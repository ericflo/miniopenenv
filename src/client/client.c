/* client.c — the client half of the host: a socket, a deadline, and strict
 * lock-step. Not the protocol; see src/client/README.md.
 *
 * WHERE IT SITS. Peer of src/server/serve.c and its opposite number: that file
 * answers requests from strangers, this one asks them of a peer its caller
 * chose. Both stand on src/wire/ and both are callers of src/proto/, which is
 * where every byte either of them puts on a wire is composed.
 *
 * WHAT IT IS NOT. A protocol implementation. The five messages it sends, the
 * four it can receive, the two fields it must read from the top level and the
 * URL it dials are all in src/proto/client_codec.c, which makes no system call
 * and is tested with no socket. What is here is when to read, how long to wait,
 * and what to do when the answer does not come.
 *
 * THE SHAPE OF THE WHOLE FILE, WHICH IS THE SHAPE OF THE PROTOCOL:
 *
 *     one request frame  ->  block  ->  exactly one response frame
 *
 * There is no pipelining, no correlation id and no server-initiated message
 * (MUST 8.B.7), so there is no state machine, no queue and no callback: a call
 * writes a frame and reads until a message arrives. Every function below that
 * a caller can name is that sentence with a different `type` in it.
 *
 * WHAT THIS FILE ANSWERS THAT THE PURE LAYER CANNOT
 *
 *   deadlines      Three, from oe_client_opts and defaulted in wire/limits.h:
 *                  the connect, one call, and the health wait.
 *   pings          The reference server pings every 20 s and drops a peer after
 *                  20 s of silence (`env_client.py:285-286`). RFC 6455 obliges
 *                  a pong with the same payload, and src/wire/ws.c has already
 *                  WRITTEN it by the time this file sees the event — all this
 *                  file does is put those bytes on the socket.
 *   the buffer     One frame must be resident and contiguous before it can be
 *                  parsed, and a client does not choose how big a server's
 *                  observation is. So the read buffer starts at 64 KiB, doubles
 *                  to fit, and is released back to 64 KiB when it next stands
 *                  empty. See wire/limits.h for both numbers and for why a
 *                  client's frame cap is twice a server's — and, at the static
 *                  assertion below, for why it is not more than twice.
 *   the end        Any socket close is terminal (MUST 8.B.16): OpenEnv has no
 *                  session id, so there is nothing to resume — a new connection
 *                  is a new session with a new environment instance. The handle
 *                  latches `dead` and every later call answers OE_EOF instead
 *                  of dialling again behind the caller's back.
 *
 * WHAT A CALLER GETS BACK, ONCE, SO THAT NO FUNCTION BELOW HAS TO REPEAT IT:
 *
 *   OE_OK         the exchange happened. An ERROR FRAME IS AN OE_OK: the server
 *                 answered, and `out->error` is which of the seven it said.
 *   OE_EOF        the socket is closed, or was already
 *   OE_ETIMEDOUT  a deadline expired with the answer incomplete
 *   OE_EIO        the connection failed, or never happened
 *   OE_EPROTO     the peer broke RFC 6455 or the upgrade
 *   OE_EJSON      the frame is not JSON this client will parse. Malformed, in
 *                 practice: OE_JSON_MAX_STRING is 4 MiB and no message this
 *                 client will now read is that big, so a string can no longer
 *                 be the reason
 *   OE_EVALID     they are, and they are not an answer to this call: an
 *                 unknown `type`, a missing `data`, or an HTTP route that
 *                 answered something other than 200
 *   OE_ETOOBIG    a frame or a reassembled message over 512 KiB — the ONE size
 *                 limit a caller of this file can meet, and the number is
 *                 OE_WS_MAX_FRAME_CLIENT in wire/limits.h
 *   OE_ENOMEM     one of this handle's arenas refused. It names a constant of
 *                 ours, not a fault of the peer's, and it is reported as itself
 *                 rather than folded into OE_EJSON for exactly that reason.
 *                 It is out of reach for every shape that has been measured:
 *                 both caps above are this handle's arena divided by the
 *                 measured worst-case cost of parsing a byte, with the worst
 *                 shape found costing half the divisor. See the three static
 *                 assertions below, and OE_JSON_ARENA_PER_BYTE for the sweep
 *   OE_EUSAGE     a NULL handle, or a base URL this client cannot dial
 *
 * oe_client_error() carries the sentence for a human beside every one of them.
 *
 * ONE HONEST LIMIT, STATED HERE RATHER THAN DISCOVERED. A client that sits idle
 * longer than the server's ping timeout is dropped, because the pong this file
 * owes is written when the caller next calls and not before. The reference
 * client has an asyncio task for it; this one has your call stack, and OpenEnv
 * gives a client nothing to resume with. Call something, or reconnect.
 */

#include "client/client.h"

#include "openenv/openenv.h"
#include "proto/client_codec.h"
#include "proto/types.h"
#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/http.h"
#include "wire/json.h"
#include "wire/limits.h"
#include "wire/net.h"
#include "wire/str.h"
#include "wire/ws.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* =============================================================================
 * 0. THE NUMBER THIS FILE ADVERTISES AND THE NUMBER IT CAN DELIVER, PINNED
 *    TOGETHER AT COMPILE TIME
 *
 * A client tells its peer, by refusing anything larger with 1009, how big a
 * message it will read. That is a promise, and a promise is only worth what the
 * layer above it can honour: the message is then PARSED, into this handle's
 * message arena, and a parse tree is many times the size of its source text.
 * For most of this project's life those two numbers were chosen independently —
 * 16 MiB advertised against a 64 MiB arena — and the caller met whichever inner
 * cap its payload's SHAPE reached first, at between a sixteenth and a quarter
 * of the headline. wire/limits.h has the measurements.
 *
 * So they are now one division, and these two typedefs are what stop them
 * drifting apart again. It is the C99 static assertion — a negative array bound
 * is a constraint violation, so an inconsistent pair does not compile — in the
 * same form as the alignment check in wire/arena.c, because _Static_assert is
 * C11. The division is written as a division rather than as
 * `cap * PER_BYTE <= arena` on purpose: the multiplication of two caps is the
 * one arithmetic in this pair that could overflow a 32-bit size_t, and a
 * silently-wrapped assertion is worse than none.
 *
 * The MESSAGE cap is the one checked against the arena, because reassembly
 * finishes before the parse begins and the parser never sees a frame. The frame
 * cap is then checked against the message cap so the pair cannot be written the
 * other way round: a per-frame cap ABOVE the per-message cap would advertise a
 * frame that the reassembly check refuses, which is a 1009 for a length this
 * file said it would read.
 *
 * AND THE THIRD ASSERTION IS THE ONE THAT WAS MISSING, WHICH IS WHY IT IS HERE
 * WITH ITS OWN PARAGRAPH. A client has TWO transports, and only the WebSocket
 * was reconciled. `http_get` below reads a describing route's response up to
 * OE_CLIENT_HTTP_MAX and parses it into this same arena, and that constant used
 * to be the server's two caps added together — 1,081,344 bytes, which against
 * the multiplier is 264 MiB of arena for a 128 MiB budget. So "which of three
 * caps bites first, and it depends on your document's shape" survived one
 * transport over: bisected through oe_client_get over a real socket, a dense
 * array was accepted to 749,778 bytes, `[[1],[1],…]` to 672,374 and `[` chains
 * at depth 59 to 523,294 — three shape-dependent numbers, all three OE_ENOMEM,
 * none of them anything the caller was ever shown. Re-bisected after, all three
 * stop at 524,194. One assertion is a coincidence; three are a rule.
 *
 * tests/t_client.c parses a maximal document of the worst SHAPE found rather
 * than trusting the arithmetic — the constant is a measurement, and a
 * measurement earns a test. It earns one twice over here: the first version of
 * these assertions was satisfied by a pair that divided to EXACTLY
 * OE_WS_MAX_MESSAGE with no slack, and the measurement it rested on had swept
 * one shape family. It passed; the promise did not.
 * ========================================================================== */
typedef char oe_client_advertises_only_what_it_can_parse
    [(OE_WS_MAX_MESSAGE <= OE_CLIENT_MSG_ARENA_MAX / OE_JSON_ARENA_PER_BYTE)
         ? 1
         : -1];
typedef char oe_client_frame_cap_is_within_its_message_cap
    [(OE_WS_MAX_FRAME_CLIENT <= OE_WS_MAX_MESSAGE) ? 1 : -1];
typedef char oe_client_http_body_is_also_within_its_arena
    [(OE_CLIENT_HTTP_MAX <= OE_CLIENT_MSG_ARENA_MAX / OE_JSON_ARENA_PER_BYTE)
         ? 1
         : -1];

/* =============================================================================
 * 1. THE URL, AFTER THE PROTOCOL HAS FINISHED WITH IT
 *
 * `oe__client_ws_url` in src/proto/ has already done the part that is the
 * protocol's: rstrip, scheme map, append `/ws`. What is left is the part that
 * is the socket's, and it is where the hostile-input rule of this program
 * applies to a string that came from our own caller rather than from a peer —
 * because that string ends up in a request line, and a request line is
 * terminated by bytes a caller could supply.
 * ========================================================================== */

/* Everything that may appear in a request target or a Host value. Excluding
 * 0x20 excludes the space that would end the request target early; excluding
 * everything under it excludes CR and LF, which would end the LINE. */
static bool printable_ascii(oe_str s)
{
    size_t i;

    for (i = 0; i < s.n; i++) {
        unsigned char ch = (unsigned char) s.p[i];

        if (ch <= 0x20u || ch >= 0x7fu) {
            return false;
        }
    }
    return true;
}

/* The authority split two ways, because an IPv6 literal contains the character
 * that separates a host from a port everywhere else. */
static bool split_authority(oe_str authority, oe_str *out_host, uint16_t *out_port)
{
    oe_str   host = authority;
    oe_str   port = oe_str_empty();
    uint64_t v    = 0;
    size_t   at   = 0;
    size_t   i;

    if (authority.n > 0 && authority.p[0] == '[') {
        if (!oe_str_chr(authority, ']', &at)) {
            return false;
        }
        host = oe_str_of(authority.p + 1, at - 1);
        port = oe_str_of(authority.p + at + 1, authority.n - at - 1);
        if (port.n > 0 && port.p[0] != ':') {
            return false; /* something between the address and the port */
        }
    } else {
        /* The LAST colon, so that a malformed bare IPv6 address is refused by
         * the digit test below rather than silently truncated to its first
         * group. */
        for (i = authority.n; i > 0; i--) {
            if (authority.p[i - 1] == ':') {
                host = oe_str_of(authority.p, i - 1);
                port = oe_str_of(authority.p + i - 1, authority.n - i + 1);
                break;
            }
        }
    }

    if (host.n == 0 || oe_str_has_nul(host)) {
        return false;
    }
    if (port.n > 0) {
        port = oe_str_of(port.p + 1, port.n - 1); /* past the ':' */
        if (port.n == 0 || !oe_parse_u64(port, &v) || v == 0 || v > 65535) {
            return false;
        }
        *out_port = (uint16_t) v;
    }
    *out_host = host;
    return true;
}

oe_err oe__client_dial_parse(oe_arena *a, oe_str url, oe_dial *out)
{
    oe_str host = oe_str_empty();
    oe_str rest;
    char  *z;
    size_t at = 0;

    if (a == NULL || out == NULL) {
        return OE_EUSAGE;
    }
    memset(out, 0, sizeof *out);
    out->host      = NULL;
    out->authority = oe_str_empty();
    out->path      = oe_str_empty();
    out->base      = oe_str_empty();

    /* The scheme decides the default port and whether this client can speak at
     * all. Both defaults are the URL scheme's own (RFC 6455 §3), not the
     * container contract's 8000: a URL that names no port is asking for the
     * standard one, and guessing 8000 there would dial somewhere the caller did
     * not write down. */
    if (oe_str_starts_with(url, OE_STR("ws://"))) {
        rest      = oe_str_of(url.p + 5, url.n - 5);
        out->port = 80;
    } else if (oe_str_starts_with(url, OE_STR("wss://"))) {
        rest      = oe_str_of(url.p + 6, url.n - 6);
        out->port = 443;
        out->tls  = true;
    } else {
        return OE_EUSAGE;
    }

    if (!oe_str_chr(rest, '/', &at)) {
        /* Every URL this function is given came out of oe__client_ws_url, which
         * appends `/ws`, so a URL with no path at all is not one of ours. */
        return OE_EUSAGE;
    }
    out->authority = oe_str_of(rest.p, at);
    out->path      = oe_str_of(rest.p + at, rest.n - at);

    /* SAFETY: the two spans below are written into the request line and the
     * Host header by src/wire/ws.c, which does not inspect them. A CR or LF
     * here would let a caller's URL write a header of its own choosing into
     * our request, so the alphabet is checked once, here, at the parse. */
    if (!printable_ascii(out->authority) || !printable_ascii(out->path)) {
        return OE_EUSAGE;
    }
    /* No credentials: OpenEnv has no authentication of any kind, and a client
     * that put some in a URL would be inventing protocol (MUST 8.B.3). */
    if (oe_str_chr(out->authority, '@', &at)) {
        return OE_EUSAGE;
    }
    /* No query, no fragment. See the note on the declaration in client.h. */
    if (oe_str_chr(out->path, '?', &at) || oe_str_chr(out->path, '#', &at)) {
        return OE_EUSAGE;
    }
    if (!split_authority(out->authority, &host, &out->port)) {
        return OE_EUSAGE;
    }
    /* The one copy in this function. Everything else a client sends is written
     * through oe_buf, which carries its own length; the resolver is the single
     * place in this program that takes a C string, so this is the single place
     * a terminator is added. */
    z = oe_arena_alloc(a, host.n + 1);
    if (z == NULL) {
        return OE_ENOMEM;
    }
    memcpy(z, host.p, host.n);
    z[host.n] = '\0';
    out->host = z;

    /* The prefix every HTTP route hangs off: this path without the `/ws` the
     * protocol layer appended to it. */
    out->base = out->path;
    if (out->base.n >= 3
        && oe_str_eq(oe_str_of(out->base.p + out->base.n - 3, 3), OE_STR("/ws"))) {
        out->base.n -= 3;
    }
    return OE_OK;
}

/* THE REFUSAL, SURVIVING THE BOUNDARY.
 *
 * `oe_client_open` and `oe_client_wait_healthy` both answer OE_EUSAGE for a URL
 * they will not dial, and for a while that was the whole of what a caller
 * learned. It is not enough, because two of the reasons are different in kind:
 * a typo is the caller's to fix, and `https://` is OURS — permanent, deliberate,
 * and the reason examples/oe_agent used to print "never became healthy" for a
 * host it had never opened a socket to. This function is the second question,
 * and it is the ONLY place the two are told apart, so the answer cannot drift
 * from what `dial_parse` above actually did.
 *
 * It allocates because the derivation does; the arena is gone before it
 * returns, and nothing here touches a socket or a clock. */
oe_url_verdict oe_client_url_verdict(const char *base_url)
{
    oe_arena      *a = NULL;
    oe_str         url;
    oe_dial        d;
    oe_err         e;
    oe_url_verdict v;

    if (base_url == NULL) {
        return OE_URL_MALFORMED;
    }
    a = oe_arena_new(0, OE_SESSION_ARENA_MAX);
    if (a == NULL) {
        /* Out of memory is not a verdict about the URL. The scheme is the only
         * part of the answer that needs no allocation, so it is still exact for
         * the one refusal that is a limit of ours; anything else is deferred to
         * oe_client_open, which will answer OE_ENOMEM rather than OE_EUSAGE. */
        return (oe_str_starts_with(oe_str_cstr(base_url), OE_STR("https://"))
                || oe_str_starts_with(oe_str_cstr(base_url), OE_STR("wss://")))
                   ? OE_URL_NO_TLS
                   : OE_URL_OK;
    }
    url = oe_str_empty();
    e   = oe__client_ws_url(a, oe_str_cstr(base_url), &url);
    if (e == OE_OK) {
        e = oe__client_dial_parse(a, url, &d);
    }
    if (e == OE_ENOMEM) {
        v = OE_URL_OK; /* same reasoning as above */
    } else if (e != OE_OK) {
        v = OE_URL_MALFORMED;
    } else if (d.tls) {
        v = OE_URL_NO_TLS;
    } else {
        v = OE_URL_OK;
    }
    oe_arena_free(a);
    return v;
}

/* =============================================================================
 * 2. THE HANDLE
 *
 * Three arenas, and they are the client's answer to the same question
 * src/server/ answers with `perm`, `session` and `msg` — what dies when?
 * ========================================================================== */

#define ERR_CAP ((size_t) 192)

struct oe_client {
    /* Lives as long as the handle: this struct, and the slices of the derived
     * URL that `dial` points into. Never reset. */
    oe_arena *own;

    /* The raw bytes off the socket. Separate from `msg` because it must
     * survive a call — bytes of the NEXT frame can arrive with this one — and
     * separate from `own` because one large observation would otherwise make
     * this handle hold that size until it is freed. */
    oe_arena *sock;

    /* One call: the outbound frame, the reassembled inbound message, the parse
     * tree over it, and everything an oe_result points at. Reset at the top of
     * every call, which is the whole of "everything this library hands you dies
     * at your next call on that handle". */
    oe_arena *msg;

    oe_dial        dial;
    oe_client_opts opts;

    int  fd;
    bool dead; /* the socket is finished; see MUST 8.B.16 */

    char  *in; /* in `sock`; capacity is `cap`, of which `have` is filled */
    size_t cap;
    size_t have;

    char err[ERR_CAP];
};

/* The diagnostic sentence. Two parts and no format string: a caller's URL and a
 * server's message both end up in here, and `%s` in a function that composes
 * bytes is banned repository-wide for the reason CONVENTIONS.md gives. It
 * truncates rather than growing, because a handle that reports failures must
 * not be able to fail. */
static void say(oe_client *c, const char *what, oe_str detail)
{
    size_t n = 0;
    size_t k;

    if (c == NULL) {
        return;
    }
    for (k = 0; what != NULL && what[k] != '\0' && n + 1 < ERR_CAP; k++) {
        c->err[n++] = what[k];
    }
    if (detail.n > 0 && n + 2 < ERR_CAP) {
        c->err[n++] = ':';
        c->err[n++] = ' ';
        for (k = 0; k < detail.n && n + 1 < ERR_CAP; k++) {
            unsigned char ch = (unsigned char) detail.p[k];

            /* A server's prose is somebody else's bytes even when the somebody
             * is friendly, and this sentence goes to a log or a terminal. The
             * C0 controls and DEL are replaced — ESC is how a message rewrites
             * a terminal — and everything at 0x80 and above is passed through,
             * because those bytes are UTF-8 and cannot form an escape. */
            c->err[n++] = (ch >= 0x20u && ch != 0x7fu) ? (char) ch : '?';
        }
    }
    c->err[n] = '\0';
}

/* Milliseconds left before `deadline`, never negative, and never so large that
 * it becomes a negative int (which is how a caller asks poll to wait forever). */
static int remaining_ms(int64_t deadline)
{
    int64_t left = deadline - oe_net_now_ms();

    if (left <= 0) {
        return 0;
    }
    return (left > 2147483000) ? 2147483000 : (int) left;
}

static int64_t deadline_in(int ms)
{
    return oe_net_now_ms() + (int64_t) ((ms > 0) ? ms : 0);
}

static int opt_or(int given, int fallback)
{
    return (given > 0) ? given : fallback;
}

/* =============================================================================
 * 3. THE READ BUFFER
 *
 * The zero-copy invariant of src/server/conn.h, restated for the side that does
 * not choose its message sizes: THE BUFFER MAY MOVE, BUT ONLY WHEN NO SLICE
 * INTO IT IS LIVE. It is grown between reads and never while a frame is being
 * parsed, and every delivered message is a slice of the reassembly buffer in
 * the message arena rather than of this one — which is what makes the growth
 * below legal at all.
 * ========================================================================== */

static oe_err in_reserve(oe_client *c, size_t want)
{
    size_t cap = (c->cap > 0) ? c->cap : OE_CLIENT_IN_START;
    char  *p;

    if (want <= c->cap) {
        return OE_OK;
    }
    if (want > OE_CLIENT_IN_MAX) {
        return OE_ETOOBIG;
    }
    while (cap < want) {
        cap = (cap > OE_CLIENT_IN_MAX / 2) ? OE_CLIENT_IN_MAX : cap * 2;
    }
    p = oe_arena_alloc(c->sock, cap);
    if (p == NULL) {
        return OE_ENOMEM;
    }
    if (c->have > 0) {
        memcpy(p, c->in, c->have);
    }
    c->in  = p;
    c->cap = cap;
    return OE_OK;
}

/* Called where a call begins, which is the one moment nothing points into this
 * buffer. An arena cannot release a block, so a handle that once read a
 * megabyte would hold that megabyte for as long as it lives; resetting the
 * arena here is what makes the peak transient. It is the client's spelling of
 * OE_CONN_MSG_KEEP. */
static oe_err in_reclaim(oe_client *c)
{
    if (c->have == 0 && c->cap > OE_CLIENT_IN_START) {
        oe_arena_reset(c->sock);
        c->in  = NULL;
        c->cap = 0;
    }
    return in_reserve(c, OE_CLIENT_IN_START);
}

static void in_consume(oe_client *c, size_t n)
{
    if (n == 0) {
        return;
    }
    if (n < c->have) {
        memmove(c->in, c->in + n, c->have - n);
        c->have -= n;
    } else {
        c->have = 0;
    }
}

static oe_err in_refill(oe_client *c, int64_t deadline)
{
    size_t got = 0;
    oe_err e;

    if (c->have == c->cap) {
        /* A whole frame has to be resident before it can be parsed, so a full
         * buffer with no complete frame in it means the frame is larger than
         * the buffer. Doubling is the answer up to the ceiling; at the ceiling
         * it is OE_ETOOBIG, which is the same verdict the frame parser would
         * have reached one byte later. */
        e = in_reserve(c, c->cap + 1);
        if (e != OE_OK) {
            return e;
        }
    }
    e = oe_net_read_some(c->fd, c->in + c->have, c->cap - c->have,
                         remaining_ms(deadline), &got);
    if (e != OE_OK) {
        return e;
    }
    c->have += got;
    return OE_OK;
}

/* =============================================================================
 * 4. HTTP, ONE EXCHANGE AT A TIME
 *
 * src/wire/http.c parses REQUESTS, because that is what a server does with
 * them, and writes RESPONSES for the same reason. A client needs exactly two
 * fields of the mirror image — the status code and `content-length` — and
 * growing the library a fifth of a parser for them would be more code than the
 * thirty lines below. examples/oe_probe.c reads a response the same way and
 * says so in the same words.
 *
 * Every request here opens its own connection and closes it. That is not a
 * simplification: every response this program can receive says
 * `connection: close` and means it.
 * ========================================================================== */

static bool head_value(oe_str head, oe_str name, oe_str *out)
{
    oe_str rest = head;

    while (rest.n > 0) {
        oe_str line = rest;
        oe_str key  = oe_str_empty();
        oe_str val  = oe_str_empty();
        size_t at   = 0;

        if (oe_str_chr(rest, '\n', &at)) {
            line = oe_str_of(rest.p, at);
            rest = oe_str_of(rest.p + at + 1, rest.n - at - 1);
        } else {
            rest = oe_str_empty();
        }
        if (line.n > 0 && line.p[line.n - 1] == '\r') {
            line.n--;
        }
        if (!oe_str_split(line, ':', &key, &val)) {
            continue; /* the status line, or the blank line */
        }
        if (oe_str_ieq(oe_str_trim_ows(key), name)) {
            *out = oe_str_trim_ows(val);
            return true;
        }
    }
    return false;
}

/* The status code out of `HTTP/1.1 200 OK`. Zero for anything that is not a
 * status line, which a caller must treat as a failure rather than as a 0. */
static int status_of(oe_str head)
{
    oe_str   rest = head;
    oe_str   tok;
    uint64_t v  = 0;
    size_t   at = 0;

    if (!oe_str_chr(rest, ' ', &at)) {
        return 0;
    }
    rest = oe_str_of(rest.p + at + 1, rest.n - at - 1);
    tok  = rest;
    if (oe_str_chr(rest, ' ', &at)) {
        tok = oe_str_of(rest.p, at);
    }
    if (!oe_parse_u64(tok, &v) || v < 100 || v > 599) {
        return 0;
    }
    return (int) v;
}

/* The whole GET, on a connection of its own. `out_body` is a slice of an
 * allocation in `a` and lives exactly as long as that arena does.
 *
 * MUST 8.B.19 is why the body comes back as bytes and not as a parsed
 * document: an unhandled environment error is `500 Internal Server Error` in
 * text/plain, so a client that parsed every response as JSON would report
 * "malformed JSON" for a server that was perfectly clear about what happened. */
static oe_err http_get(oe_arena *a, const oe_dial *d, const char *route, int timeout_ms,
                       int *out_status, oe_str *out_body)
{
    int64_t deadline = deadline_in(timeout_ms);
    oe_buf  req;
    oe_str  head     = oe_str_empty();
    oe_str  len_text = oe_str_empty();
    char   *buf      = NULL;
    size_t  cap      = OE_CLIENT_IN_START;
    size_t  have     = 0;
    size_t  scanned  = 0;
    size_t  head_len = 0;
    size_t  want     = 0;
    int     fd       = -1;
    oe_err  e;

    *out_status = 0;
    *out_body   = oe_str_empty();

    oe_buf_init(&req, a);
    oe_buf_put_cstr(&req, "GET ");
    oe_buf_put_str(&req, d->base);
    oe_buf_put_cstr(&req, route);
    oe_buf_put_cstr(&req, " HTTP/1.1\r\nHost: ");
    oe_buf_put_str(&req, d->authority);
    /* No Authorization, no cookie, no custom header of any kind: there is no
     * authentication in OpenEnv and a client that sent one would be describing
     * a protocol that does not exist (MUST 8.B.3). */
    oe_buf_put_cstr(&req, "\r\nAccept: application/json\r\nConnection: close\r\n\r\n");
    buf = oe_arena_alloc(a, cap);
    if (!oe_buf_ok(&req) || buf == NULL) {
        return OE_ENOMEM;
    }

    e = oe_net_connect(d->host, d->port, remaining_ms(deadline), &fd);
    if (e != OE_OK) {
        return e;
    }
    e = oe_net_write_all(fd, req.p, req.n, remaining_ms(deadline));

    while (e == OE_OK) {
        oe_http_head_state st = oe_http_head_scan(buf, have, &scanned, &head_len);

        if (st == OE_HTTP_HEAD_COMPLETE) {
            break;
        }
        if (st == OE_HTTP_HEAD_TOO_LONG) {
            e = OE_ETOOBIG;
            break;
        }
        if (have == cap) {
            e = OE_ETOOBIG; /* a head over 64 KiB is not a head we asked for */
            break;
        }
        {
            size_t got = 0;

            e = oe_net_read_some(fd, buf + have, cap - have, remaining_ms(deadline),
                                 &got);
            have += got;
        }
    }
    if (e != OE_OK) {
        oe_net_close(fd);
        return e;
    }

    head        = oe_str_of(buf, head_len);
    *out_status = status_of(head);

    if (head_value(head, OE_STR("content-length"), &len_text)) {
        /* SAFETY: the declared length is a claim. It is checked against the
         * ceiling by SUBTRACTION, so the comparison cannot itself overflow, and
         * the buffer is only grown to a length that has already passed. */
        if (!oe_parse_size(len_text, &want) || want > OE_CLIENT_HTTP_MAX - head_len) {
            oe_net_close(fd);
            return OE_ETOOBIG;
        }
        if (head_len + want > cap) {
            /* Exactly once, to exactly the size the peer declared. `head` is
             * dead from this line on and is not read again — the two things
             * taken from it, the status and the length, are already integers. */
            char *bigger = oe_arena_alloc(a, head_len + want);

            if (bigger == NULL) {
                oe_net_close(fd);
                return OE_ENOMEM;
            }
            memcpy(bigger, buf, have);
            buf = bigger;
            cap = head_len + want;
        }
        while (have < head_len + want && e == OE_OK) {
            size_t got = 0;

            e = oe_net_read_some(fd, buf + have, cap - have, remaining_ms(deadline),
                                 &got);
            have += got;
        }
    } else {
        /* No length. `connection: close` makes end-of-stream a legitimate
         * framing rather than a guess, so read until the peer hangs up — within
         * the same ceiling, since an undeclared body is still a body. */
        while (e == OE_OK && have < cap) {
            size_t got = 0;

            e = oe_net_read_some(fd, buf + have, cap - have, remaining_ms(deadline),
                                 &got);
            have += got;
        }
        if (e == OE_OK && have == cap) {
            oe_net_close(fd);
            return OE_ETOOBIG;
        }
        if (e == OE_EOF) {
            e = OE_OK;
        }
        want = have - head_len;
    }
    oe_net_close(fd);
    if (e != OE_OK) {
        return e;
    }
    *out_body = oe_str_of(buf + head_len, want);
    return OE_OK;
}

/* =============================================================================
 * 5. GET /health — the readiness contract, and the whole of it
 * ========================================================================== */

oe_err oe_client_wait_healthy(const char *base_url, int timeout_ms)
{
    oe_arena *a        = oe_arena_new(0, OE_SESSION_ARENA_MAX);
    int64_t   deadline = deadline_in(opt_or(timeout_ms, OE_CLIENT_HEALTH_WAIT_MS));
    oe_str    url      = oe_str_empty();
    oe_dial   d;
    oe_err    e;

    if (a == NULL) {
        return OE_ENOMEM;
    }
    /* The same derivation the WebSocket gets, because the health route has to
     * hang off the same base — a server behind a path-prefixing proxy answers
     * at {prefix}/health, and a client that polled the root would wait out its
     * whole timeout against a 404. */
    e = oe__client_ws_url(a, oe_str_cstr(base_url), &url);
    if (e == OE_OK) {
        e = oe__client_dial_parse(a, url, &d);
    }
    if (e == OE_OK && d.tls) {
        /* Refused BEFORE the loop below, so an OE_EUSAGE from this function
         * always means no socket was ever opened — which is what lets a caller
         * print "no TLS" instead of "never became healthy". Which of the two
         * OE_EUSAGEs it was, oe_client_url_verdict() says. */
        e = OE_EUSAGE;
    }
    if (e != OE_OK) {
        oe_arena_free(a);
        return e;
    }

    for (;;) {
        int    status = 0;
        oe_str body   = oe_str_empty();
        int    left;

        oe_arena_reset(a);
        /* The arena was reset, so the derived URL that `d` points into is gone.
         * It is re-derived rather than copied because deriving it is four
         * appends and copying it is a second lifetime to reason about. */
        if (oe__client_ws_url(a, oe_str_cstr(base_url), &url) != OE_OK
            || oe__client_dial_parse(a, url, &d) != OE_OK) {
            oe_arena_free(a);
            return OE_ENOMEM;
        }

        /* MUST 8.B.2: the STATUS is the contract and the body is not inspected.
         * The one dependency-free server in the reference tree answers
         * {"status":"ok"} rather than {"status":"healthy"} and the real client
         * drives it anyway, which is evidence about what the contract is. Every
         * provider in the reference does the same thing: `providers.py:277-291`
         * polls until `status_code == 200` and reads nothing. */
        if (http_get(a, &d, "/health", remaining_ms(deadline), &status, &body) == OE_OK
            && status == 200) {
            oe_arena_free(a);
            return OE_OK;
        }

        left = remaining_ms(deadline);
        if (left == 0) {
            oe_arena_free(a);
            return OE_ETIMEDOUT;
        }
        /* A container that is still starting refuses the connection instantly,
         * so without this pause the loop would spin at the speed of the
         * kernel's refusal for the whole timeout. THE RETURN VALUE IS CHECKED,
         * and that is the point: an unchecked sleep that refuses is not a slow
         * loop, it is exactly the busy spin this line exists to prevent —
         * thirty seconds of a core, silently. (It used to be `poll(NULL, 0, ms)`
         * with a (void) cast, which is also the one poll() usage the BSDs have
         * historically been unreliable about. oe_net_sleep_ms is nanosleep and
         * needs no descriptor at all.) */
        {
            int nap = (left < OE_CLIENT_HEALTH_POLL_MS) ? left
                                                        : OE_CLIENT_HEALTH_POLL_MS;

            if (oe_net_sleep_ms(nap) != OE_OK) {
                oe_arena_free(a);
                return OE_EIO;
            }
        }
    }
}

/* =============================================================================
 * 6. THE UPGRADE
 *
 * NOTHING IN THIS SECTION WRITES A SENTENCE FOR A HUMAN, AND THAT IS THE API'S
 * SHAPE RATHER THAN AN OMISSION. oe_client_error() reads a buffer inside the
 * handle, and a failed open has no handle: *out is NULL and everything the
 * attempt allocated is released before the call returns, which is what keeps a
 * caller's `if (e != OE_OK) return;` free of a leak. So the return value is the
 * whole diagnosis here, and it is made distinct enough to be one:
 *
 *   OE_EUSAGE     the base URL is not one this client can dial — a bad URL, a
 *                 query string, credentials, or `wss://`, which needs the TLS
 *                 this client does not implement
 *   OE_EIO        the connection failed, or the socket died mid-handshake
 *   OE_ETIMEDOUT  the peer did not finish the handshake in time
 *   OE_EPROTO     the answer was not a 101, or was a 101 whose accept token is
 *                 not the digest of the nonce we sent — a program that answered
 *                 without reading, most often a cache or a plain HTTP server
 *   OE_ENOMEM     an arena refused before the first byte
 * ========================================================================== */

static oe_err handshake(oe_client *c, int64_t deadline)
{
    char   keybuf[OE_WS_KEY_B64_LEN];
    oe_str key = oe_str_empty();
    oe_buf req;
    size_t head_len = 0;
    oe_err e;

    /* Sixteen bytes from the kernel. It is fallible on purpose and there is no
     * fallback to reach for: a nonce from a clock is not a nonce, it merely
     * looks like one to whoever wrote it. */
    e = oe_ws_client_key(keybuf, sizeof keybuf);
    if (e != OE_OK) {
        return e;
    }
    key = oe_str_of(keybuf, OE_WS_KEY_B64_LEN);

    oe_buf_init(&req, c->msg);
    /* No Sec-WebSocket-Protocol, no Sec-WebSocket-Extensions, no Authorization
     * and no cookie (MUST 8.B.3). The reference server negotiates no
     * subprotocol, and offering permessage-deflate is how a client ends up
     * handed compressed frames by a parser that has no zlib. */
    oe_ws_client_write_request(&req, c->dial.authority, c->dial.path, key);
    if (!oe_buf_ok(&req)) {
        return OE_ENOMEM;
    }
    e = oe_net_write_all(c->fd, req.p, req.n, remaining_ms(deadline));
    if (e != OE_OK) {
        return e;
    }

    for (;;) {
        e = oe_ws_client_check(c->in, c->have, key, &head_len);
        if (e != OE_EAGAIN) {
            break;
        }
        e = in_refill(c, deadline);
        if (e != OE_OK) {
            return e;
        }
    }
    if (e != OE_OK) {
        /* Not a 101, or a 101 whose Sec-WebSocket-Accept is not the digest of
         * the nonce we sent. The second case is a program that answered without
         * reading — a cache, or a plain HTTP server — and continuing to frame
         * bytes at it would feed our parser an unrelated protocol. */
        return e;
    }

    /* Anything the server pipelined behind the 101 is already frame data: the
     * handshake may declare no body, so there is nothing in between. */
    in_consume(c, head_len);
    return OE_OK;
}

oe_err oe_client_open(const char *base_url, const oe_client_opts *opts, oe_client **out)
{
    oe_client *c;
    oe_arena  *own;
    oe_str     url = oe_str_empty();
    int64_t    deadline;
    oe_err     e;

    if (out == NULL || base_url == NULL) {
        return OE_EUSAGE;
    }
    *out = NULL;

    own = oe_arena_new(0, OE_SESSION_ARENA_MAX);
    if (own == NULL) {
        return OE_ENOMEM;
    }
    c = oe_arena_alloc_zero(own, sizeof *c);
    if (c == NULL) {
        oe_arena_free(own);
        return OE_ENOMEM;
    }
    c->own  = own;
    c->fd   = -1;
    c->sock = oe_arena_new(OE_CLIENT_IN_START, OE_CLIENT_SOCK_ARENA_MAX);
    c->msg  = oe_arena_new(0, OE_CLIENT_MSG_ARENA_MAX);
    if (c->sock == NULL || c->msg == NULL) {
        oe_client_close(c);
        return OE_ENOMEM;
    }
    if (opts != NULL) {
        c->opts = *opts;
    }
    c->opts.connect_timeout_ms = opt_or(c->opts.connect_timeout_ms, OE_CLIENT_CONNECT_MS);
    c->opts.call_timeout_ms    = opt_or(c->opts.call_timeout_ms, OE_CLIENT_CALL_MS);
    c->opts.health_wait_ms     = opt_or(c->opts.health_wait_ms, OE_CLIENT_HEALTH_WAIT_MS);

    /* MUST 8.B.1, in one call, in the pure layer. The derived URL is kept for
     * the life of the handle because `dial` is slices of it. */
    e = oe__client_ws_url(c->own, oe_str_cstr(base_url), &url);
    if (e == OE_OK) {
        e = oe__client_dial_parse(c->own, url, &c->dial);
    }
    if (e != OE_OK) {
        oe_client_close(c);
        return (e == OE_ENOMEM) ? OE_ENOMEM : OE_EUSAGE;
    }
    if (c->dial.tls) {
        /* A LIMIT, REFUSED AT THE CALL THAT NAMES IT rather than discovered as a
         * connection that never completes. This client speaks no TLS; the
         * reference's own HF Spaces provider answers the same problem the same
         * way, by running a local plaintext proxy and pointing the client at it
         * (`hf_sandbox_provider.py:286-292`, and docs/PACKAGING.md section 5 is
         * the transcript).
         *
         * The handle is destroyed, so there is no oe_client_error() to carry the
         * sentence and the return value is all a caller gets. That is why the
         * refusal is ALSO answerable without a handle: oe_client_url_verdict()
         * turns this OE_EUSAGE into OE_URL_NO_TLS. */
        oe_client_close(c);
        return OE_EUSAGE;
    }

    deadline = deadline_in(c->opts.connect_timeout_ms);
    e        = in_reserve(c, OE_CLIENT_IN_START);
    if (e == OE_OK) {
        e = oe_net_connect(c->dial.host, c->dial.port, remaining_ms(deadline),
                           &c->fd);
    }
    if (e == OE_OK) {
        e = handshake(c, deadline);
    }
    if (e != OE_OK) {
        /* Marked before the close, so that a socket which never became a
         * WebSocket is not sent a WebSocket close frame on the way out. */
        c->dead = true;
        oe_client_close(c);
        return e;
    }
    *out = c;
    return OE_OK;
}

/* =============================================================================
 * 7. ONE ROUND: one frame out, one message in
 *
 * The function this file exists for, and it is thirty lines because everything
 * that would make it longer is somewhere else: the framing is src/wire/ws.c,
 * the JSON is src/proto/client_codec.c, and the RFC's own obligations — a pong
 * for every ping, an echo for a close — are already WRITTEN into `reply` by the
 * reader before this loop sees the event. All this function does is put those
 * bytes on the socket and keep reading.
 * ========================================================================== */

static oe_err send_frame(oe_client *c, oe_msg_kind kind, const oe_json *data,
                         int64_t deadline)
{
    oe_buf payload;
    oe_buf frame;
    oe_err e;

    oe_buf_init(&payload, c->msg);
    e = oe__client_encode(&payload, kind, data);
    if (e != OE_OK) {
        say(c, "that message cannot be spelled in this protocol", oe_str_empty());
        return e;
    }
    /* MUST 8.B.4, and RFC 6455 §5.1: a client masks every frame it sends, with
     * a FRESH key each time. oe_ws_send takes that key from the kernel, which
     * is the one thing in this exchange that can fail for a reason that is
     * neither the peer's nor ours. */
    oe_buf_init(&frame, c->msg);
    e = oe_ws_send(&frame, OE_WS_CLIENT, OE_WS_OP_TEXT, true, oe_buf_str(&payload));
    if (e != OE_OK || !oe_buf_ok(&frame)) {
        say(c, "the frame could not be masked", oe_str_empty());
        return (e != OE_OK) ? e : OE_ENOMEM;
    }
    return oe_net_write_all(c->fd, frame.p, frame.n, remaining_ms(deadline));
}

static oe_err round_trip(oe_client *c, oe_msg_kind kind, const oe_json *data,
                         oe_res_msg *out)
{
    oe_ws_reader r;
    oe_buf       msg;
    oe_buf       reply;
    int64_t      deadline;
    oe_err       e;

    memset(out, 0, sizeof *out);
    if (c->dead) {
        return OE_EOF;
    }
    c->err[0] = '\0';

    /* THE ORDER OF THE NEXT TWO STEPS IS AN API DECISION, NOT AN ACCIDENT.
     *
     * The request is composed and SENT first, and only then is the arena reset.
     * The other order is one line shorter and turns the obvious call site —
     *
     *     action = oe_json_obj(oe_client_arena(c));
     *     oe_obj_set_int(action, "amount", 1);
     *     oe_client_step(c, action, &res);
     *
     * — into a use-after-reset, because the arena the caller was told to build
     * in is the one about to be reclaimed. A design where the obvious code is
     * the broken code is a bad design, so the reclaim waits until the bytes are
     * on the socket and the caller's value has been read for the last time.
     *
     * A goodbye gets a LINGER rather than a call timeout: MUST 8.B.17 says best
     * effort, and a client that spends a minute saying goodbye to a peer that
     * has stopped reading is not making a best effort — it is hanging. */
    deadline = deadline_in((kind == OE_MSG_CLOSE) ? OE_CONN_LINGER_MS
                                                  : c->opts.call_timeout_ms);
    e        = send_frame(c, kind, data, deadline);
    if (e != OE_OK) {
        /* A usage error is the caller's and leaves the socket untouched;
         * anything else happened on the wire and ends the connection. */
        if (e != OE_EUSAGE) {
            say(c, "the request could not be sent", oe_str_empty());
            c->dead = true;
        }
        return e;
    }
    if (kind == OE_MSG_CLOSE) {
        return OE_OK; /* MUST 8.B.17: say it and do not wait. See CONF-18. */
    }

    /* THE MEMORY RULE, EXECUTED. Everything the previous call handed back — and
     * the request just sent — dies on this line, which is why the rule is
     * "your next call on this handle" and not a lifetime a caller has to
     * track. */
    oe_arena_reset(c->msg);
    e = in_reclaim(c);
    if (e != OE_OK) {
        c->dead = true;
        return e;
    }

    oe_buf_init(&msg, c->msg);
    oe_buf_init(&reply, c->msg);
    /* A fresh reader per call, and the only state that outlives one is `dead`.
     * That is sound precisely because the transport is lock-step: this function
     * does not return until a whole message has been delivered, so a fragmented
     * message is never in progress across a call boundary. */
    oe_ws_reader_init(&r, OE_WS_CLIENT, &msg, &reply);

    for (;;) {
        oe_ws_msg ev;
        size_t    used = 0;

        e = oe_ws_read(&r, c->in, c->have, &ev, &used);
        in_consume(c, used);

        if (oe_buf_len(&reply) > 0) {
            /* Whatever RFC 6455 obliged us to say back — a Pong echoing a
             * Ping's payload (MUST 8.B.5), the echo of a Close, or the Close
             * carrying a framing error we found. Best effort: if the socket is
             * already gone, the loop below is about to say so. */
            if (oe_buf_ok(&reply)) {
                (void) oe_net_write_all(c->fd, reply.p, reply.n,
                                        remaining_ms(deadline));
            }
            oe_buf_clear(&reply);
        }

        if (e == OE_EAGAIN) {
            e = in_refill(c, deadline);
            if (e != OE_OK) {
                say(c, (e == OE_ETIMEDOUT) ? "no answer before the deadline"
                                           : "the connection ended mid-answer",
                    oe_str_empty());
                c->dead = true;
                return e;
            }
            continue;
        }
        if (e != OE_OK) {
            say(c, "the peer broke RFC 6455 framing", r.fail.reason);
            c->dead = true;
            return e;
        }

        switch (ev.kind) {
        case OE_WS_EV_TEXT:
            e = oe__client_decode(c->msg, ev.payload, out);
            if (e != OE_OK) {
                /* Lock-step leaves no way to resynchronise: the next frame on
                 * this socket answers the NEXT request, so a response this
                 * client cannot read is the end of the conversation. */
                say(c, "the answer is not a frame this client can read",
                    oe_str_empty());
                c->dead = true;
            }
            return e;

        case OE_WS_EV_NONE:
        case OE_WS_EV_PING:
        case OE_WS_EV_PONG:
            continue; /* absorbed, or answered above; the answer is still coming */

        case OE_WS_EV_CLOSE:
            say(c, "the server closed the connection", ev.payload);
            c->dead = true;
            return OE_EOF;

        case OE_WS_EV_BINARY:
            /* OpenEnv is text frames only (MUST 8.A.12). A binary frame is a
             * different protocol arriving on this socket. */
            say(c, "the server sent a binary frame", oe_str_empty());
            c->dead = true;
            return OE_EPROTO;
        }
    }
}

/* =============================================================================
 * 8b. KEEPING A SOCKET ALIVE WHILE THE CALLER IS THINKING
 *
 * THE PROBLEM THIS SOLVES, MEASURED. The reference server's WebSocket layer is
 * `websockets` under uvicorn, whose stock settings are `ws_ping_interval=20.0`
 * and `ws_ping_timeout=20.0`. It sends a Ping at 20 s and closes the connection
 * at 40 s if nothing has answered. This client owes that Pong — RFC 6455
 * requires it and oe_ws_read writes it — but it only writes it while a call is
 * in flight, because the whole design is lock-step and there is no background
 * task. Against real uvicorn: a step at 30 s idle returns OE_OK; the same step
 * at 42 s returns OE_EOF with "keepalive ping timeout".
 *
 * That is the normal case for the workload this library exists to serve. An RL
 * policy doing LLM inference between steps, or an optimiser step between
 * episodes, routinely occupies more than forty seconds — and OpenEnv has no
 * session id, so a reconnect is a NEW environment instance and the rollout is
 * lost rather than delayed.
 *
 * So: one line a caller puts in its think loop. It is the control-frame half of
 * round_trip's read loop and nothing else.
 *
 *   - IT DOES NOT OBEY THE MEMORY RULE, deliberately, and it is the only call
 *     on this handle that does not. Everything the previous call handed back is
 *     still live afterwards, because a keepalive that invalidated the
 *     observation you are thinking about would be unusable in the one loop it
 *     exists for. Its own scratch arena is created and released inside the call.
 *   - IT READS CONTROL FRAMES ONLY. A data frame here would be a
 *     server-initiated message, and OpenEnv has none — so it is OE_EPROTO and
 *     the handle is finished, rather than a response quietly consumed out from
 *     under the next call.
 * ========================================================================== */

oe_err oe_client_pump(oe_client *c, int timeout_ms)
{
    oe_arena    *a;
    oe_buf       msg;
    oe_buf       reply;
    oe_ws_reader r;
    int64_t      deadline;
    bool         answered = false;
    oe_err       e        = OE_OK;

    if (c == NULL) {
        return OE_EUSAGE;
    }
    if (c->dead || c->fd < 0) {
        return OE_EOF;
    }
    a = oe_arena_new(0, OE_CLIENT_PUMP_ARENA_MAX);
    if (a == NULL) {
        return OE_ENOMEM;
    }
    deadline = deadline_in(timeout_ms);
    oe_buf_init(&msg, a);
    oe_buf_init(&reply, a);
    oe_ws_reader_init(&r, OE_WS_CLIENT, &msg, &reply);

    for (;;) {
        oe_ws_frame f;
        oe_ws_fail  fail;
        oe_ws_msg   ev;
        size_t      used = 0;

        memset(&f, 0, sizeof f);
        memset(&fail, 0, sizeof fail);
        memset(&ev, 0, sizeof ev);

        /* THE HEADER IS READ BEFORE THE READER IS. A control frame carries at
         * most 125 bytes and fits the scratch arena; a data frame does not, and
         * handing one to the reader would report our small budget as OE_ENOMEM
         * when the honest answer is that the peer said something this protocol
         * has no place for. So the opcode decides, from the header alone. */
        e = oe_ws_frame_parse(c->in, c->have, OE_WS_CLIENT, &f, &fail);
        if (e == OE_OK && !oe_ws_opcode_is_control(f.opcode)) {
            say(c, "the server sent a message nothing had asked for",
                oe_str_empty());
            c->dead = true;
            oe_arena_free(a);
            return OE_EPROTO;
        }
        if (e == OE_EAGAIN) {
            if (answered) {
                /* EVERYTHING OWED HAS BEEN SAID, SO STOP — do not spend the
                 * rest of the window waiting to see what happens next. A pump
                 * that kept blocking after answering would report the peer's
                 * eventual disconnect as this call's failure, and a keepalive
                 * whose success depends on the peer staying is not one. */
                e = OE_OK;
                break;
            }
            e = in_refill(c, deadline);
            if (e == OE_ETIMEDOUT) {
                e = OE_OK; /* nothing arrived, which is the ordinary outcome */
                break;
            }
            if (e != OE_OK) {
                say(c, "the connection ended while idle", oe_str_empty());
                c->dead = true;
                break;
            }
            continue;
        }

        e = oe_ws_read(&r, c->in, c->have, &ev, &used);
        in_consume(c, used);
        if (oe_buf_len(&reply) > 0) {
            /* The Pong that is the entire point of this function, and the Close
             * echo if the peer said goodbye while we were not looking. */
            if (oe_buf_ok(&reply)) {
                (void) oe_net_write_all(c->fd, reply.p, reply.n,
                                        remaining_ms(deadline));
            }
            oe_buf_clear(&reply);
        }
        if (e != OE_OK) {
            say(c, "the peer broke RFC 6455 framing", r.fail.reason);
            c->dead = true;
            break;
        }
        if (ev.kind == OE_WS_EV_CLOSE) {
            say(c, "the server closed the connection", ev.payload);
            c->dead = true;
            e = OE_EOF;
            break;
        }
        /* A Ping answered or a Pong absorbed. There may be another already
         * resident behind it, and draining those costs no system call. */
        answered = true;
    }
    oe_arena_free(a);
    return e;
}

/* The two rules that apply to every answer, in one place: the wrong response
 * type is unrecoverable, and three of the seven error codes mean the socket is
 * already closing (MUST 8.B.11). */
static oe_err expect(oe_client *c, oe_res_msg *in, oe_res_kind want)
{
    if (in->kind == OE_RES_ERROR) {
        /* The code as the SERVER spelled it when this program has no word for
         * it. The seven are a closed set today; a client that reported an empty
         * code for an eighth would be hiding the one fact its operator needs. */
        const char *code = (in->result.error != OE_WSERR_NONE)
                               ? oe_wserr_name(in->result.error)
                               : oe_obj_get_str(in->data, "code", "unknown error code");

        say(c, code,
            oe_str_cstr((in->result.message != NULL) ? in->result.message : ""));
        if (oe_wserr_terminal(in->result.error)) {
            c->dead = true;
        }
        return OE_OK;
    }
    if (in->kind != want) {
        say(c, "the server answered the wrong kind of frame", oe_str_empty());
        c->dead = true;
        return OE_EVALID;
    }
    return OE_OK;
}

/* =============================================================================
 * 8. The five things a caller can ask for
 * ========================================================================== */

/* The two `_raw` entry points parse the text and re-encode it, so the bytes on
 * the wire are this program's rather than the caller's. That is deliberate: a
 * client that spliced arbitrary text into a frame could put a document on the
 * wire that no server can read, and then wait out its whole timeout for an
 * answer to it. examples/oe_probe.c is the program for sending bytes nobody
 * would write. */
static oe_err parse_raw(oe_client *c, const char *json, const oe_json **out)
{
    oe_err st = OE_OK;

    *out = NULL;
    if (json == NULL) {
        return OE_EUSAGE;
    }
    oe_arena_reset(c->msg);
    *out = oe_json_parse(c->msg, json, strlen(json), &st);
    if (st != OE_OK) {
        /* Every way bytes fail to become a document is one answer to the caller
         * — that is not JSON — with one exception that is about us and not
         * about them: our own arena refusing. Blaming the caller's text for this
         * handle's budget would send them editing a document that is fine. The
         * same decision, in the same words, at oe__decode_result in
         * src/proto/client_codec.c and at oe_client_get below. */
        if (st == OE_ENOMEM) {
            say(c, "this client ran out of room for that document",
                oe_str_empty());
            return OE_ENOMEM;
        }
        say(c, "that text is not a JSON document", oe_str_empty());
        return OE_EUSAGE;
    }
    return OE_OK;
}

static oe_err envelope_call(oe_client *c, oe_msg_kind kind, const oe_json *data,
                            oe_result *out)
{
    oe_res_msg in;
    oe_err     e;

    if (c == NULL || out == NULL) {
        return OE_EUSAGE;
    }
    memset(out, 0, sizeof *out);
    e = round_trip(c, kind, data, &in);
    if (e != OE_OK) {
        return e;
    }
    e = expect(c, &in, OE_RES_OBSERVATION);
    if (e != OE_OK) {
        return e;
    }
    *out = in.result;
    return OE_OK;
}

oe_err oe_client_reset(oe_client *c, const oe_json *params, oe_result *out)
{
    return envelope_call(c, OE_MSG_RESET, params, out);
}

oe_err oe_client_step(oe_client *c, const oe_json *action, oe_result *out)
{
    /* WART-16: `action` goes through untouched and becomes `data` itself. The
     * wrapper POST /step puts around the same object is an extra key here, and
     * the marker carrying the evidence is in src/proto/client_codec.c. */
    return envelope_call(c, OE_MSG_STEP, action, out);
}

oe_err oe_client_reset_raw(oe_client *c, const char *json, oe_result *out)
{
    const oe_json *v = NULL;
    oe_err         e;

    if (c == NULL || out == NULL) {
        return OE_EUSAGE;
    }
    e = parse_raw(c, json, &v);
    return (e != OE_OK) ? e : envelope_call(c, OE_MSG_RESET, v, out);
}

oe_err oe_client_step_raw(oe_client *c, const char *json, oe_result *out)
{
    const oe_json *v = NULL;
    oe_err         e;

    if (c == NULL || out == NULL) {
        return OE_EUSAGE;
    }
    e = parse_raw(c, json, &v);
    return (e != OE_OK) ? e : envelope_call(c, OE_MSG_STEP, v, out);
}

oe_err oe_client_state(oe_client *c, const oe_json **out)
{
    oe_res_msg in;
    oe_err     e;

    if (c == NULL || out == NULL) {
        return OE_EUSAGE;
    }
    *out = NULL;
    /* No `data` key, and that is not an omission: `{"type":"state","data":{}}`
     * is a VALIDATION_ERROR with extra_forbidden at loc ["data"]. */
    e = round_trip(c, OE_MSG_STATE, NULL, &in);
    if (e != OE_OK) {
        return e;
    }
    e = expect(c, &in, OE_RES_STATE);
    if (e != OE_OK) {
        return e;
    }
    if (in.kind == OE_RES_ERROR) {
        /* This entry point has no oe_result to report a code in, so an error
         * frame is a failed call with the code and message in
         * oe_client_error(). WS `state` returns the FULL state dump, unlike
         * GET /state, which whitelists two fields (WART-05). */
        return OE_EVALID;
    }
    *out = in.data;
    return OE_OK;
}

oe_err oe_client_get(oe_client *c, const char *path, const oe_json **out)
{
    int    status = 0;
    oe_str body   = oe_str_empty();
    oe_err st     = OE_OK;
    oe_err e;

    if (c == NULL || out == NULL || path == NULL) {
        return OE_EUSAGE;
    }
    *out      = NULL;
    c->err[0] = '\0';
    /* SAFETY: this is spliced into a request line. It is our own caller's
     * string rather than a peer's, and it is checked all the same — the
     * alphabet is the one the dial parser applies to a URL, for the same
     * reason: a space would end the target early and a CR would end the line. */
    if (path[0] != '/' || !printable_ascii(oe_str_cstr(path))) {
        say(c, "not a route this client can request", oe_str_cstr(path));
        return OE_EUSAGE;
    }
    oe_arena_reset(c->msg);

    /* A second connection, deliberately. The WebSocket is upgraded and is no
     * longer an HTTP connection: the thirteen HTTP routes describe the server
     * and the WebSocket drives it, and they do not share a socket. */
    e = http_get(c->msg, &c->dial, path, c->opts.call_timeout_ms, &status, &body);
    if (e != OE_OK) {
        say(c, "the HTTP request failed", oe_str_cstr(path));
        return e;
    }
    if (status != 200) {
        oe_buf b;

        oe_buf_init(&b, c->msg);
        oe_buf_put_cstr(&b, "HTTP ");
        oe_buf_put_i64(&b, (int64_t) status);
        say(c, path, oe_buf_str(&b));
        return OE_EVALID;
    }
    /* MUST 8.B.19 again: a 200 is the only status this parses. */
    *out = oe_json_parse(c->msg, body.p, body.n, &st);
    if (st != OE_OK) {
        *out = NULL;
        /* The same exception as parse_raw above and as oe__decode_result in
         * src/proto/client_codec.c: a document that is perfectly good JSON and
         * larger than this handle's arena is our fault and not the peer's, and
         * "that route did not answer with JSON" would send an operator looking
         * in the wrong process. */
        if (st == OE_ENOMEM) {
            say(c, "this client ran out of room for that route's answer",
                oe_str_cstr(path));
            return OE_ENOMEM;
        }
        say(c, "that route did not answer with JSON", oe_str_cstr(path));
        return OE_EJSON;
    }
    return OE_OK;
}

/* =============================================================================
 * 9. The end
 * ========================================================================== */

void oe_client_close(oe_client *c)
{
    oe_arena *own;

    if (c == NULL) {
        return;
    }
    if (c->fd >= 0 && !c->dead) {
        oe_res_msg discard;

        /* MUST 8.B.17: best effort, and AWAIT NOTHING. `close` is the one
         * message the reference answers with silence (CONF-18), so a client
         * that waited for a reply here would wait out its whole timeout on
         * every well-behaved server it ever spoke to. */
        (void) round_trip(c, OE_MSG_CLOSE, NULL, &discard);
    }
    if (c->fd >= 0) {
        oe_net_close(c->fd);
        c->fd = -1;
    }
    /* The handle itself lives in `own`, so the pointer is taken before the two
     * arenas that do not are released. */
    own = c->own;
    oe_arena_free(c->sock);
    oe_arena_free(c->msg);
    oe_arena_free(own);
}

oe_arena *oe_client_arena(oe_client *c)
{
    return (c != NULL) ? c->msg : NULL;
}

const char *oe_client_error(const oe_client *c)
{
    return (c != NULL) ? c->err : "";
}
