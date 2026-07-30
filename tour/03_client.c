/* 03_client.c — READ:8c — the OpenEnv protocol from the OTHER chair, hand-written,
 * in one program: the CLIENT twin of tour/01_minimal.c. Where 01_minimal is a
 * server built with src/wire/ and nothing from src/proto/, this is a client
 * built the same way — it derives the WebSocket URL, opens one socket, and
 * drives an episode to `done` in strict lock-step, every rule of it a citation
 * below.
 *
 * WHY A SECOND COUNTED FILE. docs/PROTOCOL.md's section 8.B lists twenty things
 * a conforming client MUST do — and until this file existed the repository had a
 * counted SERVER artifact behind the 8.A rows (01_minimal, measured by
 * `make lines`) and nothing behind the 8.B ones. The boundary was measured from
 * one chair only. This is the other chair: the client half of the protocol,
 * hand-written, fenced, and counted — so the claim that the CLIENT protocol is
 * small is a measurement and not a paragraph.
 *
 * READ THE COUNT BEFORE YOU READ THE CODE. Like 01_minimal this file is two
 * programs with a fence between them, and `make lines-tour` measures both halves
 * (statements only — comments and blank lines are excluded on both sides):
 *
 *     THE PROTOCOL   the client's five requests and four replies, between the
 *                    two ==== fences below — the executable form of the 8.B MUSTs
 *     the socket     everything after the second fence: the dial, the RFC 6455
 *                    handshake, the masked frame writer and the read loop that
 *                    uvicorn's `websockets` performs for the reference client
 *
 * It uses src/wire/ — sockets, HTTP, RFC 6455, JSON parsing — and NOTHING from
 * src/proto/ or src/client/. So when this program drives the GENUINE Python
 * reference server to `done`, and its client frames come back byte-for-byte
 * identical to the ones examples/oe_agent sends through the library, what is
 * proved is that THE CLIENT PROTOCOL is small — not that our client SDK is good.
 * Those are different claims (`interop.sh` oracles 3c and 3d are each one).
 *
 * IT KNOWS ONE ENVIRONMENT, AND THAT IS THE DIFFERENCE FROM oe_agent. This
 * client drives the counter (envs/counter.c, interop/probe_env.py): it sends a
 * fixed action and reads the running total climb to `done` at three. It reads no
 * GET /schema and synthesises nothing — a schema-driven agent that has never
 * heard of its environment is examples/oe_agent.c, one layer up, and it is a
 * different program on purpose. This one is the minimal client the way
 * 01_minimal is the minimal server: it hard-codes what it talks to so that the
 * PROTOCOL is the only thing left to read.
 *
 * THIS IS NOT HARDENED. One connection, one 64 KiB buffer (IN_CAP), every wait
 * bounded (PROBE_TIMEOUT_MS) so a silent peer cannot wedge it. It trusts the one
 * server it dialled — a client is a reader of a peer it chose, and owes nobody a
 * refusal (src/proto/client_codec.c's banner says the same). Every framing rule
 * it does keep, src/wire/ keeps on its behalf. It refuses https:// by name,
 * because it links no TLS; put a local reverse proxy in front and point it here.
 *
 * NEXT ON THE TOUR is include/openenv/embed.h, step 9 — the four pure functions
 * the corpus replays through. LATER, examples/oe_probe.c (step 13b) is this same
 * conversation with every byte of every frame printed in hex. This file is step
 * 8c, sitting beside src/proto/client_codec.c (step 8b), which is the same nine
 * messages written with the library and driven with no socket at all.
 */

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
#include <stdio.h>
#include <string.h>

/* One buffer, because one connection at a time and one message in flight. A
 * server frame larger than this ends the run with a message; the library's
 * reader grows and refuses at OE_WS_MAX_FRAME_CLIENT instead. */
#define IN_CAP           ((size_t) 65536)
#define HOST_CAP         ((size_t) 256)
#define BASE_CAP         ((size_t) 256)
/* Every wait is bounded. A client that hangs teaches nothing and, pointed at a
 * container that never came up, hangs forever otherwise. */
#define PROBE_TIMEOUT_MS 10000

#define EXIT_OK    0
#define EXIT_FAIL  1
#define EXIT_USAGE 2

/* ==================== THE PROTOCOL BEGINS ====================================
 * Everything from here to the closing fence is the OpenEnv client and nothing
 * else: the five messages it may send, the four it may receive, the two fields
 * it must read from the right place. No socket, no framing, no HTTP. `make
 * lines-tour` counts exactly this region.
 * ========================================================================== */

/* --- the WebSocket URL (MUST 8.B.1) --------------------------------------------
 * rstrip("/"), map the scheme (http->ws, https->wss, a bare host gets ws://),
 * append the literal "/ws", and NEVER a query string — OpenEnv has no session
 * id, token or version to put in one. A base URL with a path keeps it. This is
 * the same derivation src/proto/client_codec.c's oe__client_ws_url performs; the
 * socket half dials the host directly, so what this returns is for the human
 * reading the transcript, and for the https refusal it makes visible. */
static oe_str ws_url(oe_arena *a, oe_str base)
{
    oe_buf b;

    while (base.n > 0 && base.p[base.n - 1] == '/') {
        base.n--; /* strips ALL of them: http://h// and http://h are one URL */
    }
    oe_buf_init(&b, a);
    if (oe_str_starts_with(base, OE_STR("http://"))) {
        oe_buf_put_cstr(&b, "ws://");
        oe_buf_put_str(&b, oe_str_of(base.p + 7, base.n - 7));
    } else if (oe_str_starts_with(base, OE_STR("https://"))) {
        oe_buf_put_cstr(&b, "wss://"); /* derived, then refused: no TLS here */
        oe_buf_put_str(&b, oe_str_of(base.p + 8, base.n - 8));
    } else {
        oe_buf_put_cstr(&b, "ws://"); /* a bare host is legal input */
        oe_buf_put_str(&b, base);
    }
    oe_buf_put_cstr(&b, "/ws");
    return oe_buf_str(&b);
}

/* --- the five things a client may say (MUST 8.B.8 / 8.B.9 / 8.B.10) ------------
 * reset carries optional data (sent here as an empty object, which is what the
 * library sends too); state and close carry NO `data` key at all — adding one is
 * a VALIDATION_ERROR. No envelope ever gains a second key: no id, no seq, no
 * version, because all five server-side models are extra="forbid". */
#define REQ_RESET "{\"type\":\"reset\",\"data\":{}}"
#define REQ_STATE "{\"type\":\"state\"}"
#define REQ_CLOSE "{\"type\":\"close\"}"

/* The one request built rather than typed, because it carries the action. MUST
 * 8.B.8: the action is the DIRECT value of `data` — bare, NOT wrapped under an
 * "action" key. That wrapping is HTTP's shape (POST /step), and a client that
 * sends {"action":{...}} here gets extra_forbidden on the key `action`. The
 * action bytes are passed through verbatim: this client trusts its own input,
 * and the shape of an action is the environment's business. */
static oe_str req_step(oe_arena *a, oe_str action)
{
    oe_buf b;

    oe_buf_init(&b, a);
    oe_buf_put_cstr(&b, "{\"type\":\"step\",\"data\":");
    oe_buf_put_str(&b, action);
    oe_buf_put_char(&b, '}');
    return oe_buf_str(&b);
}

/* --- what a client reads back --------------------------------------------------
 * Four server message types; this reader needs three (mcp is the other
 * transport). The reward's JSON TYPE is carried out whole, because it is
 * information a client written against `double` silently loses (MUST 8.B.13). */
typedef enum { REP_OBS, REP_ERR, REP_STATE, REP_OTHER } rep_kind;

typedef struct {
    rep_kind kind;
    oe_kind  reward_kind; /* OE_NULL / OE_BOOL / OE_INT / OE_REAL — its type IS data */
    double   reward;      /* the value, folded to a double for display only */
    bool     done;
    oe_str   code;        /* an error frame's WSErrorCode string (MUST 8.B.11) */
} reply;

/* Decode one server frame. False means it is not JSON or not an envelope this
 * client understands — which is TERMINAL, because the socket is strictly
 * lock-step: the next frame is the answer to the NEXT request, so a reader that
 * skipped this one would answer every future call with the previous call's data. */
static bool decode(oe_arena *a, oe_str frame, reply *out)
{
    const oe_json *root = oe_json_parse(a, frame.p, frame.n, NULL);
    const oe_json *data;
    oe_str         type = oe_str_empty();

    memset(out, 0, sizeof *out);
    if (root == NULL) {
        return false;
    }
    (void) oe_json_str(oe_json_get(root, OE_STR("type")), &type);
    data = oe_json_get(root, OE_STR("data"));

    if (oe_str_eq(type, OE_STR("observation"))) {
        const oe_json *reward = oe_json_get(data, OE_STR("reward"));

        out->kind = REP_OBS;
        /* MUST 8.B.12, the single most common client bug in this protocol:
         * `reward` and `done` come off the TOP LEVEL of `data`, NEVER from
         * inside `observation`. The reference dumps the observation with
         * exclude={"reward","done"}, so the keys are ABSENT in there and a
         * lookup hands back your own default rather than anything the server
         * sent — an episode that never ends, a reward never paid. */
        out->reward_kind = oe_json_kind_of(reward);
        out->reward      = oe_json_real(reward, 0.0);
        out->done        = oe_json_bool(oe_json_get(data, OE_STR("done")), false);
        /* MUST 8.B.15: everything else inside `observation` belongs to the
         * environment; unknown keys are tolerated, not rejected — that is what
         * an observation IS, and this reader reads none of them. */
    } else if (oe_str_eq(type, OE_STR("error"))) {
        out->kind = REP_ERR;
        /* MUST 8.B.11: branch on the CODE, never the message, which is prose a
         * human reads and the reference composes from a Python exception. */
        (void) oe_json_str(oe_json_get(data, OE_STR("code")), &out->code);
    } else if (oe_str_eq(type, OE_STR("state"))) {
        out->kind = REP_STATE;
    } else {
        out->kind = REP_OTHER;
    }
    return true;
}

/* MUST 8.B.11, the second half: three of the seven codes mean the socket is
 * already closing, and retrying on one of those is how a client spins forever. */
static bool err_terminal(oe_str code)
{
    return oe_str_eq(code, OE_STR("CAPACITY_REACHED"))
           || oe_str_eq(code, OE_STR("FACTORY_ERROR"))
           || oe_str_eq(code, OE_STR("SESSION_ERROR"));
}

/* ==================== END OF THE PROTOCOL ====================================
 * Everything below is the transport: the URL parse, the dial, the RFC 6455
 * opening handshake, the masked frame writer, and the read loop that answers a
 * Ping with a Pong and reassembles a message from its fragments. It is the price
 * of having no `websockets` library, and it is not OpenEnv. If you came to learn
 * the client protocol you are finished; if you came to learn what it costs to
 * speak it with nobody hiding the socket, keep reading.
 * ========================================================================== */

typedef struct {
    char     host[HOST_CAP];
    char     base[BASE_CAP]; /* the path prefix, "" for a bare host:port */
    uint16_t port;
    bool     tls; /* https:// was asked for, and we have no TLS to answer with */
} target;

static bool copy_cstr(char *dst, size_t cap, oe_str s)
{
    if (s.n + 1 > cap || oe_str_has_nul(s)) {
        return false;
    }
    if (s.n > 0) {
        memcpy(dst, s.p, s.n);
    }
    dst[s.n] = '\0';
    return true;
}

static bool eat_prefix(oe_str *s, oe_str prefix)
{
    if (!oe_str_starts_with(*s, prefix)) {
        return false;
    }
    *s = oe_str_of(s->p + prefix.n, s->n - prefix.n);
    return true;
}

/* http://host:port/base into its three pieces. The scheme mapping the protocol
 * half performs on the string, this performs on the socket: we dial host:port
 * and speak the /ws route, so no ws:// string is ever built here. */
static bool target_parse(const char *url, target *t)
{
    oe_str s    = oe_str_cstr(url);
    oe_str host = oe_str_empty();
    oe_str base = oe_str_empty();
    size_t at   = 0;
    size_t cut  = 0;

    memset(t, 0, sizeof *t);
    t->port = 8000; /* the container contract; see oe_serve_opts.port */
    t->tls  = eat_prefix(&s, OE_STR("https://")) || eat_prefix(&s, OE_STR("wss://"));
    if (!t->tls) {
        (void) (eat_prefix(&s, OE_STR("http://")) || eat_prefix(&s, OE_STR("ws://")));
    }

    cut = s.n;
    if (oe_str_chr(s, '/', &at) && at < cut) {
        cut = at;
    }
    if (oe_str_chr(s, ':', &at) && at < cut) {
        cut = at;
    }
    host = oe_str_of(s.p, cut);
    s    = oe_str_of(s.p + cut, s.n - cut);

    if (s.n > 0 && s.p[0] == ':') {
        uint64_t v = 0;

        s   = oe_str_of(s.p + 1, s.n - 1);
        cut = s.n;
        if (oe_str_chr(s, '/', &at)) {
            cut = at;
        }
        if (!oe_parse_u64(oe_str_of(s.p, cut), &v) || v == 0 || v > 65535) {
            return false;
        }
        t->port = (uint16_t) v;
        s       = oe_str_of(s.p + cut, s.n - cut);
    }
    base = s;
    while (base.n > 0 && base.p[base.n - 1] == '/') {
        base.n--; /* rstrip, so /ws is appended exactly once */
    }
    if (host.n == 0) {
        return false;
    }
    return copy_cstr(t->host, HOST_CAP, host) && copy_cstr(t->base, BASE_CAP, base);
}

/* The whole state of this client: where to dial, an arena, a descriptor, and the
 * bytes that have arrived and not yet been consumed. No event loop, because a
 * client is lock-step by definition. */
typedef struct {
    target    t;
    oe_arena *a;
    int       fd;
    size_t    have;
    char      in[IN_CAP];
} client;

static oe_err dial(client *c)
{
    oe_err e;

    c->have = 0;
    e       = oe_net_connect(c->t.host, c->t.port, PROBE_TIMEOUT_MS, &c->fd);
    if (e != OE_OK) {
        fprintf(stderr, "03_client: cannot connect to %s:%u (%s)\n", c->t.host,
                (unsigned) c->t.port, oe_err_name(e));
    }
    return e;
}

static void hangup(client *c)
{
    if (c->fd >= 0) {
        oe_net_close(c->fd);
        c->fd = -1;
    }
    c->have = 0;
}

static oe_err refill(client *c)
{
    size_t got = 0;
    oe_err e;

    if (c->have >= IN_CAP) {
        return OE_ETOOBIG;
    }
    e = oe_net_read_some(c->fd, c->in + c->have, IN_CAP - c->have, PROBE_TIMEOUT_MS, &got);
    if (e != OE_OK) {
        return e;
    }
    c->have += got;
    return OE_OK;
}

static oe_err send_str(client *c, oe_str s)
{
    return oe_net_write_all(c->fd, s.p, s.n, PROBE_TIMEOUT_MS);
}

static oe_str host_header(oe_arena *a, const target *t)
{
    oe_buf b;

    oe_buf_init(&b, a);
    oe_buf_put_cstr(&b, t->host);
    oe_buf_put_char(&b, ':');
    oe_buf_put_u64(&b, t->port);
    return oe_buf_str(&b);
}

static oe_str ws_route(oe_arena *a, const target *t)
{
    oe_buf b;

    oe_buf_init(&b, a);
    oe_buf_put_cstr(&b, t->base);
    oe_buf_put_cstr(&b, "/ws");
    return oe_buf_str(&b);
}

/* MUST 8.B.2: poll GET {base}/health for a 200 before connecting, and DO NOT
 * inspect the body. A container is not answering until /health says 200, and
 * dialling the WebSocket first turns a slow start into a mysterious failure. We
 * read the head, learn the status, and throw the body away unread. MUST 8.B.19
 * lives here too: a non-2xx answer is not assumed to be JSON. */
static bool health_ok(client *c)
{
    oe_buf req;
    size_t head_len = 0;
    size_t scanned  = 0;
    int    status   = 0;

    if (dial(c) != OE_OK) {
        return false;
    }
    oe_buf_init(&req, c->a);
    oe_buf_put_cstr(&req, "GET ");
    oe_buf_put_cstr(&req, c->t.base); /* the base path is kept (MUST 8.B.1) */
    oe_buf_put_cstr(&req, "/health HTTP/1.1\r\nHost: ");
    oe_buf_put_str(&req, host_header(c->a, &c->t));
    oe_buf_put_cstr(&req, "\r\nConnection: close\r\n\r\n");
    if (!oe_buf_ok(&req) || send_str(c, oe_buf_str(&req)) != OE_OK) {
        hangup(c);
        return false;
    }
    while (oe_http_head_scan(c->in, c->have, &scanned, &head_len) != OE_HTTP_HEAD_COMPLETE) {
        if (refill(c) != OE_OK) {
            hangup(c);
            return false;
        }
    }
    /* The status line only. The body is not read: the readiness contract is the
     * status code, and reading further would be inspecting it (MUST 8.B.2). */
    status = 0;
    if (head_len >= 12 && c->in[9] == '2') {
        status = 200; /* "HTTP/1.1 2xx" — a 2xx is healthy; anything else is not */
    }
    hangup(c);
    return status == 200;
}

/* MUST 8.B.3: open exactly one WebSocket to {ws_base}/ws, offering NO
 * Sec-WebSocket-Protocol, NO Authorization and no cookie — OpenEnv has no
 * authentication of any kind. oe_ws_client_write_request writes the four headers
 * and nothing else; the 16-byte key is a nonce from the kernel, not a secret. */
static oe_err ws_open(client *c)
{
    char   keybuf[OE_WS_KEY_B64_LEN];
    oe_str key      = oe_str_empty();
    oe_buf req;
    size_t head_len = 0;
    oe_err e;

    e = oe_ws_client_key(keybuf, sizeof keybuf);
    if (e != OE_OK) {
        fprintf(stderr, "03_client: the kernel would not give us 16 random bytes\n");
        return e;
    }
    key = oe_str_of(keybuf, OE_WS_KEY_B64_LEN);
    if (dial(c) != OE_OK) {
        return OE_EIO;
    }
    oe_buf_init(&req, c->a);
    oe_ws_client_write_request(&req, host_header(c->a, &c->t), ws_route(c->a, &c->t), key);
    if (!oe_buf_ok(&req) || send_str(c, oe_buf_str(&req)) != OE_OK) {
        hangup(c);
        return OE_EIO;
    }
    for (;;) {
        e = oe_ws_client_check(c->in, c->have, key, &head_len);
        if (e != OE_EAGAIN) {
            break;
        }
        if (refill(c) != OE_OK) {
            hangup(c);
            return OE_EIO;
        }
    }
    if (e != OE_OK) {
        fprintf(stderr, "03_client: the /ws handshake was refused\n");
        hangup(c);
        return e;
    }
    /* Anything pipelined behind the 101 is already frame bytes. */
    memmove(c->in, c->in + head_len, c->have - head_len);
    c->have -= head_len;
    return OE_OK;
}

/* MUST 8.B.4 / 8.B.6: send one masked TEXT frame carrying a JSON object, kept
 * far under uvicorn's 16 MiB ws_max_size. oe_ws_send in the CLIENT role masks
 * with a fresh kernel key every time — which is why two captures of the same
 * payload differ on the wire and agree once unmasked. */
static oe_err ws_send_text(client *c, oe_str payload)
{
    oe_buf frame;
    oe_err e;

    oe_buf_init(&frame, c->a);
    e = oe_ws_send(&frame, OE_WS_CLIENT, OE_WS_OP_TEXT, true, payload);
    if (e != OE_OK || !oe_buf_ok(&frame)) {
        return (e != OE_OK) ? e : OE_ENOMEM;
    }
    return send_str(c, oe_buf_str(&frame));
}

/* Read frames until one whole MESSAGE is delivered. MUST 8.B.5: a server Ping is
 * answered with a masked Pong carrying the same payload — the reader writes it
 * into `out` and all this loop does is send it. A message may arrive as several
 * frames, and a Ping may sit between two of them, so the reader is initialised
 * once by the caller and is not reset here. */
static oe_err ws_recv(client *c, oe_ws_reader *r, oe_buf *out, oe_ws_msg *ev)
{
    for (;;) {
        size_t used = 0;
        oe_err e    = oe_ws_read(r, c->in, c->have, ev, &used);

        memmove(c->in, c->in + used, c->have - used);
        c->have -= used;
        if (oe_buf_ok(out) && oe_buf_len(out) > 0) {
            (void) send_str(c, oe_buf_str(out)); /* the Pong, or a Close echo */
            oe_buf_clear(out);
        }
        if (e == OE_EAGAIN) {
            e = refill(c);
            if (e != OE_OK) {
                return e;
            }
            continue;
        }
        if (e != OE_OK) {
            return e;
        }
        if (ev->kind != OE_WS_EV_NONE) {
            return OE_OK;
        }
    }
}

/* One round: MUST 8.B.7, strictly lock-step — one request frame out, then block
 * for exactly one response frame. Nothing is pipelined and no correlation id
 * exists to pipeline with. Returns false on any transport failure or a reply
 * this client will not read, both of which end the episode. */
static bool round_trip(client *c, oe_str request, reply *out)
{
    oe_buf       msg, echo;
    oe_ws_reader r;
    oe_ws_msg    ev;

    oe_buf_init(&msg, c->a);
    oe_buf_init(&echo, c->a);
    oe_ws_reader_init(&r, OE_WS_CLIENT, &msg, &echo);
    memset(&ev, 0, sizeof ev);

    if (ws_send_text(c, request) != OE_OK) {
        fprintf(stderr, "03_client: the server hung up while we were writing\n");
        return false;
    }
    if (ws_recv(c, &r, &echo, &ev) != OE_OK || ev.kind != OE_WS_EV_TEXT) {
        fprintf(stderr, "03_client: no text reply\n");
        return false;
    }
    return decode(c->a, ev.payload, out);
}

/* The reward, with its JSON TYPE printed beside it — because the type is the
 * lesson (MUST 8.B.13) and %g renders 5.0 identically to an integer 5. */
static void print_reply(int step, const reply *r)
{
    const char *tag = "";

    switch (r->reward_kind) {
    case OE_NULL: tag = "null"; break;
    case OE_BOOL: tag = "(bool)"; break;
    case OE_INT:  tag = "(int)"; break;
    case OE_REAL: tag = "(float)"; break;
    case OE_STR:
    case OE_ARR:
    case OE_OBJ:  tag = "(?)"; break;
    }
    printf("  step %-2d  <- reward %-6g %-7s done=%s\n", step, r->reward, tag,
           r->done ? "true" : "false");
}

/* Drive one episode: reset, then step until `done`, then read state, then close.
 * The counter is `done` at total three, so a fixed {"amount":1} gets there in
 * three steps; a larger action gets there sooner. max_steps only bounds an
 * environment that never ends (nothing in the protocol obliges one to). */
static bool run_episode(client *c, oe_str action, int max_steps, bool want_state)
{
    reply r;
    oe_str step_req;
    int    i;

    if (ws_open(c) != OE_OK) {
        return false;
    }
    printf("  reset   -> %s\n", REQ_RESET);
    if (!round_trip(c, OE_STR(REQ_RESET), &r)) {
        hangup(c);
        return false;
    }
    step_req = req_step(c->a, action);
    for (i = 1; i <= max_steps; i++) {
        if (!round_trip(c, step_req, &r)) {
            hangup(c);
            return false;
        }
        if (r.kind == REP_ERR) {
            printf("  step %-2d  <- error %.*s%s\n", i, (int) r.code.n, r.code.p,
                   err_terminal(r.code) ? " (TERMINAL — not retrying)" : " (recoverable)");
            if (err_terminal(r.code)) {
                hangup(c);
                return false;
            }
            continue;
        }
        print_reply(i, &r);
        if (r.done) {
            printf("  done after %d step%s.\n", i, (i == 1) ? "" : "s");
            break;
        }
    }
    /* The `state` message, only when asked (--state). It is left OUT of the
     * default episode because the library client does not send it either: an
     * episode is reset, step, close, and the default run is byte-for-byte that.
     * MUST 8.B.9: like close, it carries NO `data` key. WART-05: the WebSocket
     * dumps every State field, where GET /state would show only the base two. */
    if (want_state && round_trip(c, OE_STR(REQ_STATE), &r)) {
        printf("  state   <- (the WebSocket dumps every State field)\n");
    }
    /* MUST 8.B.17: send close best-effort and AWAIT NOTHING. The reference
     * breaks its loop and sends Close 1000; we do not read it. MUST 8.B.16: any
     * socket close is terminal — there is no resume, no session id, no replay. */
    (void) ws_send_text(c, OE_STR(REQ_CLOSE));
    hangup(c);
    return true;
}

static void usage(FILE *out)
{
    fprintf(out,
            "03_client — drive an OpenEnv counter episode to done, wire/ only.\n\n"
            "usage: 03_client [URL] [--action JSON] [--max-steps N] [--state]\n\n"
            "  URL           http://host:port[/base]. Default http://127.0.0.1:8000.\n"
            "                https:// is refused: no TLS. Put a local proxy in front.\n"
            "  --action JSON the step action, sent verbatim as `data`. Default\n"
            "                {\"amount\":1}, which drives the counter to done in 3 steps.\n"
            "  --max-steps N give up on an episode that never ends. Default 20.\n"
            "  --state       also send {\"type\":\"state\"} before closing. Off by\n"
            "                default, so the episode matches the library client's.\n");
}

int main(int argc, char **argv)
{
    static client c; /* 64 KiB of input buffer: too much for a stack frame */
    const char   *url        = "http://127.0.0.1:8000";
    const char   *action     = "{\"amount\":1}";
    oe_str        wu         = oe_str_empty();
    int           max_steps  = 20;
    bool          want_state = false;
    int           status     = EXIT_OK;
    int           i;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0) {
            usage(stdout);
            return EXIT_OK;
        } else if (strcmp(argv[i], "--state") == 0) {
            want_state = true;
        } else if (strcmp(argv[i], "--action") == 0 && i + 1 < argc) {
            action = argv[++i];
        } else if (strcmp(argv[i], "--max-steps") == 0 && i + 1 < argc) {
            uint64_t v = 0;

            if (!oe_parse_u64(oe_str_cstr(argv[++i]), &v) || v == 0 || v > 100000) {
                fprintf(stderr, "03_client: --max-steps needs 1..100000\n");
                return EXIT_USAGE;
            }
            max_steps = (int) v;
        } else if (argv[i][0] == '-' && argv[i][1] == '-') {
            usage(stderr);
            return EXIT_USAGE;
        } else {
            url = argv[i];
        }
    }

    c.fd = -1;
    if (!target_parse(url, &c.t)) {
        fprintf(stderr, "03_client: cannot read that URL: %s\n", url);
        return EXIT_USAGE;
    }
    c.a = oe_arena_new(0, OE_SESSION_ARENA_MAX);
    if (c.a == NULL) {
        fprintf(stderr, "03_client: out of memory\n");
        return EXIT_FAIL;
    }
    if (c.t.tls) {
        /* Refused BY NAME, before a socket is opened — the same two schemes
         * oe_agent and oe_probe refuse, for the same reason: this program speaks
         * plaintext only. See docs/PACKAGING.md section 5 for the proxy recipe. */
        wu = ws_url(c.a, oe_str_cstr(url));
        fprintf(stderr, "03_client: no TLS. %s derives to %.*s, a wss:// URL this\n"
                        "           program cannot dial; put a local proxy in front.\n",
                url, (int) wu.n, wu.p);
        oe_arena_free(c.a);
        return EXIT_USAGE;
    }

    wu = ws_url(c.a, oe_str_cstr(url));
    printf("03_client — the OpenEnv client, hand-written, wire/ only.\n");
    printf("  target   %s\n", url);
    printf("  ws url   %.*s   (MUST 8.B.1: http->ws, /ws, no query)\n", (int) wu.n, wu.p);
    printf("  action   %s\n", action);

    /* MUST 8.B.2: /health before /ws. */
    if (!health_ok(&c)) {
        fprintf(stderr, "03_client: %s did not answer GET /health with 200\n", url);
        status = EXIT_FAIL;
    } else if (!run_episode(&c, oe_str_cstr(action), max_steps, want_state)) {
        status = EXIT_FAIL;
    }

    oe_arena_free(c.a);
    return status;
}
