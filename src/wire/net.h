/* net.h — the operating system, wrapped. Not protocol; see docs/PORTING.md.
 *
 * WHERE IT SITS. The floor of the wire layer, beside the arena and the byte
 * helpers. It is the only piece of plumbing in this program that makes a system
 * call, which is the other half of the claim that everything above it is a pure
 * function of bytes and can therefore be tested with no socket at all.
 *
 * WHAT IT IS NOT. An event loop, a connection object, or a buffering layer.
 * There are no callbacks to register and no hidden state beyond two small
 * caller-owned structs. Which descriptors to watch, and what to do when one of
 * them speaks, is policy, and policy lives one layer up.
 *
 * THE FIVE FACTS THIS FILE EXISTS TO KEEP TRUE
 *   1. Nothing blocks. Every descriptor handed out here is non-blocking, so a
 *      peer that sends one byte and stalls cannot park a single-threaded server
 *      for the length of its patience.
 *   2. Sending to a departed peer returns an error and never raises SIGPIPE,
 *      whose default disposition is to terminate the process. It is suppressed
 *      per-call or per-socket, never with a process-wide signal disposition:
 *      that one is the embedder's, and we do not get to change it behind them.
 *   3. EINTR is retried at every call site, and retrying never resets a
 *      deadline the caller gave us.
 *   4. Moving fewer bytes than asked is not an error and not an edge case; it
 *      is the normal behaviour of a socket. Every function here reports how
 *      many bytes actually moved and expects the caller to come back.
 *   5. Randomness comes from the kernel, and when it cannot, that is a failure
 *      and not an excuse to compute something predictable.
 *
 * PORTABILITY. Every platform conditional in this project lives in net.c, which
 * is what lets docs/PORTING.md say: to move this somewhere else, rewrite one
 * file. Nothing platform-specific appears in THIS file either — no ssize_t, no
 * struct pollfd, no sigaction — because a header must compile standalone under
 * a bare `-std=c99 -pedantic-errors` with no feature-test macros defined, and
 * every one of those spellings fails that test.
 */
#ifndef OE_WIRE_NET_H
#define OE_WIRE_NET_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#include "wire/err.h"
#include "wire/limits.h"

/* --- readiness ---------------------------------------------------------------
 * Our own three flags and our own descriptor record, translated to and from the
 * platform's inside net.c. Two reasons, and the second one is the interesting
 * one:
 *
 *   - `struct pollfd` needs a feature-test macro to exist, and this header must
 *     not define one (it would apply to whatever translation unit included us).
 *   - poll's `events` field is a `short`. Combining two flags in C promotes the
 *     result to `int`, so `ev = POLLIN | POLLOUT` is a narrowing assignment that
 *     -Wconversion is right to complain about at every single call site. Making
 *     the field an int moves that one narrowing into one line of net.c, where
 *     the reader can see it happen.
 *
 * ERR and HUP are reported in `revents` whether or not they were requested,
 * exactly as poll does it, so a caller that only asks for OUT still learns that
 * the peer is gone. */
#define OE_POLL_IN  0x01 /* readable, at end of file, or an error is pending */
#define OE_POLL_OUT 0x02 /* writable without blocking                        */
#define OE_POLL_ERR 0x04 /* error, hangup, or a descriptor that is not open  */

typedef struct {
    int fd;      /* negative: the slot is skipped, exactly as poll skips it */
    int events;  /* OE_POLL_IN | OE_POLL_OUT                                */
    int revents; /* what actually happened; written by oe_net_poll          */
} oe_pollfd;

/* The largest set oe_net_poll will accept. It is a fixed number because the
 * translation buffer inside net.c is a plain array on the stack: a variable
 * length there would be an attacker-influenced stack allocation, which is
 * exactly what -Wvla exists to prevent. The four extra slots over the
 * connection cap are the listening socket, the wakeup pipe, and slack. */
#define OE_NET_MAX_POLL (OE_MAX_CONNECTIONS + 4)

/* --- listening and connecting -------------------------------------------------
 * Both return a non-blocking, close-on-exec descriptor, and both leave `errno`
 * holding whatever the failing system call put there, so a caller that wants to
 * tell a human "address already in use" still can. (A name that does not
 * resolve is the exception: name resolution has an error channel of its own and
 * does not go through errno.) Nothing else in this program reads errno.
 *
 * `host` is a name or a numeric address. It is a parameter rather than a
 * constant because a program that is not meant to be reachable should be able
 * to say so by binding the loopback address, and a program that must be
 * reachable from outside its container has to say that too. NULL asks the
 * resolver for the wildcard address; callers that care which one pass it.
 *
 * `backlog` of 0 or less means the connection cap from limits.h. */
oe_err oe_net_listen(const char *host, uint16_t port, int backlog, int *out_fd);

/* WHY THE LAST BIND FAILED, IN WORDS, AND WHY IT IS A SEPARATE CALL.
 *
 * Every failure of `oe_net_listen` is OE_EIO, because a caller that must decide
 * what to DO has exactly one choice: stop. But a caller that must decide what to
 * SAY has more than one, and the commonest first-run failure of this whole
 * program is somebody else already holding port 8000 — for which "cannot bind"
 * is strictly less informative than the success message twenty lines away.
 *
 * `errno` is the only thing that distinguishes those cases, and `errno` is a
 * POSIX thing that this directory exists to keep out of the layers above. So the
 * translation happens HERE, immediately after the failing call and before
 * anything else can clobber it: `oe_net_listen` preserves errno across its own
 * cleanup and this reads it.
 *
 * Never NULL, never allocates, and the string is static. Empty is not possible;
 * an errno with no sentence gets a generic one. Valid only until the next
 * system call, which in practice means: call it on the line after the failure. */
const char *oe_net_listen_why(void);

/* The port actually bound, which is the only way to learn it after asking for
 * port 0. That is how the tests get a port nobody else is using instead of
 * picking a number and hoping. */
oe_err oe_net_local_port(int fd, uint16_t *out_port);

/* timeout_ms < 0 waits indefinitely; otherwise the whole attempt, resolution
 * included, is bounded and returns OE_ETIMEDOUT when the budget runs out. */
oe_err oe_net_connect(const char *host, uint16_t port, int timeout_ms,
                      int *out_fd);

/* --- the descriptor reserve, for running out of descriptors -------------------
 * A server that hits its descriptor limit finds that accept() fails instantly
 * and forever while the listening socket stays readable: poll returns at once,
 * accept fails at once, and the loop spins at 100% CPU without answering
 * anybody. The pending connection is never taken off the queue, so it cannot be
 * refused either — it just sits there. One remote peer holding descriptors open
 * takes the whole server down, and nothing in the accept path looks wrong.
 *
 * The fix is to keep one descriptor in your pocket. It is opened at startup on
 * a file nobody cares about, and when accept reports exhaustion it is closed to
 * make room, spent immediately on accepting-and-closing the pending connection,
 * and then reopened. The queue drains, the peer gets a clean refusal instead of
 * a hang, the loop stops spinning, and the cost is one descriptor and about
 * fifteen lines.
 *
 * Caller-owned, because nothing in this library allocates outside the arena. */
typedef struct {
    int fd; /* negative once spent, until it is reopened */
} oe_net_reserve;

oe_err oe_net_reserve_open(oe_net_reserve *r);
void   oe_net_reserve_close(oe_net_reserve *r);

/* Take one pending connection.
 *
 *   OE_OK       *out_fd is a prepared, non-blocking descriptor
 *   OE_EAGAIN   nothing was taken. Either the queue is empty — the usual case —
 *               or the reserve has just been spent draining it under descriptor
 *               exhaustion, which also leaves nothing to hand back.
 *   OE_EIO      A CONNECTION WAS TAKEN OFF THE QUEUE AND THEN DROPPED. It could
 *               not be made non-blocking; the descriptor is already released.
 *               The queue moved, so an immediate retry is right.
 *
 * `*out_backoff` — written on every return, and NULL is allowed — is the one
 * thing this function knows that the caller cannot work out for itself: TRUE
 * means nothing came off the queue AND AN IMMEDIATE RETRY WILL FAIL THE SAME
 * WAY. That is ENOBUFS, ENOMEM or EPERM from accept(2), and it is descriptor
 * exhaustion with no reserve to spend. A caller that retries on it spins at
 * 100% of a core with the listening socket permanently readable, which is
 * exactly the failure the reserve above exists to prevent — the reserve just
 * cannot cover these three, because there is no descriptor to spend.
 *
 * `spare` may be NULL, and then exhaustion is merely survived rather than
 * handled: OE_EAGAIN with *out_backoff true. */
oe_err oe_net_accept(int listen_fd, oe_net_reserve *spare, int *out_fd,
                     bool *out_backoff);

/* --- moving bytes -------------------------------------------------------------
 * The contract that makes partial transfers unmissable: the count moved is an
 * out-parameter, always written, including on failure, where it is zero.
 *
 *   oe_net_read   OE_OK        *out_n bytes, always at least one
 *                 OE_EAGAIN    nothing available right now; come back on POLL_IN
 *                 OE_EOF       the peer closed. No bytes, and none ever again.
 *                 OE_EIO       the connection failed; which way does not matter
 *
 *   oe_net_write  OE_OK        *out_n bytes accepted, AND IT MAY BE FEWER THAN
 *                              ASKED. Advance and come back on POLL_OUT.
 *                 OE_EAGAIN    the send buffer is full; nothing was accepted
 *                 OE_EIO       the peer is gone (this is where SIGPIPE would
 *                              have been, and is not)
 */
oe_err oe_net_read(int fd, void *buf, size_t cap, size_t *out_n);
oe_err oe_net_write(int fd, const void *buf, size_t n, size_t *out_n);

/* Deadline-bounded convenience for the strictly-lock-step callers — a client
 * waiting for the answer it just asked for, and the small standalone programs
 * in tour/. A server never calls these: a server that waits for one peer is a
 * server that is not answering the others. */
oe_err oe_net_write_all(int fd, const void *buf, size_t n, int timeout_ms);
oe_err oe_net_read_some(int fd, void *buf, size_t cap, int timeout_ms,
                        size_t *out_n);

/* Send the peer a FIN on the WRITE half only, and leave the read half open.
 *
 * This is the half-close, and it is the whole of the connection-lifetime fix
 * GAP-23 in wire/http.h names. A client that frames a response by end-of-stream
 * — which is what `Connection: close` invites — learns the response is complete
 * only when it sees EOF, and EOF is our FIN. Without this call the FIN waits for
 * the full close at the end of OE_CONN_LINGER_MS, so a peer waits a whole second
 * for an answer that was on the wire in a fraction of a millisecond; with it the
 * FIN goes out the instant the answer is flushed and the linger becomes what it
 * was always meant to be — the bound on DRAINING the peer's own bytes, not the
 * delay on the answer. Measured against build/rel/bin/counter over a real
 * socket: time-to-EOF on GET /health falls from ~1001 ms to under a millisecond.
 *
 * The read half is left open ON PURPOSE. Closing a socket that still has unread
 * bytes in its receive queue sends an RST, and an RST can discard the answer the
 * peer has not read yet. So the one caller — src/server/conn.c — half-closes,
 * keeps reading and discarding until the peer's own FIN or the linger deadline,
 * and only THEN calls oe_net_close. That makes this safe to call only once the
 * response is flushed AND the request body drained; conn.c states both.
 *
 * Best effort. OE_EIO means the peer was already gone — its RST or FIN raced
 * ours — which costs nothing: the answer is either already in the peer's buffer
 * or already lost with the connection, and the caller simply falls back to the
 * linger-then-close path. Never blocks, and never raises SIGPIPE: a FIN is a
 * control segment and not a write of our bytes. */
oe_err oe_net_shutdown_write(int fd);

/* Releases the descriptor. Never fails in any way a caller could act on, and
 * never retries: on Linux the descriptor is already gone when close reports
 * EINTR, so retrying closes whatever number was handed out next. */
void oe_net_close(int fd);

/* --- waiting -------------------------------------------------------------------
 * `timeout_ms` < 0 waits indefinitely. *out_ready is the number of descriptors
 * with something to report, and zero means the timeout expired — which is an
 * ordinary outcome, not an error, so it is OE_OK. An interruption restarts the
 * wait with the deadline recomputed, so a program taking one signal per second
 * still honours a five-second timeout. */
oe_err oe_net_poll(oe_pollfd *fds, int n, int timeout_ms, int *out_ready);

/* Sleep, and nothing else. It exists because the obvious spelling of a sleep in
 * a program that already has poll() — `poll(NULL, 0, ms)` — is the one poll()
 * usage the BSDs have historically been unreliable about, and because a caller
 * that discards its result turns a refused sleep into a busy spin at the speed
 * of the kernel's refusals. This one cannot be refused for that reason: it is
 * nanosleep, it resumes across signals with the remainder the kernel hands
 * back, and it returns OE_OK or OE_EIO and never silently returns early. A
 * non-positive `ms` returns immediately. */
oe_err oe_net_sleep_ms(int ms);

/* The same three flags, translated to and from whatever the platform's own
 * waiting primitive spells them as. They exist for a caller that owns its own
 * loop and calls that primitive itself: it needs the platform's bits, and this
 * is the only file allowed to know them. Without these two, the layer above
 * would include the platform's header to name two constants, and the claim
 * that porting this program means rewriting ONE file would stop being true.
 *
 * The value is an int in both directions and is narrowed by the caller, which
 * is where the narrowing is visible. */
int oe_net_poll_events(int oe_flags);      /* OE_POLL_* -> the platform's */
int oe_net_poll_revents(int platform_bits); /* the platform's -> OE_POLL_* */

/* Milliseconds from an arbitrary fixed point, never affected by the wall clock
 * being set. Only ever used as a difference; the absolute value means nothing. */
int64_t oe_net_now_ms(void);

/* --- the wakeup pipe -----------------------------------------------------------
 * A poll loop that is waiting for network traffic cannot be told anything by a
 * signal handler: the handler may not touch the loop's data, and by the time it
 * returns, poll is already back to sleep. The self-pipe is the standard answer.
 * The handler writes one byte — write is on the short list of calls that are
 * safe from a signal handler — the loop is watching the read end like any other
 * descriptor, and the wakeup is delivered as an ordinary readable event with no
 * data races and no re-entrancy at all.
 *
 * The same pipe serves an embedder who wants to stop a server from another part
 * of their program: oe_net_wake_signal is safe to call from anywhere. */
typedef struct {
    int rd; /* watch this one for OE_POLL_IN */
    int wr;
} oe_net_wake;

oe_err oe_net_wake_open(oe_net_wake *w);
void   oe_net_wake_signal(const oe_net_wake *w); /* safe from a signal handler */
void   oe_net_wake_drain(const oe_net_wake *w);  /* after a readable event     */
void   oe_net_wake_close(oe_net_wake *w);

/* Route a signal to a wakeup pipe and remember what the disposition used to be.
 * `signo` is an int rather than a named constant because <signal.h> is one of
 * the headers this file will not include; the caller who knows it wants
 * termination is the one who knows what that signal is called.
 *
 * A signal disposition is process-wide by definition, so this is process-wide
 * too: the most recently registered pipe is the one that gets the byte. It is
 * therefore opt-in — a library that installs handlers behind its embedder's
 * back has taken something that was not offered — and every disposition it
 * replaced is restored by oe_net_signal_restore_all. */
oe_err oe_net_signal_wake(int signo, const oe_net_wake *w);
void   oe_net_signal_restore_all(void);

/* --- entropy --------------------------------------------------------------------
 * Bytes from the kernel's generator, all of them or an error. There is no
 * fallback: a masking key or a nonce derived from the clock or from a seeded
 * pseudo-random sequence is not one, it merely looks like one to whoever writes
 * it. On failure the buffer is zeroed, so a caller who ignores the return value
 * gets an obviously wrong answer rather than an interesting one made of
 * whatever was on the stack. */
oe_err oe_net_random(void *out, size_t n);

#endif /* OE_WIRE_NET_H */
