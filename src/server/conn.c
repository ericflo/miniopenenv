/* conn.c — the five states of one connection, and the two functions that move
 * its bytes. See conn.h for the invariant and the diagram, and
 * src/server/README.md for where this sits.
 *
 * WHERE THE INTERESTING PART IS. Three functions, in the order a connection
 * meets them: `advance_request` decides whether these bytes are HTTP or an
 * upgrade, `answer_upgrade` is the accept-then-refuse path that WART-10
 * describes, and `advance_ws` is the frame loop. Everything above them is the
 * buffer discipline conn.h states as an invariant; everything below them is
 * two system calls.
 *
 * THE RULE THIS FILE FOLLOWS. A parser is invoked on a COMPLETE, RESIDENT
 * message and never on a partial one. That is why there is a framing predicate
 * before every parse, and it is why `oe__conn_advance` — which is all of the
 * decision-making here — makes no system call at all.
 */

#include "server/conn.h"

#include "proto/routes.h"
#include "server/handlers.h"
#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/err.h"
#include "wire/http.h"
#include "wire/limits.h"
#include "wire/net.h"
#include "wire/str.h"
#include "wire/ws.h"

#include <string.h>

/* =============================================================================
 * PART 1 — SAYING SOMETHING, WHICH IS NOT THE SAME AS SAYING IT TO THE PEER
 * ========================================================================== */

/* The longest diagnostic this program will compose. A log line is a fixed
 * stack buffer and not an arena allocation on purpose: the code that reports an
 * out-of-memory condition must not be able to cause one. */
#define OE_LOG_LINE_MAX ((size_t) 240)

void oe__log(const oe_conn_cfg *cfg, int level, const char *what, oe_str detail)
{
    char   line[OE_LOG_LINE_MAX + 8];
    size_t n = 0;
    size_t i;

    if (cfg == NULL || cfg->log == NULL || what == NULL) {
        return;
    }
    if (level >= OE_LOG_TRACE && !cfg->trace) {
        return;
    }
    while (what[n] != '\0' && n < OE_LOG_LINE_MAX) {
        line[n] = what[n];
        n++;
    }
    if (detail.n > 0 && n + 2 < OE_LOG_LINE_MAX) {
        line[n++] = ':';
        line[n++] = ' ';
    }
    /* SAFETY: `detail` is routinely the peer's own bytes — a request target, a
     * frame payload — and a log line is a place an attacker would like to write
     * a newline followed by a plausible entry of their own. Every byte outside
     * printable ASCII becomes a dot, so nothing they send can be more than one
     * character wide and none of it can end the line. */
    for (i = 0; i < detail.n && n < OE_LOG_LINE_MAX; i++) {
        unsigned char b = (unsigned char) detail.p[i];

        line[n++] = (b >= 0x20 && b < 0x7f) ? (char) b : '.';
    }
    if (i < detail.n) {
        line[n++] = '.';
        line[n++] = '.';
        line[n++] = '.';
    }
    line[n] = '\0';
    cfg->log(cfg->log_ctx, level, line);
}

/* =============================================================================
 * PART 2 — THE FRAMING PREDICATES
 *
 * Both answer one question — is a whole message here? — and neither answers
 * "is it any good?". That second question belongs to the parser, and keeping
 * them apart is what lets the parsers be pure functions of a complete input.
 * ========================================================================== */

oe_framing oe__request_complete(oe_req_scan *s, const char *p, size_t n)
{
    oe_http_req req;
    int         status = 0;

    if (s == NULL || (p == NULL && n > 0)) {
        return OE_FRAMING_REFUSED;
    }
    /* Once the length of the whole request is known, asking again is one
     * comparison. The peer decides how many reads it takes to deliver a body,
     * so anything more expensive than this is quadratic work it chose for us. */
    if (s->need > 0) {
        return (n >= s->need) ? OE_FRAMING_COMPLETE : OE_FRAMING_INCOMPLETE;
    }

    switch (oe_http_head_scan(p, n, &s->scanned, &s->head_len)) {
    case OE_HTTP_HEAD_INCOMPLETE:
        return OE_FRAMING_INCOMPLETE;
    case OE_HTTP_HEAD_TOO_LONG:
        /* No blank line within the header cap. More bytes cannot help, and the
         * 431 those bytes have earned is composed by the router, which is the
         * one place in this program that turns a request into a status. */
        return OE_FRAMING_REFUSED;
    case OE_HTTP_HEAD_COMPLETE:
        break;
    }

    /* The head is resident, so one parse settles how long the whole request is.
     * The parse is thrown away — the router will do its own, on the complete
     * bytes — and what is kept is a single integer. That is the trade this
     * function exists to make: parse the head once per REQUEST instead of once
     * per READ. */
    memset(&req, 0, sizeof req);
    if (oe_http_parse(p, n, &req, &status) == OE_EAGAIN) {
        s->need = req.head_len + req.content_length;
        return (n >= s->need) ? OE_FRAMING_COMPLETE : OE_FRAMING_INCOMPLETE;
    }
    /* Either a whole well-formed request, or one that is malformed in a way no
     * further byte can repair. Both are COMPLETE here, because both are ready
     * to be answered; only the router knows with what. */
    s->need = (req.head_len > 0) ? req.head_len + req.content_length : n;
    if (s->need > n) {
        s->need = n;
    }
    return OE_FRAMING_COMPLETE;
}

oe_framing oe__ws_frame_complete(const char *p, size_t n, oe_ws_role role,
                                 size_t *out_len, oe_ws_fail *fail)
{
    oe_ws_frame f;
    oe_err      e;

    *out_len = 0;
    memset(&f, 0, sizeof f);
    e = oe_ws_frame_parse(p, n, role, &f, fail);
    if (e == OE_EAGAIN) {
        return OE_FRAMING_INCOMPLETE;
    }
    if (e != OE_OK) {
        return OE_FRAMING_REFUSED; /* *fail carries the close code the peer earned */
    }
    *out_len = f.header_len + f.payload_len;
    return OE_FRAMING_COMPLETE;
}

/* =============================================================================
 * PART 3 — THE BUFFERS
 * ========================================================================== */

void oe__conn_pending(const oe_conn *c, const char **p, size_t *n)
{
    const char *base = NULL;
    size_t      len  = 0;

    *p = NULL;
    *n = 0;
    /* A buffer that refused a byte holds a PREFIX of a message, and half a
     * message is never sent: it is reported as nothing owed, and the state
     * machine ends the connection. This is buf.h's one check, made once. */
    if (c == NULL || !oe_buf_ok(&c->out)) {
        return;
    }
    oe_buf_bytes(&c->out, &base, &len);
    if (c->sent >= len) {
        return;
    }
    *p = base + c->sent;
    *n = len - c->sent;
}

void oe__conn_wrote(oe_conn *c, size_t n)
{
    if (c == NULL) {
        return;
    }
    c->sent += n;
    if (c->sent >= oe_buf_len(&c->out)) {
        /* Everything said. The buffer goes back to zero rather than growing for
         * the rest of the connection: a hundred pings must not cost a hundred
         * pongs' worth of arena. */
        oe_buf_clear(&c->out);
        c->sent = 0;
    }
}

/* Is there anything the peer has not been told yet? While there is, nothing new
 * is parsed: strict lock-step is the protocol's own shape (one message in, one
 * message out) and it is also what keeps exactly one message's worth of memory
 * live at a time. */
static bool pending(const oe_conn *c)
{
    const char *p = NULL;
    size_t      n = 0;

    oe__conn_pending(c, &p, &n);
    return n > 0;
}

/* Grow the input buffer to `want`, once, at a moment when nothing points into
 * it. Both call sites are named in conn.h's invariant, and there are no others.
 *
 * The old span is abandoned rather than freed, because an arena cannot free —
 * which is the whole reason this may happen at most twice in a connection's
 * life and why OE_CONN_ARENA_MAX budgets for both. */
static bool conn_reserve(oe_conn *c, size_t want)
{
    char *bigger;

    if (want <= c->cap) {
        return true;
    }
    bigger = (char *) oe_arena_alloc(c->a, want);
    if (bigger == NULL) {
        return false;
    }
    if (c->have > 0) {
        memcpy(bigger, c->in, c->have);
    }
    c->in  = bigger;
    c->cap = want;
    return true;
}

/* Drop `n` bytes off the front. The HTTP cursor counts from the front, so
 * moving the front resets it — wire/http.h says a caller that compacts must,
 * and this is the only place in the program that compacts. */
static void consume(oe_conn *c, size_t n)
{
    if (n >= c->have) {
        c->have = 0;
    } else {
        memmove(c->in, c->in + n, c->have - n);
        c->have -= n;
    }
    memset(&c->scan, 0, sizeof c->scan);
}

size_t oe__conn_feed(oe_conn *c, const char *p, size_t n)
{
    size_t room;

    if (c == NULL || c->in == NULL || p == NULL) {
        return 0;
    }
    room = c->cap - c->have;
    if (n > room) {
        n = room;
    }
    memcpy(c->in + c->have, p, n);
    c->have += n;
    return n;
}

/* RECLAIM AN ARENA, AND ACTUALLY GIVE THE MEMORY BACK WHEN IT IS WORTH GIVING.
 *
 * `oe_arena_reset` keeps every chunk the arena ever took from the allocator —
 * that is what makes a reset cheap, and it is also what makes a high-water mark
 * PERMANENT. The slots in serve.c are reused for the life of the process, so a
 * slot that once served a one-megabyte request would hold that peak forever
 * unless somebody hands it back. Past the keep threshold, somebody does.
 *
 * Measured before this existed: sixty concurrent one-shot POSTs with megabyte
 * bodies — 63 MiB of traffic, every peer gone — left the process holding
 * 3.69 GB. Nothing above this layer could see it, because `make test` opens no
 * sockets. See OE_CONN_MSG_KEEP and OE_CONN_ARENA_KEEP in wire/limits.h.
 *
 * A failed re-create leaves *slot NULL, and that is a safe state rather than a
 * lucky one: oe__conn_open re-creates a NULL arena and returns OE_ENOMEM after
 * releasing the descriptor if it cannot, so the slot is simply refused its next
 * peer. */
static void recycle(oe_arena **slot, size_t keep, size_t budget)
{
    if (*slot != NULL && oe_arena_reserved(*slot) > keep) {
        oe_arena_free(*slot);
        *slot = oe_arena_new(0, budget);
        return;
    }
    oe_arena_reset(*slot);
}

/* The top of a message, and the one place in this program where "the message
 * arena" is a fact about the code rather than a manner of speaking. Everything
 * the previous message allocated — its parse tree, its reassembled payload, its
 * reply — stops existing here, which is why nothing above this layer needs to
 * free anything.
 *
 * The two buffers are re-initialised rather than merely cleared because the
 * arena underneath them has just been reset: their blocks are gone and their
 * generation stamps are stale, and a debug build asserts on exactly that. */
static void begin_message(oe_conn *c)
{
    recycle(&c->msg, OE_CONN_MSG_KEEP, OE_CONN_MSG_MAX);
    oe_buf_init(&c->out, c->msg);
    oe_buf_init(&c->ws_msg, c->msg);
    c->sent = 0;
}

/* =============================================================================
 * PART 4 — LIFECYCLE
 * ========================================================================== */

oe_err oe__conn_open(oe_conn *c, int fd, const oe_conn_cfg *cfg, int64_t now_ms)
{
    oe_arena *a;
    oe_arena *msg;

    if (c == NULL || cfg == NULL || fd < 0) {
        return OE_EUSAGE;
    }
    /* The arenas belong to the SLOT and outlive the connections that use it: an
     * arena that has been reset costs nothing to keep and one allocation to
     * make, so a server that builds them per accept is a server whose worst
     * moment is a burst of connections. */
    a   = (c->a != NULL) ? c->a : oe_arena_new(0, OE_CONN_ARENA_MAX);
    /* OE_CONN_MSG_MAX and not OE_MSG_ARENA_MAX. The 64 MiB ceiling is what ONE
     * message may cost in the abstract; what a SERVER may promise sixty-four
     * strangers at once is the budget formula evaluated at the largest input
     * this program will accept, which is 8.31 MiB. wire/limits.h does the
     * multiplication out. */
    msg = (c->msg != NULL) ? c->msg : oe_arena_new(0, OE_CONN_MSG_MAX);

    memset(c, 0, sizeof *c);
    c->a   = a;
    c->msg = msg;
    c->fd  = -1;
    /* The descriptor is released HERE on every failure below, and not by the
     * caller. A half-opened connection whose fd the caller must remember to
     * close is a descriptor leak with a mandatory comment; this is the version
     * with neither. */
    if (a == NULL || msg == NULL) {
        oe_net_close(fd);
        return OE_ENOMEM;
    }

    c->in = (char *) oe_arena_alloc(a, OE_CONN_HEAD_CAP);
    if (c->in == NULL) {
        oe_net_close(fd);
        return OE_ENOMEM;
    }
    c->cap   = OE_CONN_HEAD_CAP;
    c->cfg   = cfg;
    c->fd    = fd;
    c->state = OE_CONN_READING_REQUEST;
    c->route = OE_ROUTE_NONE;
    oe_buf_init(&c->out, msg);
    oe_buf_init(&c->ws_msg, msg);

    /* The pre-upgrade deadline. It is armed here and disarmed at WS_OPEN. */
    c->deadline_ms = now_ms + OE_HANDSHAKE_TIMEOUT_MS;
    return OE_OK;
}

void oe__conn_close(oe_conn *c)
{
    if (c == NULL) {
        return;
    }
    if (c->session != NULL) {
        /* The environment's own `fini`, and the only thing about a session the
         * arena cannot release by forgetting it. */
        oe_session_free(c->session);
        c->session = NULL;
        if (c->cfg != NULL && c->cfg->active_sessions != NULL
            && *c->cfg->active_sessions > 0) {
            (*c->cfg->active_sessions)--;
        }
    }
    if (c->fd >= 0) {
        oe_net_close(c->fd);
        c->fd = -1;
    }
    c->state = OE_CONN_CLOSING;
    c->in    = NULL;
    c->cap   = 0;
    c->have  = 0;
    c->sent  = 0;
    /* RECYCLED HERE AND NOT MERELY RESET, and this is the call site the recycle
     * rule used to be missing. `begin_message` alone is enough for a WebSocket,
     * which has many messages; it is nothing at all for HTTP, where every
     * response says `connection: close` and one connection is exactly one
     * message — so a recycle that fires at the top of the NEXT message never
     * fires. The slot would keep its peak for the life of the process. */
    recycle(&c->a, OE_CONN_ARENA_KEEP, OE_CONN_ARENA_MAX);
    recycle(&c->msg, OE_CONN_MSG_KEEP, OE_CONN_MSG_MAX);
    /* Both buffers pointed into the arenas that were just reset. Re-pointing
     * them at nothing is what makes a use-after-close a refusal rather than a
     * plausible answer built out of the previous peer's bytes. */
    oe_buf_init(&c->out, NULL);
    oe_buf_init(&c->ws_msg, NULL);
}

void oe__conn_release(oe_conn *c)
{
    if (c == NULL) {
        return;
    }
    oe__conn_close(c);
    oe_arena_free(c->a);
    oe_arena_free(c->msg);
    c->a   = NULL;
    c->msg = NULL;
}

bool oe__conn_finished(const oe_conn *c)
{
    if (c == NULL || c->fd < 0) {
        return true;
    }
    /* Drained AND the peer has stopped sending. Waiting for the second half is
     * the closing handshake on a WebSocket, and on HTTP it is the difference
     * between a response the peer reads and a reset that discards it: closing a
     * socket with unread bytes still in its receive queue sends RST, and RST
     * can throw away data we already wrote. The wait is bounded by the linger
     * deadline, so a peer that never hangs up cannot hold the slot. */
    return c->state == OE_CONN_CLOSING && !pending(c) && c->peer_done;
}

bool oe__conn_expired(const oe_conn *c, int64_t now_ms)
{
    return c != NULL && c->fd >= 0 && c->deadline_ms != 0
           && now_ms >= c->deadline_ms;
}

int oe__conn_events(const oe_conn *c)
{
    int ev = 0;

    if (c == NULL || c->fd < 0) {
        return 0;
    }
    if (pending(c)) {
        ev |= OE_POLL_OUT;
    }
    /* Readable is asked for whenever there is somewhere to put a byte — and in
     * CLOSING, where the bytes are discarded, because that is how the end of
     * the peer's stream is noticed. */
    if (!c->peer_done && (c->have < c->cap || c->state == OE_CONN_CLOSING)) {
        ev |= OE_POLL_IN;
    }
    return ev;
}

/* =============================================================================
 * PART 5 — THE SOCKET HALF
 *
 * The only two functions in this file that make a system call. Neither decides
 * anything: they move bytes between the descriptor and the two buffers, and
 * every decision about those bytes is taken in PART 6, which cannot.
 * ========================================================================== */

oe_err oe__conn_recv(oe_conn *c)
{
    size_t n = 0;
    oe_err e;

    if (c == NULL || c->fd < 0 || c->in == NULL) {
        return OE_EUSAGE;
    }
    /* A closing connection reads on, for two different reasons. An HTTP one
     * reads to see the stream END — closing a socket with unread bytes in its
     * receive queue sends a reset, and a reset can discard the response we just
     * wrote — so those bytes are dropped as they arrive. A WebSocket one reads
     * to see the peer's own Close, which is the other half of a handshake, so
     * those bytes are kept until they have been parsed. Either way a full
     * buffer is emptied rather than allowed to stall the read. */
    if (c->state == OE_CONN_CLOSING
        && (c->route == OE_ROUTE_NONE || c->have >= c->cap)) {
        c->have = 0;
    }
    if (c->have >= c->cap) {
        return OE_OK; /* nowhere to put it; the state machine decides why */
    }
    e = oe_net_read(c->fd, c->in + c->have, c->cap - c->have, &n);
    if (e == OE_OK) {
        c->have += n;
        return OE_OK;
    }
    if (e == OE_EAGAIN) {
        return OE_OK;
    }
    if (e == OE_EOF) {
        c->peer_done = true;
        return OE_OK;
    }
    c->peer_done = true;
    return e;
}

/* THE HALF-CLOSE, and the whole of the connection-lifetime fix. It lives in the
 * socket half because it makes a system call, and the state machine below makes
 * none — see GAP-23 in wire/http.h for what the corpus could never see, and
 * oe_net_shutdown_write in wire/net.h for what the FIN does.
 *
 * Fired once, the instant an HTTP response is fully flushed, and only then. The
 * three conditions are the ones net.h states as the precondition of a safe FIN:
 *
 *   route == OE_ROUTE_NONE   this is HTTP, not a WebSocket — a WebSocket says
 *                            goodbye in a Close frame and never wants a bare FIN.
 *   req_consumed             the whole request, body included, was read off the
 *                            socket, so the peer is not mid-upload. A refusal
 *                            that answered before the body leaves this false and
 *                            keeps the slower linger-then-close path, which is
 *                            correct and merely holds the slot a second longer.
 *   !pending                 every byte of the answer has reached the socket, so
 *                            the FIN queues behind a COMPLETE response and TCP
 *                            delivers answer-then-EOF in order.
 *
 * The read half stays open on purpose: oe__conn_recv keeps draining in CLOSING,
 * so the real close finds an empty receive queue and sends a clean FIN rather
 * than an RST that could eat the answer. Best effort — a refused shutdown just
 * falls back to the linger, so the failure is latched like a success and never
 * retried. */
static void maybe_half_close(oe_conn *c)
{
    if (c->wr_shut || c->route != OE_ROUTE_NONE || !c->req_consumed) {
        return;
    }
    if (c->state != OE_CONN_HTTP_RESPONSE && c->state != OE_CONN_CLOSING) {
        return;
    }
    if (pending(c)) {
        return; /* the answer is not all on the wire yet; the FIN would precede it */
    }
    (void) oe_net_shutdown_write(c->fd);
    c->wr_shut = true;
}

oe_err oe__conn_send(oe_conn *c)
{
    const char *p     = NULL;
    size_t      n     = 0;
    size_t      moved = 0;
    oe_err      e;

    if (c == NULL || c->fd < 0) {
        return OE_EUSAGE;
    }
    if (!oe_buf_ok(&c->out)) {
        oe_buf_clear(&c->out); /* drop the prefix; the state machine will end it */
        c->sent = 0;
        return OE_OK;
    }
    oe__conn_pending(c, &p, &n);
    if (n == 0) {
        maybe_half_close(c); /* the answer drained on an earlier call — FIN now */
        return OE_OK;
    }
    e = oe_net_write(c->fd, p, n, &moved);
    if (e == OE_EAGAIN) {
        return OE_OK; /* the send buffer is full; POLL_OUT will say when */
    }
    if (e != OE_OK) {
        return e;
    }
    oe__conn_wrote(c, moved);
    maybe_half_close(c); /* did that write flush the last byte of the answer? */
    return OE_OK;
}

/* =============================================================================
 * PART 6 — THE STATE MACHINE
 *
 * No system call appears below this line, which is what makes tests/t_conn.c
 * able to drive every state with no socket at all.
 * ========================================================================== */

/* Nothing more can be said, so say nothing more. The output is dropped rather
 * than half-sent, and the peer gets a closed socket — which is the honest
 * report of "this server could not compose an answer". */
static void give_up(oe_conn *c, int64_t now_ms)
{
    oe_buf_clear(&c->out);
    c->sent        = 0;
    c->state       = OE_CONN_CLOSING;
    c->deadline_ms = now_ms + OE_CONN_LINGER_MS;
}

/* AND THE STEP BEFORE GIVING UP, WHICH DID NOT EXIST AND SHOULD HAVE.
 *
 * `oe_buf_clear` clears a length, not a latch. Once the message arena has
 * refused, every buffer built on it stays refusing — so the 500 that
 * src/proto/errors.c holds ready for an exhausted arena, and the 1011 that
 * `oe_ws_send_close` exists to write, were both composed into a buffer that was
 * already dead and both came out as zero bytes. MEASURED against
 * build/rel/bin/counter over a real socket, before this helper existed: bodies
 * of 87,037, 100,037 and 500,037 bytes of legal JSON all got NO REPLY and a
 * closed socket, and so did 200,039 bytes of a dense integer array. The log
 * said "no response could be composed: OE_ENOMEM" and the peer was told nothing
 * at all — while wire/limits.h promised "a defined refusal (500 on HTTP, 1011
 * on the WebSocket)". The WebSocket half is pinned in tests/t_conn.c instead of
 * over a socket: revert this helper and both new cases there fail on
 * `said.n > 0`, which is the assertion that was silently false.
 *
 * The refusal must therefore not be composed out of the arena that just
 * refused. This is the one thing a latched message arena still permits: throw
 * the round away and start the next one in a fresh arena, big enough for a
 * constant by a factor of thousands. Everything the failed round built dies
 * here — which is why the caller must be on its way out and must not read
 * `c->ws_msg` or a parse tree afterwards. The REQUEST bytes survive: `c->in`
 * lives in `c->a`, a different arena, which is what lets the HTTP refusal still
 * see which method it is answering.
 *
 * False means even a fresh arena could not be had, and then `give_up` is the
 * only honest answer left. */
static bool rearm_for_refusal(oe_conn *c)
{
    oe_arena_reset(c->msg);
    oe_buf_init(&c->out, c->msg);
    oe_buf_init(&c->ws_msg, c->msg);
    c->sent = 0;
    return oe_arena_ok(c->msg);
}

static void start_closing(oe_conn *c, int64_t now_ms)
{
    c->state = OE_CONN_CLOSING;
    /* The bound on the closing handshake. Without it, a peer that stops reading
     * after we have written a Close holds a connection slot for as long as it
     * likes; with it, the slot comes back in a second. */
    c->deadline_ms = now_ms + OE_CONN_LINGER_MS;
}

/* --- the HTTP answer ------------------------------------------------------ */

/* The whole HTTP surface of an OpenEnv server is one call, and it is the same
 * call tests/t_replay.c makes with no socket in the room.
 *
 * The request is parsed twice — once by the predicate, once inside here — and
 * that is deliberate: `oe_http_handle` is a function of BYTES, which is exactly
 * what makes it replayable, fuzzable and embeddable. Handing it a pre-parsed
 * struct would save one scan of a header block and cost the seam its shape. */
static void answer_http(oe_conn *c, size_t len, int64_t now_ms)
{
    oe_err e = oe_http_handle(c->cfg->env, c->in, len, c->cfg->production,
                              c->msg, &c->out);

    if (e != OE_OK || !oe_buf_ok(&c->out)) {
        oe__log(c->cfg, OE_LOG_ERROR, "no response could be composed",
                oe_str_cstr(oe_err_name(e)));
        /* A STRANGER IS OWED THE REFUSAL, NOT THE SILENCE. The commonest way to
         * arrive here is a body whose parse tree is larger than OE_CONN_MSG_MAX
         * — a legitimate thing for a server to refuse and not a legitimate thing
         * for it to refuse WORDLESSLY. So the round is thrown away, the buffer
         * is re-armed on a fresh arena, and WART-19's 500 goes out of constants
         * that cannot themselves fail to fit. `give_up` remains for the case
         * where even that arena cannot be had, which is a machine out of memory
         * rather than a peer over a budget. */
        if (rearm_for_refusal(c)
            && oe__srv_http_refusal(c->in, len, &c->out) == OE_OK) {
            c->state = OE_CONN_HTTP_RESPONSE;
            return;
        }
        give_up(c, now_ms);
        return;
    }
    c->state = OE_CONN_HTTP_RESPONSE;
}

/* --- the upgrade ---------------------------------------------------------- */

/* Did the peer ask to stop speaking HTTP? One header decides it, and deciding
 * it here rather than inside the RFC 6455 check is what keeps the two answers
 * apart: a request with this header and a broken handshake is owed a refusal
 * that names the version we speak, and a request WITHOUT it is not a handshake
 * at all — it is an ordinary HTTP request, and an ordinary HTTP request for a
 * path that only speaks WebSocket is a 404 that the router composes. Answering
 * 400 there would be inventing a status the reference never sends. */
static bool wants_upgrade(const oe_http_req *req)
{
    oe_str v = oe_str_empty();

    return oe_http_header_get(req, OE_STR("upgrade"), &v)
           && oe_str_ieq(v, OE_STR("websocket"));
}

static void answer_upgrade(oe_conn *c, const oe_http_req *req,
                           const oe_route *row, int64_t now_ms)
{
    oe_str  key    = oe_str_empty();
    int     status = 0;
    oe_buf *greeting;
    bool    should_close = false;
    oe_err  e;

    if (oe_ws_server_check(req, &key, &status) != OE_OK) {
        /* 426 carries the version we do speak, which is the difference between
         * a refusal a client can act on and a dead end. */
        oe_ws_server_write_refusal(&c->out, status);
        c->state = OE_CONN_HTTP_RESPONSE;
        return;
    }
    /* CONF-12: the accept names no subprotocol, because /ws negotiates none. */
    oe_ws_server_write_accept(&c->out, key);

    /* THE HANDSHAKE HAS NO BODY — ws.h refuses one that declares any
     * Content-Length at all — so everything after the blank line is already
     * frame data. `req` and `key` point into these bytes and neither is read
     * again after this line. */
    consume(c, c->scan.head_len);

    /* The buffer's second and last change of capacity: from a request head to
     * one whole frame. Nothing points into it here. */
    if (!conn_reserve(c, OE_CONN_WS_CAP)) {
        give_up(c, now_ms);
        return;
    }
    /* Initialised ONCE per connection, because two of the reader's flags — a
     * Close received, a Close sent — are facts about the socket and not about
     * a message. Its two buffers are members of this struct, so re-initialising
     * them under it at every message is safe. */
    oe_ws_reader_init(&c->ws, OE_WS_SERVER, &c->ws_msg, &c->out);
    c->route = row->id;
    c->state = OE_CONN_WS_HANDSHAKE;

    if (row->id != OE_ROUTE_WS) {
        return; /* WS /mcp creates no environment instance and holds no state */
    }

    greeting = oe_buf_new(c->msg);
    if (greeting == NULL) {
        give_up(c, now_ms);
        return;
    }
    e = oe_session_open(c->cfg->env, *c->cfg->active_sessions,
                        c->cfg->max_sessions, c->a, &c->session, greeting,
                        &should_close);
    if (e != OE_OK) {
        give_up(c, now_ms);
        return;
    }
    if (!should_close) {
        (*c->cfg->active_sessions)++;
        oe__log(c->cfg, OE_LOG_INFO, "session opened", oe_str_empty());
        return;
    }
    /* WART-10, CONF-17: the upgrade has ALREADY been accepted three statements
     * above, and the refusal is a frame rather than a status. A tidier server
     * would fail the handshake; the reference does not, and a client that reads
     * `active_sessions` out of that frame would learn nothing from a 503. */
    (void) oe_ws_send(&c->out, OE_WS_SERVER, OE_WS_OP_TEXT, true,
                      oe_buf_str(greeting));
    (void) oe_ws_send_close(&c->out, OE_WS_SERVER, OE_WS_CLOSE_NORMAL,
                            oe_str_empty());
    oe__log(c->cfg, OE_LOG_INFO, "session refused", oe_buf_str(greeting));
    /* `session` stays NULL, and that is what the handshake state reads to know
     * this connection is over once the frame has left. */
}

/* --- READING_REQUEST ------------------------------------------------------ */

static bool advance_request(oe_conn *c, int64_t now_ms)
{
    const oe_route *row;
    oe_http_req     req;
    oe_framing      f;
    size_t          len;
    int             status = 0;

    if (pending(c)) {
        return false; /* an answer is already owed; one exchange at a time */
    }
    f = oe__request_complete(&c->scan, c->in, c->have);

    /* The buffer's first change of capacity, and the only one an ordinary
     * request causes: the head is here, the body is declared, and nothing
     * points into the buffer yet. */
    if (c->scan.need > c->cap && !conn_reserve(c, c->scan.need)) {
        give_up(c, now_ms);
        return true;
    }
    if (f == OE_FRAMING_INCOMPLETE) {
        if (c->peer_done) {
            start_closing(c, now_ms); /* half a request is not a request */
            return true;
        }
        /* SAFETY: a full buffer that still holds no whole request cannot ever
         * hold one. It is not reachable today — the head cap is enforced by the
         * scan and the body cap by the parser, and the buffer is grown to fit
         * whatever survives both — and it is here so that a future cap which
         * does not add up ends as a closed socket rather than a spin. */
        if (c->have >= c->cap) {
            give_up(c, now_ms);
            return true;
        }
        return false;
    }

    /* Every byte of one request is resident. `need` is what belongs to it;
     * anything beyond is either frame data (after an upgrade) or a pipelined
     * second request, which dies with the connection. */
    len = (c->scan.need > 0 && c->scan.need <= c->have) ? c->scan.need : c->have;
    begin_message(c);

    /* A parse that returns OK means every declared body byte is resident: the
     * request has been read whole off the socket, which is the precondition
     * maybe_half_close checks before it may send a FIN. A refusal short-circuits
     * before the body, so it leaves this false and keeps the linger path. */
    memset(&req, 0, sizeof req);
    c->req_consumed = (oe_http_parse(c->in, len, &req, &status) == OE_OK);
    if (c->req_consumed && wants_upgrade(&req)) {
        row = oe__route_match(req.path, true, NULL);
        if (row != NULL) {
            oe__log(c->cfg, OE_LOG_TRACE, "upgrade", req.path);
            answer_upgrade(c, &req, row, now_ms);
            return true;
        }
        /* An upgrade for a path with no WebSocket row is an ordinary request
         * again, and the router answers it — 404 for anything shaped like a
         * route that is not one. */
    }
    oe__log(c->cfg, OE_LOG_TRACE, "http", req.target);
    answer_http(c, len, now_ms);
    return true;
}

/* --- WS_HANDSHAKE --------------------------------------------------------- */

/* GAP-08: how long may a server hold an upgraded connection that says nothing?
 * unspecified: nothing in OpenEnv says, and the reference's own reaper is
 *              configured off by default — its `session_timeout` is None, so
 *              the sweep it runs never destroys anything. What DOES protect
 *              the reference is one layer down and easy to miss: `websockets`
 *              pings every 20 s and drops a peer that has not ponged by 40 s.
 * we chose:    an idle deadline of OE_WS_IDLE_MS, re-armed by every inbound
 *              frame, and the shorter OE_WS_ASSEMBLY_MS while a message is
 *              half-delivered. We send no Ping of our own, so this is the
 *              whole mechanism rather than half of one, and a client that
 *              means to keep its socket has to speak on it.
 * a different implementer might: send Pings and reap on a missing Pong, which
 *              is what the reference's library does — a timer per connection,
 *              bought for a liveness check that survives a peer which is
 *              genuinely idle rather than gone.
 *
 * WE CHOSE THAT AFTER GETTING IT WRONG, WHICH IS THE PART WORTH READING. The
 * first version disarmed the deadline here, on the reasoning that an idle
 * WebSocket is a client between calls. That is true of /ws — capped by
 * max_sessions, eight of them — and false of /mcp, which returns from
 * answer_upgrade before oe_session_open is ever called and therefore consumes a
 * CONNECTION slot while consuming no SESSION slot. The session cap, the only
 * other limit in the program, protected nothing at all.
 *
 * Measured against envs/echo: 64 plain `GET /mcp` upgrades from one client,
 * about 150 bytes each, nothing sent afterwards — and GET /health answered
 * ConnectionReset for the life of the process. A cap that does not bound the
 * resource is not a cap, and a justification that covers one of two routes is
 * not a justification.
 *
 * /mcp is deliberately still NOT counted against max_sessions. It holds no
 * session, and a server that reported a connection as a session in a
 * CAPACITY_REACHED frame would be lying about itself on the wire — which
 * serve.c's own banner gives as the reason this program does not fork. What
 * bounds /mcp is OE_MAX_CONNECTIONS plus the clock above, which is what bounds
 * every other unauthenticated socket here. */
static bool advance_handshake(oe_conn *c, int64_t now_ms)
{
    if (pending(c)) {
        return false; /* the 101 has not left the building yet */
    }
    if (c->route == OE_ROUTE_WS && c->session == NULL) {
        /* The capacity or factory refusal has now been sent. See WART-10 in
         * answer_upgrade above: this is the ordinary end of that path. */
        start_closing(c, now_ms);
        return true;
    }
    c->state = OE_CONN_WS_OPEN;
    /* A /ws socket has an environment instance behind it and is one of at most
     * `max_sessions`, so it gets the full idle window from the moment it
     * upgrades: a client between episodes is a normal thing to be.
     *
     * A /mcp socket has NOTHING behind it — no session, no state, and no place
     * in any cap but the connection cap — so until it has said one word it gets
     * the handshake window instead. Nothing is lost by dropping it: there is no
     * conversation to lose. It is promoted to the idle window by its first
     * frame, in advance_ws, exactly like every other connection. Measured: this
     * is the difference between a 64-socket denial that clears in five seconds
     * and one that clears in twenty. */
    c->deadline_ms = now_ms + ((c->route == OE_ROUTE_WS_MCP)
                                   ? OE_HANDSHAKE_TIMEOUT_MS
                                   : OE_WS_IDLE_MS);
    return true;
}

/* --- WS_OPEN -------------------------------------------------------------- */

/* The WebSocket twin of answer_http's refusal, and the answer to the same
 * question: a round on this connection could not be composed, so what does the
 * peer get? A 1011 Close out of a FRESH arena — never the silence a bare FIN is.
 *
 * DISCARDED IS NOT THE SAME AS CLEARED, and it used to be written as if it were.
 * The commonest way here is an arena exhausted by the peer's own parse tree, and
 * `oe_buf_clear` leaves a buffer built on that arena still latched — so a Close
 * composed onto it wrote nothing and the peer got a bare FIN. `rearm_for_refusal`
 * throws the failed round away and starts a fresh one, which a reset can fund out
 * of the connection's existing chunks even when a new malloc could not be had;
 * only when that fails too is `give_up` — silence — the honest last answer, a
 * machine out of memory rather than a peer over a budget. The caller must read
 * nothing the failed round allocated after this: the reset has reclaimed it.
 *
 * The two call sites are the two ways a frame can fail to compose — the reply
 * buffer could not be allocated at all, or the protocol returned an error mid-
 * compose — and tests/t_conn.c's fault-injection sweep is what proves BOTH of
 * them refuse in words at every allocation, exactly as the HTTP twin does. */
static void refuse_ws(oe_conn *c, int64_t now_ms)
{
    if (!rearm_for_refusal(c)) {
        give_up(c, now_ms);
        return;
    }
    (void) oe_ws_send_close(&c->out, OE_WS_SERVER, OE_WS_CLOSE_INTERNAL,
                            OE_STR("internal error"));
    /* The reader did not write that Close, so it does not know one has been
     * written. Telling it is what stops it appending a Pong AFTER our goodbye
     * when the peer has pipelined a Ping behind its data frame — §5.5.1, and see
     * oe_ws_note_close_sent in wire/ws.h. */
    oe_ws_note_close_sent(&c->ws);
    start_closing(c, now_ms);
}

/* One text message, handed to the protocol and answered with whatever it says.
 * Both branches are pure functions of <openenv/embed.h>; this file contributes
 * the framing around them and nothing else. */
static void dispatch_text(oe_conn *c, oe_str text, int64_t now_ms)
{
    oe_buf *reply        = oe_buf_new(c->msg);
    bool    should_close = false;
    oe_err  e;

    if (reply == NULL) {
        /* Even the reply buffer could not be had. That is still a round this
         * connection owes an answer to, so it refuses in a 1011 rather than the
         * silence this branch used to close in — the WebSocket half of "a
         * stranger over the budget is owed words, not a closed socket". */
        oe__log(c->cfg, OE_LOG_ERROR, "frame failed",
                oe_str_cstr(oe_err_name(OE_ENOMEM)));
        refuse_ws(c, now_ms);
        return;
    }
    oe__log(c->cfg, OE_LOG_TRACE, "ws <<", text);

    if (c->route == OE_ROUTE_WS_MCP) {
        /* No session, no envelope, and — this is real, and it is the same
         * server — spaced JSON. See WART-13 in src/server/mcp.c. */
        e = oe_ws_mcp_frame(c->cfg->env, text.p, text.n, reply);
    } else {
        e = oe_session_frame(c->session, text.p, text.n, reply, &should_close);
    }
    if (e != OE_OK) {
        /* No frame could be composed at all, so the partial one is discarded and
         * the peer is told whose fault it was: 1011 is "our end failed", not "you
         * sent something wrong". `text` and `reply` both live in the arena
         * refuse_ws is about to reset, and nothing below reads either — which is
         * the precondition refuse_ws documents and the reason it is called here
         * and not one line earlier. */
        oe__log(c->cfg, OE_LOG_ERROR, "frame failed", oe_str_cstr(oe_err_name(e)));
        refuse_ws(c, now_ms);
        return;
    }
    if (oe_buf_len(reply) > 0) {
        oe__log(c->cfg, OE_LOG_TRACE, "ws >>", oe_buf_str(reply));
        (void) oe_ws_send(&c->out, OE_WS_SERVER, OE_WS_OP_TEXT, true,
                          oe_buf_str(reply));
    }
    if (should_close) {
        /* CONF-18: a `close` message is answered with silence and then a Close
         * frame carrying 1000 with an empty reason. The three terminal error
         * codes arrive here too, having already appended their frame. */
        (void) oe_ws_send_close(&c->out, OE_WS_SERVER, OE_WS_CLOSE_NORMAL,
                                oe_str_empty());
        oe_ws_note_close_sent(&c->ws);
        start_closing(c, now_ms);
    }
    if (!oe_buf_ok(&c->out)) {
        /* THE ENCODE BOUNDARY, and the last of the three places this transport
         * can compose an answer into a dead buffer. `reply` fit the arena, but
         * WRAPPING it into `out` — or the Close beside it — did not, and
         * oe_buf_len said nothing because a latched buffer reports the length it
         * reached. answer_http guards its own out buffer with exactly this test
         * and exactly this answer; without it here the half-built frame is
         * dropped by oe__conn_pending as an unexplained prefix and the peer gets
         * a bare FIN. Unreachable on working memory — tests/t_conn.c's fault
         * sweep reaches it by failing this allocation and no other. */
        refuse_ws(c, now_ms);
    }
}

static bool advance_ws(oe_conn *c, int64_t now_ms)
{
    oe_ws_msg  ev;
    oe_ws_fail fail;
    size_t     flen = 0;
    size_t     used = 0;
    oe_err     e;

    if (pending(c)) {
        return false; /* strict lock-step: nothing is read while a reply waits */
    }
    if (!c->in_msg) {
        begin_message(c);
        c->in_msg = true;
    }
    memset(&fail, 0, sizeof fail);
    if (oe__ws_frame_complete(c->in, c->have, OE_WS_SERVER, &flen, &fail)
        == OE_FRAMING_INCOMPLETE) {
        if (c->peer_done) {
            start_closing(c, now_ms); /* the stream ended mid-frame */
            return true;
        }
        return false;
    }

    /* A complete frame is resident, or a broken one is. Either way the reader
     * is the only thing that looks at its bytes, and it has already written
     * whatever RFC 6455 obliges us to say back — a Pong, a Close echo, or the
     * Close that carries a framing error. */
    memset(&ev, 0, sizeof ev);
    e = oe_ws_read(&c->ws, c->in, c->have, &ev, &used);
    consume(c, used);
    if (e == OE_EAGAIN) {
        return false; /* not reachable through the gate above */
    }
    if (e != OE_OK) {
        oe__log(c->cfg, OE_LOG_INFO, "framing refused", c->ws.fail.reason);
        /* A framing VIOLATION left the reader's Close already in `out`, and this
         * only has to flush it. OE_ENOMEM is the one the fault sweep exists for:
         * the reader composed its 1011 into `out`, which lives in the very arena
         * the reassembly just exhausted, so it came out empty — the WF-close-out
         * written into a dead buffer, the same shape rearm_for_refusal was built
         * to defeat one layer up. refuse_ws recomposes it on a fresh arena, so a
         * stranger whose frame outgrew our budget is owed the same 1011 whether
         * the budget broke while we READ his message or while we ANSWERED it. */
        if (e == OE_ENOMEM) {
            refuse_ws(c, now_ms);
        } else {
            start_closing(c, now_ms);
        }
        return true;
    }

    /* THE PEER SAID SOMETHING, SO THE CLOCK GOES BACK — and to one of two
     * numbers.
     * A connection between messages is idle, which is normal and gets
     * OE_WS_IDLE_MS. A connection PART WAY THROUGH a message is holding a
     * reassembly buffer, and a peer that opens a fragmented message and never
     * sends FIN is not idle, it is parking memory: that gets the much shorter
     * OE_WS_ASSEMBLY_MS. Before this line, `in_msg` stayed true forever in that
     * case and the message arena grew with every continuation frame — measured
     * on envs/echo, 40 sockets sending 8 MB of continuations each held 620 MB
     * ten seconds after they went silent, and would have held it until the
     * process died. The message cap bounds how MUCH; only a clock bounds how
     * LONG.
     *
     * AND "SAID SOMETHING" MEANS DATA, NOT LIVENESS. A Ping and a Pong are
     * below the conversation: they say the socket is alive, which is precisely
     * what a peer holding a resource for free wants to say. This line used to
     * sit above the switch and re-arm on every inbound frame — measured against
     * envs/counter: eight /ws sockets sending one six-byte Ping every fifteen
     * seconds held all eight session slots indefinitely at about three bytes a
     * second each, and an honest client attempting an episode at t=0/15/30/45/60
     * received CAPACITY_REACHED and a Close every single time. A cap that does
     * not bound the resource is not a cap — the same sentence, one screen up,
     * that gives /mcp its short window. So a control frame LEAVES THE DEADLINE
     * WHERE IT WAS: it is still answered, and it still does not buy time. */
    if (ev.kind == OE_WS_EV_PING || ev.kind == OE_WS_EV_PONG) {
        /* The reader has already composed the Pong, if one was owed. Nothing
         * else about this connection changed, the deadline included. */
        return true;
    }
    c->deadline_ms = now_ms + (c->ws.in_message ? OE_WS_ASSEMBLY_MS
                                                : OE_WS_IDLE_MS);

    switch (ev.kind) {
    case OE_WS_EV_NONE:
    case OE_WS_EV_PING:
    case OE_WS_EV_PONG:
        /* A fragment absorbed, and it IS progress through a message, so it
         * re-armed above. The message being assembled is untouched, which is
         * the reason the reader outlives a single frame. (The two control kinds
         * returned before this switch and cannot reach here; they are listed
         * because -Wswitch-enum wants every arm named and a `default` would
         * stop the compiler telling us about an event kind added later.) */
        return true;

    case OE_WS_EV_CLOSE:
        /* The reader has echoed it, which is the whole of our half of the
         * closing handshake (§5.5.1). Both halves are now done, so nothing more
         * is expected from the peer and the descriptor is released as soon as
         * the echo has left — §7.1.1 makes closing the TCP connection the
         * SERVER's job, and a server that waits for a client that is waiting
         * for it produces one timeout per episode. */
        c->peer_done = true;
        start_closing(c, now_ms);
        return true;

    case OE_WS_EV_BINARY:
        /* OpenEnv is text frames only (MUST 8.A.12), so a binary message is a
         * kind of data this endpoint cannot accept, which is what 1003 says. */
        (void) oe_ws_send_close(&c->out, OE_WS_SERVER, OE_WS_CLOSE_UNSUPPORTED,
                                OE_STR("text frames only"));
        start_closing(c, now_ms);
        return true;

    case OE_WS_EV_TEXT:
        dispatch_text(c, ev.payload, now_ms);
        /* The message is finished, so the next pass through this function may
         * reset the arena its payload lives in — and not one line before. */
        c->in_msg = false;
        return true;
    }
    return false; /* not reachable through the enum */
}

/* --- CLOSING -------------------------------------------------------------- */

/* The other half of a closing handshake we started. RFC 6455 §7.1.1 gives the
 * server the job of closing the TCP connection once a Close has been both sent
 * and received, and gives the client the job of waiting for it — so a server
 * that stops parsing the moment it has said goodbye ends up waiting for a peer
 * that is waiting for it, and every episode ends on a timer.
 *
 * Only a Close is being looked for. Anything else the peer sends after ours is
 * read and dropped, because the answer to "what does a data frame after a Close
 * mean" is that the connection is already over. */
static bool advance_closing(oe_conn *c)
{
    oe_ws_msg  ev;
    oe_ws_fail fail;
    size_t     flen = 0;
    size_t     used = 0;
    oe_err     e;

    if (c->route == OE_ROUTE_NONE || c->peer_done || c->have == 0) {
        return false; /* never a WebSocket, or nothing left to wait for */
    }
    memset(&fail, 0, sizeof fail);
    if (oe__ws_frame_complete(c->in, c->have, OE_WS_SERVER, &flen, &fail)
        == OE_FRAMING_INCOMPLETE) {
        return false;
    }
    memset(&ev, 0, sizeof ev);
    e = oe_ws_read(&c->ws, c->in, c->have, &ev, &used);
    consume(c, used);
    if (e != OE_OK || ev.kind == OE_WS_EV_CLOSE) {
        /* The peer's Close, a Close it had already sent (the reader answers
         * OE_EOF for that), or bytes no longer worth parsing. All three mean
         * the same thing here: expect nothing more. */
        c->peer_done = true;
        return true;
    }
    return used > 0;
}

/* --- the loop ------------------------------------------------------------- */

void oe__conn_advance(oe_conn *c, int64_t now_ms)
{
    bool progress = true;

    if (c == NULL || c->fd < 0) {
        return;
    }
    /* Each pass either changes the state or consumes bytes, so the loop is
     * bounded by what the peer has actually sent. It exists because one read
     * can deliver several frames, and answering only the first would leave the
     * rest sitting in the buffer until the peer sent something else. */
    while (progress) {
        /* The one check buf.h asks for, in the one place every composed answer
         * passes through. A latched buffer means a builder ran out of budget
         * partway: what it holds is a PREFIX, the peer must not receive it, and
         * there is nothing else this connection can honestly do. */
        if (!oe_buf_ok(&c->out)) {
            oe__log(c->cfg, OE_LOG_ERROR, "answer dropped: no memory",
                    oe_str_empty());
            give_up(c, now_ms);
            return;
        }
        progress = false;
        switch (c->state) {
        case OE_CONN_READING_REQUEST:
            progress = advance_request(c, now_ms);
            break;

        case OE_CONN_HTTP_RESPONSE:
            /* There is no arrow back to READING_REQUEST: every response this
             * program writes says `connection: close` and means it. One
             * exchange is one connection, which is also how the whole
             * request-smuggling family of attacks is answered — smuggling
             * needs a reused connection, and there is not one. */
            if (!pending(c)) {
                start_closing(c, now_ms);
                progress = true;
            }
            break;

        case OE_CONN_WS_HANDSHAKE:
            progress = advance_handshake(c, now_ms);
            break;

        case OE_CONN_WS_OPEN:
            progress = advance_ws(c, now_ms);
            break;

        case OE_CONN_CLOSING:
            progress = advance_closing(c);
            break;
        }
    }
}

void oe__conn_going_away(oe_conn *c, int64_t now_ms)
{
    if (c == NULL || c->fd < 0 || c->state == OE_CONN_CLOSING) {
        return;
    }
    if (c->state == OE_CONN_WS_OPEN) {
        /* 1001 is "the endpoint is going away", and it is the one close code
         * that tells a client the difference between a server that is stopping
         * and a socket that died — the difference between a client that
         * reconnects and one that reports an error. */
        (void) oe_ws_send_close(&c->out, OE_WS_SERVER, OE_WS_CLOSE_GOING_AWAY,
                                OE_STR("server shutting down"));
        oe_ws_note_close_sent(&c->ws);
    }
    start_closing(c, now_ms);
}
