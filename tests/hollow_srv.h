/* hollow_srv.h — a server that scores 6/6 and cannot run an episode. Not
 * protocol; see docs/TOUR.md.
 *
 * WHAT THIS IS. Six canned HTTP responses and nothing else. `GET /health`,
 * `/metadata`, `/schema`, `/openapi.json` and `POST /mcp` answer exactly what
 * the reference validator's six criteria read — a healthy status, a name and a
 * description, three schema dicts, an OpenAPI `info.version` and a simulation
 * `paths` set, a `"jsonrpc":"2.0"` envelope — so `openenv validate --url` blesses
 * it six-for-six. Every other path, INCLUDING `/ws`, is a 404. There is no
 * WebSocket handler, no session table, no environment: the transport an OpenEnv
 * episode lives on does not exist here.
 *
 * WHAT IT IS FOR. t_conform.c states in capital letters that 6/6 is a
 * NECESSARY-not-SUFFICIENT bar — "a server can score 6/6 and be incapable of
 * running a single episode." This file is that sentence made executable. Point
 * the validator's own six criteria at it (tests/t_hollow.c reimplements them from
 * `_validation.py`, exactly as t_conform does) and it passes all six; ask it for
 * one episode and the /ws handshake gets a 404 where a 101 was required. The
 * instrument being demonstrated is the validator, and the claim is about what a
 * green check does and does not prove — not about the tool, which is doing
 * precisely what it says it does, and not about anyone who ships it.
 *
 * WHY IT IS UN-COPYABLE, and why it is a header under tests/ rather than a
 * program in envs/. A file in envs/ is an example a reader is invited to fork.
 * This is the opposite of an example: it is the shape a server must NOT have,
 * kept next to the test that proves it. It owns no `oe_env`, links no
 * `src/server/`, and answers with string literals a real server computes. Copy
 * envs/counter.c for a server; read this only to see what 6/6 leaves unmeasured.
 *
 * HOW IT SERVES. A bounded accept loop over the library's own socket surface
 * (oe_net_*, oe_http_head_scan), one connection at a time, half-closing and
 * draining exactly as src/server/conn.c does so a `Connection: close` client
 * frames each answer by EOF. It allocates nothing: every buffer is on the stack,
 * so the allocator-confinement rule sees no new call site.
 */
#ifndef OE_TESTS_HOLLOW_SRV_H
#define OE_TESTS_HOLLOW_SRV_H

#include "cov.h"
#include "wire/http.h"
#include "wire/net.h"
#include "wire/str.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define OE_HOLLOW_BUF_CAP    ((size_t) 8192)
#define OE_HOLLOW_TIMEOUT_MS 2000
#define OE_HOLLOW_MAX_TICKS  300

/* THE SIX ANSWERS, each a JSON object a criterion reads one field of. The values
 * are the minimum each criterion accepts, no more: `/health` is the exact
 * `{"status":"healthy"}` (validate reads `.status`), `/metadata` carries the two
 * required strings, `/schema` the three required dicts, `/openapi.json` an
 * `info.version` string and a `paths` set that names /reset, /step and /state so
 * the mode criterion reads a consistent "simulation", and `/mcp` a `"2.0"`
 * envelope. A -32600 is a legal answer there: the criterion checks `jsonrpc`,
 * never the presence of a result (see t_conform.c conf_05). */
static const char OE_HOLLOW_HEALTH[]   = "{\"status\":\"healthy\"}";
static const char OE_HOLLOW_METADATA[] =
    "{\"name\":\"HollowEnvironment\","
    "\"description\":\"Six criteria, no episodes.\","
    "\"action_space\":{},\"observation_space\":{}}";
static const char OE_HOLLOW_SCHEMA[] =
    "{\"action\":{},\"observation\":{},\"state\":{}}";
static const char OE_HOLLOW_OPENAPI[] =
    "{\"openapi\":\"3.1.0\","
    "\"info\":{\"title\":\"HollowEnvironment\",\"version\":\"0.1.0\"},"
    "\"paths\":{\"/reset\":{},\"/step\":{},\"/state\":{},"
    "\"/health\":{},\"/metadata\":{},\"/schema\":{},\"/openapi.json\":{}}}";
static const char OE_HOLLOW_MCP[] =
    "{\"jsonrpc\":\"2.0\",\"id\":null,"
    "\"error\":{\"code\":-32600,\"message\":\"Invalid Request\"}}";
static const char OE_HOLLOW_NOT_FOUND[] = "{\"detail\":\"Not Found\"}";

/* Append a C string into `out` at `*n`, bounded by cap. */
static void hollow_put(char *out, size_t cap, size_t *n, const char *s)
{
    while (*s != '\0' && *n + 1 < cap) {
        out[(*n)++] = *s++;
    }
}

/* Append `v` in decimal — the one number in a response, the Content-Length, and
 * the reason this is not a single string literal. Written by hand because
 * sprintf is banned and an arena is not wanted for a stack buffer. */
static void hollow_put_uint(char *out, size_t cap, size_t *n, size_t v)
{
    char   d[24];
    size_t k = 0;

    do {
        d[k++] = (char) ('0' + (v % 10u));
        v /= 10u;
    } while (v > 0 && k < sizeof d);
    while (k > 0 && *n + 1 < cap) {
        out[(*n)++] = d[--k];
    }
}

/* Compose `HTTP/1.1 <status>` + the two headers a JSON body needs + the body,
 * and write it whole. `Connection: close` is what frames the answer by EOF, the
 * same contract every response in the corpus carries. */
static oe_err hollow_respond(int fd, const char *status, const char *body)
{
    char   out[OE_HOLLOW_BUF_CAP];
    size_t n    = 0;
    size_t blen = strlen(body);

    hollow_put(out, sizeof out, &n, "HTTP/1.1 ");
    hollow_put(out, sizeof out, &n, status);
    hollow_put(out, sizeof out, &n,
               "\r\nContent-Type: application/json\r\nContent-Length: ");
    hollow_put_uint(out, sizeof out, &n, blen);
    hollow_put(out, sizeof out, &n, "\r\nConnection: close\r\n\r\n");
    hollow_put(out, sizeof out, &n, body);

    return oe_net_write_all(fd, out, n, OE_HOLLOW_TIMEOUT_MS);
}

/* The first line's first two tokens: METHOD and PATH. Returns false if the head
 * is not even a request line, which a hollow server answers with a 404 like
 * anything else it does not understand. */
static bool hollow_request_line(oe_str head, oe_str *method, oe_str *path)
{
    oe_str line = head;
    oe_str rest = oe_str_empty();
    size_t at   = 0;

    if (oe_str_chr(head, '\n', &at)) {
        line = oe_str_of(head.p, at);
    }
    if (line.n > 0 && line.p[line.n - 1] == '\r') {
        line.n--;
    }
    if (!oe_str_split(line, ' ', method, &rest)) {
        return false;
    }
    if (!oe_str_split(rest, ' ', path, &rest)) {
        *path = rest; /* no HTTP-version token followed; the rest is the path */
    }
    return path->n > 0;
}

/* Route one request to one canned answer. Only GET of the four documents and
 * POST /mcp are known; everything else — a bad method, an unknown path, and
 * /ws, which has no handler at all — is the 404. That last one is the whole
 * point: /ws answering 404 is what a client's upgrade meets, and it is why no
 * episode can begin. */
static void hollow_route(int fd, oe_str method, oe_str path)
{
    bool get  = oe_str_eq(method, OE_STR("GET"));
    bool post = oe_str_eq(method, OE_STR("POST"));

    if (get && oe_str_eq(path, OE_STR("/health"))) {
        (void) hollow_respond(fd, "200 OK", OE_HOLLOW_HEALTH);
    } else if (get && oe_str_eq(path, OE_STR("/metadata"))) {
        (void) hollow_respond(fd, "200 OK", OE_HOLLOW_METADATA);
    } else if (get && oe_str_eq(path, OE_STR("/schema"))) {
        (void) hollow_respond(fd, "200 OK", OE_HOLLOW_SCHEMA);
    } else if (get && oe_str_eq(path, OE_STR("/openapi.json"))) {
        (void) hollow_respond(fd, "200 OK", OE_HOLLOW_OPENAPI);
    } else if (post && oe_str_eq(path, OE_STR("/mcp"))) {
        (void) hollow_respond(fd, "200 OK", OE_HOLLOW_MCP);
    } else {
        (void) hollow_respond(fd, "404 Not Found", OE_HOLLOW_NOT_FOUND);
    }
}

/* One connection, start to finish. Read until the head is complete, answer,
 * then half-close and drain: closing a socket that still has the request body in
 * its receive queue sends an RST that can eat the answer, which is the exact bug
 * src/server/conn.c's half-close-then-drain avoids. */
static void hollow_serve_conn(int fd)
{
    char               in[OE_HOLLOW_BUF_CAP];
    size_t             have    = 0;
    size_t             scanned = 0;
    size_t             hlen    = 0;
    oe_http_head_state st      = OE_HTTP_HEAD_INCOMPLETE;
    oe_str             method  = oe_str_empty();
    oe_str             path    = oe_str_empty();

    for (;;) {
        size_t got = 0;
        oe_err e;

        st = oe_http_head_scan(in, have, &scanned, &hlen);
        if (st != OE_HTTP_HEAD_INCOMPLETE || have >= sizeof in) {
            break;
        }
        e = oe_net_read_some(fd, in + have, sizeof in - have,
                             OE_HOLLOW_TIMEOUT_MS, &got);
        have += got;
        if (e != OE_OK) {
            break; /* EOF or error: answer with what we have, or not at all */
        }
    }

    if (st == OE_HTTP_HEAD_COMPLETE
        && hollow_request_line(oe_str_of(in, hlen), &method, &path)) {
        hollow_route(fd, method, path);
    }

    (void) oe_net_shutdown_write(fd);
    for (;;) {
        char   scratch[512];
        size_t got = 0;

        if (oe_net_read_some(fd, scratch, sizeof scratch, 200, &got) != OE_OK) {
            break;
        }
    }
    oe_net_close(fd);
}

/* The child's whole life: bind, then a bounded accept loop. Bounded so a parent
 * that dies without killing us does not leave a server behind — the same 300
 * ticks t_conform's real server uses, for the same reason. */
static int oe_hollow_serve(uint16_t port)
{
    int lfd   = -1;
    int ticks = 0;

    if (oe_net_listen("127.0.0.1", port, 16, &lfd) != OE_OK) {
        oe_cov_flush_exit(70);
    }
    oe_cov_child_arm(); /* coverage build only: let SIGTERM end the loop */

    for (ticks = 0; ticks < OE_HOLLOW_MAX_TICKS; ticks++) {
        oe_pollfd pfd;
        int       ready = 0;
        int       cfd   = -1;
        bool      backoff;

        if (oe_cov_stop_requested()) {
            break;
        }
        pfd.fd      = lfd;
        pfd.events  = OE_POLL_IN;
        pfd.revents = 0;
        if (oe_net_poll(&pfd, 1, 100, &ready) != OE_OK) {
            continue;
        }
        if (ready == 0) {
            continue;
        }
        if (oe_net_accept(lfd, NULL, &cfd, &backoff) != OE_OK) {
            continue;
        }
        hollow_serve_conn(cfd);
    }

    oe_net_close(lfd);
    oe_cov_flush_exit(0);
    return 0; /* not reached; oe_cov_flush_exit calls _exit */
}

#endif /* OE_TESTS_HOLLOW_SRV_H */
