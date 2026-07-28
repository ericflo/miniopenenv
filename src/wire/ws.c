/* ws.c — READ:14 — RFC 6455. Not protocol; see wire/ws.h for what this layer refuses.
 *
 * Read it in four parts, in this order:
 *
 *   1. the opening handshake   an HTTP request that asks to stop being HTTP
 *   2. one frame               THE rule list, and the only look at a frame
 *   3. writing                 two to fourteen header bytes, and the mask
 *   4. reading a message       fragments, UTF-8 across them, ping, close
 *
 * Part 2 is the file. Everything else is bookkeeping around it: a frame header
 * is fourteen bytes of pure attacker input carrying a sixty-four-bit length,
 * and validate_frame() is where every one of its bits is examined. Nothing
 * outside this file ever sees an unvalidated frame.
 *
 * Nothing here touches a descriptor except through oe_net_random, which the
 * client half calls once per frame for a masking key. */

#include "wire/ws.h"

#include "wire/base64.h"
#include "wire/bytes.h"
#include "wire/net.h"
#include "wire/sha1.h"

#include <string.h>

/* --- 1. the opening handshake ---------------------------------------------------
 *
 * RFC 6455 §4. The upgrade is an ordinary HTTP request with four fields that
 * mean "and now let us stop speaking HTTP". Three of them are constants; the
 * fourth is a nonce, and the answer to it is a digest that proves the responder
 * has read §1.3 rather than that it is anybody in particular. */

/* How many times a field name appears, and the first value found.
 *
 * SAFETY: a repeated field is refused rather than resolved. HTTP permits a
 * repeat only where the value is a comma-list, and none of these four is one,
 * so two Sec-WebSocket-Key fields mean two parties disagree about what we are
 * about to answer. Picking one is how a request-splitting bug starts; counting
 * them and saying no is one line. */
static size_t header_count(const oe_http_req *req, oe_str name, oe_str *out_value)
{
    size_t found = 0;
    size_t i;

    for (i = 0; i < req->header_count; i++) {
        if (!oe_str_ieq(req->headers[i].name, name)) {
            continue;
        }
        if (found == 0 && out_value != NULL) {
            *out_value = req->headers[i].value;
        }
        found++;
    }
    return found;
}

static bool header_once(const oe_http_req *req, oe_str name, oe_str *out_value)
{
    return header_count(req, name, out_value) == 1;
}

/* Is `token` one of the comma-separated tokens in `value`, ignoring ASCII case?
 * `Connection: keep-alive, Upgrade` is one field carrying two tokens, and a
 * client behind a proxy really does send it that way — an equality test against
 * the whole value fails those clients for no reason. */
static bool has_token(oe_str value, oe_str token)
{
    oe_str rest = value;
    oe_str item;

    while (rest.n > 0) {
        (void) oe_str_split(rest, ',', &item, &rest);
        if (oe_str_ieq(oe_str_trim_ows(item), token)) {
            return true;
        }
    }
    return false;
}

bool oe_ws_accept_token(oe_str key, char *out, size_t cap)
{
    oe_sha1_ctx   ctx;
    unsigned char digest[OE_SHA1_DIGEST_LEN];
    size_t        n = 0;

    if (out == NULL || cap < OE_WS_ACCEPT_LEN) {
        return false;
    }

    /* The digest is over the header VALUE as the peer spelled it, concatenated
     * with the GUID — not over the sixteen bytes it decodes to. Re-encoding the
     * nonce first is the classic way to compute a plausible token that no peer
     * on earth accepts. */
    oe_sha1_init(&ctx);
    if (key.n > 0) {
        oe_sha1_update(&ctx, key.p, key.n);
    }
    oe_sha1_update(&ctx, OE_WS_GUID, sizeof(OE_WS_GUID) - 1);
    oe_sha1_final(&ctx, digest);

    return oe_base64_encode(digest, sizeof digest, out, cap, &n)
        && n == OE_WS_ACCEPT_LEN;
}

oe_err oe_ws_server_check(const oe_http_req *req, oe_str *out_key, int *out_status)
{
    unsigned char nonce[OE_WS_KEY_BYTES];
    oe_str        value = oe_str_empty();
    oe_str        key   = oe_str_empty();
    size_t        got   = 0;

    if (out_status != NULL) {
        *out_status = 400;
    }
    if (req == NULL || out_key == NULL || out_status == NULL) {
        return OE_EUSAGE;
    }
    *out_key = oe_str_empty();

    /* §4.2.1: the handshake is a GET, and it is HTTP/1.1 or better. A POST that
     * carries every other field is not an upgrade with a typo, it is something
     * else entirely — most often a scanner. */
    if (req->method != OE_HTTP_M_GET || req->minor < 1) {
        return OE_EPROTO;
    }

    if (!header_once(req, OE_STR("Upgrade"), &value)
        || !has_token(value, OE_STR("websocket"))) {
        return OE_EPROTO;
    }
    if (!header_once(req, OE_STR("Connection"), &value)
        || !has_token(value, OE_STR("Upgrade"))) {
        return OE_EPROTO;
    }

    /* §4.4: an unsupported version is answered 426 and the answer NAMES the
     * version we do speak. A 400 here is technically a refusal and practically
     * a dead end, because it leaves the client with nothing to retry with. */
    if (!header_once(req, OE_STR("Sec-WebSocket-Version"), &value)) {
        return OE_EPROTO;
    }
    if (!oe_str_eq(value, OE_STR(OE_WS_VERSION))) {
        *out_status = 426;
        return OE_EPROTO;
    }

    /* §4.1: the nonce is sixteen random bytes, base64-encoded — twenty-four
     * characters, and decoding is the only way to know it really is that and
     * not twenty-four characters of something else.
     *
     * The LAX decoder, on purpose. The strict one also insists the two bits a
     * "==" group discards are zero, and the reference stack does not: it
     * completes a handshake for a nonce whose last character sets them, so
     * refusing here would fail a client the server we reproduce accepts. The
     * canonical rule is worth having in general (see wire/base64.h) and buys
     * nothing at all here, because the decoded bytes are never used — the
     * digest is taken over the header value as sent, not over what it means. */
    if (!header_once(req, OE_STR("Sec-WebSocket-Key"), &key)) {
        return OE_EPROTO;
    }
    if (key.n != OE_WS_KEY_B64_LEN) {
        return OE_EPROTO;
    }
    if (!oe_base64_decode_lax(key.p, key.n, nonce, sizeof nonce, &got)
        || got != OE_WS_KEY_BYTES) {
        return OE_EPROTO;
    }

    /* SAFETY (desync): an upgrade MUST NOT declare a body. This is the one path
     * in the program that keeps the connection alive past the request, so it is
     * the one path where the anti-smuggling rules in wire/http.c can actually be
     * cashed in — and it was the one place they were not applied. Bytes behind
     * an upgrade that declares `Content-Length: 8` are an HTTP entity body to
     * whatever sits in front of us and frame data to us, which is exactly the
     * two-programs-disagree desync oe_http_check_framing exists to eliminate
     * (verified: eight such bytes were framed as a masked TEXT plus a PING).
     *
     * An explicit `Content-Length: 0` is refused as well. It is legal HTTP and
     * it is meaningless on a handshake, so a request that carries one was
     * written by something exploring what we will tolerate. */
    if (req->content_length != 0
        || header_count(req, OE_STR("Content-Length"), NULL) != 0) {
        return OE_EPROTO;
    }

    *out_key    = key;
    *out_status = 101;
    return OE_OK;
}

void oe_ws_server_write_accept(oe_buf *out, oe_str key)
{
    char token[OE_WS_ACCEPT_LEN];

    if (!oe_ws_accept_token(key, token, sizeof token)) {
        return;
    }

    /* Header names are Title-Case here and lower-case in every JSON response
     * this program writes, which looks like an inconsistency and is not: it is
     * what the reference stack puts on the wire in each case, and byte-exactness
     * is the point. HTTP itself does not care. Absent on purpose: `Date`, which
     * needs a wall clock this layer does not have, and `server: uvicorn`, which
     * would be a lie. */
    oe_buf_put_cstr(out, "HTTP/1.1 101 Switching Protocols\r\n"
                         "Upgrade: websocket\r\n"
                         "Connection: Upgrade\r\n"
                         "Sec-WebSocket-Accept: ");
    oe_buf_put(out, token, sizeof token);
    oe_buf_put_cstr(out, "\r\n\r\n");
}

void oe_ws_server_write_refusal(oe_buf *out, int status)
{
    oe_buf_put_cstr(out, "HTTP/1.1 ");
    oe_buf_put_u64(out, (uint64_t) (status < 0 ? 0 : status));
    oe_buf_put_char(out, ' ');
    oe_buf_put_cstr(out, status == 426 ? "Upgrade Required" : oe_http_reason(status));
    oe_buf_put_cstr(out, "\r\ncontent-length: 0\r\n");
    if (status == 426) {
        oe_buf_put_cstr(out, "sec-websocket-version: " OE_WS_VERSION "\r\n");
    }
    oe_buf_put_cstr(out, "connection: close\r\n\r\n");
}

oe_err oe_ws_client_key(char *out, size_t cap)
{
    unsigned char nonce[OE_WS_KEY_BYTES];
    size_t        n = 0;

    if (out == NULL || cap < OE_WS_KEY_B64_LEN) {
        return OE_EUSAGE;
    }
    /* SAFETY: no fallback. §4.1 wants a nonce "selected randomly"; its job is to
     * stop a cache from replaying somebody else's completed handshake at us, and
     * a value derived from the clock does not do that job. If the kernel will
     * not give us entropy we do not connect. */
    OE_TRY(oe_net_random(nonce, sizeof nonce));
    if (!oe_base64_encode(nonce, sizeof nonce, out, cap, &n)
        || n != OE_WS_KEY_B64_LEN) {
        return OE_EUSAGE;
    }
    return OE_OK;
}

void oe_ws_client_write_request(oe_buf *out, oe_str host, oe_str target, oe_str key)
{
    oe_buf_put_cstr(out, "GET ");
    oe_buf_put_str(out, target);
    oe_buf_put_cstr(out, " HTTP/1.1\r\nHost: ");
    oe_buf_put_str(out, host);

    /* No Sec-WebSocket-Protocol and no Sec-WebSocket-Extensions, ever. Offering
     * permessage-deflate is how a server ends up sending compressed frames to a
     * parser that has no zlib; offering a subprotocol is how it ends up sending
     * a dialect this program cannot read. Nothing is negotiated, so nothing can
     * be negotiated away from underneath the frame reader. */
    oe_buf_put_cstr(out, "\r\nUpgrade: websocket"
                         "\r\nConnection: Upgrade"
                         "\r\nSec-WebSocket-Key: ");
    oe_buf_put_str(out, key);
    oe_buf_put_cstr(out, "\r\nSec-WebSocket-Version: " OE_WS_VERSION "\r\n\r\n");
}

/* One CRLF-or-LF-terminated line out of `rest`, with the terminator removed.
 * Lenient about the CR for the reason wire/http.c is: a peer that ends its
 * lines with a bare LF should be refused by a rule that names the problem, not
 * by a scan that never finds an end. */
static bool next_line(oe_str *rest, oe_str *line)
{
    size_t i;

    if (rest->n == 0) {
        return false;
    }
    for (i = 0; i < rest->n; i++) {
        if (rest->p[i] == '\n') {
            break;
        }
    }
    if (i == rest->n) {
        *line = *rest;
        *rest = oe_str_empty();
        return true;
    }
    *line = oe_str_of(rest->p, i);
    if (line->n > 0 && line->p[line->n - 1] == '\r') {
        line->n--;
    }
    *rest = oe_str_of(rest->p + i + 1, rest->n - i - 1);
    return true;
}

oe_err oe_ws_client_check(const char *p, size_t n, oe_str key, size_t *out_head_len)
{
    char   want[OE_WS_ACCEPT_LEN];
    size_t head           = 0;
    size_t scanned        = 0; /* one-shot: this function is handed the bytes */
    bool   saw_upgrade    = false;
    bool   saw_connection = false;
    bool   saw_accept     = false;
    oe_str rest, line, name, value;

    if (out_head_len != NULL) {
        *out_head_len = 0;
    }
    if (out_head_len == NULL || (p == NULL && n > 0)) {
        return OE_EUSAGE;
    }

    switch (oe_http_head_scan(p, n, &scanned, &head)) {
    case OE_HTTP_HEAD_INCOMPLETE:
        return OE_EAGAIN;
    case OE_HTTP_HEAD_TOO_LONG:
        return OE_EPROTO;
    case OE_HTTP_HEAD_COMPLETE:
        break;
    }

    rest = oe_str_of(p, head);
    if (!next_line(&rest, &line)) {
        return OE_EPROTO;
    }
    /* Exactly one status line means the upgrade happened. A 200 with all the
     * right fields is a server that answered the request as HTTP, and framing
     * its body as WebSocket would feed the frame parser an unrelated protocol. */
    if (!oe_str_starts_with(line, OE_STR("HTTP/1.1 101"))) {
        return OE_EPROTO;
    }
    if (line.n > 12 && line.p[12] != ' ') {
        return OE_EPROTO;
    }

    if (!oe_ws_accept_token(key, want, sizeof want)) {
        return OE_EUSAGE;
    }

    while (next_line(&rest, &line)) {
        if (line.n == 0) {
            break; /* the blank line: the head is over */
        }
        if (!oe_str_split(line, ':', &name, &value)) {
            return OE_EPROTO;
        }
        value = oe_str_trim_ows(value);
        if (oe_str_ieq(name, OE_STR("Upgrade"))) {
            saw_upgrade = has_token(value, OE_STR("websocket"));
        } else if (oe_str_ieq(name, OE_STR("Connection"))) {
            saw_connection = has_token(value, OE_STR("Upgrade"));
        } else if (oe_str_ieq(name, OE_STR("Sec-WebSocket-Accept"))) {
            /* The whole token, byte for byte. A server that echoes a wrong
             * digest has not read our request — most often a cache or a plain
             * HTTP server that answered 101 by accident. */
            saw_accept = oe_str_eq(value, oe_str_of(want, sizeof want));
        }
    }
    if (!saw_upgrade || !saw_connection || !saw_accept) {
        return OE_EPROTO;
    }

    *out_head_len = head;
    return OE_OK;
}

/* --- 2. one frame ---------------------------------------------------------------- */

const char *oe_ws_opcode_name(oe_ws_opcode op)
{
    switch (op) {
    case OE_WS_OP_CONT:
        return "CONTINUATION";
    case OE_WS_OP_TEXT:
        return "TEXT";
    case OE_WS_OP_BIN:
        return "BINARY";
    case OE_WS_OP_CLOSE:
        return "CLOSE";
    case OE_WS_OP_PING:
        return "PING";
    case OE_WS_OP_PONG:
        return "PONG";
    default:
        break;
    }
    /* Reserved, and therefore never delivered by the parser — but a frame
     * dumper is shown raw bytes and a logger must not be the thing that
     * crashes. */
    return "RESERVED";
}

bool oe_ws_close_code_valid(uint16_t code)
{
    /* §7.4.2: 3000..3999 are registered with IANA, 4000..4999 are private. Both
     * are legal on a wire and neither means anything to this layer. */
    if (code >= 3000u && code <= 4999u) {
        return true;
    }
    /* §7.4.1 and the IANA registry, minus the four that exist only for a local
     * API to report: 1004 was never assigned, 1005 means "the peer sent no
     * code", 1006 means "the socket died" and 1015 means "the TLS handshake
     * failed", so putting any of them in a frame is a claim that cannot be true
     * of a frame that arrived.
     *
     * The upper end of the registered band is 1014 and not 1011. 1012 Service
     * Restart, 1013 Try Again Later and 1014 Bad Gateway are registered, the
     * `websockets` library lists all three, and the reference server echoes
     * them cleanly — verified by sweeping 995..1019 against it. Refusing 1013
     * would fail the closing handshake with any load-shedding proxy that sends
     * it. The band that really is unassigned is 1015..2999. */
    return (code >= 1000u && code <= 1003u) || (code >= 1007u && code <= 1014u);
}

bool oe_ws_opcode_is_control(oe_ws_opcode op)
{
    /* §5.6: the high bit of the opcode is the control bit. That is why CLOSE,
     * PING and PONG are 0x8, 0x9 and 0xA and not 0x3, 0x4 and 0x5. */
    return (((unsigned) op) & 0x08u) != 0u;
}

static oe_err set_fail(oe_ws_fail *fail, uint16_t code, oe_str reason, oe_err e)
{
    fail->code   = code;
    fail->reason = reason;
    return e;
}

/* THE rule list. Every framing rule RFC 6455 states about a single frame is one
 * numbered block below, each with the close code the peer has earned. Nothing
 * else in this program reads a frame's header bits, so this function is the
 * complete answer to "which cases do you handle".
 *
 * OUR REASON STRINGS ARE NOT THE REFERENCE'S, except one. The close CODE is the
 * diagnosis and the code is what a peer acts on; the reason is prose, and ours
 * is the clearer prose. Both columns are recorded so that a reader diffing a
 * capture against the reference is not surprised by a byte difference in a
 * frame that is otherwise identical (measured against the live server):
 *
 *   rule  ours                                  the reference's
 *   1     "reserved bit set"                    "reserved bits must be 0"
 *   2     "unknown opcode"                      "invalid opcode"
 *   3     "control frame over 125 bytes"        "control frame too long"
 *   4     "non-minimal 16/64-bit length"        (accepted; see rule 4)
 *   5     "64-bit length with the sign bit set" 1009 "frame with N bytes
 *                                               exceeds limit of M bytes"
 *   6     "incorrect masking"                   "incorrect masking"
 *   7     "frame over the cap"                  same shape as rule 5's
 *   —     "truncated close code"                "close frame too short"
 *   —     "close code not permitted on the wire" "invalid status code"
 *   —     "text frame is not utf-8"             (1007 with NO reason at all)
 *
 * Rule 5 is also a code difference and not only a wording one: the reference
 * answers 1009 where we answer 1002. We keep 1002 because a length with its
 * sign bit set is a malformed header, and teaching a peer to retry with a
 * smaller number implies the number could ever have been legal.
 *
 * `claimed_len` is the peer's number and carries the prefix that says so; it
 * becomes f->payload_len only after rule 6, in the caller, through the one
 * audited narrowing in the program. */
static oe_err validate_frame(const oe_ws_frame *f, uint64_t claimed_len,
                             oe_ws_role reader_role, oe_ws_fail *fail)
{
    /* 1. RESERVED BITS (§5.2). RSV1/2/3 mean something only if an extension was
     *    negotiated, and this program negotiates none — it never offers one and
     *    never accepts one — so a set bit is by definition unnegotiated. */
    if (f->rsv != 0u) {
        return set_fail(fail, OE_WS_CLOSE_PROTOCOL, OE_STR("reserved bit set"),
                        OE_EPROTO);
    }

    /* 2. OPCODE (§11.8). Six of sixteen values are defined; 0x3..0x7 and
     *    0xB..0xF are reserved for future data and control frames. Reserved
     *    means "an endpoint MUST fail the connection", not "ignore". */
    switch (f->opcode) {
    case OE_WS_OP_CONT:
    case OE_WS_OP_TEXT:
    case OE_WS_OP_BIN:
    case OE_WS_OP_CLOSE:
    case OE_WS_OP_PING:
    case OE_WS_OP_PONG:
        break;
    default:
        return set_fail(fail, OE_WS_CLOSE_PROTOCOL, OE_STR("unknown opcode"),
                        OE_EPROTO);
    }

    /* 3. CONTROL FRAMES (§5.5). "All control frames MUST have a payload length
     *    of 125 bytes or less and MUST NOT be fragmented." Both halves matter:
     *    a fragmented Close has no code until the last fragment arrives, and a
     *    control frame over 125 bytes is how a fixed 125-byte reply buffer —
     *    like this file's — becomes a stack overflow somewhere else. */
    if (oe_ws_opcode_is_control(f->opcode)) {
        if (!f->fin) {
            return set_fail(fail, OE_WS_CLOSE_PROTOCOL,
                            OE_STR("fragmented control frame"), OE_EPROTO);
        }
        if (claimed_len > (uint64_t) OE_WS_MAX_CONTROL_PAYLOAD) {
            return set_fail(fail, OE_WS_CLOSE_PROTOCOL,
                            OE_STR("control frame over 125 bytes"), OE_EPROTO);
        }
    }

    /* 4. LENGTH FORM MINIMALITY (§5.2). A length under 126 must use the 7-bit
     *    form and a length under 65536 must not use the 64-bit form. Two
     *    spellings of one number is an ambiguity, and every ambiguity on a wire
     *    is somebody's parser differential: the proxy in front of us reads the
     *    short form, we read the long one, and the two disagree about where the
     *    next frame begins.
     *
     *    DIVERGENCE, and the only one in this rule list. The reference server
     *    ACCEPTS both non-minimal forms — verified live: a text frame sent with
     *    `81 FE 00 02` and again with the 127 form was answered normally, where
     *    we answer 1002 and hang up. RFC 6455 §5.2 is on our side and we are
     *    keeping the refusal, but this is the one framing rule where we refuse
     *    traffic the implementation being reproduced serves, and a reader
     *    diffing a capture deserves to be told rather than to find out. */
    if (f->len_bits == 16 && claimed_len < 126u) {
        return set_fail(fail, OE_WS_CLOSE_PROTOCOL,
                        OE_STR("non-minimal 16-bit length"), OE_EPROTO);
    }
    if (f->len_bits == 64 && claimed_len < 65536u) {
        return set_fail(fail, OE_WS_CLOSE_PROTOCOL,
                        OE_STR("non-minimal 64-bit length"), OE_EPROTO);
    }

    /* 5. THE SIGN BIT (§5.2): "the most significant bit MUST be 0". It is
     *    checked before the size cap and not folded into it, because the two
     *    are different diagnoses: this is a malformed header, whereas rule 6 is
     *    a well-formed request for more than we will carry. A reader that
     *    answers 1009 here teaches a peer to retry with a smaller number when
     *    the number was never legal. */
    if (f->len_bits == 64 && (claimed_len >> 63) != 0u) {
        return set_fail(fail, OE_WS_CLOSE_PROTOCOL,
                        OE_STR("64-bit length with the sign bit set"), OE_EPROTO);
    }

    /* 6. MASKING (§5.1), the direction-dependent rule and the one a hand-rolled
     *    implementation gets wrong first: "the client MUST mask all frames"
     *    and "a server MUST NOT mask any frames". The reason is not secrecy —
     *    the key travels in the clear, one field earlier — it is that an
     *    unmasked payload can be crafted to look like an HTTP request to an
     *    intermediary that does not understand WebSocket, and masking with a
     *    fresh key makes that impossible to arrange.
     *
     *    "incorrect masking" is the reference implementation's string, byte for
     *    byte. IT IS THE ONLY ONE THAT IS — see the table above this function. */
    if (reader_role == OE_WS_SERVER && !f->masked) {
        return set_fail(fail, OE_WS_CLOSE_PROTOCOL, OE_STR("incorrect masking"),
                        OE_EPROTO);
    }
    if (reader_role == OE_WS_CLIENT && f->masked) {
        return set_fail(fail, OE_WS_CLOSE_PROTOCOL, OE_STR("incorrect masking"),
                        OE_EPROTO);
    }

    /* 7. THE CAP (wire/limits.h). Compared as a 64-bit quantity, before any
     *    narrowing, so a 2^32 + 10 byte claim cannot become a 10-byte one on a
     *    32-bit target.
     *
     *    AND IT IS THE ONLY RULE IN THIS LIST THAT IS NOT THE SAME RULE FOR
     *    BOTH SIDES. Every rule above is RFC 6455 and applies to whoever reads
     *    the frame; this one is a budget, and a budget is a property of the
     *    reader rather than of the specification. A server is dialled by
     *    strangers, sixty-four at a time, and chooses what it will accept; a
     *    client dialled out to one address of its operator's choosing and must
     *    accept what that peer sends, because a single real message has been
     *    measured at 403,316 bytes in one unfragmented frame. The two
     *    numbers, the argument for their ratio, and the reason the client's is
     *    twice the server's rather than any larger multiple, are at the top of
     *    wire/limits.h. */
    if (claimed_len > (uint64_t) ((reader_role == OE_WS_CLIENT)
                                      ? OE_WS_MAX_FRAME_CLIENT
                                      : OE_WS_MAX_FRAME)) {
        return set_fail(fail, OE_WS_CLOSE_TOO_BIG, OE_STR("frame over the cap"),
                        OE_ETOOBIG);
    }
    return OE_OK;
}

oe_err oe_ws_frame_parse(const char *p, size_t n, oe_ws_role reader_role,
                         oe_ws_frame *out, oe_ws_fail *fail)
{
    const unsigned char *u = (const unsigned char *) p;
    oe_ws_fail           discard;
    oe_ws_frame          f;
    uint64_t             claimed_len;
    unsigned char        b0, b1;
    oe_err               e;

    if (fail == NULL) {
        fail = &discard;
    }
    fail->code   = 0;
    fail->reason = oe_str_empty();
    if (out == NULL || (p == NULL && n > 0)) {
        return OE_EUSAGE;
    }
    memset(out, 0, sizeof *out);
    memset(&f, 0, sizeof f);

    if (n < 2) {
        return OE_EAGAIN;
    }
    b0 = u[0];
    b1 = u[1];

    f.fin    = (b0 & 0x80u) != 0u;
    f.rsv    = ((unsigned) b0 >> 4) & 0x07u;
    f.opcode = (oe_ws_opcode) (b0 & 0x0Fu);
    f.masked = (b1 & 0x80u) != 0u;

    /* The length is one field with three widths, chosen by its own first seven
     * bits. Working out how many header bytes that implies needs no trust at
     * all — it is arithmetic on a 7-bit number — which is why it happens before
     * validation and why validation happens exactly once, below, on a header
     * that is entirely resident. */
    claimed_len  = (uint64_t) (b1 & 0x7Fu);
    f.len_bits   = 7;
    f.header_len = 2;
    if (claimed_len == 126u) {
        f.len_bits   = 16;
        f.header_len = 4;
    } else if (claimed_len == 127u) {
        f.len_bits   = 64;
        f.header_len = 10;
    }
    if (f.masked) {
        f.header_len += 4;
    }
    if (n < f.header_len) {
        return OE_EAGAIN;
    }
    if (f.len_bits == 16) {
        claimed_len = (uint64_t) oe_rd_be16(u + 2);
    } else if (f.len_bits == 64) {
        claimed_len = oe_rd_be64(u + 2);
    }
    if (f.masked) {
        memcpy(f.mask, u + f.header_len - 4, sizeof f.mask);
    }

    e = validate_frame(&f, claimed_len, reader_role, fail);
    if (e != OE_OK) {
        return e;
    }

    /* The one audited narrowing, kept even though rule 7 has already bounded
     * the value: `grep -rn oe_size_from_u64 src/` is meant to be the complete
     * list of places a peer's number changes width, and a value that skips it
     * because the author reasoned it was safe is a value nobody can audit. */
    if (!oe_size_from_u64(claimed_len, &f.payload_len)) {
        return set_fail(fail, OE_WS_CLOSE_TOO_BIG,
                        OE_STR("length exceeds this machine"), OE_ETOOBIG);
    }

    /* SAFETY: residency is decided by SUBTRACTION on what we hold, never by
     * `header_len + payload_len > n`, which is the addition that wraps and lets
     * a 2^64-3 byte claim look like a frame that has already arrived. */
    if (f.payload_len > n - f.header_len) {
        return OE_EAGAIN;
    }

    *out = f;
    return OE_OK;
}

/* --- 3. writing ------------------------------------------------------------------ */

void oe_ws_write_frame(oe_buf *out, oe_ws_opcode op, bool fin, oe_str payload,
                       const unsigned char *mask4)
{
    unsigned char hdr[14];
    size_t        h;
    size_t        i;
    char         *dst;

    hdr[0] = (unsigned char) ((fin ? 0x80u : 0x00u) | (((unsigned) op) & 0x0Fu));

    /* The writer picks the SHORTEST form that fits, which is the same rule the
     * reader enforces in validate_frame rule 4 — stated twice because a codec
     * whose two halves disagree about minimality only fails against somebody
     * else's implementation. */
    if (payload.n < 126u) {
        hdr[1] = (unsigned char) payload.n;
        h      = 2;
    } else if (payload.n <= 0xFFFFu) {
        hdr[1] = 126u;
        oe_wr_be16(hdr + 2, (uint16_t) payload.n);
        h = 4;
    } else {
        hdr[1] = 127u;
        oe_wr_be64(hdr + 2, (uint64_t) payload.n);
        h = 10;
    }
    if (mask4 != NULL) {
        hdr[1] = (unsigned char) (hdr[1] | 0x80u);
        memcpy(hdr + h, mask4, 4);
        h += 4;
    }

    /* SAFETY: the WHOLE frame is reserved before one byte of it is written.
     * Writing the header first and discovering afterwards that the payload does
     * not fit leaves a bare header announcing bytes that are not there — and
     * `oe_ws_send_close` is called on the out-of-memory path, by a caller that
     * is already failing and deliberately ignores the return, so that truncated
     * header is what would actually go on the wire. oe_buf_reserve latches on
     * refusal, so past this line the two appends below cannot fail
     * independently and "half a frame is never mistaken for a frame" is a fact
     * rather than an intention. */
    {
        size_t total;

        if (!oe_add_size(h, payload.n, &total) || !oe_buf_reserve(out, total)) {
            oe_buf_poison(out);
            return;
        }
    }
    oe_buf_put(out, (const char *) hdr, h);

    if (payload.n == 0) {
        return;
    }
    if (mask4 == NULL) {
        oe_buf_put(out, payload.p, payload.n);
        return;
    }
    /* Masking is a repeating four-byte XOR, and it is its own inverse. Written
     * into the output buffer rather than over the caller's payload: a sender
     * that mutates the bytes it was handed cannot retransmit them, and this
     * program hands the same slice to a logger. */
    dst = oe_buf_extend(out, payload.n);
    if (dst == NULL) {
        return; /* the buffer has latched; the caller checks oe_buf_ok once */
    }
    for (i = 0; i < payload.n; i++) {
        dst[i] = (char) (((unsigned char) payload.p[i]) ^ mask4[i & 3u]);
    }
}

oe_err oe_ws_send(oe_buf *out, oe_ws_role role, oe_ws_opcode op, bool fin,
                  oe_str payload)
{
    unsigned char key[4];

    if (role == OE_WS_SERVER) {
        oe_ws_write_frame(out, op, fin, payload, NULL);
        return OE_OK;
    }
    /* A FRESH key per frame, from the kernel. Reusing one across frames, or
     * deriving it from a counter, gives an intermediary exactly the predictable
     * relationship between plaintext and wire bytes that masking exists to
     * deny. This is the only reason sending can fail. */
    OE_TRY(oe_net_random(key, sizeof key));
    oe_ws_write_frame(out, op, fin, payload, key);
    return OE_OK;
}

oe_err oe_ws_send_close(oe_buf *out, oe_ws_role role, uint16_t code, oe_str reason)
{
    unsigned char body[OE_WS_MAX_CONTROL_PAYLOAD];
    size_t        n = 0;

    /* §5.5.1: the body is empty, or a two-byte code optionally followed by a
     * reason. There is no way to send a reason without a code, and 1005 is not
     * a code — it is what a local API reports when the peer sent none — so both
     * spellings of "no code" produce an empty body. */
    if (code != 0u && code != OE_WS_CLOSE_NONE) {
        oe_wr_be16(body, code);
        n = 2;
        if (reason.n > 0) {
            size_t room = sizeof body - 2;
            size_t take = oe_utf8_truncate(reason.p, oe_min_size(reason.n, room));

            /* SAFETY: oe_utf8_truncate finds a code-point boundary; it is NOT a
             * validator, and it hands back the length unchanged when the byte
             * it walked to is not a lead byte at all (see wire/utf8.h). So the
             * bytes are checked here, before they are copied. §5.5.1 says the
             * reason is UTF-8, and a Close whose reason is not obliges the peer
             * to answer 1007 — turning our goodbye into its error. Every reason
             * inside this library is an ASCII literal, so this is unreachable
             * today; it stops being unreachable the first time the layer above
             * wants an application message in a Close, which is a natural thing
             * to want. Dropping the reason keeps the code, which is the half
             * that carries the meaning. */
            if (!oe_utf8_valid(reason.p, take)) {
                take = 0;
            }
            memcpy(body + 2, reason.p, take);
            n += take;
        }
    }
    /* The reason is cut on a code-point boundary, never at byte 123: a Close
     * whose reason ends in half a character is a Close the peer is obliged to
     * answer with 1007, which turns our polite goodbye into its error. */
    return oe_ws_send(out, role, OE_WS_OP_CLOSE, true,
                      oe_str_of((const char *) body, n));
}

/* --- 4. reading a message -------------------------------------------------------- */

void oe_ws_reader_init(oe_ws_reader *r, oe_ws_role role, oe_buf *msg, oe_buf *out)
{
    if (r == NULL) {
        return;
    }
    memset(r, 0, sizeof *r);
    r->role = role;
    r->msg  = msg;
    r->out  = out;
    oe_utf8_init(&r->utf8);
}

void oe_ws_note_close_sent(oe_ws_reader *r)
{
    if (r != NULL) {
        r->sent_close = true;
    }
}

/* One exit for every violation: latch the diagnosis, write the Close the peer
 * is owed, return the error. At most one Close is ever written, so a second
 * failure cannot append a second one — and the FIRST diagnosis is the one kept,
 * because it is the one that describes what actually went wrong. */
static oe_err reader_fail(oe_ws_reader *r, uint16_t code, oe_str reason, oe_err e)
{
    if (r->fail.code == 0u) {
        r->fail.code   = code;
        r->fail.reason = reason;
    }
    if (r->out != NULL && !r->sent_close) {
        r->sent_close = true;
        /* Ignored deliberately: we are already failing, and a masking key we
         * cannot obtain does not change what the caller must now do. */
        (void) oe_ws_send_close(r->out, r->role, r->fail.code, r->fail.reason);
    }
    return e;
}

static oe_err handle_close(oe_ws_reader *r, oe_str payload, oe_ws_msg *ev)
{
    uint16_t code   = OE_WS_CLOSE_NONE;
    oe_str   reason = oe_str_empty();

    /* §5.5.1: empty, or two bytes and a reason. One byte is neither, and
     * "neither" is a framing error rather than a code to guess at — half a
     * big-endian integer is not a small one. */
    if (payload.n == 1) {
        return reader_fail(r, OE_WS_CLOSE_PROTOCOL, OE_STR("truncated close code"),
                           OE_EPROTO);
    }
    if (payload.n >= 2) {
        code   = oe_rd_be16((const unsigned char *) payload.p);
        reason = oe_str_of(payload.p + 2, payload.n - 2);
        if (!oe_ws_close_code_valid(code)) {
            return reader_fail(r, OE_WS_CLOSE_PROTOCOL,
                               OE_STR("close code not permitted on the wire"),
                               OE_EPROTO);
        }
        /* §5.5.1 says the reason is UTF-8, and it is not exempt from §8.1
         * because it is short. All at once rather than incrementally: a control
         * frame is never fragmented, so there is no boundary to carry state
         * across. */
        if (!oe_utf8_valid(reason.p, reason.n)) {
            return reader_fail(r, OE_WS_CLOSE_BAD_PAYLOAD,
                               OE_STR("close reason is not utf-8"), OE_EUTF8);
        }
    }

    r->got_close   = true;
    ev->kind       = OE_WS_EV_CLOSE;
    ev->close_code = code;
    ev->payload    = reason;

    /* The closing handshake's second half (§5.5.1): the peer's own payload,
     * back. Echoing the code rather than always answering 1000 is what lets a
     * peer see its own goodbye acknowledged, and echoing the REASON with it is
     * what the reference does — `websockets` answers with
     * write_close_frame(self.close_rcvd), so Close(1000,"bye") comes back as
     * `88 05 03 e8 62 79 65` and not `88 02 03 e8`. Sending the reason back is
     * not inventing one; the bytes are the peer's, they have just been checked
     * as UTF-8 above, and a conformance suite that byte-compares the closing
     * handshake sees the same frame it sent. */
    if (r->out != NULL && !r->sent_close) {
        r->sent_close = true;
        OE_TRY(oe_ws_send_close(r->out, r->role, code, reason));
    }
    return OE_OK;
}

static oe_err handle_control(oe_ws_reader *r, const oe_ws_frame *f, oe_ws_msg *ev)
{
    oe_str payload = oe_str_of((const char *) r->ctrl, f->payload_len);

    switch (f->opcode) {
    case OE_WS_OP_PING:
        ev->kind    = OE_WS_EV_PING;
        ev->payload = payload;
        /* §5.5.2: "A Pong frame sent in response to a Ping frame must have
         * identical Application data." A heartbeat whose reply does not carry
         * the payload back cannot tell this reply from the reply to a Ping sent
         * thirty seconds ago, which is the whole measurement. */
        if (r->out != NULL && !r->sent_close) {
            OE_TRY(oe_ws_send(r->out, r->role, OE_WS_OP_PONG, true, payload));
        }
        return OE_OK;

    case OE_WS_OP_PONG:
        /* Unsolicited pongs are legal (§5.5.3) and are a one-way heartbeat.
         * Reported, never answered: answering a Pong with a Pong is a loop. */
        ev->kind    = OE_WS_EV_PONG;
        ev->payload = payload;
        return OE_OK;

    case OE_WS_OP_CLOSE:
        return handle_close(r, payload, ev);

    case OE_WS_OP_CONT:
    case OE_WS_OP_TEXT:
    case OE_WS_OP_BIN:
    default:
        break;
    }
    return OE_EUSAGE; /* unreachable: rule 2 and the control bit already agreed */
}

static oe_err handle_data(oe_ws_reader *r, const oe_ws_frame *f,
                          const unsigned char *body, oe_ws_msg *ev)
{
    char  *dst;
    size_t i;

    /* The two fragmentation-state rules (§5.4). They need memory of the frame
     * before, which is why they live here and not in validate_frame: a frame is
     * legal or not on its own, whereas these two are about a SEQUENCE. */
    if (f->opcode == OE_WS_OP_CONT) {
        if (!r->in_message) {
            return reader_fail(r, OE_WS_CLOSE_PROTOCOL,
                               OE_STR("continuation with nothing to continue"),
                               OE_EPROTO);
        }
    } else {
        if (r->in_message) {
            return reader_fail(r, OE_WS_CLOSE_PROTOCOL,
                               OE_STR("new data frame inside a fragmented message"),
                               OE_EPROTO);
        }
        if (r->msg != NULL) {
            oe_buf_clear(r->msg);
        }
        r->in_message  = true;
        r->msg_is_text = (f->opcode == OE_WS_OP_TEXT);
        r->msg_len     = 0;
        oe_utf8_init(&r->utf8);
    }

    /* SAFETY: the cap is on the ACCUMULATED message, checked before every
     * append. A per-frame cap alone lets a thousand maximal continuation frames
     * assemble sixteen gigabytes one legal frame at a time.
     *
     * AND IT PICKS ON THE READER'S ROLE, exactly as rule 7 does for the frame
     * cap and for exactly the same reason: a client must accept what its one
     * chosen peer sends, and a server chooses what sixty-four strangers may
     * make it hold. Before this branch existed, a peer that opened a fragmented
     * message and never sent FIN parked the client's whole message cap of
     * reassembly per socket for as long as it kept the socket — the frame cap
     * did not bound it, because every individual frame was legal.
     *
     * AT A CLIENT THIS IS ALSO THE CAP THE PARSE BUDGET IS DERIVED FROM, since
     * what the parser is handed is the reassembled message and never a frame.
     * src/client/client.c asserts the two against each other at compile time. */
    if (!oe_room_ok(r->msg_len, (uint64_t) f->payload_len,
                    (r->role == OE_WS_CLIENT) ? OE_WS_MAX_MESSAGE
                                              : OE_WS_MAX_MESSAGE_SERVER)) {
        return reader_fail(r, OE_WS_CLOSE_TOO_BIG,
                           OE_STR("message over the cap"), OE_ETOOBIG);
    }
    if (r->msg == NULL) {
        return reader_fail(r, OE_WS_CLOSE_INTERNAL,
                           OE_STR("no reassembly buffer"), OE_EUSAGE);
    }

    if (f->payload_len > 0) {
        dst = oe_buf_extend(r->msg, f->payload_len);
        if (dst == NULL) {
            /* 1011 and not 1009: the peer asked for something we agreed to
             * carry and we ran out of room. Blaming the peer for our budget is
             * how a client learns to retry with a smaller message that also
             * fails. */
            return reader_fail(r, OE_WS_CLOSE_INTERNAL, OE_STR("out of memory"),
                               OE_ENOMEM);
        }
        for (i = 0; i < f->payload_len; i++) {
            dst[i] = f->masked
                       ? (char) (body[i] ^ f->mask[i & 3u])
                       : (char) body[i];
        }
        /* THE reason wire/utf8.c is incremental. The validator's three bytes of
         * state cross this fragment boundary, so a character split between two
         * frames is one character, and a message known to be broken is refused
         * at the byte that broke it rather than after a whole megabyte. */
        if (r->msg_is_text
            && oe_utf8_feed(&r->utf8, dst, f->payload_len) != OE_OK) {
            return reader_fail(r, OE_WS_CLOSE_BAD_PAYLOAD,
                               OE_STR("text frame is not utf-8"), OE_EUTF8);
        }
        r->msg_len += f->payload_len;
    }

    if (!f->fin) {
        return OE_OK; /* absorbed; ev->kind stays OE_WS_EV_NONE */
    }

    /* A message that ends mid-character is invalid even though every byte in it
     * was a legal prefix. This is the check only the caller of an incremental
     * validator can make, because only it knows where the end is. */
    if (r->msg_is_text && oe_utf8_pending(&r->utf8)) {
        return reader_fail(r, OE_WS_CLOSE_BAD_PAYLOAD,
                           OE_STR("message ended mid-character"), OE_EUTF8);
    }

    r->in_message = false;
    ev->kind      = r->msg_is_text ? OE_WS_EV_TEXT : OE_WS_EV_BINARY;
    ev->payload   = oe_buf_str(r->msg);
    return OE_OK;
}

oe_err oe_ws_read(oe_ws_reader *r, const char *p, size_t n, oe_ws_msg *ev,
                  size_t *consumed)
{
    const unsigned char *body;
    oe_ws_frame          f;
    oe_ws_fail           fail;
    oe_err               e;
    size_t               i;

    if (ev != NULL) {
        ev->kind       = OE_WS_EV_NONE;
        ev->payload    = oe_str_empty();
        ev->close_code = 0;
    }
    if (consumed != NULL) {
        *consumed = 0;
    }
    if (r == NULL || ev == NULL || consumed == NULL) {
        return OE_EUSAGE;
    }

    /* Both latches. A reader that has diagnosed a violation has already written
     * the Close for it, so continuing to parse would be parsing bytes we have
     * told the peer we are no longer reading. */
    if (r->fail.code != 0u) {
        return OE_EPROTO;
    }
    if (r->got_close) {
        return OE_EOF;
    }

    e = oe_ws_frame_parse(p, n, r->role, &f, &fail);
    if (e == OE_EAGAIN || e == OE_EUSAGE) {
        return e;
    }
    if (e != OE_OK) {
        return reader_fail(r, fail.code, fail.reason, e);
    }
    *consumed = f.header_len + f.payload_len;
    body      = (const unsigned char *) p + f.header_len;

    if (!oe_ws_opcode_is_control(f.opcode)) {
        return handle_data(r, &f, body, ev);
    }

    /* SAFETY: rule 3 has already bounded a control payload at 125, and this
     * says so a second time in the language the compiler checks — because the
     * destination is a fixed array and a bound that is only true elsewhere is a
     * bound that a future edit can delete without noticing. */
    if (f.payload_len > sizeof r->ctrl) {
        return reader_fail(r, OE_WS_CLOSE_PROTOCOL,
                           OE_STR("control frame over 125 bytes"), OE_EPROTO);
    }
    /* Unmasked into our own buffer, never over the caller's bytes: the input is
     * const, the caller may still want to log the frame as it arrived, and a
     * parser that rewrites its input cannot be run twice on it. */
    for (i = 0; i < f.payload_len; i++) {
        r->ctrl[i] = f.masked ? (unsigned char) (body[i] ^ f.mask[i & 3u]) : body[i];
    }
    return handle_control(r, &f, ev);
}
