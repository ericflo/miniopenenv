/* t_conform.c — the official conformance suite, reimplemented in C, plus the
 * six things it does not test. Not protocol; see docs/TOUR.md.
 *
 * WHAT THIS IS. `openenv validate --url http://host:port` is the reference
 * project's own conformance check. It is Python, it needs `requests`, and
 * `make interop` runs it as one of three outside oracles. This file is its SIX
 * REQUIRED CRITERIA rewritten against a server this process forked, so that
 * `make check` proves conformance on a machine with no Python, no virtualenv
 * and no reference tree.
 *
 * THE SOURCE IS CITED PER CRITERION, and the citations are line numbers in
 * reference/OpenEnv/src/openenv/cli/_validation.py as vendored under
 * reference/. Each `conf_0n_*` function below reimplements exactly the boolean
 * that `validate_running_environment` computes — not a stricter one. Where our
 * server does more than the criterion asks, the extra assertion is in part 2.
 *
 * THE SEPARATION IS THE LESSON. Part 1 is the official suite and nothing else.
 * Part 2 is "beyond the official suite": the WebSocket handshake, an episode,
 * the error-frame vocabulary, the terminal half of that vocabulary, the close
 * semantics, and the two encoders that disagree about one observation.
 *
 *   THE OFFICIAL CONFORMANCE SUITE NEVER OPENS A WEBSOCKET.
 *
 * All six criteria are HTTP GETs and one HTTP POST. `/ws` is the only transport
 * on which an OpenEnv episode can exist — `/reset` and `/step` over HTTP are a
 * stateless mirror that forgets everything between calls (WART-01) — so a
 * server can score 6/6 and be incapable of running a single episode. Part 2's
 * second case demonstrates that gap rather than asserting it: it drives the
 * same two steps over both transports and shows HTTP answering `2` twice where
 * the WebSocket answers `2` then `4`.
 *
 * TWO NUMBERINGS, AND THEY ARE NOT THE SAME NUMBERING.
 *   `CONF_0n` (underscore) below is the official criterion's ORDINAL, 1 to 6, in
 *   the order `_validation.py` appends them to its report.
 *   `CONF-nn` (hyphen) elsewhere in this tree is the repository's marker ledger
 *   over the server MUST list in PROTOCOL.md, which runs to 23. docs/WARTS.md
 *   indexes those. The mapping between them is:
 *
 *     CONF_01  openapi_version_available   ledger CONF-03  src/proto/openapi.c
 *     CONF_02  health_endpoint             ledger CONF-02  src/server/http_const.c
 *     CONF_03  metadata_endpoint           ledger —        (no MUST cites it)
 *     CONF_04  schema_endpoint             ledger CONF-05  src/proto/schema.c
 *     CONF_05  mcp_endpoint                ledger CONF-06  src/proto/jsonrpc.c
 *     CONF_06  mode_endpoint_consistency   ledger CONF-07  src/proto/openapi.c
 *
 * AND THE OTHER SEVENTEEN LEDGER ENTRIES ARE NOT NAMED ASSERTIONS HERE, WHICH
 * IS WORTH SAYING BECAUSE THE DESIGN ONCE ASKED FOR THEM TO BE. `make test`
 * prints six `CONF_0n` names, not twenty-three: `CONF_01`-`CONF_06` are the
 * OFFICIAL criteria, and being able to say "this binary is `validate --url`"
 * about a file that also asserted seventeen unofficial things would be worth
 * less than the six are. The other seventeen requirements are covered, and each
 * is covered where its bytes are:
 *
 *     8.A.1, 8.A.23   tools/docker.sh — a bound port and a clean SIGTERM are
 *                     not things a linked test can observe about itself
 *     8.A.8-8.A.11    tests/t_replay.c, against the captured corpus, plus
 *                     tests/t_decode.c and t_validate.c for the 422 shapes
 *     8.A.12-8.A.18   tests/t_conn.c and tests/t_ws.c for the transport,
 *                     tests/t_encoders.c for the two encoders, and part 2 of
 *                     THIS file for the episode and the error vocabulary
 *     8.A.19          tests/t_jsonrpc.c
 *     8.A.20          tests/t_routes.c and tests/t_http.c
 *     8.A.21, 8.A.22  tests/t_http.c and tests/t_routes.c
 *
 * Every one of them also carries a `CONF-nn` citation at the line that
 * satisfies it, and docs/WARTS.md is the generated index of where each landed.
 * What does not exist is a printed twenty-three-line checklist, and this
 * paragraph is here so that nobody looks for one.
 *
 * WHY THIS FILE SPEAKS HTTP AND WEBSOCKET BY HAND. It does not link
 * src/client/. A conformance harness built on our own client would be testing
 * the pair, and would pass for any bug the two share. The thirty lines of
 * response reading below are the same thirty in src/client/client.c and in
 * examples/oe_probe.c, and they are duplicated for the same reason all three
 * say: src/wire/http.c parses REQUESTS and writes RESPONSES, because that is
 * what a server does, and a client needs only the status code and
 * `content-length` from the mirror image.
 *
 * IF THE FORK OR THE PORT IS UNAVAILABLE every case prints a loud SKIP. A
 * conformance suite that quietly passes because it never ran is worse than no
 * conformance suite. */

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "cov.h"
#include "openenv/openenv.h"
#include "t.h"
#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/http.h"
#include "wire/json.h"
#include "wire/limits.h"
#include "wire/net.h"
#include "wire/str.h"
#include "wire/ws.h"

#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define T_SLICE_IS(sl, want)                                                   \
    do {                                                                       \
        oe_str oe_t_s_ = (sl);                                                 \
        T_EQ_MEM(oe_t_s_.p, oe_t_s_.n, "" want, sizeof(want) - 1);             \
    } while (0)

/* Every exchange in this file is against loopback and answers immediately; five
 * seconds is a hang, not a slow machine. */
#define CONF_TIMEOUT_MS 5000
#define CONF_IN_CAP     ((size_t) 262144)

/* =============================================================================
 * THE ENVIRONMENT UNDER TEST
 *
 * One int in, one int out, and three deliberate behaviours part 2 needs:
 *   - `amount: 13` returns OE_EENV, which is the only way to see an
 *     EXECUTION_ERROR frame;
 *   - step writes NO metadata, so the two encoders' disagreement about an empty
 *     `metadata` is observable (WART-04);
 *   - state() writes a third member beyond the two base fields, so the HTTP
 *     encoder's truncation of GET /state is observable (WART-05).
 * ========================================================================== */

/* clang-format off */
static const oe_field CONF_ACTION_FIELDS[] = {
    { "amount", OE_F_INT, "1", NULL },
    OE_FIELDS_END
};
static const oe_field CONF_OBS_FIELDS[] = {
    { "total", OE_F_INT, "0", NULL },
    OE_FIELDS_END
};
/* clang-format on */

typedef struct {
    int64_t total;
    int64_t steps;
} conf_state;

static oe_err conf_reset(void *self, const oe_json *params, oe_obs *out)
{
    conf_state *s = (conf_state *) self;

    (void) params; /* WS reset validates nothing at all (WART-08) */
    s->total = 0;
    s->steps = 0;
    oe_obj_set_int(out->fields, "total", 0);
    return OE_OK;
}

static oe_err conf_step(void *self, const oe_json *action, oe_obs *out)
{
    conf_state *s      = (conf_state *) self;
    int64_t     amount = oe_obj_get_int(action, "amount", 1);

    if (amount == 13) {
        return OE_EENV; /* the environment's own failure, not the peer's */
    }
    s->total += amount;
    s->steps += 1;
    oe_obj_set_int(out->fields, "total", s->total);
    out->reward = OE_REWARD_INT(s->total);
    out->done   = false;
    return OE_OK;
}

static oe_err conf_state_fn(void *self, oe_json *out)
{
    conf_state *s = (conf_state *) self;

    oe_obj_set_str(out, "episode_id", "ep-conform");
    oe_obj_set_int(out, "step_count", s->steps);
    oe_obj_set_int(out, "total", s->total);
    return OE_OK;
}

static const oe_env CONF_ENV = {
    .name               = "ConformanceEnvironment",
    .description        = "ConformanceEnvironment environment",
    .action_fields      = CONF_ACTION_FIELDS,
    .observation_fields = CONF_OBS_FIELDS,
    .state_size         = sizeof(conf_state),
    .reset              = conf_reset,
    .step               = conf_step,
    .state              = conf_state_fn,
    .last_error         = "thirteen is unlucky"
};

/* =============================================================================
 * A SERVER IN A CHILD PROCESS
 *
 * Two of them, because one criterion of part 2 needs a server whose session
 * table is full and the others need one that is not.
 * ========================================================================== */

typedef struct {
    pid_t    pid;
    uint16_t port;
} conf_srv;

static conf_srv g_srv;      /* max_sessions default (8) */
static conf_srv g_full;     /* max_sessions 1           */

/* A port nobody else is using: bind zero, ask which one that was, let it go.
 * The window between the release and the child's bind is the reason
 * SO_REUSEADDR exists, and src/wire/net.c sets it. */
static bool pick_port(uint16_t *out)
{
    int fd = -1;

    if (oe_net_listen("127.0.0.1", 0, 0, &fd) != OE_OK) {
        return false;
    }
    if (oe_net_local_port(fd, out) != OE_OK) {
        oe_net_close(fd);
        return false;
    }
    oe_net_close(fd);
    return true;
}

static bool srv_start(conf_srv *s, int max_sessions)
{
    s->pid = 0;
    if (!pick_port(&s->port)) {
        return false;
    }
    s->pid = fork();
    if (s->pid < 0) {
        s->pid = 0;
        return false;
    }
    if (s->pid == 0) {
        oe_serve_opts o;
        oe_server    *srv = NULL;
        oe_err        e   = OE_OK;
        int           ticks;

        memset(&o, 0, sizeof o);
        o.host            = "127.0.0.1";
        o.port            = s->port;
        o.max_sessions    = max_sessions;
        o.install_signals = false; /* the parent kills this child directly */

        srv = oe_server_new(&CONF_ENV, &o, &e);
        if (srv == NULL) {
            oe_cov_flush_exit(70);
        }
        oe_cov_child_arm(); /* coverage build only: let SIGTERM end the loop */
        /* THIS LOOP IS oe_server_fds + poll + oe_server_tick AND NOT
         * oe_server_poll, DELIBERATELY.
         *
         * Those two are the public "you already own a main loop" seam, and
         * until the close-out sweep nothing in the tree called either of them:
         * they were declared, defined, linked and never once run. `nm` cannot
         * tell a working function from a plausible one. So the server that
         * answers all six official criteria and all six WebSocket checks below
         * is now driven through them, and oe_server_poll — which is the same
         * three steps with the poll inside — keeps its own coverage in
         * tests/t_client.c part 6. If the embeddable form ever stops agreeing
         * with the blocking one, this binary fails.
         *
         * The two-call idiom is the one the header documents: ask for the
         * count, then fill. OE_NET_MAX_POLL is the ceiling oe_server_fds
         * itself uses, so the array cannot be short.
         *
         * Bounded at 300 ticks, so a parent that dies without killing us leaves
         * no server behind: thirty seconds is far longer than this file needs
         * and far shorter than a stray process is tolerable. */
        for (ticks = 0; ticks < 300; ticks++) {
            int           fds[OE_NET_MAX_POLL];
            short         events[OE_NET_MAX_POLL];
            struct pollfd set[OE_NET_MAX_POLL];
            short         revents[OE_NET_MAX_POLL];
            int           n;
            int           i;

            if (oe_cov_stop_requested()) {
                break; /* coverage build: the parent asked us to flush and go */
            }
            n = oe_server_fds(srv, NULL, NULL, 0);
            if (n <= 0 || n > OE_NET_MAX_POLL) {
                break; /* nothing left to watch is nothing left to wait for */
            }
            if (oe_server_fds(srv, fds, events, OE_NET_MAX_POLL) != n) {
                oe_cov_flush_exit(71);
            }
            for (i = 0; i < n; i++) {
                set[i].fd      = fds[i];
                set[i].events  = events[i];
                set[i].revents = 0;
            }
            if (poll(set, (nfds_t) n, 100) < 0) {
                continue; /* EINTR is the parent arriving; ask again */
            }
            for (i = 0; i < n; i++) {
                revents[i] = set[i].revents;
            }
            if (oe_server_tick(srv, fds, revents, n) != OE_OK) {
                break;
            }
        }
        oe_server_free(srv);
        oe_cov_flush_exit(0);
    }
    return true;
}

static void srv_stop(conf_srv *s)
{
    int status = 0;

    if (s->pid > 0) {
        (void) kill(s->pid, oe_cov_kill_sig());
        (void) waitpid(s->pid, &status, 0);
        s->pid = 0;
    }
}

/* =============================================================================
 * ONE HTTP EXCHANGE
 *
 * `requests.get(url)` and `requests.post(url, json={})` are the two calls the
 * official suite makes. These are those two, minus the parts that are the
 * library's rather than the protocol's: no Accept-Encoding, no User-Agent, no
 * cookies, no redirects. `Connection: close` is what every response this server
 * writes says anyway, so end-of-stream is exact framing and no length is
 * guessed at.
 * ========================================================================== */

/* "127.0.0.1:<port>", written without a format string. */
static void write_authority(char *buf, size_t cap, uint16_t port)
{
    static const char head[] = "127.0.0.1:";
    char              digits[8];
    size_t            n = 0;
    size_t            d = 0;
    unsigned          v = port;

    while (n + 1 < cap && head[n] != '\0') {
        buf[n] = head[n];
        n++;
    }
    do {
        digits[d++] = (char) ('0' + (v % 10u));
        v /= 10u;
    } while (v > 0 && d < sizeof digits);
    while (d > 0 && n + 1 < cap) {
        buf[n++] = digits[--d];
    }
    buf[n] = '\0';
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

/* `json_body` NULL means GET; anything else means POST of exactly those bytes
 * with `Content-Type: application/json`, which is what `requests.post(json=...)`
 * sends and is the only thing about criterion 5 that is not a URL. */
static oe_err http_do(oe_arena *a, uint16_t port, const char *path,
                      const char *json_body, int *out_status, oe_str *out_head,
                      oe_str *out_body)
{
    oe_buf req;
    char   authority[32];
    char  *in      = NULL;
    size_t have    = 0;
    size_t scanned = 0;
    size_t hlen    = 0;
    int    fd      = -1;
    oe_str reqs;
    oe_err e;

    *out_status = 0;
    *out_head   = oe_str_empty();
    *out_body   = oe_str_empty();

    write_authority(authority, sizeof authority, port);
    oe_buf_init(&req, a);
    oe_buf_put_cstr(&req, (json_body == NULL) ? "GET " : "POST ");
    oe_buf_put_cstr(&req, path);
    oe_buf_put_cstr(&req, " HTTP/1.1\r\nHost: ");
    oe_buf_put_cstr(&req, authority);
    oe_buf_put_cstr(&req, "\r\nAccept: application/json\r\nConnection: close\r\n");
    if (json_body != NULL) {
        oe_buf_put_cstr(&req, "Content-Type: application/json\r\nContent-Length: ");
        oe_buf_put_u64(&req, (uint64_t) strlen(json_body));
        oe_buf_put_cstr(&req, "\r\n");
    }
    oe_buf_put_cstr(&req, "\r\n");
    if (json_body != NULL) {
        oe_buf_put_cstr(&req, json_body);
    }
    in = oe_arena_alloc(a, CONF_IN_CAP);
    if (!oe_buf_ok(&req) || in == NULL) {
        return OE_ENOMEM;
    }
    reqs = oe_buf_str(&req);

    e = oe_net_connect("127.0.0.1", port, CONF_TIMEOUT_MS, &fd);
    if (e != OE_OK) {
        return e;
    }
    e = oe_net_write_all(fd, reqs.p, reqs.n, CONF_TIMEOUT_MS);
    while (e == OE_OK && have < CONF_IN_CAP) {
        size_t got = 0;

        e = oe_net_read_some(fd, in + have, CONF_IN_CAP - have, CONF_TIMEOUT_MS,
                             &got);
        have += got;
    }
    oe_net_close(fd);
    if (e != OE_EOF) {
        /* OE_OK here means the ceiling was reached before the peer hung up. */
        return (e == OE_OK) ? OE_ETOOBIG : e;
    }
    if (oe_http_head_scan(in, have, &scanned, &hlen) != OE_HTTP_HEAD_COMPLETE) {
        return OE_EPROTO;
    }
    *out_head   = oe_str_of(in, hlen);
    *out_status = status_of(*out_head);
    *out_body   = oe_str_of(in + hlen, have - hlen);
    return OE_OK;
}

/* GET, parsed. `*out_doc` is NULL when the body was not JSON at all, which is
 * exactly the distinction `_validation.py:141-144` draws with its try/except
 * around `response.json()`. */
static int http_json(oe_arena *a, uint16_t port, const char *path,
                     const char *json_body, oe_json **out_doc, oe_str *out_body)
{
    oe_str head   = oe_str_empty();
    int    status = 0;

    *out_doc = NULL;
    if (http_do(a, port, path, json_body, &status, &head, out_body) != OE_OK) {
        return 0;
    }
    *out_doc = oe_json_parse(a, out_body->p, out_body->n, NULL);
    return status;
}

/* The readiness contract, and nothing else: poll until the status is 200 and do
 * not look at the body (MUST 8.B.2). Criterion 2 does look at the body, which
 * is the divergence noted at conf_02_health_endpoint. */
static bool wait_healthy(uint16_t port, int tries)
{
    int i;

    for (i = 0; i < tries; i++) {
        oe_arena *a = oe_arena_new(0, (size_t) 1048576);
        oe_str    head, body;
        int       status = 0;
        bool      ok;

        if (a == NULL) {
            return false;
        }
        ok = (http_do(a, port, "/health", NULL, &status, &head, &body) == OE_OK)
             && status == 200;
        oe_arena_free(a);
        if (ok) {
            return true;
        }
        (void) oe_net_sleep_ms(20);
    }
    return false;
}

/* =============================================================================
 * ONE WEBSOCKET CONNECTION
 *
 * Part 2 only. Nothing in part 1 reaches this section, which is the point of
 * the file.
 * ========================================================================== */

typedef struct {
    int          fd;
    char        *in;
    size_t       have;
    oe_buf      *out; /* pongs and close echoes the reader owes the peer */
    oe_buf      *msg; /* reassembly; a delivered TEXT payload is a slice of it */
    oe_ws_reader r;
} conf_ws;

static void ws_shutdown(conf_ws *w)
{
    if (w->fd >= 0) {
        oe_net_close(w->fd);
        w->fd = -1;
    }
}

static oe_err ws_flush(conf_ws *w)
{
    oe_str pending = oe_buf_str(w->out);
    oe_err e       = OE_OK;

    if (pending.n > 0) {
        e = oe_net_write_all(w->fd, pending.p, pending.n, CONF_TIMEOUT_MS);
        oe_buf_clear(w->out);
    }
    return e;
}

/* `key` is the nonce to offer. Part 2 case 1 passes the fixed one from RFC 6455
 * §1.3 so that the accept token can be compared against the value the RFC
 * itself publishes; every other case passes a real one from the kernel. */
static oe_err ws_open(conf_ws *w, oe_arena *a, uint16_t port, oe_str key)
{
    oe_buf req;
    char   authority[32];
    oe_str reqs;
    size_t hlen = 0;
    oe_err e;

    memset(w, 0, sizeof *w);
    w->fd  = -1;
    w->in  = oe_arena_alloc(a, CONF_IN_CAP);
    w->out = oe_buf_new(a);
    w->msg = oe_buf_new(a);
    if (w->in == NULL || w->out == NULL || w->msg == NULL) {
        return OE_ENOMEM;
    }
    oe_ws_reader_init(&w->r, OE_WS_CLIENT, w->msg, w->out);

    write_authority(authority, sizeof authority, port);
    oe_buf_init(&req, a);
    oe_ws_client_write_request(&req, oe_str_cstr(authority), OE_STR("/ws"), key);
    if (!oe_buf_ok(&req)) {
        return OE_ENOMEM;
    }
    reqs = oe_buf_str(&req);

    e = oe_net_connect("127.0.0.1", port, CONF_TIMEOUT_MS, &w->fd);
    if (e != OE_OK) {
        return e;
    }
    e = oe_net_write_all(w->fd, reqs.p, reqs.n, CONF_TIMEOUT_MS);
    while (e == OE_OK) {
        size_t got = 0;

        e = oe_ws_client_check(w->in, w->have, key, &hlen);
        if (e != OE_EAGAIN) {
            break;
        }
        if (w->have == CONF_IN_CAP) {
            e = OE_ETOOBIG;
            break;
        }
        e = oe_net_read_some(w->fd, w->in + w->have, CONF_IN_CAP - w->have,
                             CONF_TIMEOUT_MS, &got);
        w->have += got;
    }
    if (e != OE_OK) {
        /* The descriptor is closed here rather than left to the caller, so that
         * `w.fd < 0` is a complete report of "there is no connection". */
        ws_shutdown(w);
        return e;
    }
    /* Everything past the blank line is already frame data — §4.1 and the note
     * on oe_ws_server_check: the handshake declares no body, so there is
     * nothing between them that could be one. Dropping the head leaves the
     * buffer starting at the first frame byte, which is what the reader wants.
     * (This helper discards the head; the case that asserts on its BYTES does
     * its own handshake by hand, twenty lines below.) */
    memmove(w->in, w->in + hlen, w->have - hlen);
    w->have -= hlen;
    return OE_OK;
}

static oe_err ws_send_text(conf_ws *w, const char *text)
{
    oe_err e = oe_ws_send(w->out, OE_WS_CLIENT, OE_WS_OP_TEXT, true,
                          oe_str_cstr(text));

    return (e != OE_OK) ? e : ws_flush(w);
}

/* One deliverable message. Control frames the peer sends are answered by the
 * reader and reported here too, so a caller that wants a data frame loops. */
static oe_err ws_recv(conf_ws *w, oe_ws_msg *ev)
{
    for (;;) {
        size_t used = 0;
        size_t got  = 0;
        oe_err e    = oe_ws_read(&w->r, w->in, w->have, ev, &used);

        if (used > 0) {
            memmove(w->in, w->in + used, w->have - used);
            w->have -= used;
        }
        if (e == OE_OK) {
            (void) ws_flush(w);
            if (ev->kind != OE_WS_EV_NONE) {
                return OE_OK;
            }
            continue;
        }
        if (e != OE_EAGAIN) {
            (void) ws_flush(w);
            return e;
        }
        if (w->have == CONF_IN_CAP) {
            return OE_ETOOBIG;
        }
        e = oe_net_read_some(w->fd, w->in + w->have, CONF_IN_CAP - w->have,
                             CONF_TIMEOUT_MS, &got);
        if (e != OE_OK) {
            return e;
        }
        w->have += got;
    }
}

/* Send one text frame and read the one text frame that answers it. The protocol
 * is strictly lock-step on /ws, so "the answer to your last frame is the next
 * frame you read" is a rule and not an assumption. */
static oe_err ws_call(conf_ws *w, const char *text, oe_str *out_payload)
{
    oe_ws_msg ev;
    oe_err    e;

    *out_payload = oe_str_empty();
    e            = ws_send_text(w, text);
    if (e != OE_OK) {
        return e;
    }
    e = ws_recv(w, &ev);
    if (e != OE_OK) {
        return e;
    }
    if (ev.kind != OE_WS_EV_TEXT) {
        return OE_EPROTO;
    }
    *out_payload = ev.payload;
    return OE_OK;
}

/* The `data` member of a `{"type":...,"data":...}` frame, parsed. */
static const oe_json *frame_data(oe_arena *a, oe_str payload, oe_str *out_type)
{
    oe_json *doc = oe_json_parse(a, payload.p, payload.n, NULL);

    *out_type = oe_str_empty();
    (void) oe_json_str(oe_json_get(doc, OE_STR("type")), out_type);
    return oe_json_get(doc, OE_STR("data"));
}

/* The `code` of an error frame — the one member of the vocabulary a client is
 * entitled to switch on exhaustively. */
static oe_str error_code(oe_arena *a, oe_str payload)
{
    oe_str         type = oe_str_empty();
    const oe_json *data = frame_data(a, payload, &type);
    oe_str         code = oe_str_empty();

    (void) oe_json_str(oe_json_get(data, OE_STR("code")), &code);
    return code;
}

static oe_arena *arena_new(void)
{
    oe_arena *a = oe_arena_new(0, (size_t) 4194304);

    T_TRUE(a != NULL);
    return a;
}

/* =============================================================================
 * PART 1 — THE SIX REQUIRED CRITERIA OF `openenv validate --url`
 *
 * reference/OpenEnv/src/openenv/cli/_validation.py, function
 * `validate_running_environment` (line 99). Every criterion it appends is
 * `required=True` — the keyword defaults that way at line 29 and no call site
 * overrides it — so `report["passed"]` at line 420 is the conjunction of all
 * six, and 6/6 is the only passing score.
 *
 * Two things the criteria deliberately do NOT do, both worth knowing before
 * reading a green result:
 *   - no criterion sends a WebSocket upgrade;
 *   - no criterion calls /reset or /step. Criterion 6 reads the OpenAPI
 *     document and checks which paths are DECLARED. A server that publishes
 *     /reset and answers it with a 500 scores 6/6.
 * ========================================================================== */

/* The two things criterion 1 extracts and something later consumes:
 * `_validation.py:154` keeps the version for the report's `standard_version`,
 * and `:155` keeps the `paths` object because criterion 6 has no fetch of its
 * own. We keep the version's BYTES (the parse tree it came from dies with
 * conf_01's arena) and, for the paths, only the fact that there were any —
 * conf_06 fetches the document again rather than carrying a tree across two
 * arenas, since the criterion's boolean is a function of the document either
 * way. `g_have_paths` is what models `_validation.py:381`'s `if paths:`. */
static oe_str g_api_version = OE_STR_INIT("unknown");
static bool   g_have_paths;
static char   g_version_buf[32];

/* `_validation.py:66-70`. A version beginning "1." selects the profile
 * "openenv-http/1.x"; anything else is "openenv-http/unknown". */
static const char *runtime_standard_profile(oe_str version)
{
    return oe_str_starts_with(version, OE_STR("1.")) ? "openenv-http/1.x"
                                                     : "openenv-http/unknown";
}

/* CONF_01 — openapi_version_available.  _validation.py:125-185.
 * The boolean is line 146-151:
 *     status_code == 200
 *     and isinstance(openapi_json, dict)
 *     and isinstance(openapi_json.get("info"), dict)
 *     and isinstance(openapi_json["info"]["version"], str)
 * On success line 154 takes the version and line 155 takes `paths`. */
static void conf_01_openapi_version_available(void)
{
    oe_arena      *a    = arena_new();
    oe_json       *doc  = NULL;
    oe_str         body = oe_str_empty();
    const oe_json *info;
    const oe_json *paths;
    oe_str         version = oe_str_empty();
    int            status;

    status = http_json(a, g_srv.port, "/openapi.json", NULL, &doc, &body);
    T_EQ_INT(status, 200);
    T_TRUE(oe_json_is_obj(doc));
    info = oe_json_get(doc, OE_STR("info"));
    T_TRUE(oe_json_is_obj(info));
    T_TRUE(oe_json_str(oe_json_get(info, OE_STR("version")), &version));

    /* The criterion ends at "is a string". The value and the profile it selects
     * are recorded because criterion 6 needs the paths from the same fetch, and
     * because the profile string is what a build log actually prints. */
    if (version.n > 0 && version.n <= sizeof g_version_buf) {
        memcpy(g_version_buf, version.p, version.n);
        g_api_version = oe_str_of(g_version_buf, version.n);
    }
    T_SLICE_IS(g_api_version, "1.0.0");
    T_EQ_STR(runtime_standard_profile(g_api_version), "openenv-http/1.x");

    paths        = oe_json_get(doc, OE_STR("paths"));
    g_have_paths = oe_json_is_obj(paths) && oe_json_len(paths) > 0;
    T_TRUE(g_have_paths);

    oe_arena_free(a);
}

/* CONF_02 — health_endpoint.  _validation.py:190-229.
 * The boolean is line 209-213:
 *     status_code == 200
 *     and isinstance(health_json, dict)
 *     and health_json.get("status") == "healthy"
 *
 * THE VALIDATOR INSPECTS THE BODY AND A CLIENT MUST NOT. MUST 8.B.2 is
 * `status_code == 200` and nothing more, and one dependency-free server in the
 * reference tree answers {"status":"ok"} — it would fail this criterion while
 * every real client drives it happily. So this criterion is stricter than the
 * protocol, and the strictness belongs to the validator rather than to the
 * wire. wait_healthy() above is what a client does; this is what the checker
 * does; both are in this file on purpose. */
static void conf_02_health_endpoint(void)
{
    oe_arena *a    = arena_new();
    oe_json  *doc  = NULL;
    oe_str    body = oe_str_empty();
    oe_str    st   = oe_str_empty();
    int       status;

    status = http_json(a, g_srv.port, "/health", NULL, &doc, &body);
    T_EQ_INT(status, 200);
    T_TRUE(oe_json_is_obj(doc));
    T_TRUE(oe_json_str(oe_json_get(doc, OE_STR("status")), &st));
    T_SLICE_IS(st, "healthy");

    /* The captured reference body, byte for byte (corpus case 1). */
    T_SLICE_IS(body, "{\"status\":\"healthy\"}");

    oe_arena_free(a);
}

/* CONF_03 — metadata_endpoint.  _validation.py:231-278.
 * The boolean is line 252-257:
 *     status_code == 200
 *     and isinstance(metadata_json, dict)
 *     and isinstance(metadata_json.get("name"), str)
 *     and isinstance(metadata_json.get("description"), str)
 * Only two of the six keys /metadata answers are required, and neither is
 * required to be non-empty. */
static void conf_03_metadata_endpoint(void)
{
    oe_arena *a    = arena_new();
    oe_json  *doc  = NULL;
    oe_str    body = oe_str_empty();
    oe_str    name = oe_str_empty();
    oe_str    desc = oe_str_empty();
    int       status;

    status = http_json(a, g_srv.port, "/metadata", NULL, &doc, &body);
    T_EQ_INT(status, 200);
    T_TRUE(oe_json_is_obj(doc));
    T_TRUE(oe_json_str(oe_json_get(doc, OE_STR("name")), &name));
    T_TRUE(oe_json_str(oe_json_get(doc, OE_STR("description")), &desc));

    /* WART-07: `name` is the environment CLASS's name and not a manifest's, so
     * these are the two strings src/server/http_const.c copies from oe_env. */
    T_SLICE_IS(name, "ConformanceEnvironment");
    T_SLICE_IS(desc, "ConformanceEnvironment environment");

    oe_arena_free(a);
}

/* CONF_04 — schema_endpoint.  _validation.py:280-337.
 * The boolean is line 302-308:
 *     status_code == 200
 *     and isinstance(schema_json, dict)
 *     and isinstance(schema_json.get("action"), dict)
 *     and isinstance(schema_json.get("observation"), dict)
 *     and isinstance(schema_json.get("state"), dict)
 * "is a dict" is the whole test: the criterion never looks inside. */
static void conf_04_schema_endpoint(void)
{
    oe_arena *a    = arena_new();
    oe_json  *doc  = NULL;
    oe_str    body = oe_str_empty();
    int       status;

    status = http_json(a, g_srv.port, "/schema", NULL, &doc, &body);
    T_EQ_INT(status, 200);
    T_TRUE(oe_json_is_obj(doc));
    T_TRUE(oe_json_is_obj(oe_json_get(doc, OE_STR("action"))));
    T_TRUE(oe_json_is_obj(oe_json_get(doc, OE_STR("observation"))));
    T_TRUE(oe_json_is_obj(oe_json_get(doc, OE_STR("state"))));

    oe_arena_free(a);
}

/* CONF_05 — mcp_endpoint.  _validation.py:339-378.
 * The request is `requests.post(f"{url}/mcp", json={})` — the two-byte body
 * `{}` with `Content-Type: application/json`. The boolean is line 360-364:
 *     status_code == 200
 *     and isinstance(mcp_json, dict)
 *     and mcp_json.get("jsonrpc") == "2.0"
 *
 * THE PAYLOAD THAT PASSES THIS IS AN ERROR. `{}` has no `method`, so the answer
 * is JSON-RPC -32600, and the criterion is satisfied anyway because in this
 * dialect an error is a 200 carrying an `error` member. That is the one place
 * OpenEnv's HTTP surface refuses to use HTTP's own error channel (ledger
 * CONF-06 and CONF-19), and the official criterion is written around it. */
static void conf_05_mcp_endpoint(void)
{
    oe_arena      *a    = arena_new();
    oe_json       *doc  = NULL;
    oe_str         body = oe_str_empty();
    oe_str         ver  = oe_str_empty();
    const oe_json *err;
    int            status;

    status = http_json(a, g_srv.port, "/mcp", "{}", &doc, &body);
    T_EQ_INT(status, 200);
    T_TRUE(oe_json_is_obj(doc));
    T_TRUE(oe_json_str(oe_json_get(doc, OE_STR("jsonrpc")), &ver));
    T_SLICE_IS(ver, "2.0");

    /* Not part of the criterion; recorded because a reader who has just watched
     * a validator pass on an error payload should see the error. */
    err = oe_json_get(doc, OE_STR("error"));
    T_TRUE(oe_json_is_obj(err));
    T_EQ_INT(oe_json_int(oe_json_get(err, OE_STR("code")), 0), -32600);

    oe_arena_free(a);
}

/* CONF_06 — mode_endpoint_consistency.  _validation.py:380-418.
 * No request of its own: it reads the `paths` object criterion 1 already
 * fetched. Lines 381-393:
 *     if paths is a non-empty dict:
 *         has_reset/has_step/has_state = the three keys' presence
 *         if has_reset: mode = "simulation";  ok = has_step and has_state
 *         else:         mode = "production";  ok = (not has_step) and (not has_state)
 *     else: fail, "Cannot determine mode without OpenAPI paths"
 *
 * The three are `simulation_only` rows of one route table, so for us the
 * criterion is satisfied by the table's shape rather than by two files
 * agreeing at runtime (ledger CONF-07). */
static void conf_06_mode_endpoint_consistency(void)
{
    oe_arena      *a    = arena_new();
    oe_json       *doc  = NULL;
    oe_str         body = oe_str_empty();
    const oe_json *paths;
    bool           has_reset, has_step, has_state, mode_ok;
    int            status;

    /* `_validation.py:381` and `:408-418`: with no `paths` there is no verdict
     * to give and the criterion fails outright, "Cannot determine mode without
     * OpenAPI paths". Criterion 1 is what discovers whether there were any. */
    T_TRUE(g_have_paths);

    status = http_json(a, g_srv.port, "/openapi.json", NULL, &doc, &body);
    T_EQ_INT(status, 200);
    paths = oe_json_get(doc, OE_STR("paths"));
    T_TRUE(oe_json_is_obj(paths) && oe_json_len(paths) > 0);

    has_reset = oe_json_get(paths, OE_STR("/reset")) != NULL;
    has_step  = oe_json_get(paths, OE_STR("/step")) != NULL;
    has_state = oe_json_get(paths, OE_STR("/state")) != NULL;

    /* The boolean, in the shape lines 386-393 compute it: /reset alone decides
     * WHICH contract applies, and the contract decides what the other two must
     * be. Publishing /step without /reset satisfies neither arm — that is the
     * failure this criterion exists to catch, and no combination of the other
     * five would notice it. */
    mode_ok = has_reset ? (has_step && has_state) : (!has_step && !has_state);
    T_TRUE(mode_ok);

    /* And which arm we are in. `report["mode"]` is "simulation" here; a
     * production deployment removes the three HTTP rows and keeps /ws, so the
     * transport an episode lives on is the same in both modes. */
    T_TRUE(has_reset && has_step && has_state);

    oe_arena_free(a);
}

/* =============================================================================
 * PART 2 — BEYOND THE OFFICIAL SUITE
 *
 * Everything a real client depends on that no criterion above touches. The
 * order is the order a client meets them.
 * ========================================================================== */

/* RFC 6455 §1.3 publishes this nonce and the accept token it produces. Using
 * the RFC's own pair means the assertion below is checked against a document
 * outside this repository rather than against our own SHA-1. */
#define RFC6455_KEY    "dGhlIHNhbXBsZSBub25jZQ=="
#define RFC6455_ACCEPT "s3pPLMBiTxaQ9kYGzzhZRbK+xOo="

/* THE HANDSHAKE THE OFFICIAL SUITE NEVER PERFORMS.
 *
 * Six criteria and not one `Upgrade: websocket`. This case sends one by hand,
 * with a nonce whose answer is published in the RFC, and checks the four things
 * a client is entitled to check before it starts framing bytes. */
static void the_handshake_the_official_suite_never_performs(void)
{
    oe_arena *a = arena_new();
    oe_buf    req;
    char      authority[32];
    char     *in   = oe_arena_alloc(a, CONF_IN_CAP);
    size_t    have = 0;
    size_t    hlen = 0;
    oe_str    reqs;
    oe_str    head;
    oe_str    value  = oe_str_empty();
    int       fd     = -1;
    oe_err    e;
    char      expect[64];

    /* Our own SHA-1 against the RFC's published pair, before any socket: if
     * this line fails, nothing below is evidence about the server. */
    T_TRUE(oe_ws_accept_token(OE_STR(RFC6455_KEY), expect, sizeof expect));
    T_EQ_MEM(expect, OE_WS_ACCEPT_LEN, RFC6455_ACCEPT, OE_WS_ACCEPT_LEN);

    write_authority(authority, sizeof authority, g_srv.port);
    oe_buf_init(&req, a);
    oe_ws_client_write_request(&req, oe_str_cstr(authority), OE_STR("/ws"),
                               OE_STR(RFC6455_KEY));
    T_TRUE(oe_buf_ok(&req) && in != NULL);
    if (!oe_buf_ok(&req) || in == NULL) {
        oe_arena_free(a);
        return;
    }
    reqs = oe_buf_str(&req);

    T_EQ_INT(oe_net_connect("127.0.0.1", g_srv.port, CONF_TIMEOUT_MS, &fd), OE_OK);
    if (fd < 0) {
        oe_arena_free(a);
        return;
    }
    T_EQ_INT(oe_net_write_all(fd, reqs.p, reqs.n, CONF_TIMEOUT_MS), OE_OK);
    e = OE_EAGAIN;
    while (e == OE_EAGAIN && have < CONF_IN_CAP) {
        size_t got = 0;

        if (oe_net_read_some(fd, in + have, CONF_IN_CAP - have, CONF_TIMEOUT_MS,
                             &got) != OE_OK) {
            break;
        }
        have += got;
        e = oe_ws_client_check(in, have, OE_STR(RFC6455_KEY), &hlen);
    }
    /* 1. The library's own verdict: a 101 whose accept token matches. */
    T_EQ_INT(e, OE_OK);
    head = oe_str_of(in, hlen);

    /* 2. The status line, spelled out. */
    T_TRUE(oe_str_starts_with(head, OE_STR("HTTP/1.1 101 Switching Protocols\r\n")));

    /* 3. The accept token equals the value RFC 6455 §1.3 prints. */
    T_TRUE(head_value(head, OE_STR("sec-websocket-accept"), &value));
    T_SLICE_IS(value, RFC6455_ACCEPT);

    /* 4. No subprotocol was named, because /ws negotiates none — ledger
     * CONF-12. A client that offered none and is told one has been selected
     * must fail the connection (§4.1), so its absence is load-bearing. */
    T_TRUE(!head_value(head, OE_STR("sec-websocket-protocol"), &value));
    T_TRUE(!head_value(head, OE_STR("sec-websocket-extensions"), &value));

    /* 5. Nothing follows the blank line. A server with capacity sends no
     * greeting; the only unsolicited frame in this protocol is the capacity
     * refusal, which the last case of part 2 goes and gets. */
    T_EQ_INT((long long) (have - hlen), 0);

    oe_net_close(fd);

    /* AND THE OTHER HALF: a plain GET of the same path is a 404, not a 400 and
     * not a 101. `/ws` exists only in the WebSocket routing space, which is
     * also why OpenAPI cannot describe it and why criterion 6 cannot see it. */
    {
        oe_str body   = oe_str_empty();
        oe_str h2     = oe_str_empty();
        int    status = 0;

        T_EQ_INT(http_do(a, g_srv.port, "/ws", NULL, &status, &h2, &body), OE_OK);
        T_EQ_INT(status, 404);
        T_SLICE_IS(body, "{\"detail\":\"Not Found\"}");
    }

    oe_arena_free(a);
}

/* AN EPISODE, WHICH NO CRITERION CAN OBSERVE.
 *
 * The same two actions, driven twice against the SAME server: once over /ws and
 * once over the stateless HTTP mirror. The WebSocket accumulates; the mirror
 * does not. Both transports are conformant and only one of them has an episode
 * on it, which is why a six-for-six score says nothing about whether this
 * server can be trained against. */
static void an_episode_round_trip_and_the_mirror_that_cannot_do_it(void)
{
    oe_arena      *a = arena_new();
    conf_ws        w;
    char           key[64];
    oe_str         payload = oe_str_empty();
    oe_str         type    = oe_str_empty();
    const oe_json *data;
    const oe_json *obs;

    T_EQ_INT(oe_ws_client_key(key, sizeof key), OE_OK);
    T_EQ_INT(ws_open(&w, a, g_srv.port, oe_str_of(key, OE_WS_KEY_B64_LEN)), OE_OK);
    if (w.fd < 0) {
        oe_arena_free(a);
        return;
    }

    /* reset, then two steps of 2. */
    T_EQ_INT(ws_call(&w, "{\"type\":\"reset\",\"data\":{}}", &payload), OE_OK);
    data = frame_data(a, payload, &type);
    T_SLICE_IS(type, "observation");
    obs = oe_json_get(data, OE_STR("observation"));
    T_EQ_INT(oe_json_int(oe_json_get(obs, OE_STR("total")), -1), 0);
    T_TRUE(oe_json_is_null(oe_json_get(data, OE_STR("reward"))));
    T_TRUE(!oe_json_bool(oe_json_get(data, OE_STR("done")), true));

    T_EQ_INT(ws_call(&w, "{\"type\":\"step\",\"data\":{\"amount\":2}}", &payload),
             OE_OK);
    data = frame_data(a, payload, &type);
    obs  = oe_json_get(data, OE_STR("observation"));
    T_EQ_INT(oe_json_int(oe_json_get(obs, OE_STR("total")), -1), 2);

    T_EQ_INT(ws_call(&w, "{\"type\":\"step\",\"data\":{\"amount\":2}}", &payload),
             OE_OK);
    data = frame_data(a, payload, &type);
    obs  = oe_json_get(data, OE_STR("observation"));
    /* FOUR. The second step saw the first, which is the whole of what an
     * episode is and the one thing the six criteria cannot reach. */
    T_EQ_INT(oe_json_int(oe_json_get(obs, OE_STR("total")), -1), 4);

    T_EQ_INT(ws_call(&w, "{\"type\":\"state\"}", &payload), OE_OK);
    data = frame_data(a, payload, &type);
    T_SLICE_IS(type, "state");
    T_EQ_INT(oe_json_int(oe_json_get(data, OE_STR("step_count")), -1), 2);
    T_EQ_INT(oe_json_int(oe_json_get(data, OE_STR("total")), -1), 4);
    ws_shutdown(&w);

    /* The same two actions over POST /step. WART-01: each call constructs the
     * environment, runs one step and destroys it, so `total` is 2 both times.
     * A client that mistook this route for an episode would train on a
     * trajectory of length one, repeated. */
    {
        oe_json *doc  = NULL;
        oe_str   body = oe_str_empty();
        int      i;

        for (i = 0; i < 2; i++) {
            T_EQ_INT(http_json(a, g_srv.port, "/step", "{\"action\":{\"amount\":2}}",
                               &doc, &body),
                     200);
            obs = oe_json_get(doc, OE_STR("observation"));
            T_EQ_INT(oe_json_int(oe_json_get(obs, OE_STR("total")), -1), 2);
        }
    }

    oe_arena_free(a);
}

/* THE ERROR-FRAME VOCABULARY.
 *
 * Four recoverable codes on one connection, each followed by a good step, so
 * that "recoverable" is demonstrated rather than asserted. `oe_wserr` is a
 * CLOSED set of seven strings (ledger CONF-16) and a conforming client is
 * entitled to switch on it exhaustively — which is only safe if a server never
 * invents an eighth. */
static void the_error_frame_vocabulary_a_client_switches_on(void)
{
    oe_arena      *a = arena_new();
    conf_ws        w;
    char           key[64];
    oe_str         payload = oe_str_empty();
    oe_str         type    = oe_str_empty();
    const oe_json *data;
    const oe_json *obs;

    T_EQ_INT(oe_ws_client_key(key, sizeof key), OE_OK);
    T_EQ_INT(ws_open(&w, a, g_srv.port, oe_str_of(key, OE_WS_KEY_B64_LEN)), OE_OK);
    if (w.fd < 0) {
        oe_arena_free(a);
        return;
    }
    T_EQ_INT(ws_call(&w, "{\"type\":\"reset\",\"data\":{}}", &payload), OE_OK);

    /* 1. Bytes that are not JSON. */
    T_EQ_INT(ws_call(&w, "{not json", &payload), OE_OK);
    T_SLICE_IS(error_code(a, payload), "INVALID_JSON");

    /* 2. A `type` this protocol does not have. */
    T_EQ_INT(ws_call(&w, "{\"type\":\"teleport\"}", &payload), OE_OK);
    T_SLICE_IS(error_code(a, payload), "UNKNOWN_TYPE");

    /* 3. An action the schema refuses. VALIDATION_ERROR is the one recoverable
     * code that carries a second key, `errors`, holding pydantic's own items —
     * ledger CONF-11 and CONF-16. */
    T_EQ_INT(ws_call(&w, "{\"type\":\"step\",\"data\":{\"amount\":\"nope\"}}",
                     &payload),
             OE_OK);
    T_SLICE_IS(error_code(a, payload), "VALIDATION_ERROR");
    data = frame_data(a, payload, &type);
    T_SLICE_IS(type, "error");
    T_TRUE(oe_json_is_arr(oe_json_get(data, OE_STR("errors"))));
    T_EQ_INT((long long) oe_json_len(oe_json_get(data, OE_STR("errors"))), 1);

    /* 4. The environment itself failing. The message is oe_env.last_error, the
     * author's own words, verbatim on the wire. */
    T_EQ_INT(ws_call(&w, "{\"type\":\"step\",\"data\":{\"amount\":13}}", &payload),
             OE_OK);
    T_SLICE_IS(error_code(a, payload), "EXECUTION_ERROR");
    data = frame_data(a, payload, &type);
    {
        oe_str msg = oe_str_empty();

        T_TRUE(oe_json_str(oe_json_get(data, OE_STR("message")), &msg));
        T_SLICE_IS(msg, "thirteen is unlucky");
    }

    /* AND THE SESSION SURVIVED ALL FOUR. `total` is 2 and not 0: the connection
     * that took four errors is the same connection, with the same episode, as
     * the one that stepped before them. */
    T_EQ_INT(ws_call(&w, "{\"type\":\"step\",\"data\":{\"amount\":2}}", &payload),
             OE_OK);
    data = frame_data(a, payload, &type);
    obs  = oe_json_get(data, OE_STR("observation"));
    T_SLICE_IS(type, "observation");
    T_EQ_INT(oe_json_int(oe_json_get(obs, OE_STR("total")), -1), 2);

    ws_shutdown(&w);

    /* The seven names, as the library spells them. A client's switch is only
     * exhaustive if this list is the whole list. */
    T_EQ_STR(oe_wserr_name(OE_WSERR_INVALID_JSON), "INVALID_JSON");
    T_EQ_STR(oe_wserr_name(OE_WSERR_UNKNOWN_TYPE), "UNKNOWN_TYPE");
    T_EQ_STR(oe_wserr_name(OE_WSERR_VALIDATION_ERROR), "VALIDATION_ERROR");
    T_EQ_STR(oe_wserr_name(OE_WSERR_EXECUTION_ERROR), "EXECUTION_ERROR");
    T_EQ_STR(oe_wserr_name(OE_WSERR_CAPACITY_REACHED), "CAPACITY_REACHED");
    T_EQ_STR(oe_wserr_name(OE_WSERR_FACTORY_ERROR), "FACTORY_ERROR");
    T_EQ_STR(oe_wserr_name(OE_WSERR_SESSION_ERROR), "SESSION_ERROR");
    T_TRUE(!oe_wserr_terminal(OE_WSERR_INVALID_JSON));
    T_TRUE(!oe_wserr_terminal(OE_WSERR_UNKNOWN_TYPE));
    T_TRUE(!oe_wserr_terminal(OE_WSERR_VALIDATION_ERROR));
    T_TRUE(!oe_wserr_terminal(OE_WSERR_EXECUTION_ERROR));
    T_TRUE(oe_wserr_terminal(OE_WSERR_CAPACITY_REACHED));
    T_TRUE(oe_wserr_terminal(OE_WSERR_FACTORY_ERROR));
    T_TRUE(oe_wserr_terminal(OE_WSERR_SESSION_ERROR));

    oe_arena_free(a);
}

/* A TERMINAL CODE, WHICH NEEDS A SECOND SERVER.
 *
 * WART-10 and ledger CONF-17: a server at capacity ACCEPTS the upgrade and then
 * refuses in a frame. So the handshake succeeds, the refusal is the first thing
 * on the socket, and a client that treated 101 as "I have a session" is wrong
 * about the one case that matters under load. */
static void a_full_server_answers_101_and_then_refuses_in_a_frame(void)
{
    oe_arena      *a = arena_new();
    conf_ws        hold;
    conf_ws        second;
    char           k1[64];
    char           k2[64];
    oe_str         payload = oe_str_empty();
    oe_str         type    = oe_str_empty();
    const oe_json *data;
    oe_ws_msg      ev;

    T_EQ_INT(oe_ws_client_key(k1, sizeof k1), OE_OK);
    T_EQ_INT(oe_ws_client_key(k2, sizeof k2), OE_OK);

    /* One session, taken and held. */
    T_EQ_INT(ws_open(&hold, a, g_full.port, oe_str_of(k1, OE_WS_KEY_B64_LEN)), OE_OK);
    if (hold.fd < 0) {
        oe_arena_free(a);
        return;
    }
    T_EQ_INT(ws_call(&hold, "{\"type\":\"reset\",\"data\":{}}", &payload), OE_OK);

    /* The second connection: the handshake SUCCEEDS. */
    T_EQ_INT(ws_open(&second, a, g_full.port, oe_str_of(k2, OE_WS_KEY_B64_LEN)), OE_OK);
    if (second.fd < 0) {
        ws_shutdown(&hold);
        oe_arena_free(a);
        return;
    }
    /* ...and the first frame arrives unsolicited, answering no message. */
    T_EQ_INT(ws_recv(&second, &ev), OE_OK);
    T_EQ_INT(ev.kind, OE_WS_EV_TEXT);
    T_SLICE_IS(error_code(a, ev.payload), "CAPACITY_REACHED");
    data = frame_data(a, ev.payload, &type);
    T_SLICE_IS(type, "error");
    T_EQ_INT(oe_json_int(oe_json_get(data, OE_STR("active_sessions")), -1), 1);
    T_EQ_INT(oe_json_int(oe_json_get(data, OE_STR("max_sessions")), -1), 1);

    /* Terminal means the socket is already going away: the next event is the
     * Close, not another frame. */
    T_EQ_INT(ws_recv(&second, &ev), OE_OK);
    T_EQ_INT(ev.kind, OE_WS_EV_CLOSE);
    T_EQ_INT(ev.close_code, OE_WS_CLOSE_NORMAL);

    ws_shutdown(&second);
    ws_shutdown(&hold);
    oe_arena_free(a);
}

/* THE CLOSE SEMANTICS.
 *
 * Ledger CONF-18 and WART-11: `{"type":"close"}` is answered with SILENCE and
 * then a Close frame carrying 1000 with an empty reason. There is no
 * acknowledgement frame, and a client that waited for one would hang. This is
 * the one message in the protocol that breaks lock-step, so it is the one a
 * client must special-case. */
static void a_close_message_is_answered_with_silence_then_a_close_frame(void)
{
    oe_arena *a = arena_new();
    conf_ws   w;
    char      key[64];
    oe_str    payload = oe_str_empty();
    oe_ws_msg ev;

    T_EQ_INT(oe_ws_client_key(key, sizeof key), OE_OK);
    T_EQ_INT(ws_open(&w, a, g_srv.port, oe_str_of(key, OE_WS_KEY_B64_LEN)), OE_OK);
    if (w.fd < 0) {
        oe_arena_free(a);
        return;
    }
    T_EQ_INT(ws_call(&w, "{\"type\":\"reset\",\"data\":{}}", &payload), OE_OK);

    T_EQ_INT(ws_send_text(&w, "{\"type\":\"close\"}"), OE_OK);
    T_EQ_INT(ws_recv(&w, &ev), OE_OK);

    /* NOT a text frame. The next thing on the wire is the goodbye. */
    T_EQ_INT(ev.kind, OE_WS_EV_CLOSE);
    T_EQ_INT(ev.close_code, OE_WS_CLOSE_NORMAL);
    T_EQ_INT((long long) ev.payload.n, 0);

    /* And after a Close there is nothing more to read, by RFC 6455 §5.5.1 and
     * by the reader's own bookkeeping. */
    T_EQ_INT(ws_recv(&w, &ev), OE_EOF);

    ws_shutdown(&w);
    oe_arena_free(a);
}

/* THE TWO ENCODERS DISAGREE ABOUT ONE OBSERVATION.
 *
 * The same action, `{"amount":1}`, against the same environment, over the two
 * transports, compared as BYTES. Three disagreements, all of them the
 * reference's and none of them ours:
 *
 *   reward    HTTP coerces to a JSON float; WS passes through raw   (WART-03)
 *   metadata  HTTP always emits the key, null when empty; WS omits  (WART-04)
 *   state     HTTP truncates to the two base fields; WS dumps all   (WART-05)
 *
 * A client that reads `reward` as a double breaks on the WebSocket. A client
 * that requires `metadata` breaks on the WebSocket. A client that expects
 * GET /state to describe the environment breaks on HTTP. None of the six
 * criteria would notice any of it. */
static void the_two_encoders_disagree_about_one_observation(void)
{
    oe_arena      *a = arena_new();
    conf_ws        w;
    char           key[64];
    oe_str         payload = oe_str_empty();
    oe_str         type    = oe_str_empty();
    oe_json       *doc     = NULL;
    oe_str         body    = oe_str_empty();
    const oe_json *data;

    /* --- HTTP: the stateless mirror, one step of 1. --- */
    T_EQ_INT(http_json(a, g_srv.port, "/step", "{\"action\":{\"amount\":1}}", &doc,
                       &body),
             200);
    T_SLICE_IS(body, "{\"observation\":{\"metadata\":{},\"total\":1},"
                     "\"reward\":1.0,\"done\":false,\"metadata\":null}");
    T_TRUE(oe_json_is_real(oe_json_get(doc, OE_STR("reward"))));
    T_TRUE(oe_json_is_null(oe_json_get(doc, OE_STR("metadata"))));

    /* --- WS: the same step, on a real session. --- */
    T_EQ_INT(oe_ws_client_key(key, sizeof key), OE_OK);
    T_EQ_INT(ws_open(&w, a, g_srv.port, oe_str_of(key, OE_WS_KEY_B64_LEN)), OE_OK);
    if (w.fd < 0) {
        oe_arena_free(a);
        return;
    }
    T_EQ_INT(ws_call(&w, "{\"type\":\"reset\",\"data\":{}}", &payload), OE_OK);
    T_EQ_INT(ws_call(&w, "{\"type\":\"step\",\"data\":{\"amount\":1}}", &payload),
             OE_OK);
    T_SLICE_IS(payload, "{\"type\":\"observation\",\"data\":{\"observation\":"
                        "{\"metadata\":{},\"total\":1},\"reward\":1,"
                        "\"done\":false}}");
    data = frame_data(a, payload, &type);
    T_TRUE(oe_json_is_int(oe_json_get(data, OE_STR("reward"))));
    T_TRUE(oe_json_get(data, OE_STR("metadata")) == NULL);

    /* --- And `state`, where the truncation runs the other way. --- */
    T_EQ_INT(ws_call(&w, "{\"type\":\"state\"}", &payload), OE_OK);
    T_SLICE_IS(payload, "{\"type\":\"state\",\"data\":{\"episode_id\":"
                        "\"ep-conform\",\"step_count\":1,\"total\":1}}");
    ws_shutdown(&w);

    T_EQ_INT(http_json(a, g_srv.port, "/state", NULL, &doc, &body), 200);
    /* `total` IS GONE. GET /state answers exactly the base State model's two
     * fields, whatever the environment wrote beside them — so the member the
     * WebSocket dump carried a line ago is not merely stale here, it is absent.
     * (`step_count` is 0 rather than 1 for the other reason: WART-01 again, a
     * fresh environment per HTTP call.) */
    T_SLICE_IS(body, "{\"episode_id\":\"ep-conform\",\"step_count\":0}");

    oe_arena_free(a);
}

/* --- the half-close does not eat its own answer, even when the peer overspends
 *
 * conn.c sends a FIN the instant an HTTP answer is flushed (GAP-23), which is
 * why every read-to-EOF exchange in THIS file returns in microseconds now where
 * it once waited out OE_CONN_LINGER_MS — a full second, per exchange, thirteen
 * of them. The risk that early FIN buys is the one it is famous for: half-close,
 * then close a socket with unread bytes still in its receive queue, and the
 * close is an RST that can discard the answer the peer has not read yet.
 *
 * So this peer OVERSPENDS. It chases a `GET /health` — a request with no body —
 * with 300 KiB the server never asked for and never reads, all of it resident in
 * the server's receive queue at the moment it answers and half-closes. The
 * answer still arrives (OE_EOF, never OE_EIO: an orderly FIN, not an RST) and
 * still arrives fast (well under the linger), because the read half stays open
 * and conn.c drains the excess before the real close. Revert the drain or the
 * half-close and this is the case that fails. */
static void a_peer_that_overspends_its_body_still_gets_its_answer(void)
{
    static char  blob[4096];
    const size_t EXTRA = (size_t) 300 * 1024;
    /* Room for the request buffer (~EXTRA, doubled as it grows) AND the separate
     * CONF_IN_CAP read buffer, both out of this one arena. */
    oe_arena    *a = oe_arena_new(0, (size_t) 2 * 1024 * 1024);
    oe_buf       req;
    char         authority[32];
    char        *in      = NULL;
    size_t       have    = 0;
    size_t       scanned = 0;
    size_t       hlen    = 0;
    size_t       filled  = 0;
    int          fd      = -1;
    int64_t      t0;
    int64_t      eof_ms;
    oe_str       reqs;
    oe_err       e;

    if (a == NULL) {
        T_TRUE(a != NULL);
        return;
    }
    memset(blob, 'x', sizeof blob);
    write_authority(authority, sizeof authority, g_srv.port);
    oe_buf_init(&req, a);
    oe_buf_put_cstr(&req, "GET /health HTTP/1.1\r\nHost: ");
    oe_buf_put_cstr(&req, authority);
    oe_buf_put_cstr(&req, "\r\nAccept: application/json\r\nConnection: close\r\n\r\n");
    while (filled < EXTRA) { /* the overspend, appended after a complete request */
        oe_buf_put(&req, blob, sizeof blob);
        filled += sizeof blob;
    }
    in = oe_arena_alloc(a, CONF_IN_CAP);
    if (!oe_buf_ok(&req) || in == NULL) {
        T_TRUE(oe_buf_ok(&req) && in != NULL);
        oe_arena_free(a);
        return;
    }
    reqs = oe_buf_str(&req);

    T_EQ_INT(oe_net_connect("127.0.0.1", g_srv.port, CONF_TIMEOUT_MS, &fd), OE_OK);
    if (fd < 0) {
        oe_arena_free(a);
        return;
    }
    t0 = oe_net_now_ms();
    e  = oe_net_write_all(fd, reqs.p, reqs.n, CONF_TIMEOUT_MS);
    while (e == OE_OK && have < CONF_IN_CAP) {
        size_t got = 0;

        e = oe_net_read_some(fd, in + have, CONF_IN_CAP - have, CONF_TIMEOUT_MS,
                             &got);
        have += got;
    }
    eof_ms = oe_net_now_ms() - t0;
    oe_net_close(fd);

    /* OE_EOF and not OE_EIO is the whole point: the stream ended in a FIN the
     * server chose, not an RST that threw the answer away. */
    T_EQ_INT(e, OE_EOF);
    T_TRUE(oe_http_head_scan(in, have, &scanned, &hlen) == OE_HTTP_HEAD_COMPLETE);
    T_EQ_INT(status_of(oe_str_of(in, hlen)), 200);
    T_TRUE(have > hlen); /* a body came back, not just a head */

    /* And it came on the half-close, not on the linger. A full second would mean
     * the FIN waited for the close and the latency fix regressed; half the linger
     * is a wide margin, since draining 300 KiB on loopback is microseconds. */
    T_TRUE(eof_ms < (int64_t) (OE_CONN_LINGER_MS / 2));

    oe_arena_free(a);
}

/* =============================================================================
 * The runner
 * ========================================================================== */

static int g_required_total;
static int g_required_pass;

/* T_RUN, plus the bookkeeping `_build_summary` does at _validation.py:73 —
 * required_passed_count over required_total_count. Every criterion is required,
 * so the printed line is the report's verdict. */
#define CRITERION(fn)                                                          \
    do {                                                                       \
        int oe_c_before_ = oe_t_fails;                                         \
        T_RUN(fn);                                                             \
        g_required_total++;                                                    \
        if (oe_t_fails == oe_c_before_) {                                      \
            g_required_pass++;                                                 \
        }                                                                      \
    } while (0)

static void skip_everything(void)
{
    static const char *const names[] = {
        "conf_01_openapi_version_available",
        "conf_02_health_endpoint",
        "conf_03_metadata_endpoint",
        "conf_04_schema_endpoint",
        "conf_05_mcp_endpoint",
        "conf_06_mode_endpoint_consistency",
        "the_handshake_the_official_suite_never_performs",
        "an_episode_round_trip_and_the_mirror_that_cannot_do_it",
        "the_error_frame_vocabulary_a_client_switches_on",
        "a_full_server_answers_101_and_then_refuses_in_a_frame",
        "a_close_message_is_answered_with_silence_then_a_close_frame",
        "the_two_encoders_disagree_about_one_observation",
        "a_peer_that_overspends_its_body_still_gets_its_answer"
    };
    size_t i;

    printf("  SKIP  t_conform — no port, no fork, or the server did not come up.\n");
    printf("  SKIP  NOTHING BELOW WAS CHECKED:\n");
    for (i = 0; i < sizeof names / sizeof names[0]; i++) {
        printf("  SKIP    %s\n", names[i]);
    }
}

int main(void)
{
    if (!srv_start(&g_srv, 0) || !srv_start(&g_full, 1)
        || !wait_healthy(g_srv.port, 250) || !wait_healthy(g_full.port, 250)) {
        srv_stop(&g_srv);
        srv_stop(&g_full);
        skip_everything();
        return T_SUMMARY("t_conform");
    }

    /* Part 1 — the official suite, in its own order. */
    CRITERION(conf_01_openapi_version_available);
    CRITERION(conf_02_health_endpoint);
    CRITERION(conf_03_metadata_endpoint);
    CRITERION(conf_04_schema_endpoint);
    CRITERION(conf_05_mcp_endpoint);
    CRITERION(conf_06_mode_endpoint_consistency);
    printf("     validate --url: %d/%d required criteria passed, profile %s\n",
           g_required_pass, g_required_total,
           runtime_standard_profile(g_api_version));

    /* Part 2 — beyond it. The banner is verbose-only because without V=1 there
     * are no case names for it to separate. */
    if (oe_t_is_verbose()) {
        printf("     --- beyond the official suite: the WebSocket no criterion\n"
               "         opens, and the episode that exists only there ---\n");
    }
    T_RUN(the_handshake_the_official_suite_never_performs);
    T_RUN(an_episode_round_trip_and_the_mirror_that_cannot_do_it);
    T_RUN(the_error_frame_vocabulary_a_client_switches_on);
    T_RUN(a_full_server_answers_101_and_then_refuses_in_a_frame);
    T_RUN(a_close_message_is_answered_with_silence_then_a_close_frame);
    T_RUN(the_two_encoders_disagree_about_one_observation);
    T_RUN(a_peer_that_overspends_its_body_still_gets_its_answer);

    srv_stop(&g_srv);
    srv_stop(&g_full);
    return T_SUMMARY("t_conform");
}
