/* fuzz_http.c — the HTTP/1.1 request parser, and the smuggling invariants.
 * Not protocol; see docs/FUZZING.md.
 *
 * THREE ENTRY POINTS, IN THE ORDER A CONNECTION MEETS THEM.
 *
 *   oe_http_head_scan   the framing predicate, called after every read. It is
 *                       fuzzed INCREMENTALLY, one byte at a time, because its
 *                       whole reason for taking a cursor is that a peer chooses
 *                       how many reads a request arrives in — and a cursor is
 *                       exactly the sort of state that is right for one arrival
 *                       pattern and wrong for another.
 *   oe_http_parse       bytes to a struct of slices. Every slice must point
 *                       inside the buffer it was cut from, and the head/body
 *                       split must add up: those two facts are what "no request
 *                       smuggling" reduces to at this layer.
 *   oe_http_handle      the whole stateless transport, from raw bytes to a
 *                       complete response. The response is then re-read by this
 *                       file's own miniature response checker, because a
 *                       content-length that disagrees with the body it precedes
 *                       is the same defect on the way out as on the way in.
 *
 * THE PROPERTY WORTH STATING TWICE.
 *   A parse of n bytes must produce head_len + content_length <= n. If it ever
 *   produced more, we would be reporting a body that continues past what the
 *   peer sent — reading somebody else's bytes — and if it produced a
 *   content_length disagreeing with body.n, the router downstream would be
 *   parsing JSON out of a span nobody validated. Both are checked on every
 *   input that parses.
 */

#include "fuzz.h"

#include "counter_env.h"
#include "openenv/embed.h"
#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/http.h"
#include "wire/limits.h"
#include "wire/str.h"

#include <stdbool.h>
#include <string.h>

const char *const oe_fz_name = "http";

/* The request grammar, as tokens. A mutator that has to discover "\r\n\r\n" by
 * chance never reaches the parser at all; with these it starts there. */
/* clang-format off */
const oe_str oe_fz_dict[] = {
    OE_STR_INIT("GET "), OE_STR_INIT("HEAD "), OE_STR_INIT("POST "),
    OE_STR_INIT("PUT "), OE_STR_INIT("DELETE "), OE_STR_INIT("PATCH "),
    OE_STR_INIT("OPTIONS "), OE_STR_INIT("TRACE "),
    OE_STR_INIT(" HTTP/1.1\r\n"), OE_STR_INIT(" HTTP/1.0\r\n"),
    OE_STR_INIT(" HTTP/2.0\r\n"), OE_STR_INIT(" HTTP/1.9\r\n"),
    OE_STR_INIT("\r\n"), OE_STR_INIT("\r\n\r\n"), OE_STR_INIT("\n\n"),
    OE_STR_INIT("\r"), OE_STR_INIT("\n"), OE_STR_INIT("\t"), OE_STR_INIT(" "),
    OE_STR_INIT("Host: 127.0.0.1:8000\r\n"), OE_STR_INIT("Host: \r\n"),
    OE_STR_INIT("Host: a\r\nHost: b\r\n"),
    OE_STR_INIT("Content-Length: 0\r\n"), OE_STR_INIT("Content-Length: 1\r\n"),
    OE_STR_INIT("Content-Length: -1\r\n"), OE_STR_INIT("Content-Length: 0, 0\r\n"),
    OE_STR_INIT("content-length: 018446744073709551617\r\n"),
    OE_STR_INIT("Transfer-Encoding: chunked\r\n"),
    OE_STR_INIT("Transfer-Encoding: identity\r\n"),
    OE_STR_INIT("Connection: close\r\n"), OE_STR_INIT("Connection: keep-alive\r\n"),
    OE_STR_INIT("Expect: 100-continue\r\n"),
    OE_STR_INIT("Content-Type: application/json\r\n"),
    OE_STR_INIT("Content-Type: text/plain\r\n"),
    OE_STR_INIT("Upgrade: websocket\r\n"), OE_STR_INIT("Connection: Upgrade\r\n"),
    OE_STR_INIT("Sec-WebSocket-Key: MDEyMzQ1Njc4OWFiY2RlZg==\r\n"),
    OE_STR_INIT("Sec-WebSocket-Version: 13\r\n"),
    OE_STR_INIT("/health"), OE_STR_INIT("/metadata"), OE_STR_INIT("/schema"),
    OE_STR_INIT("/state"), OE_STR_INIT("/reset"), OE_STR_INIT("/step"),
    OE_STR_INIT("/mcp"), OE_STR_INIT("/openapi.json"),
    OE_STR_INIT("/list_environments"), OE_STR_INIT("/ws"), OE_STR_INIT("/health/"),
    OE_STR_INIT("/../"), OE_STR_INIT("//"), OE_STR_INIT("?a=b"),
    OE_STR_INIT("#frag"), OE_STR_INIT("%2e%2e"), OE_STR_INIT("http://x/y"),
    OE_STR_INIT("{\"seed\":1}"), OE_STR_INIT("{}"),
    OE_STR_INIT("{\"action\":{\"amount\":2,\"note\":\"\"}}"),
    { NULL, 0 }
};
/* clang-format on */

/* Is `s` a slice of p[0..n)?
 *
 * IT ASKS THE QUESTION C WILL NOT ANSWER, and that is stated rather than hidden.
 * Comparing two pointers that are not into the same object is undefined, so a
 * `false` from this function is a verdict the standard does not owe us — which
 * is exactly why no code in the LIBRARY does this, and why wire/json.h's
 * oe_json_str_is_slice carries the same paragraph. It lives here, in a test,
 * because the alternative is not checking that a parser's slices point into the
 * buffer it was given, and on every implementation this program will ever be
 * built for the comparison means what it looks like it means. */
static bool inside(oe_str s, const char *p, size_t n)
{
    if (s.p == NULL) {
        return s.n == 0;
    }
    if (s.p < p || s.p > p + n) {
        return false;
    }
    return s.n <= (size_t) (p + n - s.p);
}

/* oe_str_chr writes through its out-parameter unconditionally, so it has no
 * NULL form; this is the "is it in there at all" question the checks below ask
 * a dozen times. */
static bool has_byte(oe_str s, char c)
{
    size_t at = 0;

    return oe_str_chr(s, c, &at);
}

/* Everything oe_http_parse promises about a request it accepted. */
static void check_request(const oe_http_req *req, const char *p, size_t n)
{
    size_t i;

    OE_FZ_CHECK(req->head_len <= n);
    OE_FZ_CHECK(req->head_len >= 4); /* a request line and a blank line, at least */
    OE_FZ_CHECK(req->content_length <= n - req->head_len);
    OE_FZ_CHECK(req->body.n == req->content_length);
    OE_FZ_CHECK(req->content_length <= OE_HTTP_MAX_BODY);
    OE_FZ_CHECK(req->header_count <= OE_HTTP_MAX_HEADERS);
    OE_FZ_CHECK(req->target.n <= OE_HTTP_MAX_TARGET);
    OE_FZ_CHECK(req->minor == 0 || req->minor == 1);

    /* Every slice is a view into the caller's bytes and nothing else. */
    OE_FZ_CHECK(inside(req->method_text, p, n));
    OE_FZ_CHECK(inside(req->target, p, n));
    OE_FZ_CHECK(inside(req->path, p, n));
    OE_FZ_CHECK(inside(req->query, p, n));
    OE_FZ_CHECK(inside(req->host, p, n));
    OE_FZ_CHECK(inside(req->body, p, n));

    /* The target is the path and the query, and the query never carries its
     * own '?': target.n is path.n + query.n, plus one for the separator when
     * there is a query at all. */
    OE_FZ_CHECK(req->path.n <= req->target.n);
    OE_FZ_CHECK(req->query.n <= req->target.n);

    for (i = 0; i < req->header_count; i++) {
        OE_FZ_CHECK(inside(req->headers[i].name, p, n));
        OE_FZ_CHECK(inside(req->headers[i].value, p, n));
        OE_FZ_CHECK(req->headers[i].name.n > 0);
        /* A field name is a token: no space, no colon, no control byte. This is
         * the check that stands between us and a header a proxy would split
         * differently than we do. */
        OE_FZ_CHECK(!has_byte(req->headers[i].name, ' '));
        OE_FZ_CHECK(!has_byte(req->headers[i].name, ':'));
        OE_FZ_CHECK(!has_byte(req->headers[i].name, '\r'));
        OE_FZ_CHECK(!has_byte(req->headers[i].name, '\n'));
        OE_FZ_CHECK(!has_byte(req->headers[i].value, '\r'));
        OE_FZ_CHECK(!has_byte(req->headers[i].value, '\n'));
    }
    /* Host is mandatory in HTTP/1.1 and the parser guarantees it is printable
     * ASCII, so a routing decision made on it cannot smuggle a control byte. */
    for (i = 0; i < req->host.n; i++) {
        unsigned char c = (unsigned char) req->host.p[i];

        OE_FZ_CHECK(c >= 0x20 && c < 0x7f);
    }
}

/* The framing predicate, driven the way a slow peer drives it: one byte per
 * read, with the cursor carried across every call. Two things must hold —
 * the cursor never moves backwards, and the answer is the same one a single
 * arrival of all n bytes would have produced. */
static void scan_incrementally(const char *p, size_t n)
{
    size_t             cursor = 0;
    size_t             len    = 0;
    size_t             i;
    oe_http_head_state st       = OE_HTTP_HEAD_INCOMPLETE;
    size_t             prev     = 0;
    size_t             at_once  = 0;
    oe_http_head_state st_once;

    for (i = 0; i < n && st == OE_HTTP_HEAD_INCOMPLETE; i++) {
        st = oe_http_head_scan(p, i + 1, &cursor, &len);
        OE_FZ_CHECK(cursor >= prev);
        OE_FZ_CHECK(cursor <= i + 1);
        prev = cursor;
    }
    if (st == OE_HTTP_HEAD_COMPLETE) {
        OE_FZ_CHECK(len > 0 && len <= n);
    }

    cursor  = 0;
    st_once = oe_http_head_scan(p, n, &cursor, &at_once);
    /* Byte-at-a-time stops at the first complete head; all-at-once sees the
     * same bytes and must reach the same verdict about the same prefix. */
    OE_FZ_CHECK(st == st_once || st == OE_HTTP_HEAD_INCOMPLETE);
    if (st == st_once && st == OE_HTTP_HEAD_COMPLETE) {
        OE_FZ_CHECK(len == at_once);
    }
}

/* A response is a status line, headers, a blank line and exactly
 * content-length bytes. This re-reads our own output far enough to prove those
 * four agree — the same arithmetic the request side is checked for, applied to
 * the direction where WE are the one making the claim.
 *
 * `head_only` is true for a HEAD request, where content-length deliberately
 * describes the body the equivalent GET would have returned and no body
 * follows. That is HTTP's rule and not a special case of ours, but a checker
 * that did not know it would call every HEAD response a length bug. */
static void check_response(oe_str r, bool head_only)
{
    oe_str rest = r;
    oe_str line = oe_str_empty();
    size_t body_at;
    bool   have_len = false;
    size_t claimed  = 0;
    size_t i;

    OE_FZ_CHECK(r.n >= 12);
    OE_FZ_CHECK(memcmp(r.p, "HTTP/1.1 ", 9) == 0);
    for (i = 9; i < 12; i++) {
        OE_FZ_CHECK(oe_is_digit(r.p[i]));
    }

    /* Walk the header block. Every line ends CRLF, and the blank line ends it. */
    rest = oe_str_of(r.p + 9, r.n - 9);
    for (;;) {
        size_t at = 0;

        OE_FZ_CHECK(oe_str_chr(rest, '\n', &at));
        OE_FZ_CHECK(at > 0 && rest.p[at - 1] == '\r');
        line = oe_str_of(rest.p, at - 1);
        rest = oe_str_of(rest.p + at + 1, rest.n - at - 1);
        if (line.n == 0) {
            break; /* the blank line: the body starts here */
        }
        OE_FZ_CHECK(!has_byte(line, '\r'));
        if (oe_str_starts_with(line, OE_STR("content-length: "))) {
            oe_str v = oe_str_of(line.p + 16, line.n - 16);

            OE_FZ_CHECK(oe_parse_size(v, &claimed));
            have_len = true;
        }
    }
    body_at = (size_t) (rest.p - r.p);
    OE_FZ_CHECK(body_at <= r.n);
    /* content-length is always emitted, even when it is zero: a response
     * delimited only by the close is the ambiguity wire/http.h exists to
     * refuse. */
    OE_FZ_CHECK(have_len);
    OE_FZ_CHECK(r.n - body_at == (head_only ? (size_t) 0 : claimed));
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    const char *p         = (const char *) data;
    bool        head_only = false;
    oe_http_req req;
    int         status = -1;
    oe_err      e;
    oe_arena   *msg;

    if (p == NULL) {
        return 0; /* a zero-length input with no buffer; nothing to say */
    }
    scan_incrementally(p, size);

    /* Zeroed for the same reason src/server/http_handle.c zeroes its own copy,
     * and it is worth a sentence: the parser zeroes *req too, but only AFTER
     * its argument guard, so on OE_EUSAGE every field is whatever the stack
     * held — and `method` is read below. */
    memset(&req, 0, sizeof req);

    e = oe_http_parse(p, size, &req, &status);
    /* *out_status is ALWAYS written, so a caller that answers with it can never
     * answer with an uninitialised number. */
    OE_FZ_CHECK(status >= 0);
    if (e == OE_OK) {
        OE_FZ_CHECK(status == 0 || status == 200);
        check_request(&req, p, size);
    } else if (e == OE_EAGAIN) {
        OE_FZ_CHECK(status == 0);
    } else {
        OE_FZ_CHECK(status >= 400 && status < 600);
    }

    /* THE METHOD DECIDES THE BODY EVEN WHEN NOTHING ELSE PARSED, and this line
     * is where a fuzz run taught the oracle rather than the other way round.
     * The first version of this file asked `parse succeeded AND method is HEAD`
     * and died on `HEAD /health HTTP/1.1 ... Conne\xbdtion: close`: the 0xBD is
     * not a token byte, the parse fails with 400, and oe_http_res_write is
     * still handed r.method — so the 400 carries `content-length: 24` and no
     * body, exactly as RFC 7231 §4.3.2 requires of every response to a HEAD.
     * The parser fills `method` before it reaches the byte it rejects, so the
     * answer is well defined and it is the parser's, not the router's. */
    head_only = (req.method == OE_HTTP_M_HEAD);

    /* And now the whole transport. The environment is the one the reference
     * corpus was captured against, so a route that answers here answers with
     * the bytes t_replay.c pins. */
    msg = oe_arena_new(0, OE_CONN_MSG_MAX);
    if (msg != NULL) {
        oe_buf *out = oe_buf_new(msg);

        if (out != NULL) {
            e = oe_http_handle(&OE_COUNTER_ENV, p, size, false, msg, out);
            if (e == OE_OK) {
                OE_FZ_CHECK(oe_buf_ok(out));
                check_response(oe_buf_str(out), head_only);
            } else {
                /* The only outcome that is not a response is "not all here
                 * yet", and it appends nothing at all. */
                OE_FZ_CHECK(e == OE_EAGAIN || e == OE_ENOMEM || e == OE_EUSAGE);
                if (e == OE_EAGAIN || e == OE_EUSAGE) {
                    OE_FZ_CHECK(oe_buf_len(out) == 0);
                }
            }
        }
        oe_arena_free(msg);
    }
    return 0;
}
