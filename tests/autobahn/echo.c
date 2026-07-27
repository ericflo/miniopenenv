/* echo.c — the subject the Autobahn|Testsuite tests. Not protocol; see
 * docs/FUZZING.md.
 *
 * WHY THIS PROGRAM EXISTS AND `envs/counter` DOES NOT SERVE.
 *   Autobahn tests RFC 6455 and nothing else, and it tests it by ECHOING: case
 *   1.1.1 sends a text message and asserts the same bytes come back. The `/ws`
 *   route of a real OpenEnv server does not echo — it parses the payload as an
 *   envelope and answers with an observation — so pointing the fuzzingclient at
 *   it would measure the protocol layer through a suite that knows nothing
 *   about it, and every payload comparison would fail for a reason that is not
 *   a defect.
 *
 *   The layer Autobahn is about is src/wire/ws.c, and this file is that layer
 *   with a socket and nothing else in between: no route table, no JSON, no
 *   environment, no session. Every uWebSockets-shaped project ships exactly
 *   this program for exactly this reason, and saying so is better than
 *   pretending the suite ran against something it did not.
 *
 * WHAT IT INHERITS, AND THEREFORE WHAT AUTOBAHN WILL REFUSE.
 *   The reader is constructed in the SERVER role, so it enforces the server's
 *   caps from wire/limits.h: OE_WS_MAX_FRAME (256 KiB) and
 *   OE_WS_MAX_MESSAGE_SERVER (1 MiB). Autobahn's 9.x cases go to 16 MiB, and
 *   the ones above those numbers get close 1009 rather than an echo. That is
 *   the cap working, it is recorded case by case in
 *   tests/autobahn/expected.txt, and it is not hidden.
 *
 * ONE CONNECTION AT A TIME, ON PURPOSE. The fuzzingclient opens one, runs one
 * case, and closes it. A poll loop here would be forty lines of machinery in
 * service of a workload that is strictly sequential.
 */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE 1
#endif

#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/err.h"
#include "wire/http.h"
#include "wire/limits.h"
#include "wire/net.h"
#include "wire/str.h"
#include "wire/ws.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The read window. A frame whose header declares more than OE_WS_MAX_FRAME is
 * refused from its header alone, so the payload of a refused frame never has to
 * fit here — which is what makes a 16 MiB case cost fourteen bytes. */
#define IN_CAP (OE_WS_MAX_FRAME + 16u)

static unsigned char in[IN_CAP];

/* Everything queued for the peer, drained after every read. `out` is the
 * buffer oe_ws_read writes pongs, close echoes and refusals into, so flushing
 * it is not an optimisation — it is how the closing handshake completes. */
static oe_err flush(int fd, oe_buf *out)
{
    oe_str s = oe_buf_str(out);
    oe_err e;

    if (!oe_buf_ok(out)) {
        return OE_ENOMEM;
    }
    if (s.n == 0) {
        return OE_OK;
    }
    e = oe_net_write_all(fd, s.p, s.n, 10000);
    oe_buf_clear(out);
    return e;
}

/* CLOSE, WITHOUT TURNING OUR GOODBYE INTO A RESET.
 *
 * close() on a socket whose receive queue still holds unread bytes sends a TCP
 * RST rather than a FIN, and a RST discards whatever was still in flight —
 * including the Close frame we just wrote. Autobahn 9.2.3 is exactly that
 * shape: it streams a megabyte, our 256 KiB frame cap refuses it, we answer
 * 1009 and hang up while three quarters of the megabyte are still in the
 * kernel's queue, and the client reported a dropped connection instead of the
 * close code it had been sent.
 *
 * SO THE QUEUE IS DRAINED, AND THE SHAPE OF THE DRAIN IS THE WHOLE LESSON.
 * The obvious spelling — read with a one-second timeout until EOF — cost 7m43s
 * and turned 207 clean closes into `FAILED BY CLIENT`, because after a normal
 * closing handshake the peer is waiting for US to hang up and a blocking read
 * is both sides waiting. This one reads only what is ALREADY THERE: it stops
 * after two consecutive reads that would have blocked, so a connection with
 * nothing pending costs two milliseconds and one with a megabyte pending costs
 * the time to read a megabyte. Both bounded by OE_CONN_LINGER_MS, which is the
 * same bound and the same argument as `start_closing` in src/server/conn.c. */
static void linger_close(int fd)
{
    unsigned char sink[4096];
    int64_t       deadline = oe_net_now_ms() + OE_CONN_LINGER_MS;
    int           idle     = 0;

    while (idle < 2 && oe_net_now_ms() < deadline) {
        size_t got = 0;
        oe_err e   = oe_net_read(fd, sink, sizeof sink, &got);

        if (e == OE_OK) {
            idle = 0;
            continue;
        }
        if (e != OE_EAGAIN) {
            break; /* EOF, or the socket is gone: there is nothing to drain */
        }
        idle++;
        (void) oe_net_sleep_ms(1);
    }
    oe_net_close(fd);
}

/* The handshake. Read until the head is complete, parse it, check it is an
 * upgrade, answer 101 — and hand back how many bytes of `in` were the request,
 * because anything past the blank line is already frame data. */
static oe_err handshake(int fd, oe_arena *a, size_t *have, size_t *head_len)
{
    oe_http_req        req;
    oe_buf            *out  = oe_buf_new(a);
    oe_str             key  = oe_str_empty();
    size_t             seen = 0;
    size_t             len  = 0;
    int                status = 0;
    oe_http_head_state hs;
    oe_err             e;

    if (out == NULL) {
        return OE_ENOMEM;
    }
    for (;;) {
        size_t got = 0;

        hs = oe_http_head_scan((const char *) in, *have, &seen, &len);
        if (hs == OE_HTTP_HEAD_COMPLETE) {
            break;
        }
        if (hs == OE_HTTP_HEAD_TOO_LONG || *have == sizeof in) {
            return OE_ETOOBIG;
        }
        e = oe_net_read_some(fd, in + *have, sizeof in - *have, 10000, &got);
        if (e != OE_OK) {
            return e;
        }
        *have += got;
    }

    e = oe_http_parse((const char *) in, *have, &req, &status);
    if (e != OE_OK) {
        return e;
    }
    e = oe_ws_server_check(&req, &key, &status);
    if (e != OE_OK) {
        oe_ws_server_write_refusal(out, status);
        (void) flush(fd, out);
        return e;
    }
    oe_ws_server_write_accept(out, key);
    *head_len = req.head_len;
    return flush(fd, out);
}

/* One connection, from the upgrade to the close.
 *
 * THE TWO BUFFERS LIVE ON THIS STACK AND THEIR BYTES LIVE IN THE ARENA, which
 * is what makes the recycle below possible: an arena cannot release one
 * allocation, so a connection that echoes a thousand messages abandons a
 * thousand grown buffers and hits its budget. Between messages — and only
 * between them, when nothing points into the arena any more — it is reset and
 * the two handles are re-pointed at the fresh space. Autobahn cases 9.7 to 9.9
 * send a thousand messages down one socket and are the reason this is here. */
static void serve_one(int fd)
{
    oe_arena    *a = oe_arena_new(0, OE_CONN_MSG_MAX);
    oe_buf       msg;
    oe_buf       out;
    oe_ws_reader r;
    size_t       have     = 0;
    size_t       at       = 0;
    size_t       head_len = 0;

    if (a == NULL) {
        oe_net_close(fd);
        return;
    }
    if (handshake(fd, a, &have, &head_len) != OE_OK) {
        oe_arena_free(a);
        linger_close(fd);
        return;
    }
    oe_arena_reset(a); /* the handshake's buffer is spent */
    oe_buf_init(&msg, a);
    oe_buf_init(&out, a);
    at = head_len;
    have -= head_len;
    oe_ws_reader_init(&r, OE_WS_SERVER, &msg, &out);

    for (;;) {
        oe_ws_msg ev;
        size_t    used = 0;
        oe_err    e;

        memset(&ev, 0, sizeof ev);
        e = oe_ws_read(&r, (const char *) in + at, have, &ev, &used);
        at += used;
        have -= used;

        if (e == OE_EAGAIN) {
            size_t got = 0;

            /* Compacting is what makes a 256 KiB frame arriving in 1 KiB reads
             * fit in a 256 KiB window. The reader's slices die at the next
             * call, so there is nothing pointing into the bytes being moved —
             * that is the contract oe_ws_read's banner states, used here rather
             * than described. */
            if (at > 0) {
                memmove(in, in + at, have);
                at = 0;
            }
            if (have == sizeof in) {
                break; /* a frame that cannot fit, that the cap did not refuse */
            }
            if (oe_net_read_some(fd, in + have, sizeof in - have, 20000, &got)
                != OE_OK) {
                break;
            }
            have += got;
            continue;
        }

        /* THE ECHO, and the whole of what Autobahn measures: the same opcode,
         * one frame, unfragmented, with the payload as reassembled. Everything
         * else on this list — the pong, the close echo, the 1002 for a broken
         * frame — oe_ws_read has already written into `out`. */
        if (e == OE_OK && (ev.kind == OE_WS_EV_TEXT || ev.kind == OE_WS_EV_BINARY)) {
            oe_ws_opcode op = (ev.kind == OE_WS_EV_TEXT) ? OE_WS_OP_TEXT
                                                         : OE_WS_OP_BIN;

            if (oe_ws_send(&out, OE_WS_SERVER, op, true, ev.payload) != OE_OK) {
                break;
            }
        }
        if (flush(fd, &out) != OE_OK) {
            break;
        }
        if (e != OE_OK) {
            break; /* including OE_EOF: the peer said goodbye and we answered */
        }
        /* The recycle. Only between messages, and only when the peer is owed
         * nothing: at that instant every slice the reader handed out is already
         * on the wire and the arena holds nothing anybody can still read. */
        if (!r.in_message && oe_buf_len(&out) == 0
            && oe_arena_used(a) > OE_CONN_MSG_KEEP) {
            oe_arena_reset(a);
            oe_buf_init(&msg, a);
            oe_buf_init(&out, a);
        }
    }
    (void) flush(fd, &out);
    oe_arena_free(a);
    linger_close(fd);
}

int main(int argc, char **argv)
{
    const char *host = "127.0.0.1";
    long        port = 9101;
    int         listen_fd = -1;
    uint16_t    bound = 0;
    oe_err      e;

    if (argc > 1) {
        port = strtol(argv[1], NULL, 10);
    }
    if (argc > 2) {
        host = argv[2];
    }
    /* Checked rather than cast, because `(uint16_t) 65537` is 1 and a harness
     * that silently listened on the wrong port would look like a suite that
     * could not reach the server. 0 is legal and means "any free port", which
     * is what the line below prints. */
    if (port < 0 || port > 65535) {
        (void) fprintf(stderr, "ws_echo: port %ld is not a port\n", port);
        return 2;
    }
    e = oe_net_listen(host, (uint16_t) port, 0, &listen_fd);
    if (e != OE_OK) {
        (void) fprintf(stderr, "ws_echo: cannot listen on %s:%ld (%s)\n", host,
                       port, oe_err_name(e));
        return 1;
    }
    (void) oe_net_local_port(listen_fd, &bound);
    /* On one line and flushed, because the harness reads this to learn the port
     * and will otherwise wait for a buffer that never fills. */
    (void) printf("ws_echo listening %s:%u\n", host, (unsigned) bound);
    (void) fflush(stdout);

    for (;;) {
        oe_pollfd p;
        int       ready = 0;
        int       fd    = -1;

        p.fd      = listen_fd;
        p.events  = OE_POLL_IN;
        p.revents = 0;
        if (oe_net_poll(&p, 1, 1000, &ready) != OE_OK) {
            break;
        }
        if (ready == 0) {
            continue;
        }
        e = oe_net_accept(listen_fd, NULL, &fd, NULL);
        if (e == OE_EAGAIN) {
            continue;
        }
        if (e != OE_OK) {
            break;
        }
        serve_one(fd);
    }
    oe_net_close(listen_fd);
    return 0;
}
