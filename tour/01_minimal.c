/* 01_minimal.c — READ:2 — the OpenEnv protocol, hand-written, in one program: the C twin
 * of a 109-line Python server that lives in the reference implementation, not
 * here. Same order, same behaviour: GET /health and WS /ws with
 * reset/step/state/close, every byte of it a string literal below.
 *
 * THE PYTHON TWIN. Nothing of the reference implementation is copied into this
 * repository — that is the point of writing it in C. To read the two side by
 * side, fetch the original:
 *
 *     git clone https://github.com/huggingface/OpenEnv
 *     $EDITOR OpenEnv/tests/test_core/aca_integration_server.py
 *
 *     upstream  tests/test_core/aca_integration_server.py
 *     revision  60ecc7b7d6ecf830448aa9fbf330e3c7cecbc542   (2026-07-23)
 *     shape     109 lines total; 78 of protocol; 0 of socket
 *
 * That file matters because its own docstring says it "implements exactly what
 * GenericEnvClient (simulation mode) needs" — and it is enough for the genuine
 * upstream client to complete a full episode. It is the reference project's own
 * admission of how small the protocol is.
 *
 * READ THE COUNT BEFORE YOU READ THE CODE. This file is two programs with a
 * fence between them, and `make lines` measures both halves rather than asking
 * you to believe a paragraph (statements only — comments and blank lines are
 * excluded on both sides, because comment density is not the comparison):
 *
 *     THE PROTOCOL    64 lines   between the two ==== fences below
 *     the socket     177 lines   everything after the second fence
 *     neither         13 lines   the twelve #includes and one #define above
 *                                the first fence, which belong to both halves
 *                                and are counted in neither
 *
 * The Python twin is 78 lines of protocol and ZERO lines of socket, because
 * uvicorn is its other 177. So the comparison is 64 against 78 — which is the
 * sharpest fact this project has, and it is invisible if you compare 466 lines
 * of C against 109 lines of Python and conclude that C is verbose. Those two
 * are the real whole-file counts (`wc -l` on this file, and the figure at the
 * top of this banner), and they are the numbers a reader would reach for.
 * Run `make lines` and see the split instead.
 *
 * BE PRECISE ABOUT WHAT IS AND IS NOT LIKE-FOR-LIKE. The Python's counted range
 * includes its `from fastapi import ...` line; this file's thirteen include
 * lines are in neither region. Counted symmetrically the two are near enough a
 * dead heat, and the surviving claim is the one worth having: the protocol is
 * tiny in BOTH languages, and everything else is plumbing somebody wrote once.
 *
 * It uses src/wire/ — sockets, HTTP, RFC 6455, JSON parsing — and NOTHING from
 * src/proto/. So when the genuine Python EnvClient completes an episode against
 * it, what is proved is that THE PROTOCOL is small, not that our SDK is good.
 *
 * THIS IS NOT HARDENED. It validates no message, checks no envelope, and serves
 * ONE CONNECTION AT A TIME — the real limitation, and the reason a second peer
 * waits. Its only two limits are its own: a 64 KiB input buffer (IN_CAP, below)
 * and a one-second linger on close; it does bound the wait for a request with
 * OE_HANDSHAKE_TIMEOUT_MS, so a silent peer cannot hold it forever. Every other
 * refusal it makes, wire/ makes on its behalf. Do not expose it. It binds
 * 127.0.0.1; the library binds 0.0.0.0, because that is the container contract
 * and this is not the library.
 *
 * NEXT ON THE TOUR is include/openenv/openenv.h, step 3 — every file here
 * carries its step number in its first line so the in-tree path and
 * docs/TOUR.md cannot disagree, and this one is step 2.
 *
 * LATER: tour/02_conformant.c (step 8) is THIS EXACT ENVIRONMENT written with
 * the library — 77 statements, no socket half at all, sixteen routes, eight
 * concurrent sessions, and the same five server frames byte for byte. Its
 * banner carries the diff that proves the last of those. Six stops come first,
 * and two of them — src/proto/types.h and src/proto/encode.c — are where the
 * bytes this file hand-writes are actually specified. */

#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/http.h"
#include "wire/json.h"
#include "wire/limits.h"
#include "wire/net.h"
#include "wire/str.h"
#include "wire/ws.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* One buffer, because one connection at a time. A frame larger than this stalls
 * the program; the library grows and refuses at OE_WS_MAX_FRAME instead, which
 * is most of the difference between a demo and a server. */
#define IN_CAP ((size_t) 65536)

/* ==================== THE PROTOCOL BEGINS ====================================
 * Everything from here to the closing fence is OpenEnv and nothing else: no
 * socket, no buffer management, no HTTP framing. `make lines` counts exactly
 * this region, and the README prints exactly this region beside the Python.
 * ========================================================================== */

/* THE ENVIRONMENT, ENTIRE. It is the counter of interop/probe_env.py, whose
 * captured traffic is tests/fixtures/reference-corpus.json: the action's
 * `amount` accumulates, the episode is done at three, the reward is the total
 * as a float. Two globals, because there is one session. */
static int64_t g_total;
static int64_t g_steps;

/* --- the four replies ----------------------------------------------------------
 * Bytes, because they are short enough to be bytes, and that is the whole
 * lesson of this file. Diff them against the `response` fields of case
 * "ws: happy path + close" in the corpus: same keys, same order, same spacing.
 * The reference produces them through pydantic; we produce them by typing them.
 *
 * The reference puts CPython's decoder message in the INVALID_JSON one and the
 * offending type name in the UNKNOWN_TYPE one. Both would be the peer's bytes
 * going back out through a JSON string, and escaping those needs a writer —
 * which is precisely the file this program may not use. */
#define REPLY_RESET                                                            \
    "{\"type\":\"observation\",\"data\":{\"observation\":"                     \
    "{\"metadata\":{},\"total\":0,\"last_note\":\"reset\"},"                   \
    "\"reward\":null,\"done\":false}}"
#define REPLY_INVALID_JSON                                                     \
    "{\"type\":\"error\",\"data\":{\"message\":\"Invalid JSON\","              \
    "\"code\":\"INVALID_JSON\"}}"
#define REPLY_UNKNOWN_TYPE                                                     \
    "{\"type\":\"error\",\"data\":{\"message\":\"Unknown message type\","      \
    "\"code\":\"UNKNOWN_TYPE\"}}"

/* `metadata` appears twice, once inside the observation and once beside it, and
 * `reward` is a float even when the number is whole — `2` and `2.0` are two
 * different documents. Both facts are the reference's. `last_note` is a
 * constant here and an echo of the action's note there, for the escaping reason
 * above: literals get you an episode, and the first field you echo gets you
 * src/wire/json_write.c. */
static void reply_step(oe_buf *b)
{
    oe_buf_put_cstr(b, "{\"type\":\"observation\",\"data\":{\"observation\":"
                       "{\"metadata\":{\"steps\":");
    oe_buf_put_i64(b, g_steps);
    oe_buf_put_cstr(b, "},\"total\":");
    oe_buf_put_i64(b, g_total);
    oe_buf_put_cstr(b, ",\"last_note\":\"step\"},\"reward\":");
    oe_buf_put_i64(b, g_total);
    oe_buf_put_cstr(b, ".0,\"done\":");
    oe_buf_put_cstr(b, g_total >= 3 ? "true" : "false");
    oe_buf_put_cstr(b, ",\"metadata\":{\"steps\":");
    oe_buf_put_i64(b, g_steps);
    oe_buf_put_cstr(b, "}}}");
}

/* Unlike GET /state, which the reference truncates to the two base fields, the
 * WebSocket dumps the whole state object, subclass fields included. */
static void reply_state(oe_buf *b)
{
    oe_buf_put_cstr(b, "{\"type\":\"state\",\"data\":"
                       "{\"episode_id\":\"ep-fixed\",\"step_count\":");
    oe_buf_put_i64(b, g_steps);
    oe_buf_put_cstr(b, ",\"total\":");
    oe_buf_put_i64(b, g_total);
    oe_buf_put_cstr(b, "}}");
}

/* --- one message in, one message out -------------------------------------------
 * The whole of WS /ws, and the counterpart of the `if mtype == ...` chain in the
 * Python. Strict lock-step: one reply per request, no correlation ids, no
 * server-initiated pushes. False means `close`, the one message answered with
 * silence rather than a frame. */
static bool on_message(oe_arena *a, oe_str text, oe_buf *reply)
{
    const oe_json *root = oe_json_parse(a, text.p, text.n, NULL);
    oe_str         type = oe_str_empty();

    /* The parse failure is answered FIRST, before anything reads `root` — which
     * is what `json.loads` raising before `msg.get("type")` runs does in the
     * Python, and what a C reader expects to see. (Every accessor in wire/json.h
     * does in fact tolerate a NULL value, so the other order would also work;
     * it would just look exactly like the archetypal C bug, in the one function
     * more people will read than any other in this repository.) */
    if (root == NULL) {
        oe_buf_put_cstr(reply, REPLY_INVALID_JSON);
        return true;
    }
    (void) oe_json_str(oe_json_get(root, OE_STR("type")), &type);

    if (oe_str_eq(type, OE_STR("reset"))) {
        /* `data` carries reset kwargs. This environment has none, and ignoring
         * them is conformant: the reference filters them against reset()'s
         * signature and silently drops whatever does not fit. */
        g_total = 0;
        g_steps = 0;
        oe_buf_put_cstr(reply, REPLY_RESET);
    } else if (oe_str_eq(type, OE_STR("step"))) {
        /* The action is the bare `data` object — NOT wrapped under "action" the
         * way POST /step wraps it. That asymmetry is real, and it is the thing
         * a hand-written client gets wrong first.
         * SAFETY, and read the second half of it: `amount` is the peer's number
         * and signed overflow is undefined behaviour, so the ADDEND is clamped.
         * That bounds one addition. What has to be bounded is the ACCUMULATOR:
         * `g_total` still grows without limit, so the clamp moved the overflow
         * about 9.2e12 steps away rather than removing it. The clamp is not the
         * technique — bounding the running total is, and tour/02_conformant.c
         * is this same environment doing exactly that in a four-line saturating
         * add. The library does NOT do it for you: the field table it publishes
         * carries a type and not a bound, so `{"amount": 9223372036854775807}`
         * is a perfectly valid action there too and the accumulator stays the
         * author's problem. */
        const oe_json *data = oe_json_get(root, OE_STR("data"));
        int64_t        amt  = oe_json_int(oe_json_get(data, OE_STR("amount")), 1);

        g_total += (amt > 1000000) ? 1000000 : (amt < -1000000) ? -1000000 : amt;
        g_steps += 1;
        reply_step(reply);
    } else if (oe_str_eq(type, OE_STR("state"))) {
        reply_state(reply);
    } else if (oe_str_eq(type, OE_STR("close"))) {
        return false;
    } else {
        oe_buf_put_cstr(reply, REPLY_UNKNOWN_TYPE);
    }
    return true;
}

/* ==================== END OF THE PROTOCOL ====================================
 * 64 statements above this fence, and 177 below it. Everything below is the
 * accept loop, the partial reads, the buffer compaction and the closing
 * handshake that uvicorn performs for the Python twin — it is the price of
 * having no framework, and it is not OpenEnv. If you came here to learn the
 * protocol you are finished; if you came to learn what a protocol costs when
 * nobody is hiding the socket from you, keep reading.
 * ========================================================================== */

static oe_err send_all(int fd, oe_str s)
{
    return oe_net_write_all(fd, s.p, s.n, -1);
}

/* More bytes into in[*have]. False means the peer is gone, the buffer is full,
 * or nothing arrived in OE_HANDSHAKE_TIMEOUT_MS — and all three mean this
 * connection is over. The timeout costs one argument and is the difference
 * between "serves one connection at a time" and "any peer that opens a socket
 * and says nothing wedges the whole program", which is what -1 here bought:
 * verified, a legitimate GET /health could not be answered at all while one
 * silent connection was held open. */
static bool refill(int fd, char *in, size_t *have)
{
    size_t got = 0;

    if (*have == IN_CAP
        || oe_net_read_some(fd, in + *have, IN_CAP - *have,
                            OE_HANDSHAKE_TIMEOUT_MS, &got)
               != OE_OK) {
        return false;
    }
    *have += got;
    return true;
}

static void respond(int fd, oe_arena *a, int status, oe_str body)
{
    oe_http_res res;
    oe_buf      out;

    oe_buf_init(&out, a);
    oe_http_res_json(&res, status, body);
    oe_http_res_write(&out, &res, OE_HTTP_M_GET);
    if (oe_buf_ok(&out)) {
        (void) send_all(fd, oe_buf_str(&out));
    }
}

/* `{"detail":"<reason>"}`, which is what Starlette answers with. The reason
 * phrase is ours, so it is the one peer-facing string here needing no escape. */
static oe_str detail(oe_arena *a, int status)
{
    oe_buf b;

    oe_buf_init(&b, a);
    oe_buf_put_cstr(&b, "{\"detail\":\"");
    oe_buf_put_cstr(&b, oe_http_reason(status));
    oe_buf_put_cstr(&b, "\"}");
    return oe_buf_str(&b);
}

/* The frame loop. `in` holds the `have` bytes that arrived after the handshake;
 * it lives outside the arena because the arena is reset at every message and
 * these bytes must outlive that. */
static void serve_ws(int fd, oe_arena *a, char *in, size_t have)
{
    for (;;) {
        oe_buf       msg, out, reply;
        oe_ws_reader r;
        oe_ws_msg    ev;
        oe_err       e    = OE_OK;
        size_t       sink = 0;

        oe_arena_reset(a);
        oe_buf_init(&msg, a);
        oe_buf_init(&out, a);
        oe_ws_reader_init(&r, OE_WS_SERVER, &msg, &out);
        memset(&ev, 0, sizeof ev);

        /* Until one whole MESSAGE is here, which is not one frame: a message can
         * arrive as several, and oe_ws_read answers OE_WS_EV_NONE until the last
         * of them lands. A Ping may arrive BETWEEN two of those fragments, so
         * answering one must not end the message being assembled — which is why
         * the reader is initialised outside this loop and Ping does not leave
         * it. */
        for (;;) {
            size_t used = 0;

            e = oe_ws_read(&r, in, have, &ev, &used);
            memmove(in, in + used, have - used);
            have -= used;

            /* Everything RFC 6455 obliges us to say back, already written by the
             * reader: the Pong for a Ping, the echo of a Close, and the Close
             * that carries a framing error. Saying it is all there is to do. */
            if (oe_buf_ok(&out) && oe_buf_len(&out) > 0) {
                if (send_all(fd, oe_buf_str(&out)) != OE_OK) {
                    return;
                }
                oe_buf_clear(&out);
            }
            if (e == OE_EAGAIN) {
                if (!refill(fd, in, &have)) {
                    return;
                }
                continue;
            }
            if (e != OE_OK) {
                return;
            }
            if (ev.kind != OE_WS_EV_NONE && ev.kind != OE_WS_EV_PING
                && ev.kind != OE_WS_EV_PONG) {
                break;
            }
        }
        if (ev.kind != OE_WS_EV_TEXT) {
            return; /* a Close, or binary, which is not this protocol */
        }

        oe_buf_init(&reply, a);
        oe_buf_clear(&out);
        if (!on_message(a, ev.payload, &reply)) {
            /* A `close` message gets no reply frame: the reference breaks its
             * loop and sends Close 1000 with an empty reason. Then we wait for
             * the peer's Close, because dropping a socket with bytes still
             * arriving sends a reset and the peer loses its own goodbye. */
            (void) oe_ws_send_close(&out, OE_WS_SERVER, OE_WS_CLOSE_NORMAL,
                                    oe_str_empty());
            (void) send_all(fd, oe_buf_str(&out));
            (void) oe_net_read_some(fd, in, IN_CAP, 1000, &sink);
            return;
        }
        (void) oe_ws_send(&out, OE_WS_SERVER, OE_WS_OP_TEXT, true, oe_buf_str(&reply));
        if (!oe_buf_ok(&out) || send_all(fd, oe_buf_str(&out)) != OE_OK) {
            return;
        }
    }
}

/* One connection: read the request head, then either answer it or stop speaking
 * HTTP. There is no keep-alive here, and none in the library either. */
static void serve(int fd, oe_arena *a, char *in)
{
    oe_http_req req;
    oe_buf      out;
    oe_str      key      = oe_str_empty();
    size_t      have     = 0;
    size_t      head_len = 0;
    size_t      scanned  = 0;
    int         status   = 0;

    oe_arena_reset(a);
    /* `scanned` is why this loop is linear in the bytes received rather than
     * quadratic. Without it every read rescans the whole buffer from byte 0, and
     * the peer chooses how many bytes each read returns — one byte at a time for
     * 32 KiB is 250x more comparisons than bytes. See wire/http.h. */
    while (oe_http_head_scan(in, have, &scanned, &head_len)
           == OE_HTTP_HEAD_INCOMPLETE) {
        if (!refill(fd, in, &have)) {
            return;
        }
    }
    if (oe_http_parse(in, have, &req, &status) != OE_OK) {
        /* 400, 413, 414, 426, 431 or 501, decided by anti-smuggling rules this
         * file does not restate — they are all in wire/http.h. */
        respond(fd, a, status, detail(a, status));
        return;
    }
    /* The readiness contract: every container provider polls this and waits for
     * a 200 before it hands the address to a client. */
    if (req.method == OE_HTTP_M_GET && oe_str_eq(req.path, OE_STR("/health"))) {
        respond(fd, a, 200, OE_STR("{\"status\":\"healthy\"}"));
        return;
    }
    if (!oe_str_eq(req.path, OE_STR("/ws"))) {
        respond(fd, a, 404, detail(a, 404));
        return;
    }

    /* WHICH path upgrades is a routing decision and is decided here; whether the
     * request IS an upgrade is RFC 6455 and is decided in wire/. */
    oe_buf_init(&out, a);
    if (oe_ws_server_check(&req, &key, &status) != OE_OK) {
        oe_ws_server_write_refusal(&out, status);
    } else {
        oe_ws_server_write_accept(&out, key);
    }
    if (!oe_buf_ok(&out) || send_all(fd, oe_buf_str(&out)) != OE_OK || status != 101) {
        return;
    }
    /* Whatever the peer pipelined behind the upgrade is already frame bytes, and
     * `head_len` is the WHOLE request: oe_ws_server_check refuses a handshake
     * that declares any body at all, so there is nothing between the blank line
     * and the first frame byte. `req` and `key` point into these bytes and
     * neither is read again. */
    memmove(in, in + head_len, have - head_len);
    serve_ws(fd, a, in, have - head_len);
}

int main(int argc, char **argv)
{
    char      in[IN_CAP];
    oe_arena *a         = NULL;
    uint16_t  port      = 8000;
    int       listen_fd = -1;
    int       i;

    for (i = 1; i + 1 < argc; i++) {
        uint64_t v = 0;

        if (oe_str_eq(oe_str_cstr(argv[i]), OE_STR("--port"))
            && oe_parse_u64(oe_str_cstr(argv[i + 1]), &v) && v <= 65535) {
            port = (uint16_t) v;
        }
    }
    a = oe_arena_new(0, OE_SESSION_ARENA_MAX);
    if (a == NULL || oe_net_listen("127.0.0.1", port, 0, &listen_fd) != OE_OK) {
        fprintf(stderr, "01_minimal: cannot bind 127.0.0.1:%u\n", (unsigned) port);
        return 1;
    }
    printf("01_minimal — OpenEnv at http://127.0.0.1:%u\n", (unsigned) port);
    printf("  serves     GET /health, and WS /ws with reset/step/state/close\n");
    printf("  is         the whole protocol as string literals, in one file\n");
    printf("  is not     validated, concurrent, or hardened — ONE peer at a time\n");
    printf("  does       drop a peer that says nothing for %d ms\n",
           OE_HANDSHAKE_TIMEOUT_MS);
    printf("  do not expose it. Ctrl-C to stop.\n");
    fflush(stdout);

    for (;;) {
        oe_pollfd p;
        int       ready = 0;
        int       fd    = -1;

        p.fd      = listen_fd;
        p.events  = OE_POLL_IN;
        p.revents = 0;
        if (oe_net_poll(&p, 1, -1, &ready) != OE_OK) {
            break;
        }
        if (oe_net_accept(listen_fd, NULL, &fd, NULL) == OE_OK) {
            serve(fd, a, in);
            oe_net_close(fd);
        }
    }
    oe_net_close(listen_fd);
    oe_arena_free(a);
    return 0;
}
