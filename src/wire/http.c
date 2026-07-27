/* http.c — the parser and the writer. Not protocol; see wire/http.h for the
 * list of constructs this file refuses and why each one is refused.
 *
 * Read it in four parts, in this order:
 *
 *   1. the classifiers        which bytes a token, a value and a target admit
 *   2. the framing predicate  where does the header block end
 *   3. the parser             request line, then header lines, then the rules
 *   4. the writer             one status line, five possible headers, one body
 *
 * Part 3 ends in oe_http_check_framing, which is the one function in the
 * program whose entire job is to refuse ambiguity. Every smuggling rule in the
 * header's list is a line in it, deliberately, so that "how do you know you
 * handled duplicate Content-Length" is answered by pointing rather than by
 * searching.
 *
 * Nothing here allocates and nothing here can block. The only memory this file
 * writes to is the caller's oe_http_req and the caller's oe_buf. */

#include "wire/http.h"

#include "wire/bytes.h"
#include "wire/limits.h"

#include <string.h>

/* Every refusal goes through here, so that a status code and an oe_err are set
 * in the same expression and can never drift apart. It is a function rather
 * than a macro because there is nothing to hide: it assigns and returns. */
static oe_err refuse(int *out_status, int status, oe_err e)
{
    *out_status = status;
    return e;
}

/* --- 1. the classifiers -----------------------------------------------------
 * All three take a char and are total over every one of the 256 values, for the
 * reason wire/str.h bans <ctype.h>: a plain char is signed on most machines and
 * every byte here came off a socket. */

/* RFC 7230 §3.2.6 tchar: what a method name and a field name may contain.
 * Notice what is absent — space, tab, colon, and every control character — and
 * that absence is what makes `Content-Length : 5` a syntax error here rather
 * than a header with an interesting name. */
static bool is_tchar(char c)
{
    switch (c) {
    case '!': case '#': case '$': case '%': case '&': case '\'':
    case '*': case '+': case '-': case '.': case '^': case '_':
    case '`': case '|': case '~':
        return true;
    default:
        break;
    }
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z')
        || (c >= 'A' && c <= 'Z');
}

/* What a field value may contain. HTAB and printable US-ASCII, plus obs-text
 * (0x80..0xFF), which RFC 7230 deprecates but which real clients still put in a
 * User-Agent — refusing a whole request over one of those would be an interop
 * bug wearing a security costume. What is refused is every control character,
 * because a control character in a value is either a NUL smuggled past a C
 * string or a terminator the peer is hoping we disagree about. */
static bool is_field_byte(char c)
{
    unsigned char u = (unsigned char) c;
    return u == 0x09u || (u >= 0x20u && u != 0x7fu);
}

/* What a request target may contain: visible US-ASCII and nothing else.
 * SAFETY: the target is the one attacker-controlled span this file ever writes
 * back out, in the `location` of a 307. The alphabet is enforced in TWO places
 * — here, on the way in, and again in res_is_writable() on the way out — and
 * that is not belt-and-braces, it is the only way the property holds for every
 * caller. Enforcing it at parse time alone makes header injection impossible
 * only for slices that came out of THIS file's parser; oe_http_res_write is
 * public, the router above will hand it values routing chose, and a
 * percent-decoded path (see the note at the top of http.h) can contain CR, LF
 * and NUL by construction. */
static bool is_target_byte(char c)
{
    unsigned char u = (unsigned char) c;
    return u > 0x20u && u < 0x7fu;
}

static bool all_bytes(oe_str s, bool (*pred)(char))
{
    size_t i;

    for (i = 0; i < s.n; i++) {
        if (!pred(s.p[i])) {
            return false;
        }
    }
    return true;
}

/* --- 2. the framing predicate ------------------------------------------------ */

oe_http_head_state oe_http_head_scan(const char *p, size_t n, size_t *inout_scanned,
                                     size_t *out_len)
{
    size_t cap = oe_min_size(n, OE_HTTP_MAX_HEADER_BYTES);
    size_t i;

    if (p == NULL || out_len == NULL || inout_scanned == NULL) {
        return OE_HTTP_HEAD_INCOMPLETE;
    }

    /* SAFETY (availability): the scan RESUMES. Without the cursor a connection
     * loop rescans the whole accumulated buffer after every read, and the peer
     * chooses how many bytes each read returns — so a peer dribbling 32 KiB one
     * byte at a time costs 5.4e8 byte comparisons for 32 KiB sent, about 250x
     * amplification, and it is all spent BEFORE the handshake deadline can
     * expire. The per-call cost was already bounded; it is the number of calls
     * that is attacker-controlled, and only a cursor bounds the product. */
    i = oe_min_size(*inout_scanned, cap);

    /* Find the first EMPTY line, whatever the peer used to end its lines. The
     * strict rule (CRLF and only CRLF) belongs to the parser: this function's
     * job is to decide when there are enough bytes to hand over, and answering
     * "never" to a request spelled with bare LF just turns a 400 into a
     * timeout.
     *
     * "The line before this '\n' was empty" is decided from the two bytes
     * before it rather than from a running line_start, which is what makes
     * resuming possible at all: the state a resumed scan would have needed is
     * still sitting in the caller's buffer, and the caller has promised not to
     * move it. */
    for (; i < cap; i++) {
        if (p[i] != '\n') {
            continue;
        }
        if (i == 0                                             /* "\n"      */
            || (i == 1 && p[0] == '\r')                        /* "\r\n"    */
            || p[i - 1] == '\n'                                /* "...\n\n" */
            || (p[i - 1] == '\r' && i >= 2 && p[i - 2] == '\n')) { /* \n\r\n */
            *out_len       = i + 1;
            *inout_scanned = i + 1;
            return OE_HTTP_HEAD_COMPLETE;
        }
    }
    *inout_scanned = i;

    /* No blank line, and we have already looked at as much as we will ever
     * accept: the peer is either broken or filling our buffer on purpose. */
    if (n >= OE_HTTP_MAX_HEADER_BYTES) {
        return OE_HTTP_HEAD_TOO_LONG;
    }
    return OE_HTTP_HEAD_INCOMPLETE;
}

/* --- 3. the parser ----------------------------------------------------------- */

/* Cut one CRLF-terminated line off the front of `region`, refusing every other
 * spelling of a line ending. This is where "reject a bare CR or LF" actually
 * happens, and it happens once for the request line and once per header, so
 * there is no line in the block that escapes the rule. */
static oe_err next_line(oe_str *region, oe_str *line)
{
    size_t i;

    for (i = 0; i < region->n; i++) {
        char c = region->p[i];

        if (c == '\n' || c == '\0') {
            return OE_EPROTO; /* bare LF, or a NUL smuggled into the block */
        }
        if (c == '\r') {
            if (i + 1 >= region->n || region->p[i + 1] != '\n') {
                return OE_EPROTO; /* bare CR */
            }
            *line   = oe_str_of(region->p, i);
            *region = oe_str_of(region->p + i + 2, region->n - i - 2);
            return OE_OK;
        }
    }
    /* The region is every line before the blank one, so it ends with CRLF by
     * construction and we cannot get here. Returning an error rather than
     * asserting keeps the function total for a caller we have not written yet. */
    return OE_EPROTO;
}

static oe_http_method method_of(oe_str m)
{
    if (oe_str_eq(m, OE_STR("GET"))) {
        return OE_HTTP_M_GET;
    }
    if (oe_str_eq(m, OE_STR("POST"))) {
        return OE_HTTP_M_POST;
    }
    if (oe_str_eq(m, OE_STR("HEAD"))) {
        return OE_HTTP_M_HEAD;
    }
    if (oe_str_eq(m, OE_STR("PUT"))) {
        return OE_HTTP_M_PUT;
    }
    if (oe_str_eq(m, OE_STR("DELETE"))) {
        return OE_HTTP_M_DELETE;
    }
    if (oe_str_eq(m, OE_STR("PATCH"))) {
        return OE_HTTP_M_PATCH;
    }
    if (oe_str_eq(m, OE_STR("OPTIONS"))) {
        return OE_HTTP_M_OPTIONS;
    }
    return OE_HTTP_M_OTHER;
}

/* METHOD SP target SP HTTP/1.x — three fields, two spaces, no leeway. RFC 7230
 * §3.1.1 permits a server to be liberal about the whitespace here; being
 * liberal about whitespace in a request line is how two programs come to
 * disagree about where the target ends, so we are not. */
static oe_err parse_request_line(oe_str line, oe_http_req *req, int *st)
{
    oe_str rest, version;

    if (!oe_str_split(line, ' ', &req->method_text, &rest)) {
        return refuse(st, 400, OE_EPROTO);
    }
    if (!oe_str_split(rest, ' ', &req->target, &version)) {
        return refuse(st, 400, OE_EPROTO);
    }
    if (req->method_text.n == 0 || !all_bytes(req->method_text, is_tchar)) {
        return refuse(st, 400, OE_EPROTO);
    }
    req->method = method_of(req->method_text);

    /* Exactly eight bytes, HTTP/<digit>.<digit>. A version we recognise the
     * shape of but cannot speak is 505; anything else is not a request line at
     * all, so it is 400. The distinction matters to a peer trying to work out
     * whether to retry. */
    if (version.n != 8 || memcmp(version.p, "HTTP/", 5) != 0
        || !oe_is_digit(version.p[5]) || version.p[6] != '.'
        || !oe_is_digit(version.p[7])) {
        return refuse(st, 400, OE_EPROTO);
    }
    if (version.p[5] != '1' || (version.p[7] != '0' && version.p[7] != '1')) {
        return refuse(st, 505, OE_EPROTO);
    }
    req->minor = version.p[7] - '0';

    if (req->target.n > OE_HTTP_MAX_TARGET) {
        return refuse(st, 414, OE_ETOOBIG);
    }
    if (req->target.n == 0 || !all_bytes(req->target, is_target_byte)) {
        return refuse(st, 400, OE_EPROTO);
    }
    /* Origin-form only. An absolute-form target ("http://elsewhere/x") carries
     * a second, disagreeing statement of who this request is for, and the
     * authority-form and asterisk-form exist for CONNECT and OPTIONS *, neither
     * of which anything above us serves. */
    if (req->target.p[0] != '/') {
        return refuse(st, 400, OE_EPROTO);
    }
    (void) oe_str_split(req->target, '?', &req->path, &req->query);
    return OE_OK;
}

static oe_err parse_header_line(oe_str line, oe_http_req *req, int *st)
{
    oe_http_header *h;
    oe_str          name, value;

    /* obs-fold: a header line beginning with space or tab continues the one
     * before it. Deprecated by RFC 7230 §3.2.4, which also says a server MAY
     * reject it with 400 — and every smuggling technique that survives a modern
     * proxy uses it, because the proxy and the origin fold differently. */
    if (line.n > 0 && (line.p[0] == ' ' || line.p[0] == '\t')) {
        return refuse(st, 400, OE_EPROTO);
    }
    if (!oe_str_split(line, ':', &name, &value)) {
        return refuse(st, 400, OE_EPROTO);
    }
    /* No whitespace before the colon: `Content-Length : 5` is a header named
     * "Content-Length " to a program that trims and a syntax error to one that
     * does not, and that difference of opinion is the whole attack. Space and
     * tab are not tchar, so this check is already written. */
    if (name.n == 0 || !all_bytes(name, is_tchar)) {
        return refuse(st, 400, OE_EPROTO);
    }
    value = oe_str_trim_ows(value);
    if (!all_bytes(value, is_field_byte)) {
        return refuse(st, 400, OE_EPROTO);
    }
    /* A header block can be small in bytes and still be thousands of fields, so
     * the count is capped separately from the byte total. Both answer 431. */
    if (req->header_count >= (size_t) OE_HTTP_MAX_HEADERS) {
        return refuse(st, 431, OE_ETOOBIG);
    }
    h        = &req->headers[req->header_count++];
    h->name  = name;
    h->value = value;
    return OE_OK;
}

/* THE SMUGGLING RULES, all of them, in one pass over the parsed headers.
 *
 * The shape of this function is the point: it makes no attempt to reconcile
 * conflicting framing information, because reconciling is exactly what the two
 * programs in a smuggling attack do differently. Ambiguity is a status code. */
static oe_err oe_http_check_framing(oe_http_req *req, int *st)
{
    size_t i;
    size_t cl_seen   = 0;
    size_t host_seen = 0;

    for (i = 0; i < req->header_count; i++) {
        oe_str name = req->headers[i].name;
        oe_str val  = req->headers[i].value;

        /* Refused entirely, and refused before the value is looked at: this
         * program has no chunked decoder, so the only question worth asking is
         * whether the header is present. A server that ignores an unknown
         * Transfer-Encoding while honouring Content-Length is the classic
         * TE.CL desync. */
        if (oe_str_ieq(name, OE_STR("transfer-encoding"))) {
            return refuse(st, 501, OE_EPROTO);
        }

        if (oe_str_ieq(name, OE_STR("content-length"))) {
            uint64_t claimed_body;

            /* Duplicate, even when the two values agree: a request that states
             * its length twice was written by something that wanted a
             * disagreement. */
            if (++cl_seen > 1) {
                return refuse(st, 400, OE_EPROTO);
            }
            /* Strictly 1*DIGIT, overflow-checked, no sign, no leeway. This is
             * the function that makes "-1", "+5", "0x10", "5, 5" and " " all
             * fail instead of quietly becoming a number. */
            if (!oe_parse_u64(val, &claimed_body)) {
                return refuse(st, 400, OE_EPROTO);
            }
            if (!oe_room_ok(0, claimed_body, OE_HTTP_MAX_BODY)
                || !oe_size_from_u64(claimed_body, &req->content_length)) {
                return refuse(st, 413, OE_ETOOBIG);
            }
        }

        if (oe_str_ieq(name, OE_STR("host"))) {
            if (++host_seen > 1) {
                return refuse(st, 400, OE_EPROTO);
            }
            /* SAFETY: this value is reflected into the `location` of a 307, so
             * it is held to the target's alphabet and not the looser one every
             * other field value gets. */
            if (val.n == 0 || !all_bytes(val, is_target_byte)) {
                return refuse(st, 400, OE_EPROTO);
            }
            req->host = val;
        }
    }

    /* RFC 7230 §5.4: an HTTP/1.1 request without exactly one Host is invalid,
     * and a server MUST respond 400. We need it for the redirect anyway. */
    if (host_seen == 0 && req->minor >= 1) {
        return refuse(st, 400, OE_EPROTO);
    }
    return OE_OK;
}

oe_err oe_http_parse(const char *p, size_t n, oe_http_req *req, int *out_status)
{
    oe_str line   = oe_str_empty();
    oe_str region = oe_str_empty();
    size_t head_len;
    size_t scanned;

    if (req == NULL || out_status == NULL || (p == NULL && n != 0)) {
        return OE_EUSAGE;
    }
    *out_status = 0;
    memset(req, 0, sizeof *req);

    /* A fresh cursor every time. This function is a one-shot parse of bytes the
     * caller already holds, so there is nothing to resume: the amplification the
     * cursor defends against is in the READ LOOP, and the read loop keeps its
     * own. */
    head_len = 0;
    scanned  = 0;
    switch (oe_http_head_scan(p, n, &scanned, &head_len)) {
    case OE_HTTP_HEAD_INCOMPLETE:
        return OE_EAGAIN;
    case OE_HTTP_HEAD_TOO_LONG:
        return refuse(out_status, 431, OE_ETOOBIG);
    case OE_HTTP_HEAD_COMPLETE:
        break;
    }
    req->head_len = head_len;

    /* The scan is lenient about the blank line; the parse is not. Everything
     * the scan accepted that is not CRLF-terminated dies here, with a status
     * code, instead of being interpreted by two programs in two ways. */
    if (head_len < 4 || memcmp(p + head_len - 4, "\r\n\r\n", 4) != 0) {
        return refuse(out_status, 400, OE_EPROTO);
    }

    /* Everything except the terminating blank line's own CRLF. Each line in
     * here still carries its CRLF, which is what next_line consumes. */
    region = oe_str_of(p, head_len - 2);

    if (next_line(&region, &line) != OE_OK) {
        return refuse(out_status, 400, OE_EPROTO);
    }
    OE_TRY(parse_request_line(line, req, out_status));

    while (region.n > 0) {
        if (next_line(&region, &line) != OE_OK) {
            return refuse(out_status, 400, OE_EPROTO);
        }
        OE_TRY(parse_header_line(line, req, out_status));
    }
    OE_TRY(oe_http_check_framing(req, out_status));

    /* The body is a slice, so "waiting for the body" costs nothing and copies
     * nothing: either the bytes are already resident or they are not. */
    if (n - head_len < req->content_length) {
        return OE_EAGAIN;
    }
    req->body = oe_str_of(p + head_len, req->content_length);
    return OE_OK;
}

bool oe_http_header_get(const oe_http_req *req, oe_str name, oe_str *out_value)
{
    size_t i;

    if (req == NULL || out_value == NULL) {
        return false;
    }
    for (i = 0; i < req->header_count; i++) {
        if (oe_str_ieq(req->headers[i].name, name)) {
            *out_value = req->headers[i].value;
            return true;
        }
    }
    return false;
}

/* --- 4. the writer ------------------------------------------------------------ */

const char *oe_http_reason(int status)
{
    static const struct {
        int         status;
        const char *reason;
    } table[] = {
        { 200, "OK" },
        { 307, "Temporary Redirect" },
        { 400, "Bad Request" },
        { 404, "Not Found" },
        { 405, "Method Not Allowed" },
        { 413, "Content Too Large" },
        { 414, "URI Too Long" },
        { 422, "Unprocessable Content" },
        { 431, "Request Header Fields Too Large" },
        { 500, "Internal Server Error" },
        { 501, "Not Implemented" },
        { 505, "HTTP Version Not Supported" }
    };
    size_t i;

    for (i = 0; i < sizeof table / sizeof table[0]; i++) {
        if (table[i].status == status) {
            return table[i].reason;
        }
    }
    /* A status this program does not emit still gets a syntactically valid
     * reason phrase, because a logger or a test harness must not be the thing
     * that produces a malformed status line. */
    return "Unknown";
}

/* The Allow mask, rendered. Our routes take exactly one method each, so the
 * order is only ever theoretical — but a fixed order is still worth having,
 * because a header whose bytes depend on hash iteration order is a header no
 * test can pin. (Upstream's does; it joins a Python set.) */
static void put_allow(oe_buf *b, unsigned mask)
{
    static const struct {
        unsigned    bit;
        const char *name;
    } bits[] = {
        { OE_HTTP_ALLOW_GET, "GET" },
        { OE_HTTP_ALLOW_HEAD, "HEAD" },
        { OE_HTTP_ALLOW_POST, "POST" },
        { OE_HTTP_ALLOW_PUT, "PUT" },
        { OE_HTTP_ALLOW_DELETE, "DELETE" },
        { OE_HTTP_ALLOW_PATCH, "PATCH" },
        { OE_HTTP_ALLOW_OPTIONS, "OPTIONS" }
    };
    bool   first = true;
    size_t i;

    oe_buf_put_cstr(b, "allow: ");
    for (i = 0; i < sizeof bits / sizeof bits[0]; i++) {
        if ((mask & bits[i].bit) == 0u) {
            continue;
        }
        if (!first) {
            oe_buf_put_cstr(b, ", ");
        }
        oe_buf_put_cstr(b, bits[i].name);
        first = false;
    }
    oe_buf_put_cstr(b, "\r\n");
}

/* A content-type is a field value, minus the two bytes that end a field. HTAB
 * and obs-text are tolerated in an INBOUND value because real clients send
 * them; there is no reason to tolerate either in a value we are choosing, so
 * this is the tighter alphabet. */
static bool is_ct_byte(char c)
{
    unsigned char u = (unsigned char) c;
    return u >= 0x20u && u != 0x7fu;
}

/* SAFETY: the gate for every span this writer reflects. Four of the six fields
 * of an oe_http_res are spans a CALLER chose, and three of them come from the
 * peer by way of the router. A CR or an LF in any of them ends the header block
 * early and everything after it is a second response of the attacker's design —
 * verified: a target carrying CRLF produces `location: http://h/health\r\n
 * x-injected: yes\r\n\r\nHTTP/1.1 200 OK...`.
 *
 * The answer is to refuse the WHOLE response rather than to sanitise a field.
 * Escaping produces a response nobody asked for; refusing produces no bytes at
 * all and a latched buffer, and the caller already checks oe_buf_ok() once
 * before anything goes out. Half a response is never mistaken for a response —
 * the same rule the arena and the frame writer keep. */
static bool res_is_writable(const oe_http_res *res)
{
    return all_bytes(res->content_type, is_ct_byte)
        && all_bytes(res->redirect_host, is_target_byte)
        && all_bytes(res->redirect_path, is_target_byte)
        && all_bytes(res->redirect_query, is_target_byte);
}

void oe_http_res_write(oe_buf *out, const oe_http_res *res, oe_http_method method)
{
    if (res == NULL) {
        return;
    }
    if (!res_is_writable(res)) {
        oe_buf_poison(out);
        return;
    }

    /* Field names are lower-case because that is what the reference stack puts
     * on the wire, and byte-exactness is the point of this project. HTTP itself
     * does not care. */
    oe_buf_put_cstr(out, "HTTP/1.1 ");
    oe_buf_put_u64(out, (uint64_t) (res->status < 0 ? 0 : res->status));
    oe_buf_put_char(out, ' ');
    oe_buf_put_cstr(out, oe_http_reason(res->status));
    oe_buf_put_cstr(out, "\r\n");

    if (res->allow != 0u) {
        put_allow(out, res->allow);
    }

    /* Always emitted, even when zero, and emitted for a HEAD whose body is
     * suppressed: content-length describes the body the equivalent GET would
     * have returned. A response with neither a content-length nor a chunked
     * encoding is delimited by the close, which is exactly the ambiguity this
     * file exists to avoid. */
    oe_buf_put_cstr(out, "content-length: ");
    oe_buf_put_u64(out, (uint64_t) res->body.n);
    oe_buf_put_cstr(out, "\r\n");

    if (res->content_type.n > 0) {
        oe_buf_put_cstr(out, "content-type: ");
        oe_buf_put_str(out, res->content_type);
        oe_buf_put_cstr(out, "\r\n");
    }

    if (res->redirect_host.n > 0) {
        /* Always http://, never https://. A server behind an ingress that
         * terminates TLS cannot tell how it was reached, so it guesses, and it
         * guesses wrong — the reference does the same thing, and a client that
         * follows this redirect across a TLS boundary downgrades. Reproduced
         * because it is on the wire, and named here because it is a trap. */
        oe_buf_put_cstr(out, "location: http://");
        oe_buf_put_str(out, res->redirect_host);
        oe_buf_put_str(out, res->redirect_path);
        oe_buf_put_str(out, res->redirect_query);
        oe_buf_put_cstr(out, "\r\n");
    }

    /* One request per connection, stated to the peer rather than assumed. Every
     * keep-alive hazard in the header's list needs a connection the peer can
     * put a second request on, and this line is why there is not one. */
    oe_buf_put_cstr(out, "connection: close\r\n\r\n");

    switch (method) {
    case OE_HTTP_M_HEAD:
        break; /* headers of the GET response, none of its body */
    case OE_HTTP_M_OTHER:
    case OE_HTTP_M_GET:
    case OE_HTTP_M_POST:
    case OE_HTTP_M_PUT:
    case OE_HTTP_M_DELETE:
    case OE_HTTP_M_PATCH:
    case OE_HTTP_M_OPTIONS:
        oe_buf_put_str(out, res->body);
        break;
    }
}

/* --- the four defaults --------------------------------------------------------
 * Corpus cases 6, 7, 8 and 10/11. The bytes below are transcribed from that
 * capture; the only difference between what this writes and what the reference
 * wrote is the pair of headers only the reference can produce, `date` (a wall
 * clock, which nothing in this layer has) and `server: uvicorn` (a claim that
 * would be false). Header ORDER is the reference's, including the fact that
 * `allow` precedes content-length while `location` follows it. */

void oe_http_res_init(oe_http_res *res, int status)
{
    if (res != NULL) {
        memset(res, 0, sizeof *res);
        res->status = status;
    }
}

void oe_http_res_json(oe_http_res *res, int status, oe_str body)
{
    oe_http_res_init(res, status);
    if (res != NULL) {
        res->content_type = OE_STR(OE_HTTP_CT_JSON);
        res->body         = body;
    }
}

void oe_http_res_not_found(oe_http_res *res)
{
    oe_http_res_json(res, 404, OE_STR(OE_HTTP_BODY_NOT_FOUND));
}

void oe_http_res_not_allowed(oe_http_res *res, unsigned allow)
{
    oe_http_res_json(res, 405, OE_STR(OE_HTTP_BODY_NOT_ALLOWED));
    if (res != NULL) {
        res->allow = allow;
    }
}

void oe_http_res_redirect_slash(oe_http_res *res, oe_str host, oe_str target)
{
    oe_str path, query;

    if (res == NULL) {
        return;
    }
    /* The query is kept with its '?' attached, so a target ending in a bare '?'
     * redirects to a target ending in a bare '?' — faithful round-tripping
     * costs one slice and saves a conversation about a corner case. */
    if (oe_str_split(target, '?', &path, &query)) {
        query = oe_str_of(target.p + path.n, target.n - path.n);
    }
    while (path.n > 0 && path.p[path.n - 1] == '/') {
        path.n--;
    }

    oe_http_res_init(res, 307);
    res->redirect_host  = host;
    res->redirect_path  = path;
    res->redirect_query = query;
}
