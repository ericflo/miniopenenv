/* http.h — HTTP/1.1, restricted to the small hostile subset this program needs.
 * Not protocol; see docs/TOUR.md.
 *
 * WHAT THIS IS. A request parser and a fixed-length response writer. It sits in
 * the wire layer beside the JSON codec and the socket wrapper, one floor below
 * anything that knows what a route is. It knows nothing about paths, methods
 * that mean something, or bodies that mean something: it turns bytes into
 * slices and slices back into bytes.
 *
 * WHAT THIS IS NOT. A web server, and not even a complete HTTP implementation.
 * There is no chunked transfer coding, no `Expect: 100-continue`, no
 * content negotiation, no compression, no cookies, no caching, no pipelining
 * and no keep-alive: every response this file writes says `connection: close`
 * and the caller is expected to mean it. Those absences are not laziness, they
 * are the security posture — see THE SMUGGLING RULES below.
 *
 * GAP-23: connection reuse, and WHEN a connection ends — the blind spot the byte
 *         replay cannot see by construction.
 * unspecified: nothing above this layer says whether a client may send a second
 *              request on one socket, nor how long a server may hold that socket
 *              after the last byte of a response. The corpus cannot answer
 *              either, because all 78 captured HTTP exchanges forced
 *              `Connection: close` — so not one of them records a reuse or a
 *              timing, and the whole class is invisible to a byte diff BY
 *              CONSTRUCTION: a fossil has no second request and no clock. It is
 *              why a client once waited ~1001 ms to EOF for a 0.14 ms answer and
 *              all 103 cases stayed green.
 * we chose:    one exchange per connection (the smuggling posture below), and a
 *              half-close the instant the response is flushed and the request
 *              drained — so time-to-EOF is the compute time and OE_CONN_LINGER_MS
 *              is the DRAIN bound, not the answer's delay. See
 *              oe_net_shutdown_write in wire/net.h and maybe_half_close in
 *              src/server/conn.c.
 * a different implementer might: keep the socket open for a second request — and
 *              the reference does exactly that, honouring keep-alive whenever a
 *              client does not force close. Measured live: a second request on
 *              one socket gets a second answer at the reference and a clean EOF
 *              here. The corpus cannot tell the two apart, because its capture
 *              client always sent `Connection: close`, so tools/interop.sh
 *              measures the divergence live instead.
 *
 * WHY THE PARSER TOUCHES NO SOCKET AND NO ARENA.
 *   `oe_http_parse` is a pure function from a byte range to a struct of slices.
 *   It allocates nothing, so it cannot fail for want of memory; it blocks on
 *   nothing, so a peer that sends one byte and stalls cannot park the server.
 *   The connection layer reads non-blocking into a buffer and calls this only
 *   when the buffer might hold a whole request; when it does not, the answer is
 *   OE_EAGAIN and the loop comes back. There is not one partial-read case in
 *   this file.
 *
 *   The price is one invariant the caller owes us, and it is stated at the top
 *   of the connection layer too: THE BUFFER MUST NOT MOVE OR CHANGE while an
 *   oe_http_req derived from it is alive. Every slice in that struct points
 *   into the caller's bytes. Nothing is copied.
 *
 * THE SMUGGLING RULES.
 *   Request smuggling is what happens when two programs reading the same bytes
 *   disagree about where one request ends and the next begins. It needs a
 *   disagreement and it needs a reused connection. This file removes the
 *   disagreement by refusing every construct that has ever produced one, and
 *   the server removes the reuse by closing after a single exchange.
 *
 *     duplicate Content-Length            400, even when the two values agree
 *     Content-Length that is not 1*DIGIT  400  ("-1", "+5", "0x10", "5, 5", "")
 *     Content-Length over the body cap    413
 *     ANY Transfer-Encoding               501, before the value is even read
 *     bare CR or bare LF as a terminator  400
 *     whitespace before a header colon    400  ("Content-Length : 5")
 *     obs-fold (a continuation line)      400
 *     NUL anywhere in the header block    400
 *     a target that is not origin-form    400  (no "http://host/x", no "*")
 *     a repeated Host, or none on 1.1     400
 *     header block over the byte cap      431
 *     more headers than the count cap     431
 *     target over the target cap          414
 *
 *   Note what is NOT in that list: there is no rule that prefers Content-Length
 *   to Transfer-Encoding, or the first Content-Length to the second. A parser
 *   with a preference has an opinion an attacker can exploit. This one has no
 *   opinion, because ambiguity is answered with a status code and a closed
 *   socket.
 *
 * THE PERCENT SIGN IS SOMEBODY ELSE'S PROBLEM. `req.path` is the raw bytes the
 * peer sent, undecoded. Whether `/%77idget` should reach the `/widget` handler
 * is a routing decision and routing is not in this layer.
 */
#ifndef OE_WIRE_HTTP_H
#define OE_WIRE_HTTP_H

#include "wire/buf.h"
#include "wire/err.h"
#include "wire/limits.h"
#include "wire/str.h"

#include <stdbool.h>
#include <stddef.h>

/* --- methods -------------------------------------------------------------------
 * Method names are case-SENSITIVE tokens (RFC 7231 §4.1): `get` is not `GET`,
 * and a parser that folds them is a parser that accepts a request the origin
 * server would have refused. Anything that is a syntactically valid token but
 * not one of the six below arrives as OE_HTTP_M_OTHER, because deciding what to
 * do about `PROPFIND` is a routing decision, not a parsing one. */
typedef enum {
    OE_HTTP_M_OTHER = 0, /* a valid token we have no name for */
    OE_HTTP_M_GET,
    OE_HTTP_M_HEAD,
    OE_HTTP_M_POST,
    OE_HTTP_M_PUT,
    OE_HTTP_M_DELETE,
    OE_HTTP_M_PATCH,
    OE_HTTP_M_OPTIONS
} oe_http_method;

/* The same six as a bit set, for the `Allow` header of a 405. A router holds
 * one of these per path and hands it straight to oe_http_res_not_allowed; that
 * is the whole mechanism, and it is why "which methods does this path take" is
 * stated exactly once, in the route table, rather than once per error site. */
#define OE_HTTP_ALLOW_GET     0x01u
#define OE_HTTP_ALLOW_HEAD    0x02u
#define OE_HTTP_ALLOW_POST    0x04u
#define OE_HTTP_ALLOW_PUT     0x08u
#define OE_HTTP_ALLOW_DELETE  0x10u
#define OE_HTTP_ALLOW_PATCH   0x20u
#define OE_HTTP_ALLOW_OPTIONS 0x40u

/* --- the parsed request ----------------------------------------------------- */

typedef struct {
    oe_str name;  /* as sent, so compare it with oe_str_ieq and never with == */
    oe_str value; /* OWS-trimmed */
} oe_http_header;

/* Every member is a view into the caller's buffer, except the three counts.
 * The header array is a fixed member rather than an arena allocation so that
 * the parser can promise never to allocate — a promise worth about two
 * kilobytes of the caller's memory, which the caller was going to spend on a
 * read buffer anyway. */
typedef struct {
    oe_http_method method;
    oe_str         method_text; /* the token as sent, for logs and for OTHER   */
    oe_str         target;      /* origin-form, exactly as sent                */
    oe_str         path;        /* target up to '?', NOT percent-decoded       */
    oe_str         query;       /* after '?', without it; empty when absent    */
    int            minor;       /* 0 or 1, from HTTP/1.<minor>                 */

    oe_http_header headers[OE_HTTP_MAX_HEADERS];
    size_t         header_count;

    oe_str host; /* the Host value; guaranteed present and printable-ASCII */
    oe_str body; /* exactly content_length bytes; empty when there is none */

    size_t content_length;
    size_t head_len; /* bytes up to and including the terminating blank line */
} oe_http_req;

/* --- is a request even here yet? ------------------------------------------------
 * The framing predicate the connection loop calls after every read, before it
 * is willing to spend a parse. Deliberately cheap and deliberately LENIENT
 * about how the blank line is spelled: a peer that terminates its lines with
 * bare LF gets framed here and then refused with a 400 by the parser, which is
 * a better answer than a connection that hangs until the handshake deadline
 * because we were waiting for a CR that is never coming. */
typedef enum {
    OE_HTTP_HEAD_INCOMPLETE = 0, /* keep reading                              */
    OE_HTTP_HEAD_COMPLETE,       /* *out_len bytes, blank line included       */
    OE_HTTP_HEAD_TOO_LONG        /* no blank line within the cap; answer 431   */
} oe_http_head_state;

/* `inout_scanned` IS NOT OPTIONAL, and it is the whole reason this function has
 * four parameters instead of three. Initialise it to 0 for a new connection and
 * hand back the same variable, untouched, after every read: it carries how far
 * this buffer has already been examined, so N reads of one byte cost O(N) in
 * total instead of O(N^2). The peer picks N. See the SAFETY note in http.c.
 *
 * The invariant it depends on is the same one oe_http_parse depends on: the
 * bytes below *inout_scanned MUST NOT MOVE OR CHANGE between calls. Appending
 * to the end is fine; compacting the front is not, and a caller that does it
 * must reset the cursor to 0. */
oe_http_head_state oe_http_head_scan(const char *p, size_t n, size_t *inout_scanned,
                                     size_t *out_len);

/* --- parsing --------------------------------------------------------------------
 * Bytes in, struct of slices out. `n` is everything the caller currently holds,
 * head and body together; extra bytes beyond one request are ignored, never
 * buffered, and never returned — a pipelined second request dies with the
 * connection, which is the other half of the anti-smuggling posture.
 *
 *   OE_OK       a complete request; every member of *req is valid
 *   OE_EAGAIN   incomplete; read more and call again. *out_status is 0
 *   OE_EPROTO   malformed; answer *out_status (400, 501 or 505) and close
 *   OE_ETOOBIG  a cap in limits.h was exceeded; answer *out_status (413/414/431)
 *   OE_EUSAGE   our bug: a NULL argument
 *
 * *out_status is ALWAYS written, so the caller cannot answer with an
 * uninitialised number, and *req is always zeroed first, so a caller that
 * ignores the return value reads empty slices rather than last time's. */
oe_err oe_http_parse(const char *p, size_t n, oe_http_req *req, int *out_status);

/* First header whose name matches case-insensitively, which is the only
 * comparison HTTP field names admit. False leaves *out_value untouched.
 * "First" is unambiguous for the three headers where it would matter, because
 * a repeated Host or Content-Length never reaches this function alive. */
bool oe_http_header_get(const oe_http_req *req, oe_str name, oe_str *out_value);

/* --- the response ---------------------------------------------------------------
 * FIXED LENGTH ONLY. The body is a slice that already exists, so
 * `content-length` is known before the first byte goes out and there is no
 * chunked encoding, no streaming and no state machine. That is not a
 * simplification of HTTP so much as an accurate description of this protocol:
 * every answer it has is one JSON document that was built in an arena.
 *
 * Fill the struct, call the writer. Fields left zero emit no header. */
typedef struct {
    int      status;       /* 200, 307, 404, ...                              */
    unsigned allow;        /* OE_HTTP_ALLOW_* mask; 0 emits no Allow          */
    oe_str   content_type; /* empty emits no content-type                     */
    oe_str   body;         /* the whole body; content-length is its length    */

    /* Set redirect_host to emit `location: http://<host><path><query>`. It is
     * split into three slices instead of one composed string because composing
     * needs a buffer, and the writer is the only thing here that has one.
     * redirect_query carries its own leading '?' when there is one. */
    oe_str redirect_host;
    oe_str redirect_path;
    oe_str redirect_query;
} oe_http_res;

/* A builder, so it returns void and is always safe to call: on an exhausted
 * arena the buffer latches and writes nothing, and the caller checks
 * oe_buf_ok() once, where the bytes would have gone out.
 *
 * `method` is taken because RFC 7231 §4.3.2 says a HEAD response carries the
 * header fields of the GET response and none of its body — content-length
 * included, describing a body that is not sent. Putting that rule in the writer
 * is the only way no caller can forget it.
 *
 * IT CAN ALSO REFUSE. The four reflected spans (content_type and the three
 * redirect_* fields) are re-checked against the same alphabets the parser
 * applies, HERE, at the reflection site — because this function is public and
 * the values a router hands it did not necessarily come from this file's
 * parser. A CR, LF or NUL in any of them means the whole response is dropped
 * and the buffer is poisoned: no header is sanitised, no field is truncated,
 * nothing partial goes out. That lands on the SAME oe_buf_ok() check the caller
 * already owes for an exhausted arena, which is why refusing costs the caller
 * no new branch. */
void oe_http_res_write(oe_buf *out, const oe_http_res *res, oe_http_method method);

/* Reason phrases, RFC 9110 spellings, matching the reference stack byte for
 * byte where the corpus pins one (note 422 is "Unprocessable Content", not the
 * older "Unprocessable Entity"). Never NULL. */
const char *oe_http_reason(int status);

/* --- the four defaults the reference stack leaks onto the wire -------------------
 * A FastAPI application is a Starlette router, and a Starlette router answers
 * four things before any application code runs. They are not chosen behaviour
 * and they are not documented anywhere upstream, but they are on the wire, so
 * they are part of what a compatible server must produce. All four are pinned
 * by captured reference traffic; the corpus case numbers are in http.c.
 *
 *   trailing slash   307 + `location`, computed from the peer's own Host
 *   wrong method     405 + `allow`, with a JSON body
 *   unknown path     404, with a JSON body
 *   HEAD or OPTIONS  405 — and this one is not a fourth mechanism. There is no
 *                    HEAD or OPTIONS support on any route, so those two verbs
 *                    fall into the wrong-method case like any other. The
 *                    absence of code IS the behaviour.
 */
#define OE_HTTP_CT_JSON          "application/json"
#define OE_HTTP_BODY_NOT_FOUND   "{\"detail\":\"Not Found\"}"
#define OE_HTTP_BODY_NOT_ALLOWED "{\"detail\":\"Method Not Allowed\"}"

void oe_http_res_init(oe_http_res *res, int status);
void oe_http_res_json(oe_http_res *res, int status, oe_str body);
void oe_http_res_not_found(oe_http_res *res);
void oe_http_res_not_allowed(oe_http_res *res, unsigned allow);

/* `target` is the request target as sent, trailing slashes and all; the query
 * is preserved and the path is right-stripped of '/'. Whether a stripped target
 * actually names something is the router's question — this only builds the
 * answer once the router has decided to give it. */
void oe_http_res_redirect_slash(oe_http_res *res, oe_str host, oe_str target);

#endif /* OE_WIRE_HTTP_H */
