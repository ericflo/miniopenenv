/* t_hollow.c — 6/6 proven necessary, proven not sufficient, by one server. Not
 * protocol; see docs/TOUR.md.
 *
 * WHAT THIS PROVES. t_conform.c makes a capital-letter claim: the six criteria of
 * `openenv validate --url` are a NECESSARY bar and not a SUFFICIENT one — "a
 * server can score 6/6 and be incapable of running a single episode." t_conform
 * shows the sufficient half positively, with a real server that does run
 * episodes. This file shows the gap directly: it stands up the server from
 * tests/hollow_srv.h — six canned HTTP answers and no WebSocket at all — points
 * the validator's own six criteria at it, watches all six pass, and then asks it
 * for one episode and watches the /ws handshake fail by name.
 *
 * THE TOOL IS THE VALIDATOR, and the six checks below are its `_validation.py`
 * reimplemented, criterion for criterion, exactly as t_conform.c's part 1 is —
 * same line citations, same "is a string" / "is a dict" shallowness. The point
 * is not that the validator is wrong: it is doing precisely what it documents.
 * The point is what a green six-for-six does and does not tell a reader, shown
 * with the reader's own instrument rather than argued in prose.
 *
 * WHY BY HAND, AND WHY A SKIP IS LOUD. Like t_conform, this speaks HTTP and the
 * WebSocket handshake without linking src/client/, so the harness and the thing
 * it grades cannot share a bug. If the fork or the port is unavailable every
 * check prints a loud SKIP: a conformance point that quietly passes because it
 * never ran is worse than none.
 */

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "hollow_srv.h"

#include "cov.h"
#include "t.h"
#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/http.h"
#include "wire/json.h"
#include "wire/net.h"
#include "wire/str.h"
#include "wire/ws.h"

#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define HOLLOW_TIMEOUT_MS 5000
#define HOLLOW_IN_CAP     ((size_t) 65536)

#define T_SLICE_IS(sl, want)                                                   \
    do {                                                                       \
        oe_str oe_t_s_ = (sl);                                                 \
        T_EQ_MEM(oe_t_s_.p, oe_t_s_.n, "" want, sizeof(want) - 1);             \
    } while (0)

/* =============================================================================
 * THE SERVER IN A CHILD PROCESS
 * ========================================================================== */

typedef struct {
    pid_t    pid;
    uint16_t port;
} hollow_srv;

static hollow_srv g_hollow;

/* Bind zero, ask which port that was, release it: the same port-picking dance
 * t_conform uses, with the same SO_REUSEADDR window. */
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

static bool srv_start(hollow_srv *s)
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
        /* The child is nothing but the hollow server; it never returns. */
        _exit(oe_hollow_serve(s->port));
    }
    return true;
}

static void srv_stop(hollow_srv *s)
{
    int status = 0;

    if (s->pid > 0) {
        (void) kill(s->pid, oe_cov_kill_sig());
        (void) waitpid(s->pid, &status, 0);
        s->pid = 0;
    }
}

/* =============================================================================
 * ONE HTTP EXCHANGE, BY HAND
 *
 * `requests.get(url)` and `requests.post(url, json={})`, minus the library
 * niceties. `Connection: close` frames each answer by EOF, which is what the
 * hollow server writes anyway.
 * ========================================================================== */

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

/* `json_body` NULL means GET; anything else is a POST of exactly those bytes. */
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
    in = oe_arena_alloc(a, HOLLOW_IN_CAP);
    if (!oe_buf_ok(&req) || in == NULL) {
        return OE_ENOMEM;
    }
    reqs = oe_buf_str(&req);

    e = oe_net_connect("127.0.0.1", port, HOLLOW_TIMEOUT_MS, &fd);
    if (e != OE_OK) {
        return e;
    }
    e = oe_net_write_all(fd, reqs.p, reqs.n, HOLLOW_TIMEOUT_MS);
    while (e == OE_OK && have < HOLLOW_IN_CAP) {
        size_t got = 0;

        e = oe_net_read_some(fd, in + have, HOLLOW_IN_CAP - have,
                             HOLLOW_TIMEOUT_MS, &got);
        have += got;
    }
    oe_net_close(fd);
    if (e != OE_EOF) {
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

static oe_arena *arena_new(void)
{
    oe_arena *a = oe_arena_new(0, (size_t) 1048576);

    T_TRUE(a != NULL);
    return a;
}

/* =============================================================================
 * THE SIX REQUIRED CRITERIA — `_validation.py`, reimplemented
 *
 * The same six t_conform.c runs, against the hollow server. Each is the
 * criterion's own predicate and nothing stricter: where t_conform adds a
 * byte-exact assertion beyond the criterion, this file does not, because the
 * whole subject here is what the criterion ALONE accepts.
 * ========================================================================== */

/* CONF_01 — openapi_version_available.  _validation.py:125-185. */
static void conf_01_openapi_version_available(void)
{
    oe_arena      *a    = arena_new();
    oe_json       *doc  = NULL;
    oe_str         body = oe_str_empty();
    const oe_json *info;

    T_EQ_INT(http_json(a, g_hollow.port, "/openapi.json", NULL, &doc, &body), 200);
    T_TRUE(oe_json_is_obj(doc));
    info = oe_json_get(doc, OE_STR("info"));
    T_TRUE(oe_json_is_obj(info));
    T_TRUE(oe_json_is_str(oe_json_get(info, OE_STR("version"))));

    oe_arena_free(a);
}

/* CONF_02 — health_endpoint.  _validation.py:190-229.  status == "healthy". */
static void conf_02_health_endpoint(void)
{
    oe_arena *a    = arena_new();
    oe_json  *doc  = NULL;
    oe_str    body = oe_str_empty();
    oe_str    st   = oe_str_empty();

    T_EQ_INT(http_json(a, g_hollow.port, "/health", NULL, &doc, &body), 200);
    T_TRUE(oe_json_is_obj(doc));
    T_TRUE(oe_json_str(oe_json_get(doc, OE_STR("status")), &st));
    T_SLICE_IS(st, "healthy");

    oe_arena_free(a);
}

/* CONF_03 — metadata_endpoint.  _validation.py:231-278.  name & description are
 * strings; the other four keys /metadata may carry are not required. */
static void conf_03_metadata_endpoint(void)
{
    oe_arena *a    = arena_new();
    oe_json  *doc  = NULL;
    oe_str    body = oe_str_empty();

    T_EQ_INT(http_json(a, g_hollow.port, "/metadata", NULL, &doc, &body), 200);
    T_TRUE(oe_json_is_obj(doc));
    T_TRUE(oe_json_is_str(oe_json_get(doc, OE_STR("name"))));
    T_TRUE(oe_json_is_str(oe_json_get(doc, OE_STR("description"))));

    oe_arena_free(a);
}

/* CONF_04 — schema_endpoint.  _validation.py:280-337.  action, observation and
 * state are each a dict; the criterion never looks inside. */
static void conf_04_schema_endpoint(void)
{
    oe_arena *a    = arena_new();
    oe_json  *doc  = NULL;
    oe_str    body = oe_str_empty();

    T_EQ_INT(http_json(a, g_hollow.port, "/schema", NULL, &doc, &body), 200);
    T_TRUE(oe_json_is_obj(doc));
    T_TRUE(oe_json_is_obj(oe_json_get(doc, OE_STR("action"))));
    T_TRUE(oe_json_is_obj(oe_json_get(doc, OE_STR("observation"))));
    T_TRUE(oe_json_is_obj(oe_json_get(doc, OE_STR("state"))));

    oe_arena_free(a);
}

/* CONF_05 — mcp_endpoint.  _validation.py:339-378.  POST {} and jsonrpc ==
 * "2.0". A -32600 satisfies it: the criterion checks the envelope, not a
 * result, which is why the hollow /mcp is allowed to be an error. */
static void conf_05_mcp_endpoint(void)
{
    oe_arena *a    = arena_new();
    oe_json  *doc  = NULL;
    oe_str    body = oe_str_empty();
    oe_str    jr   = oe_str_empty();

    T_EQ_INT(http_json(a, g_hollow.port, "/mcp", "{}", &doc, &body), 200);
    T_TRUE(oe_json_is_obj(doc));
    T_TRUE(oe_json_str(oe_json_get(doc, OE_STR("jsonrpc")), &jr));
    T_SLICE_IS(jr, "2.0");

    oe_arena_free(a);
}

/* CONF_06 — mode_endpoint_consistency.  _validation.py:380-418.  With /reset the
 * contract is "simulation" and demands /step and /state too; the hollow paths
 * name all three, so the criterion reads a consistent simulation mode. */
static void conf_06_mode_endpoint_consistency(void)
{
    oe_arena      *a    = arena_new();
    oe_json       *doc  = NULL;
    oe_str         body = oe_str_empty();
    const oe_json *paths;
    bool           has_reset, has_step, has_state, mode_ok;

    T_EQ_INT(http_json(a, g_hollow.port, "/openapi.json", NULL, &doc, &body), 200);
    paths = oe_json_get(doc, OE_STR("paths"));
    T_TRUE(oe_json_is_obj(paths) && oe_json_len(paths) > 0);

    has_reset = oe_json_get(paths, OE_STR("/reset")) != NULL;
    has_step  = oe_json_get(paths, OE_STR("/step")) != NULL;
    has_state = oe_json_get(paths, OE_STR("/state")) != NULL;

    mode_ok = has_reset ? (has_step && has_state) : (!has_step && !has_state);
    T_TRUE(mode_ok);

    oe_arena_free(a);
}

/* =============================================================================
 * AND NOW THE THING NO CRITERION TOUCHED: AN EPISODE
 *
 * Six criteria, not one `Upgrade: websocket`. A trainer's first act on /ws is
 * the handshake, and here it meets the same 404 every unknown path meets — so
 * `oe_ws_client_check` returns OE_EPROTO, "a plain HTTP answer where a 101 was
 * required", and there is nowhere for reset/step to go. That is the whole
 * distance between a green six-for-six and a server you can train against.
 * ========================================================================== */
static void the_episode_the_six_criteria_could_not_see_never_begins(void)
{
    oe_arena *a      = arena_new();
    oe_str    head   = oe_str_empty();
    oe_str    body   = oe_str_empty();
    int       status = 0;
    char      key[64];
    oe_buf    req;
    char      authority[32];
    char     *in   = oe_arena_alloc(a, HOLLOW_IN_CAP);
    size_t    have = 0;
    size_t    hlen = 0;
    oe_str    reqs;
    int       fd = -1;
    oe_err    e;

    /* The plain-HTTP view first: GET /ws is a 404, exactly as it is against a
     * REAL server, whose /ws lives only in the WebSocket routing space (see
     * t_conform.c's the_handshake_the_official_suite_never_performs). The 404 is
     * not the defect; the missing handler behind it is. */
    T_EQ_INT(http_do(a, g_hollow.port, "/ws", NULL, &status, &head, &body), OE_OK);
    T_EQ_INT(status, 404);

    /* Now the upgrade a client actually sends. Against a real server this is a
     * 101 and an episode follows; here the library's own client check reads the
     * 404 and refuses to start framing. */
    T_EQ_INT(oe_ws_client_key(key, sizeof key), OE_OK);
    T_TRUE(in != NULL);
    write_authority(authority, sizeof authority, g_hollow.port);
    oe_buf_init(&req, a);
    oe_ws_client_write_request(&req, oe_str_cstr(authority), OE_STR("/ws"),
                               oe_str_of(key, OE_WS_KEY_B64_LEN));
    T_TRUE(oe_buf_ok(&req));
    reqs = oe_buf_str(&req);

    T_EQ_INT(oe_net_connect("127.0.0.1", g_hollow.port, HOLLOW_TIMEOUT_MS, &fd),
             OE_OK);
    if (fd < 0) {
        oe_arena_free(a);
        return;
    }
    T_EQ_INT(oe_net_write_all(fd, reqs.p, reqs.n, HOLLOW_TIMEOUT_MS), OE_OK);

    e = OE_EAGAIN;
    for (;;) {
        size_t got = 0;
        oe_err rc;

        e = oe_ws_client_check(in, have, oe_str_of(key, OE_WS_KEY_B64_LEN), &hlen);
        if (e != OE_EAGAIN || have >= HOLLOW_IN_CAP) {
            break;
        }
        rc = oe_net_read_some(fd, in + have, HOLLOW_IN_CAP - have,
                              HOLLOW_TIMEOUT_MS, &got);
        have += got;
        if (rc != OE_OK) {
            e = oe_ws_client_check(in, have, oe_str_of(key, OE_WS_KEY_B64_LEN),
                                   &hlen);
            break;
        }
    }
    /* THE NAMED FAILURE. Not OE_OK (there was no 101), not OE_EAGAIN (the head
     * completed): OE_EPROTO, the verdict the client reaches for a peer that
     * answered the upgrade as ordinary HTTP. */
    T_EQ_INT(e, OE_EPROTO);
    oe_net_close(fd);

    /* And the server is unharmed and still conformant: /health is still 200.
     * The hollowness is permanent, not a crash — 6/6 forever, an episode never. */
    T_EQ_INT(http_do(a, g_hollow.port, "/health", NULL, &status, &head, &body),
             OE_OK);
    T_EQ_INT(status, 200);

    oe_arena_free(a);
}

/* =============================================================================
 * The runner
 * ========================================================================== */

static int g_required_total;
static int g_required_pass;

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
        "the_episode_the_six_criteria_could_not_see_never_begins"
    };
    size_t i;

    printf("  SKIP  t_hollow — no port, no fork, or the server did not come up.\n");
    printf("  SKIP  NOTHING BELOW WAS CHECKED:\n");
    for (i = 0; i < sizeof names / sizeof names[0]; i++) {
        printf("  SKIP    %s\n", names[i]);
    }
}

int main(void)
{
    if (!srv_start(&g_hollow) || !wait_healthy(g_hollow.port, 250)) {
        srv_stop(&g_hollow);
        skip_everything();
        return T_SUMMARY("t_hollow");
    }

    /* The necessary bar, met in full by a server that serves no episodes. */
    CRITERION(conf_01_openapi_version_available);
    CRITERION(conf_02_health_endpoint);
    CRITERION(conf_03_metadata_endpoint);
    CRITERION(conf_04_schema_endpoint);
    CRITERION(conf_05_mcp_endpoint);
    CRITERION(conf_06_mode_endpoint_consistency);
    printf("     validate --url: %d/%d required criteria passed — and no episode\n",
           g_required_pass, g_required_total);

    /* The bar it does not clear. */
    T_RUN(the_episode_the_six_criteria_could_not_see_never_begins);

    srv_stop(&g_hollow);
    return T_SUMMARY("t_hollow");
}
