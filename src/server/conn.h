/* conn.h — READ:15 — one connection: its buffers, its framing predicates, and the five
 * states a socket passes through between accept and close. Not the protocol;
 * see src/server/README.md.
 *
 * WHERE IT SITS. Directly above src/wire/net.h and directly below serve.c. It
 * is the file that turns "bytes arrived" into "a whole message is here", and
 * nothing else in this program is allowed to be interested in a partial one.
 *
 * WHAT IT IS NOT. A protocol implementation. Every byte it sends was composed
 * by `oe_http_handle`, `oe_session_frame` or `oe_ws_mcp_frame` — the three pure
 * functions of <openenv/embed.h> — or by the RFC 6455 reader in src/wire/ws.c.
 * This file decides WHEN they are called and with which bytes, and that is all
 * it decides.
 *
 * =============================================================================
 * THE ZERO-COPY INVARIANT — the one rule this file exists to keep
 * =============================================================================
 *
 *     THE INPUT BUFFER IS FIXED-CAPACITY FOR THE LIFETIME OF ONE MESSAGE.
 *     NOTHING IS EVER REALLOCATED WHILE A SLICE INTO IT IS LIVE.
 *
 * Everything above this layer is built out of borrowed slices. `oe_str` is a
 * pointer and a length into somebody else's bytes; an unescaped JSON string is
 * a slice of the frame it arrived in; every field of an `oe_http_req` points
 * into the read buffer. That is what makes the parsers allocation-free and the
 * whole program's memory model legible — and it is also a use-after-free
 * waiting to happen the first time a buffer moves while one of those slices is
 * still being read.
 *
 * So the capacity is chosen ONCE PER MESSAGE, before a single byte of that
 * message is parsed, and never changes afterwards:
 *
 *   at accept        OE_CONN_HEAD_CAP — enough for the largest request head,
 *                    which is all a connection needs before it can learn how
 *                    long the whole request is.
 *   body declared    grown, exactly once, to head + Content-Length. At this
 *                    moment the request has NOT been parsed for real: the only
 *                    things pointing into the buffer are two integer offsets.
 *   upgraded         grown, exactly once, to OE_CONN_WS_CAP: one whole frame,
 *                    which is the largest unit the framing layer will deliver.
 *
 * Between those three points the pointer does not move. `oe_http_parse` and
 * `oe_ws_read` are called on a COMPLETE, RESIDENT unit and their output is
 * consumed before the next byte is read. There is not one partial-read case
 * anywhere above this file, and that is not an accident of the parsers — it is
 * this paragraph, paid for.
 *
 * =============================================================================
 * THE STATE MACHINE
 * =============================================================================
 *
 *                              accept()
 *                                 |
 *                                 v
 *                     +---------------------+ <---- more bytes, no whole
 *                     |   READING_REQUEST   | ----- request yet
 *                     +---------------------+
 *                        |                |
 *         not an upgrade |                | an upgrade, on a WebSocket route
 *                        v                v
 *              +---------------+   +----------------+
 *              | HTTP_RESPONSE |   |  WS_HANDSHAKE  |
 *              +---------------+   +----------------+
 *                        |            |          |
 *                written |    written |          | written, and the session
 *                        |            v          | was refused (capacity,
 *                        |     +-----------+     | or a factory failure)
 *                        |     |  WS_OPEN  |     |
 *                        |     +-----------+     |
 *                        |            |          |
 *                        |    close / |          |
 *                        |    error / |          |
 *                        |    EOF     v          v
 *                        +------->+---------+<---+
 *                                 | CLOSING |
 *                                 +---------+
 *                                      |
 *                                      v  the last byte has left
 *                                   close()
 *
 * Two things the diagram is trying to say. First, HTTP_RESPONSE has no arrow
 * back to READING_REQUEST: there is no keep-alive, one exchange is one
 * connection, and half the request-smuggling literature is about the arrow that
 * is not drawn there. Second, WS_HANDSHAKE leads to CLOSING as readily as to
 * WS_OPEN, and that path is not an error path — it is a full server accepting
 * the upgrade and then saying so in a frame, which is what the reference does
 * and is the reason `oe_session_open` returns a greeting (WART-10, CONF-17).
 *
 * =============================================================================
 * WHY THE SOCKET AND THE STATE MACHINE ARE DIFFERENT FUNCTIONS
 * =============================================================================
 *
 * `oe__conn_recv` and `oe__conn_send` are the only two functions here that
 * touch a descriptor, and they do nothing else: they move bytes between the
 * socket and the two buffers. `oe__conn_advance` is the state machine, and it
 * makes no system call at all — it consumes complete messages out of the input
 * buffer and appends complete answers to the output buffer.
 *
 * That split is why tests/t_conn.c can drive every state, every framing
 * predicate and the whole capacity path with no socket, no port and no poll
 * loop, in the same way tests/t_replay.c drives the protocol with none.
 */
#ifndef OE_SERVER_CONN_H
#define OE_SERVER_CONN_H

#include "openenv/embed.h"
#include "openenv/openenv.h"
#include "proto/routes.h"
#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/err.h"
#include "wire/http.h"
#include "wire/limits.h"
#include "wire/str.h"
#include "wire/ws.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* =============================================================================
 * 1. The framing predicates
 *
 * "Is a whole message here yet?", asked twice — once of HTTP and once of RFC
 * 6455 — and asked without parsing anything the answer does not require. They
 * are the gate the security posture rests on: a parser is invoked only on a
 * complete, resident unit, so a peer that sends one byte and stalls parks
 * nothing and holds nobody.
 * ========================================================================== */

/* [SDK] Three answers, and the third one is the interesting one: REFUSED does
 * not mean "malformed", it means THIS WILL NEVER BECOME A WHOLE MESSAGE — stop
 * reading and answer with what you have. Which status those bytes deserve is
 * not this function's business; `oe_http_handle` decides that, in one place,
 * for every malformed request there is. */
typedef enum {                                                    /* [SDK] */
    OE_FRAMING_INCOMPLETE = 0, /* read more and ask again          */
    OE_FRAMING_COMPLETE,       /* every byte of one message is here */
    OE_FRAMING_REFUSED         /* no amount of reading will finish it */
} oe_framing;

/* [SDK] The cursor the HTTP predicate carries between calls. Initialise it to
 * all zeroes for a new connection and hand back the same one, untouched, after
 * every read.
 *
 * `scanned` is what makes the loop linear rather than quadratic: without it,
 * every read rescans the whole buffer from byte 0, and the PEER chooses how
 * many bytes each read returns. `need` is what makes it linear a second time —
 * once the head is here, the length of the whole request is known, and asking
 * the question again costs one comparison instead of one parse. */
typedef struct {                                                  /* [SDK] */
    size_t scanned;  /* how far the blank-line scan has looked      */
    size_t head_len; /* set once the blank line is found            */
    size_t need;     /* head + body; 0 until the head is resident   */
} oe_req_scan;

/* [SDK] Is one whole HTTP request resident in p[0..n)? */
oe_framing oe__request_complete(oe_req_scan *s, const char *p, size_t n);

/* [SDK] Is one whole WebSocket frame resident in p[0..n)? On COMPLETE,
 * *out_len is the frame's total size, header included. On REFUSED, *fail
 * carries the close code the peer is owed — this function does not send it,
 * because the reader in src/wire/ws.c composes that frame and this one must not
 * be a second place that knows how.
 *
 * It delegates to oe_ws_frame_parse and does no byte-picking of its own: ws.h
 * says every path that looks at a frame's bytes goes through that one function,
 * and a predicate that re-derived the length rules would be exactly the second
 * implementation that rule exists to prevent. */
oe_framing oe__ws_frame_complete(const char *p, size_t n, oe_ws_role role,
                                 size_t *out_len, oe_ws_fail *fail);

/* =============================================================================
 * 2. The connection
 * ========================================================================== */

typedef enum {                                                    /* [SDK] */
    OE_CONN_READING_REQUEST = 0,
    OE_CONN_HTTP_RESPONSE,
    OE_CONN_WS_HANDSHAKE,
    OE_CONN_WS_OPEN,
    OE_CONN_CLOSING
} oe_conn_state;

/* [SDK] Our diagnostic levels. Nothing here is on the wire and nothing here is
 * a protocol fact: a log line is for whoever is reading the terminal. */
#define OE_LOG_ERROR 0
#define OE_LOG_INFO  1
#define OE_LOG_TRACE 2

/* [SDK] Everything a connection needs to know about the server it belongs to,
 * as one const block every connection points at rather than eight copies.
 *
 * `active_sessions` is a pointer to the server's own counter and the connection
 * MAINTAINS it: a session is created and destroyed here and nowhere else, so
 * the thing that owns the event is the thing that owns the count. It is read
 * once — at the upgrade, to decide capacity — and adjusted twice. */
typedef struct {                                                  /* [SDK] */
    const oe_env *env;
    int          *active_sessions;
    int           max_sessions;
    bool          production; /* the server MODE, passed straight to
                               * oe_http_handle; WS is unaffected by it */
    bool          trace;
    oe_log_fn     log;
    void         *log_ctx;
} oe_conn_cfg;

/* [SDK] One connection. The struct is visible because a reader following the
 * state machine should be able to see what it is moving between; the members
 * are not an interface, and serve.c reaches for exactly three of them:
 *
 *   `fd`           to know whether a slot is occupied
 *   `deadline_ms`  because `sleep_ms` has to fold every promised deadline into
 *                  one poll timeout, and a predicate cannot answer "how long
 *                  until" — this is the one place the encapsulation below
 *                  genuinely leaks, and it leaks for that reason
 *   `state`        to say 1001 before reaping an open WebSocket, and nowhere
 *                  else
 *
 * Every other member is touched only by conn.c. */
typedef struct {                                                  /* [SDK] */
    oe_conn_state      state;
    const oe_conn_cfg *cfg;
    int                fd; /* < 0 when the slot holds no connection */

    /* The two arenas a connection owns. They are created once per SLOT — not
     * once per connection — because an arena that is reset costs nothing to
     * keep and one malloc to make, and a server that allocates per accept is a
     * server whose worst minute is its first.
     *
     *   a    connection lifetime: the input buffer and the environment's
     *        zeroed state block. Reset only when the connection ends.
     *   msg  message lifetime: the parse tree, the reassembled message and the
     *        reply. Reset at the top of every message, which is the one place
     *        in this program where the phrase "the message arena" is a fact
     *        about the code rather than a convention. */
    oe_arena *a;
    oe_arena *msg;

    /* THE INPUT BUFFER, and the invariant at the top of this file. `cap` is
     * chosen at three points and at no others; `have` is how much of it is
     * occupied. */
    char  *in;
    size_t cap;
    size_t have;

    /* Everything we owe the peer, in the order we owe it: an HTTP response, a
     * 101, a pong the RFC obliges us to send, an observation frame, a close.
     * `sent` is how much of it has reached the socket; when they meet, the
     * buffer is cleared and both go back to zero. */
    oe_buf out;
    size_t sent;

    /* The RFC 6455 reader and the buffer it reassembles a fragmented message
     * into. The reader is initialised ONCE, at the upgrade, because two of its
     * flags (a Close seen, a Close sent) are facts about the connection rather
     * than about a message; the buffer is re-initialised at the top of every
     * message, because its bytes belong to the message arena that was just
     * reset underneath it. */
    oe_ws_reader ws;
    oe_buf       ws_msg;

    oe_req_scan  scan;    /* the HTTP framing cursor                        */
    oe_route_id  route;   /* which WebSocket route, once upgraded           */
    oe_session  *session; /* NULL for /mcp, which has no session at all     */
    bool         in_msg;  /* a message is being assembled; do not reset yet */
    bool         peer_done; /* the peer has stopped sending                 */

    /* THE HALF-CLOSE, and the two facts it rests on. See GAP-23 in wire/http.h
     * and oe_net_shutdown_write in wire/net.h.
     *
     * `req_consumed` is set when a request was parsed whole — head AND declared
     * body resident — so the peer is not mid-upload and a FIN is honest. A
     * refusal that short-circuits before the body leaves it false, which is what
     * keeps the half-close to the clean path.
     *
     * `wr_shut` latches the FIN to exactly once. Both are HTTP-only; a WebSocket
     * closes with a frame, never with a bare FIN, and never reads either. */
    bool         req_consumed;
    bool         wr_shut;

    /* THE DEADLINE, as a monotonic millisecond stamp, and there is always one:
     * OE_HANDSHAKE_TIMEOUT_MS before the upgrade, OE_WS_IDLE_MS after it,
     * OE_WS_ASSEMBLY_MS while a message is half-delivered, OE_CONN_LINGER_MS
     * once we have said our last word. Zero means "no deadline" and no live
     * connection carries it — see GAP-08 in conn.c, which records what it cost
     * to learn that an upgraded connection needs one too. */
    int64_t deadline_ms;
} oe_conn;

/* =============================================================================
 * 3. The lifecycle — what serve.c calls, in the order it calls it
 * ========================================================================== */

/* [SDK] Take an accepted descriptor. `now_ms` is oe_net_now_ms(); it is passed
 * rather than read so that this file makes no call the state machine cannot be
 * tested without. On failure the connection is left closed and the descriptor
 * is released. */
oe_err oe__conn_open(oe_conn *c, int fd, const oe_conn_cfg *cfg, int64_t now_ms);

/* [SDK] Release the session (running the environment's `fini`), close the
 * descriptor and reset the arenas so the slot is ready for the next peer. Safe
 * on a slot that holds no connection. */
void oe__conn_close(oe_conn *c);

/* [SDK] Free the two arenas. Called once per slot, when the server itself is
 * being taken down. */
void oe__conn_release(oe_conn *c);

/* [SDK] Which readiness this connection is waiting for, as OE_POLL_* flags.
 * Zero means it wants nothing and is finished. */
int oe__conn_events(const oe_conn *c);

/* [SDK] True once the connection has said everything it had to say. */
bool oe__conn_finished(const oe_conn *c);

/* [SDK] True when the pre-upgrade deadline has passed. */
bool oe__conn_expired(const oe_conn *c, int64_t now_ms);

/* [SDK] The socket half: read what is available into the input buffer, write
 * what is pending out of the output buffer. These two are the only functions
 * in this file that make a system call, and neither of them decides anything. */
oe_err oe__conn_recv(oe_conn *c);
oe_err oe__conn_send(oe_conn *c);

/* [SDK] The state machine half: consume every complete message the input buffer
 * holds and append every answer they are owed. Makes no system call, which is
 * what makes tests/t_conn.c possible. Call it after a read, after a write, and
 * once after opening. */
void oe__conn_advance(oe_conn *c, int64_t now_ms);

/* [SDK] Push bytes into the input buffer as though they had arrived on the
 * socket, and report how many fitted. It is what oe__conn_recv reads into and
 * what a test feeds by hand — one buffer, one bounds check, exercised the same
 * way in both. */
size_t oe__conn_feed(oe_conn *c, const char *p, size_t n);

/* [SDK] The outbound half of the same pair: what the connection still owes the
 * peer, and how much of it has left. `oe__conn_send` is written in terms of
 * these two and adds one system call; a test drives them directly and needs no
 * descriptor at all.
 *
 * `*n` is 0 when a builder refused partway through — a buffer holding a PREFIX
 * of a message never reports one, because half a message is never sent. */
void oe__conn_pending(const oe_conn *c, const char **p, size_t *n);
void oe__conn_wrote(oe_conn *c, size_t n);

/* [SDK] Begin a graceful shutdown of this connection: an open WebSocket is told
 * 1001 "going away", anything else is closed once its answer has drained. The
 * peer learns the difference between a server that is stopping and a socket
 * that died, which is the difference between a client that reconnects and one
 * that reports an error. */
void oe__conn_going_away(oe_conn *c, int64_t now_ms);

/* [SDK] One diagnostic line. `detail` may be empty; it is escaped and capped
 * before it is shown, because a log line built out of a peer's bytes is a log
 * line a peer can forge entries into. */
void oe__log(const oe_conn_cfg *cfg, int level, const char *what, oe_str detail);

#endif /* OE_SERVER_CONN_H */
