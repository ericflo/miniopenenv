/* serve.c — the poll loop: accept, dispatch, close, and stop when told to.
 * Not the protocol; see src/server/README.md.
 *
 * WHERE THE INTERESTING PART IS. Three parts, in the order a connection meets
 * them.
 *   PART 1 builds the server and takes it down.
 *   PART 2 is the loop. `wanted_fds` says which descriptors matter, `sleep_ms`
 *     says how long we may sleep, `deliver` hands each ready one to its owner,
 *     and `housekeep` is the ONLY place a descriptor is closed — and
 *     `oe_server_poll` is those four in fifteen lines.
 *   PART 3 is not a server at all: it is the health-probe client the
 *     `healthcheck` subcommand needs, because a container built FROM scratch
 *     has no curl to run.
 *
 * ONE THREAD, ONE PROCESS, AND THE TRADE THAT BUYS.
 *   There is no thread pool here, no fork, and no prefork, and the reason is on
 *   the wire rather than in a benchmark: `max_sessions` is a number the server
 *   PUTS IN A FRAME (`{"code":"CAPACITY_REACHED","active_sessions":8,
 *   "max_sessions":8}`), so a forked server with four workers holding two
 *   sessions each would tell a refused client "2/2" while eight sessions ran.
 *   That is the server lying about itself to a peer, and no amount of
 *   throughput is worth it. OpenEnv's own answer to parallelism is one
 *   container per environment.
 *
 *   THE COST, STATED PLAINLY: an environment's `step()` is called from this
 *   loop, so a slow step blocks every other session and `GET /health` with it.
 *   That matches the reference under a synchronous environment — where
 *   `timeout_s` is validated and then never enforced — so there is no protocol
 *   obligation being missed, but it does make this server the wrong host for an
 *   environment whose step makes a network call of its own.
 *
 * WHAT IS NOT BLOCKING. Everything else. Reads and writes are non-blocking and
 * a parser is only ever handed a complete, resident message (src/server/conn.h),
 * so a peer that sends one byte and stalls parks nothing at all.
 */

#include "openenv/openenv.h"
#include "server/conn.h"
#include "server/serve.h"
#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/err.h"
#include "wire/limits.h"
#include "wire/net.h"
#include "wire/str.h"

#include <signal.h>
#include <stdio.h>
#include <string.h>

/* =============================================================================
 * PART 1 — THE SERVER
 * ========================================================================== */

struct oe_server {
    const oe_env *env;
    oe_serve_opts opts; /* copied, with every default already applied */
    oe_conn_cfg   cfg;  /* the one block every connection points at    */

    /* The process-lifetime arena. This struct is allocated out of it, so
     * freeing the arena is what frees the server — there is no second owner and
     * no destructor that has to run in an order. */
    oe_arena *perm;

    int            listen_fd;
    oe_net_reserve spare; /* the descriptor kept in a pocket; see net.h */
    oe_net_wake    wake;  /* the self-pipe a signal handler can reach   */
    bool           wake_open;
    bool           signals_installed;

    int  active_sessions; /* what a CAPACITY_REACHED frame reports */
    int  max_conns;
    bool stopping;
    int64_t stop_deadline;

    /* A fixed array and not an allocation: the number of connections a peer can
     * cause us to hold is exactly the sort of quantity that must not be able to
     * grow. Slots are reused, and each keeps its two arenas between peers. */
    oe_conn conns[OE_MAX_CONNECTIONS];
};

void oe__serve_log_stderr(void *ctx, int level, const char *msg)
{
    /* clang-format off */
    static const char *const tag[] = { "error", "info ", "trace" };
    /* clang-format on */

    (void) ctx;
    if (msg == NULL) {
        return;
    }
    if (level < OE_LOG_ERROR) {
        level = OE_LOG_ERROR;
    }
    if (level > OE_LOG_TRACE) {
        level = OE_LOG_TRACE;
    }
    /* `msg` has already been escaped and capped by oe__log, which is the only
     * function that composes one — a sink is not the place to discover that a
     * peer put a newline in a request target. */
    fprintf(stderr, "openenv %s  %s\n", tag[level], msg);
    fflush(stderr);
}

/* --- construction --------------------------------------------------------- */

static void apply_defaults(oe_serve_opts *o)
{
    /* CONF-01: the container contract is TCP 8000 on 0.0.0.0, and both halves
     * of it are defaults rather than arguments because every provider maps the
     * container side to 8000 and several refuse any other value. A server that
     * binds the loopback answers nothing from outside its container. */
    if (o->port == 0) {
        o->port = 8000;
    }
    if (o->host == NULL) {
        o->host = "0.0.0.0";
    }
    if (o->max_sessions <= 0) {
        o->max_sessions = OE_MAX_SESSIONS;
    }
    if (o->max_connections <= 0 || o->max_connections > OE_MAX_CONNECTIONS) {
        /* Clamped rather than honoured: the slot array is a fixed size, and a
         * cap above it would be a number the server could not keep. */
        o->max_connections = OE_MAX_CONNECTIONS;
    }
}

static void log_listening(oe_server *s)
{
    oe_buf b;

    oe_buf_init(&b, s->perm);
    oe_buf_put_cstr(&b, s->opts.host);
    oe_buf_put_char(&b, ':');
    oe_buf_put_u64(&b, (uint64_t) s->opts.port);
    oe_buf_put_cstr(&b, "  max_sessions=");
    oe_buf_put_i64(&b, (int64_t) s->opts.max_sessions);
    oe_buf_put_cstr(&b, " max_connections=");
    oe_buf_put_i64(&b, (int64_t) s->opts.max_connections);
    if (oe_buf_ok(&b)) {
        oe__log(&s->cfg, OE_LOG_INFO, "listening on", oe_buf_str(&b));
    }
}

oe_server *oe_server_new(const oe_env *env, const oe_serve_opts *opts, oe_err *st)
{
    oe_arena  *perm;
    oe_server *s;
    oe_err     e;

    if (st != NULL) {
        *st = OE_EUSAGE;
    }
    if (env == NULL) {
        return NULL;
    }
    perm = oe_arena_new(0, OE_PERM_ARENA_MAX);
    if (perm == NULL) {
        if (st != NULL) {
            *st = OE_ENOMEM;
        }
        return NULL;
    }
    s = (oe_server *) oe_arena_alloc_zero(perm, sizeof *s);
    if (s == NULL) {
        oe_arena_free(perm);
        if (st != NULL) {
            *st = OE_ENOMEM;
        }
        return NULL;
    }
    s->perm      = perm;
    s->env       = env;
    s->listen_fd = -1;
    s->spare.fd  = -1;
    s->wake.rd   = -1;
    s->wake.wr   = -1;
    if (opts != NULL) {
        s->opts = *opts;
    }
    apply_defaults(&s->opts);
    s->max_conns = s->opts.max_connections;

    s->cfg.env             = env;
    s->cfg.active_sessions = &s->active_sessions;
    s->cfg.max_sessions    = s->opts.max_sessions;
    s->cfg.trace           = s->opts.trace;
    s->cfg.log             = s->opts.log;
    s->cfg.log_ctx         = s->opts.log_ctx;

    { /* Every slot starts empty and closed. */
        int i;

        for (i = 0; i < OE_MAX_CONNECTIONS; i++) {
            s->conns[i].fd = -1;
        }
    }

    e = oe_net_listen(s->opts.host, s->opts.port, 0, &s->listen_fd);
    if (e != OE_OK) {
        oe__log(&s->cfg, OE_LOG_ERROR, "cannot bind",
                oe_str_cstr(s->opts.host));
        oe_server_free(s);
        if (st != NULL) {
            *st = e;
        }
        return NULL;
    }
    /* Ask for the port that was actually bound, which is the only way to learn
     * it after asking for port 0 — how a test gets a port nobody else is
     * using instead of picking a number and hoping. */
    (void) oe_net_local_port(s->listen_fd, &s->opts.port);

    /* The descriptor kept in a pocket for the moment accept() reports
     * exhaustion. Its absence is survivable, so it is not a construction
     * failure — see the EMFILE paragraph in wire/net.h. */
    (void) oe_net_reserve_open(&s->spare);

    /* The self-pipe, and it is opened whether or not signals are installed:
     * oe_serve_stop() writes to it from another part of an embedder's program,
     * and that has nothing to do with signal dispositions. */
    if (oe_net_wake_open(&s->wake) == OE_OK) {
        s->wake_open = true;
    }
    if (s->opts.install_signals && s->wake_open) {
        /* CONF-23: a termination signal must produce a clean exit, and the only
         * thing a handler does is write one byte to the pipe the loop is
         * already watching. `docker stop` sends SIGTERM and then SIGKILLs ten
         * seconds later; a server that ignores it makes every teardown take
         * those ten seconds.
         *
         * SIGPIPE is deliberately NOT touched: it is suppressed per-send inside
         * wire/net.c, because a process-wide disposition is the embedder's and
         * we do not get to change it behind them. */
        if (oe_net_signal_wake(SIGTERM, &s->wake) == OE_OK
            && oe_net_signal_wake(SIGINT, &s->wake) == OE_OK) {
            s->signals_installed = true;
        }
    }

    log_listening(s);
    if (st != NULL) {
        *st = OE_OK;
    }
    return s;
}

void oe_server_free(oe_server *s)
{
    oe_arena *perm;
    int       i;

    if (s == NULL) {
        return;
    }
    for (i = 0; i < OE_MAX_CONNECTIONS; i++) {
        oe__conn_release(&s->conns[i]);
    }
    if (s->listen_fd >= 0) {
        oe_net_close(s->listen_fd);
        s->listen_fd = -1;
    }
    oe_net_reserve_close(&s->spare);
    if (s->signals_installed) {
        /* Every disposition we replaced goes back. A library that leaves its
         * handlers behind has taken something that was only lent. */
        oe_net_signal_restore_all();
    }
    if (s->wake_open) {
        oe_net_wake_close(&s->wake);
    }
    /* The struct itself lives in this arena, so this is the last statement that
     * may touch `s`. */
    perm = s->perm;
    oe_arena_free(perm);
}

void oe_serve_stop(oe_server *s)
{
    /* Async-signal-safe, and that is the whole reason it takes the handle: a
     * void-parameter stop() implies a file-scope pipe, which breaks the moment
     * an embedder runs two servers in one process. */
    if (s != NULL && s->wake_open) {
        oe_net_wake_signal(&s->wake);
    }
}

/* =============================================================================
 * PART 2 — THE LOOP
 * ========================================================================== */

static int live_connections(const oe_server *s)
{
    int n = 0;
    int i;

    for (i = 0; i < OE_MAX_CONNECTIONS; i++) {
        if (s->conns[i].fd >= 0) {
            n++;
        }
    }
    return n;
}

static bool server_done(const oe_server *s)
{
    return s->stopping && live_connections(s) == 0;
}

/* The descriptor set, counted and optionally filled. Two jobs in one function
 * so that "which descriptors does this server care about" is answered in
 * exactly one place, whether the loop asking is ours or an embedder's. */
static int wanted_fds(oe_server *s, oe_pollfd *set, int cap, bool fill)
{
    int n = 0;
    int i;

    if (s->listen_fd >= 0) {
        if (fill && n < cap) {
            set[n].fd      = s->listen_fd;
            set[n].events  = OE_POLL_IN;
            set[n].revents = 0;
        }
        n++;
    }
    if (s->wake_open) {
        if (fill && n < cap) {
            set[n].fd      = s->wake.rd;
            set[n].events  = OE_POLL_IN;
            set[n].revents = 0;
        }
        n++;
    }
    for (i = 0; i < OE_MAX_CONNECTIONS; i++) {
        int ev = oe__conn_events(&s->conns[i]);

        if (s->conns[i].fd < 0 || ev == 0) {
            continue;
        }
        if (fill && n < cap) {
            set[n].fd      = s->conns[i].fd;
            set[n].events  = ev;
            set[n].revents = 0;
        }
        n++;
    }
    return n;
}

/* How long the loop may sleep: never past a deadline it has promised to
 * enforce, because a timeout that only fires when some unrelated peer sends a
 * byte is not a timeout. */
static int sleep_ms(const oe_server *s, int timeout_ms, int64_t now)
{
    int64_t soonest = -1;
    int     i;
    int64_t left;

    for (i = 0; i < OE_MAX_CONNECTIONS; i++) {
        int64_t d = s->conns[i].deadline_ms;

        if (s->conns[i].fd >= 0 && d != 0 && (soonest < 0 || d < soonest)) {
            soonest = d;
        }
    }
    if (s->stopping && (soonest < 0 || s->stop_deadline < soonest)) {
        soonest = s->stop_deadline;
    }
    /* A stop flag an embedder owns is polled rather than signalled, so the loop
     * must wake often enough to notice one. */
    if (s->opts.stop != NULL && (timeout_ms < 0 || timeout_ms > 200)) {
        timeout_ms = 200;
    }
    if (soonest < 0) {
        return timeout_ms;
    }
    left = soonest - now;
    if (left < 0) {
        left = 0;
    }
    if (timeout_ms < 0 || left < (int64_t) timeout_ms) {
        return (int) left;
    }
    return timeout_ms;
}

static oe_conn *free_slot(oe_server *s)
{
    int i;

    for (i = 0; i < s->max_conns; i++) {
        if (s->conns[i].fd < 0) {
            return &s->conns[i];
        }
    }
    return NULL;
}

static void do_accept(oe_server *s, int64_t now)
{
    for (;;) {
        oe_conn *slot;
        int      fd = -1;
        oe_err   e  = oe_net_accept(s->listen_fd, &s->spare, &fd);

        if (e == OE_EAGAIN) {
            return; /* the queue is empty, which is the usual exit */
        }
        if (e != OE_OK) {
            /* THE OTHER EXIT, AND IT IS NOT THE SAME ONE. oe_net_accept answers
             * OE_EIO when it took a connection off the queue and could not make
             * the socket non-blocking; it has already released that descriptor,
             * so the server's state is fine and the only casualty is that one
             * peer. Treating it as "the queue is empty" would abandon every
             * other connection still queued until the next wakeup. */
            oe__log(&s->cfg, OE_LOG_ERROR, "accept failed", oe_str_empty());
            continue;
        }
        slot = free_slot(s);
        if (slot == NULL) {
            /* Over the CONNECTION cap, which is not the session cap: an idle
             * socket that has never spoken is not a session and the two
             * resources are budgeted separately. Accepting and closing at once
             * is what drains the kernel backlog — refusing to accept would
             * leave the peer queued and the listener readable forever. */
            oe_net_close(fd);
            oe__log(&s->cfg, OE_LOG_INFO, "refused: connection cap reached",
                    oe_str_empty());
            continue;
        }
        if (oe__conn_open(slot, fd, &s->cfg, now) != OE_OK) {
            oe__log(&s->cfg, OE_LOG_ERROR, "connection not opened",
                    oe_str_empty());
            continue; /* the descriptor was released by oe__conn_open */
        }
        oe__log(&s->cfg, OE_LOG_TRACE, "accepted", oe_str_empty());
    }
}

static void conn_io(oe_conn *c, int flags, int64_t now)
{
    if ((flags & (OE_POLL_IN | OE_POLL_ERR)) != 0
        && oe__conn_recv(c) != OE_OK) {
        oe__conn_close(c);
        return;
    }
    oe__conn_advance(c, now);
    /* An optimistic write. The answer is usually a few hundred bytes and the
     * socket is usually writable, so waiting for a readiness report that is
     * already true would cost every message a second trip through the loop. */
    if (oe__conn_send(c) != OE_OK) {
        oe__conn_close(c);
        return;
    }
    oe__conn_advance(c, now);
}

static void begin_shutdown(oe_server *s, int64_t now)
{
    int i;

    if (s->stopping) {
        return;
    }
    s->stopping      = true;
    s->stop_deadline = now + OE_SHUTDOWN_MS;
    oe__log(&s->cfg, OE_LOG_INFO, "stopping", oe_str_empty());

    /* The listening socket goes first, so the port is released and anything
     * still queued gets a refusal instead of a connection this server is about
     * to abandon. */
    if (s->listen_fd >= 0) {
        oe_net_close(s->listen_fd);
        s->listen_fd = -1;
    }
    for (i = 0; i < OE_MAX_CONNECTIONS; i++) {
        oe__conn_going_away(&s->conns[i], now);
    }
}

static void deliver(oe_server *s, int fd, int flags, int64_t now)
{
    int i;

    if (fd < 0 || flags == 0) {
        return;
    }
    if (fd == s->listen_fd) {
        if ((flags & OE_POLL_IN) != 0) {
            do_accept(s, now);
        }
        return;
    }
    if (s->wake_open && fd == s->wake.rd) {
        /* One byte from a signal handler or from oe_serve_stop, and both mean
         * the same thing. The handler itself touched nothing else, which is
         * the entire point of the self-pipe. */
        oe_net_wake_drain(&s->wake);
        begin_shutdown(s, now);
        return;
    }
    for (i = 0; i < OE_MAX_CONNECTIONS; i++) {
        if (s->conns[i].fd == fd) {
            conn_io(&s->conns[i], flags, now);
            return;
        }
    }
}

/* The sweep. Everything that ends a connection ends it here, in one place, so
 * that "when is a descriptor closed" has one answer. */
static void housekeep(oe_server *s, int64_t now)
{
    int i;

    for (i = 0; i < OE_MAX_CONNECTIONS; i++) {
        oe_conn *c = &s->conns[i];

        if (c->fd < 0) {
            continue;
        }
        if (s->stopping && now >= s->stop_deadline) {
            /* The grace period is over. A connection that has not finished by
             * now is dropped, because exiting late is the failure mode
             * `docker stop` turns into SIGKILL. */
            oe__conn_close(c);
            continue;
        }
        if (oe__conn_expired(c, now)) {
            oe__log(&s->cfg, OE_LOG_INFO, "closed: deadline", oe_str_empty());
            /* An open WebSocket is told WHY. 1001 "going away" is four bytes
             * and is the difference between a client that reconnects and one
             * that reports a broken socket; `oe__conn_going_away` re-arms the
             * linger deadline, so the next sweep closes it for real whether or
             * not the peer was still reading. */
            if (c->state == OE_CONN_WS_OPEN) {
                oe__conn_going_away(c, now);
                continue;
            }
            oe__conn_close(c);
            continue;
        }
        /* A connection that wants neither readability nor writability can make
         * no further progress on its own, so it is finished whether or not it
         * says so. */
        if (oe__conn_finished(c) || oe__conn_events(c) == 0) {
            oe__conn_close(c);
        }
    }
}

/* An embedder's own stop flag, polled where a signal would have been. */
static void check_stop_flag(oe_server *s, int64_t now)
{
    if (s->opts.stop != NULL && *s->opts.stop != 0) {
        begin_shutdown(s, now);
    }
}

int oe_server_fds(oe_server *s, int *fds, short *events, int cap)
{
    oe_pollfd set[OE_NET_MAX_POLL];
    int       n;
    int       i;

    if (s == NULL) {
        return -1;
    }
    n = wanted_fds(s, set, OE_NET_MAX_POLL, true);
    if (fds == NULL || events == NULL || cap < n) {
        /* Nothing is written and the count is still reported, so the idiom is:
         * ask once with cap 0 to size the array, once more to fill it. There is
         * no version of this that writes past `cap` and tells you afterwards. */
        return n;
    }
    for (i = 0; i < n; i++) {
        fds[i]    = set[i].fd;
        events[i] = (short) oe_net_poll_events(set[i].events);
    }
    return n;
}

oe_err oe_server_tick(oe_server *s, const int *fds, const short *revents, int n)
{
    int64_t now;
    int     i;

    if (s == NULL || n < 0 || (n > 0 && (fds == NULL || revents == NULL))) {
        return OE_EUSAGE;
    }
    now = oe_net_now_ms();
    check_stop_flag(s, now);
    for (i = 0; i < n; i++) {
        deliver(s, fds[i], oe_net_poll_revents(revents[i]), now);
    }
    housekeep(s, now);
    return server_done(s) ? OE_EOF : OE_OK;
}

oe_err oe_server_poll(oe_server *s, int timeout_ms)
{
    oe_pollfd set[OE_NET_MAX_POLL];
    int64_t   now;
    int       ready = 0;
    int       n;
    int       i;
    oe_err    e;

    if (s == NULL) {
        return OE_EUSAGE;
    }
    now = oe_net_now_ms();
    check_stop_flag(s, now);
    if (server_done(s)) {
        return OE_EOF;
    }
    n = wanted_fds(s, set, OE_NET_MAX_POLL, true);
    if (n == 0) {
        return OE_EOF; /* nothing left to watch, and nothing left to wait for */
    }
    e = oe_net_poll(set, n, sleep_ms(s, timeout_ms, now), &ready);
    if (e != OE_OK) {
        return e;
    }
    now = oe_net_now_ms();
    for (i = 0; i < n; i++) {
        deliver(s, set[i].fd, set[i].revents, now);
    }
    housekeep(s, now);
    return server_done(s) ? OE_EOF : OE_OK;
}

oe_err oe_serve(const oe_env *env, const oe_serve_opts *opts)
{
    oe_server *s;
    oe_err     e = OE_OK;

    s = oe_server_new(env, opts, &e);
    if (s == NULL) {
        return e;
    }
    /* -1 is an indefinite wait, and it is safe here because every deadline this
     * server owes anybody is folded into the timeout by sleep_ms. */
    while ((e = oe_server_poll(s, -1)) == OE_OK) {
        /* the whole loop */
    }
    oe_server_free(s);
    /* OE_EOF is how the loop reports a finished shutdown, and a finished
     * shutdown is a success. */
    return (e == OE_EOF) ? OE_OK : e;
}

/* =============================================================================
 * PART 3 — THE HEALTH PROBE
 *
 * A client, and the only one in this file. It exists so that a container built
 * FROM scratch — no shell, no curl — can still answer a HEALTHCHECK by
 * re-executing the one binary it has.
 * ========================================================================== */

oe_err oe__serve_probe_health(const char *host, uint16_t port, int timeout_ms,
                              int *out_status)
{
    static const char REQ[] = "GET /health HTTP/1.1\r\n"
                              "Host: localhost\r\n"
                              "Connection: close\r\n"
                              "\r\n";
    char     buf[256];
    size_t   got = 0;
    uint64_t code;
    int      fd = -1;
    oe_err   e;

    if (out_status == NULL || host == NULL) {
        return OE_EUSAGE;
    }
    *out_status = 0;
    e           = oe_net_connect(host, port, timeout_ms, &fd);
    if (e != OE_OK) {
        return e;
    }
    e = oe_net_write_all(fd, REQ, sizeof REQ - 1, timeout_ms);
    /* Enough of the answer to hold a status line, and not one byte more: a
     * readiness probe that reads a body is a readiness probe that can be made
     * to wait. */
    while (e == OE_OK && got < 16) {
        size_t n = 0;

        e = oe_net_read_some(fd, buf + got, sizeof buf - got, timeout_ms, &n);
        got += n;
    }
    oe_net_close(fd);
    if (e == OE_EOF && got >= 12) {
        e = OE_OK; /* a short answer that is still a whole status line */
    }
    if (e != OE_OK) {
        return e;
    }
    if (!oe_str_starts_with(oe_str_of(buf, got), OE_STR("HTTP/1."))
        || !oe_parse_u64(oe_str_of(buf + 9, 3), &code)) {
        return OE_EPROTO;
    }
    *out_status = (int) code;
    /* MUST 8.B.2: the status is the contract and the body is not inspected. */
    return (code == 200) ? OE_OK : OE_EPROTO;
}
