/* t_replay.c — the whole captured reference corpus, through pure functions,
 * with no socket. Not protocol; see docs/TOUR.md.
 *
 * WHAT THIS IS. Seventy-nine cases recorded byte for byte from a real
 * OpenEnv server — a Python process running interop/probe_env.py behind uvicorn
 * — fed back into the four functions of <openenv/embed.h> (`oe_session_open`,
 * `oe_session_frame`, `oe_ws_mcp_frame`, `oe_http_handle`) and diffed against
 * what came out. No port is opened, no clock is read, no
 * Python interpreter exists, and the whole thing finishes in single-digit
 * milliseconds, which is why it runs on every commit rather than ceremonially
 * before a release.
 *
 * THE TWO NORMALISATIONS, STATED ONCE, BECAUSE A SILENT ONE WOULD BE A LIE.
 *
 *   1. `date:` and `server: uvicorn` are deleted from every recorded HTTP
 *      response before the comparison. The first needs a wall clock, which the
 *      pure layer does not have and must not have; the second is a claim about
 *      a program this is not. Every other byte of every response — the status
 *      line, the header names, their order, their spelling and the body — is
 *      compared exactly.
 *
 *   2. A WebSocket close is compared as SILENCE. The recorded response for a
 *      `{"type":"close"}` exchange is the RFC 6455 close frame's payload, which
 *      belongs to src/wire/ws.c and is tested in t_ws.c; what this file asserts
 *      is the protocol fact — that the session appends no text frame at all and
 *      asks to be closed.
 *
 * AND THE THIRD THING, WHICH IS NOT A NORMALISATION. Nine of the seventy-nine
 * cases are not replayable here, and every one of them is PRINTED with its
 * reason whether it passed or not. A skip you cannot see is the one thing that
 * would make this file worthless.
 */

#include "counter_env.h"
#include "reward_env.h"
#include "openenv/embed.h"
#include "proto/routes.h"
#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/json.h"
#include "wire/limits.h"
#include "wire/str.h"
#include "t.h"

#include <stdio.h>
#include <string.h>

#define CORPUS_PATH "tests/fixtures/reference-corpus.json"

/* The reference was captured from three servers on three ports, and which port
 * a case came from is the single most useful fact about it. */
#define PORT_COUNTER    8901 /* interop/probe_env.py, simulation mode */
#define PORT_ECHO_MCP   8902 /* an MCP-backed echo environment        */
#define PORT_PRODUCTION 8903 /* the same counter, production mode     */
#define PORT_REWARD     8905 /* interop/reward_env.py, reward typing   */

/* Which environment a case was captured against. The corpus records the port it
 * came from, so this is a fact about the case and not a guess: replaying a
 * reward_env exchange against the counter would answer `extra_forbidden` on
 * `kind` and look like a protocol bug when it is only the wrong environment. */
static const oe_env *env_for_case(const oe_json *c)
{
    int port = (int) oe_json_int(oe_json_get(c, OE_STR("port")), 0);
    return (port == PORT_REWARD) ? &OE_REWARD_ENV : &OE_COUNTER_ENV;
}

/* =============================================================================
 * 1. THE VERDICT
 *
 * Three, and the difference between the second and the third is the difference
 * between "we answer this differently on purpose" and "this asks about
 * something we do not implement".
 * ========================================================================== */
typedef enum {
    V_REPLAY = 0,   /* the bytes must match */
    V_DIVERGENT,    /* we answer, and deliberately not with these bytes */
    V_OUT_OF_SCOPE  /* the question is about a server this is not */
} verdict;

static int n_replayed;
static int n_divergent;
static int n_out_of_scope;
static int n_exchanges; /* HTTP cases plus WebSocket frames */

/* --- the corpus, in an arena ---------------------------------------------- */

static bool slurp(const char *path, oe_arena *a, oe_str *out)
{
    FILE  *f = fopen(path, "rb");
    char  *p;
    long   end;
    size_t n;

    if (f == NULL) {
        return false;
    }
    if (fseek(f, 0, SEEK_END) != 0 || (end = ftell(f)) < 0
        || fseek(f, 0, SEEK_SET) != 0) {
        (void) fclose(f);
        return false;
    }
    n = (size_t) end;
    p = oe_arena_alloc(a, n + 1);
    if (p == NULL) {
        (void) fclose(f);
        return false;
    }
    if (fread(p, 1, n, f) != n) {
        (void) fclose(f);
        return false;
    }
    (void) fclose(f);
    *out = oe_str_of(p, n);
    return true;
}

static oe_str field(const oe_json *obj, const char *key)
{
    oe_str s = oe_str_empty();

    (void) oe_json_str(oe_json_get(obj, oe_str_cstr(key)), &s);
    return s;
}

static const char *label_of(const oe_json *c, char *buf, size_t cap)
{
    oe_str s = field(c, "label");
    size_t n = (s.n < cap - 1) ? s.n : cap - 1;

    if (n > 0) {
        memcpy(buf, s.p, n);
    }
    buf[n] = '\0';
    return buf;
}

/* --- what a case asks about ------------------------------------------------ */

/* The request target of an HTTP case: the second token of the request line. */
static oe_str http_target(oe_str request)
{
    oe_str rest = request;
    oe_str tok  = oe_str_empty();

    (void) oe_str_split(rest, ' ', &tok, &rest);   /* the method  */
    (void) oe_str_split(rest, ' ', &tok, &rest);   /* the target  */
    return tok;
}

static bool target_is(oe_str target, const char *path)
{
    return oe_str_eq(target, oe_str_cstr(path));
}

/* THE CLASSIFIER, AND IT IS DELIBERATELY MADE OF FACTS ABOUT THE CASE — which
 * server it came from and which path it names — rather than of a list of case
 * numbers. A hand-maintained skip list drifts into a place to hide a failure;
 * a rule has to be argued for, and every argument is one line below. */
static verdict classify(const oe_json *c, const char **why)
{
    oe_str target = http_target(field(c, "request"));
    int    port   = (int) oe_json_int(oe_json_get(c, OE_STR("port")), 0);

    if (port == PORT_ECHO_MCP) {
        *why = "the MCP echo environment: this project refuses to implement MCP "
               "tool tables, because no OpenEnv-defined shape for one exists "
               "(three incompatible tools/list shapes upstream). "
               "docs/NOT-THE-PROTOCOL.md";
        return V_OUT_OF_SCOPE;
    }

    if (port == PORT_PRODUCTION
        && (target_is(target, "/reset") || target_is(target, "/step")
            || target_is(target, "/state"))) {
        *why = "production mode removes the three simulation-only rows and "
               "answers 404. The route table marks exactly those three "
               "simulation_only, and nothing ever puts this server into "
               "production mode. The WebSocket is unaffected, which is why "
               "case 70 replays";
        return V_DIVERGENT;
    }

    if (target_is(target, "/openapi.json")) {
        *why = "we emit the smallest well-formed OpenAPI 3.1 document that "
               "answers the two questions anything has ever been observed to "
               "ask of it; the reference emits 17 KB of FastAPI prose, "
               "summaries and internal models. Both are checked below";
        return V_DIVERGENT;
    }

    (void) c;
    return V_REPLAY;
}

/* =============================================================================
 * 2. HTTP
 * ========================================================================== */

/* HTTP field names fold under ASCII case, so the comparison does too — the
 * capture has `date:` on responses and `Date:` on the WebSocket handshake, and a
 * byte comparison would silently keep one of them. */
static bool line_names(oe_str line, const char *field_name)
{
    oe_str name = oe_str_cstr(field_name);

    return line.n >= name.n && oe_str_ieq(oe_str_of(line.p, name.n), name);
}

/* Delete the two headers no C program can honestly produce, and nothing else.
 * The scan is line-oriented and STOPS at the blank line, so a body that happens
 * to contain "date:" at the start of a line is untouched. */
static oe_str strip_uncomputable_headers(oe_str resp, oe_arena *a)
{
    oe_buf *b    = oe_buf_new(a);
    oe_str  rest = resp;
    size_t  at;

    if (b == NULL) {
        return oe_str_empty();
    }
    /* The status line, whatever it says. */
    if (!oe_str_chr(rest, '\n', &at)) {
        return resp;
    }
    oe_buf_put_str(b, oe_str_of(rest.p, at + 1));
    rest = oe_str_of(rest.p + at + 1, rest.n - at - 1);

    while (oe_str_chr(rest, '\n', &at)) {
        oe_str line = oe_str_of(rest.p, at + 1);

        rest = oe_str_of(rest.p + at + 1, rest.n - at - 1);
        if (line.n <= 2) {
            oe_buf_put_str(b, line); /* the blank line, then the body verbatim */
            break;
        }
        if (line_names(line, "date:") || line_names(line, "server:")) {
            continue;
        }
        oe_buf_put_str(b, line);
    }
    oe_buf_put_str(b, rest);
    return oe_buf_str(b);
}

static void replay_http(const oe_json *c, oe_arena *a, const char *name)
{
    oe_str  request = field(c, "request");
    oe_str  want    = strip_uncomputable_headers(field(c, "response"), a);
    oe_buf *got     = oe_buf_new(a);
    oe_err  e;

    n_exchanges++;
    e = oe_http_handle(env_for_case(c), request.p, request.n, a, got);
    oe_t_eqi(__FILE__, __LINE__, name, (long long) e, (long long) OE_OK);
    oe_t_mem(__FILE__, __LINE__, name, oe_buf_str(got).p, oe_buf_len(got),
             want.p, want.n);
}

/* =============================================================================
 * 3. WEBSOCKET
 *
 * One case is one connection is one session is one environment instance, and
 * `total` accumulating across the frames of case 48 is the whole difference
 * between this transport and the HTTP one.
 * ========================================================================== */

static void replay_ws(const oe_json *c, oe_arena *msg, const char *name)
{
    oe_arena      *session = oe_arena_new(0, OE_SESSION_ARENA_MAX);
    oe_str         path    = field(c, "path");
    const oe_json *frames  = oe_json_get(c, OE_STR("frames"));
    oe_session    *s       = NULL;
    bool           is_ws   = oe_str_eq(path, OE_STR("/ws"));
    bool           closing = false;
    size_t         i;

    if (session == NULL) {
        oe_t_true(__FILE__, __LINE__, "session arena", 0);
        return;
    }

    if (is_ws) {
        oe_buf *greeting = oe_buf_new(msg);
        oe_err  e = oe_session_open(env_for_case(c), 0, OE_MAX_SESSIONS,
                                    session, &s, greeting, &closing);

        oe_t_eqi(__FILE__, __LINE__, name, (long long) e, (long long) OE_OK);
        /* An accepted session greets with silence: the reference sends a frame
         * here only when it is refusing the connection. */
        oe_t_eqi(__FILE__, __LINE__, name, (long long) oe_buf_len(greeting), 0);
        oe_t_true(__FILE__, __LINE__, name, !closing && s != NULL);
        if (s == NULL) {
            oe_arena_free(session);
            return;
        }
    }

    for (i = 0; i < oe_json_len(frames); i++) {
        const oe_json *f      = oe_json_at(frames, i);
        oe_str         in     = field(f, "request");
        oe_str         want   = field(f, "response");
        int64_t        opcode = oe_json_int(oe_json_get(f, OE_STR("opcode")), 1);
        oe_buf        *out;
        oe_err         e;

        /* The message arena dies between frames, exactly as it does in a
         * server. Anything the environment wanted to keep — the counter's
         * episode id — it copied into its own state block, which lives in the
         * session arena. This loop is where that lesson is enforced rather than
         * described: a session that held a pointer into `msg` would read
         * somebody else's bytes on the next frame, and the debug build's
         * generation guard would abort at the read.
         *
         * `in` and `want` survive the reset because they are slices of the
         * CORPUS arena, which is a third arena and is never reset at all. */
        oe_arena_reset(msg);
        out = oe_buf_new(msg);
        n_exchanges++;

        if (is_ws) {
            e = oe_session_frame(s, in.p, in.n, out, &closing);
        } else {
            e = oe_ws_mcp_frame(env_for_case(c), in.p, in.n, out);
        }
        oe_t_eqi(__FILE__, __LINE__, name, (long long) e, (long long) OE_OK);

        if (opcode != 1) {
            /* Opcode 8: the recorded "response" is the close frame's payload,
             * which is RFC 6455 framing and belongs to t_ws.c. What the
             * protocol owes here is nothing at all — CONF-18 — plus the request
             * to close. */
            oe_t_eqi(__FILE__, __LINE__, name, (long long) oe_buf_len(out), 0);
            oe_t_true(__FILE__, __LINE__, name, closing);
            continue;
        }
        oe_t_mem(__FILE__, __LINE__, name, oe_buf_str(out).p, oe_buf_len(out),
                 want.p, want.n);
    }

    oe_session_free(s);
    oe_arena_free(session);
}

/* =============================================================================
 * 4. THE DIVERGENCES, CHECKED RATHER THAN WAVED AT
 *
 * A case marked divergent is a case nothing else tests, so each one still
 * asserts the part of the answer that is contractual. For /openapi.json the
 * contract is two things and only two: `info.version`, from which the official
 * validator derives the profile string, and the KEYS of `paths`, from which it
 * infers the server's mode. Everything else in the reference's document is read
 * by nothing.
 * ========================================================================== */

static void check_openapi_divergence(oe_arena *a)
{
    static const char *const REQUEST =
        "GET /openapi.json HTTP/1.1\r\nHost: h\r\nConnection: close\r\n\r\n";
    static const char *const WANT_PATHS[] = {
        "/list_environments", "/{env_name}/splits",     "/{env_name}/tasks",
        "/{env_name}/num_tasks", "/{env_name}/task",    "/{env_name}/task_range",
        "/reset",             "/step",                  "/state",
        "/metadata",          "/health",                "/schema",
        "/mcp"
    };
    oe_buf        *out  = oe_buf_new(a);
    const oe_json *doc  = NULL;
    const oe_json *paths;
    oe_str         body = oe_str_empty();
    size_t         at;
    size_t         i;
    oe_err         st   = OE_OK;

    T_EQ_INT(oe_http_handle(&OE_COUNTER_ENV, REQUEST, strlen(REQUEST), a, out),
             OE_OK);
    body = oe_buf_str(out);
    T_TRUE(oe_str_chr(body, '{', &at));
    body = oe_str_of(body.p + at, body.n - at);

    doc = oe_json_parse(a, body.p, body.n, &st);
    T_EQ_INT(st, OE_OK);

    /* The one string the validator parses: its first segment becomes the
     * profile "openenv-http/1.x". Every OpenEnv server ever shipped reports
     * "1.0.0", because the framework hardcodes it. */
    T_EQ_STR(oe_as_str(oe_obj_get(oe_obj_get(doc, "info"), "version"), ""),
             "1.0.0");

    /* Thirteen paths for sixteen routes. The three that are absent are
     * /openapi.json itself and the two WebSocket rows — OpenAPI 3.1 has no way
     * to describe a WebSocket route, so a validator reading this document would
     * conclude that OpenEnv has no episode transport at all. */
    paths = oe_obj_get(doc, "paths");
    T_EQ_INT((long long) oe_len(paths),
             (long long) (sizeof WANT_PATHS / sizeof WANT_PATHS[0]));
    for (i = 0; i < sizeof WANT_PATHS / sizeof WANT_PATHS[0]; i++) {
        T_EQ_STR(oe_key_at(paths, i), WANT_PATHS[i]);
    }
    /* mode_endpoint_consistency: /reset implies /step and /state. */
    T_TRUE(oe_obj_get(paths, "/reset") != NULL);
    T_TRUE(oe_obj_get(paths, "/step") != NULL);
    T_TRUE(oe_obj_get(paths, "/state") != NULL);
}

/* The three production-mode 404s. We answer them, and asserting that is what
 * keeps "divergent" from meaning "untested": the divergence is exactly that the
 * rows exist here, not that they behave differently.
 *
 * IT ITERATES THE SAME RULE IT COMPENSATES FOR. The classifier excludes three
 * cases by one rule — port 8903 and one of three targets — so a compensating
 * check that probed ONE of them by hand would leave two exclusions with nothing
 * behind them: if `/reset` or `/step` stopped being served, the classifier would
 * go on excluding those cases and nothing would notice. The route table already
 * carries the `simulation_only` column, so the loop below is the rule itself. */
static void check_production_divergence(oe_arena *a)
{
    /* clang-format off */
    static const struct { oe_route_id id; const char *request; } ROWS[] = {
        { OE_ROUTE_RESET,
          "POST /reset HTTP/1.1\r\nHost: h\r\nConnection: close\r\n\r\n" },
        { OE_ROUTE_STEP,
          "POST /step HTTP/1.1\r\nHost: h\r\ncontent-type: application/json\r\n"
          "content-length: 13\r\nConnection: close\r\n\r\n{\"action\":{}}" },
        { OE_ROUTE_STATE,
          "GET /state HTTP/1.1\r\nHost: h\r\nConnection: close\r\n\r\n" }
    };
    /* clang-format on */
    size_t i;
    int    simulation_only_rows = 0;

    for (i = 0; i < sizeof ROWS / sizeof ROWS[0]; i++) {
        const oe_route *row = oe__route_by_id(ROWS[i].id);
        oe_buf         *out = oe_buf_new(a);
        oe_str          answer;

        T_TRUE(row != NULL);
        T_TRUE(row->simulation_only); /* the column the classifier's rule is */
        simulation_only_rows++;

        T_EQ_INT(oe_http_handle(&OE_COUNTER_ENV, ROWS[i].request,
                                strlen(ROWS[i].request), a, out),
                 OE_OK);
        answer = oe_buf_str(out);
        /* Served here, whatever the answer is. NOT a 404 is the divergence. */
        T_TRUE(!oe_str_starts_with(answer, OE_STR("HTTP/1.1 404")));
        T_TRUE(oe_str_starts_with(answer, OE_STR("HTTP/1.1 2")));
    }

    /* And the column has exactly these three rows, so a fourth simulation-only
     * route could not join the table without joining this check. */
    {
        size_t          n    = 0;
        const oe_route *rows = oe__routes(&n);
        int             all  = 0;

        for (i = 0; i < n; i++) {
            if (rows[i].simulation_only) {
                all++;
            }
        }
        T_EQ_INT(all, simulation_only_rows);
    }
}

/* =============================================================================
 * 5. THE TWO FRAMES THE CORPUS CANNOT CONTAIN
 *
 * `CAPACITY_REACHED` and `FACTORY_ERROR` are sent with no client frame in front
 * of them — the reference accepts the WebSocket upgrade and only then refuses —
 * and that is the entire reason `oe_session_open` returns a greeting instead of
 * just a session. The capture has neither, because provoking them means filling
 * a server's session table or breaking its factory, so they are tested here
 * against the message formats t_errors.c pins.
 * ========================================================================== */

static void expect_bytes(const oe_buf *b, const char *want)
{
    oe_t_mem(__FILE__, __LINE__, "frame", oe_buf_str(b).p, oe_buf_len(b), want,
             strlen(want));
}

static void capacity_is_refused_after_the_upgrade_not_before(void)
{
    oe_arena   *msg     = oe_arena_new(0, OE_MSG_ARENA_MAX);
    oe_arena   *session = oe_arena_new(0, OE_SESSION_ARENA_MAX);
    oe_buf     *greet   = oe_buf_new(msg);
    oe_session *s       = NULL;
    bool        closing = false;

    T_EQ_INT(oe_session_open(&OE_COUNTER_ENV, 8, 8, session, &s, greet,
                             &closing),
             OE_OK);
    /* No session, one frame, and the socket is over: the three halves of a
     * refusal that a handshake-time rejection could not have expressed. */
    T_TRUE(s == NULL);
    T_TRUE(closing);
    expect_bytes(greet,
                 "{\"type\":\"error\",\"data\":{\"message\":"
                 "\"Server at capacity: 8/8 sessions active. "
                 "Cannot accept new connections.\","
                 "\"code\":\"CAPACITY_REACHED\","
                 "\"active_sessions\":8,\"max_sessions\":8}}");

    oe_arena_free(session);
    oe_arena_free(msg);
}

static oe_err a_broken_init(void *self)
{
    (void) self;
    return OE_EENV;
}

static void an_environment_that_cannot_be_built_is_a_factory_error(void)
{
    oe_env      broken  = OE_COUNTER_ENV;
    oe_arena   *msg     = oe_arena_new(0, OE_MSG_ARENA_MAX);
    oe_arena   *session = oe_arena_new(0, OE_SESSION_ARENA_MAX);
    oe_buf     *greet   = oe_buf_new(msg);
    oe_session *s       = NULL;
    bool        closing = false;

    broken.init = a_broken_init;

    T_EQ_INT(oe_session_open(&broken, 0, 8, session, &s, greet, &closing),
             OE_OK);
    T_TRUE(s == NULL);
    T_TRUE(closing);
    /* The name appears twice — once inside the sentence and once as its own
     * key — because they are one fact, and a client that branches on `code`
     * still gets the machine-readable half. */
    expect_bytes(greet,
                 "{\"type\":\"error\",\"data\":{\"message\":"
                 "\"Environment factory 'CounterEnvironment' failed to create "
                 "instance.\",\"code\":\"FACTORY_ERROR\","
                 "\"factory_name\":\"CounterEnvironment\"}}");

    oe_arena_free(session);
    oe_arena_free(msg);
}

/* =============================================================================
 * 6. THE SENTENCE THE WHOLE PROJECT IS BUILT TO MAKE LITERAL
 *
 * The same environment, the same two actions, two transports, and only one of
 * them has an episode in it. Nothing else in this suite states it as one claim.
 * ========================================================================== */

static void http_cannot_hold_an_episode_and_the_websocket_can(void)
{
    static const char *const STEP2 =
        "POST /step HTTP/1.1\r\nHost: h\r\nContent-Type: application/json\r\n"
        "Content-Length: 25\r\n\r\n{\"action\": {\"amount\": 2}}";
    static const char *const STEP_WS_2 =
        "{\"type\":\"step\",\"data\":{\"amount\":2}}";
    static const char *const STEP_WS_5 =
        "{\"type\":\"step\",\"data\":{\"amount\":5}}";
    static const char *const BODY_TOTAL_2 =
        "{\"observation\":{\"metadata\":{\"steps\":1},\"total\":2,"
        "\"last_note\":\"\"},\"reward\":2.0,\"done\":false,"
        "\"metadata\":{\"steps\":1}}";

    oe_arena   *msg     = oe_arena_new(0, OE_MSG_ARENA_MAX);
    oe_arena   *session = oe_arena_new(0, OE_SESSION_ARENA_MAX);
    oe_session *s       = NULL;
    oe_buf     *a1;
    oe_buf     *a2;
    oe_buf     *out;
    bool        closing = false;
    oe_str      body1;

    /* HTTP: two identical calls, and the second is not the second step of
     * anything. `total` is 2 both times and the nested `steps` is 1 both times,
     * because the environment that served the first call was destroyed before
     * the response was written. */
    a1 = oe_buf_new(msg);
    T_EQ_INT(oe_http_handle(&OE_COUNTER_ENV, STEP2, strlen(STEP2), msg, a1),
             OE_OK);
    a2 = oe_buf_new(msg);
    T_EQ_INT(oe_http_handle(&OE_COUNTER_ENV, STEP2, strlen(STEP2), msg, a2),
             OE_OK);
    T_EQ_MEM(oe_buf_str(a1).p, oe_buf_len(a1), oe_buf_str(a2).p,
             oe_buf_len(a2));
    body1 = oe_buf_str(a1);
    T_TRUE(body1.n > strlen(BODY_TOTAL_2));
    T_EQ_MEM(body1.p + (body1.n - strlen(BODY_TOTAL_2)), strlen(BODY_TOTAL_2),
             BODY_TOTAL_2, strlen(BODY_TOTAL_2));

    /* The WebSocket: the same two actions against one session, and the totals
     * accumulate 2 then 7 — which also crosses `done`, a thing the HTTP mirror
     * can never reach with these actions no matter how many times it is
     * called. */
    {
        oe_buf *greet = oe_buf_new(msg);

        T_EQ_INT(oe_session_open(&OE_COUNTER_ENV, 0, 8, session, &s, greet,
                                 &closing),
                 OE_OK);
        T_TRUE(s != NULL && oe_buf_len(greet) == 0);
    }
    out = oe_buf_new(msg);
    T_EQ_INT(oe_session_frame(s, STEP_WS_2, strlen(STEP_WS_2), out, &closing),
             OE_OK);
    expect_bytes(out,
                 "{\"type\":\"observation\",\"data\":{\"observation\":"
                 "{\"metadata\":{\"steps\":1},\"total\":2,\"last_note\":\"\"},"
                 "\"reward\":2.0,\"done\":false,\"metadata\":{\"steps\":1}}}");

    out = oe_buf_new(msg);
    T_EQ_INT(oe_session_frame(s, STEP_WS_5, strlen(STEP_WS_5), out, &closing),
             OE_OK);
    expect_bytes(out,
                 "{\"type\":\"observation\",\"data\":{\"observation\":"
                 "{\"metadata\":{\"steps\":2},\"total\":7,\"last_note\":\"\"},"
                 "\"reward\":7.0,\"done\":true,\"metadata\":{\"steps\":2}}}");
    T_TRUE(!closing);

    oe_session_free(s);
    oe_arena_free(session);
    oe_arena_free(msg);
}

/* =============================================================================
 * 7. THE RUN
 * ========================================================================== */

static void report(const char *kind, int index, const char *name,
                   const char *why)
{
    printf("      %-18s [%2d] %s\n", kind, index, name);
    printf("                            reason: %s\n", why);
}

static void replay_the_corpus(void)
{
    oe_arena      *corpus = oe_arena_new(0, 16u * 1024u * 1024u);
    oe_arena      *msg    = oe_arena_new(0, OE_MSG_ARENA_MAX);
    const oe_json *doc    = NULL;
    const oe_json *cases;
    oe_str         text   = oe_str_empty();
    oe_err         st     = OE_OK;
    size_t         i;

    if (corpus == NULL || msg == NULL) {
        oe_t_true(__FILE__, __LINE__, "arenas", 0);
        return;
    }
    if (!slurp(CORPUS_PATH, corpus, &text)) {
        printf("FAIL  cannot read %s — run from the repository root\n",
               CORPUS_PATH);
        oe_t_true(__FILE__, __LINE__, CORPUS_PATH, 0);
        return;
    }
    doc = oe_json_parse(corpus, text.p, text.n, &st);
    oe_t_eqi(__FILE__, __LINE__, "corpus parses", (long long) st,
             (long long) OE_OK);

    cases = oe_json_get(doc, OE_STR("cases"));
    oe_t_true(__FILE__, __LINE__, "corpus has cases", oe_json_len(cases) > 0);

    printf("  %lu cases from %s\n", (unsigned long) oe_json_len(cases),
           CORPUS_PATH);
    printf("  captured from %s\n",
           oe_as_str(oe_obj_get(oe_obj_get(doc, "captured_with"),
                                "reference_revision"),
                     "(unknown)"));
    printf("  not replayed, and why:\n");

    for (i = 0; i < oe_json_len(cases); i++) {
        const oe_json *c = oe_json_at(cases, i);
        char           name[160];
        const char    *why = "";
        verdict        v;

        (void) label_of(c, name, sizeof name);
        oe_t_case = name;
        v         = classify(c, &why);

        switch (v) {
        case V_OUT_OF_SCOPE:
            n_out_of_scope++;
            report("OUT-OF-SCOPE", (int) i, name, why);
            continue;
        case V_DIVERGENT:
            n_divergent++;
            report("EXPECTED-DIVERGENT", (int) i, name, why);
            continue;
        case V_REPLAY:
            break;
        }

        n_replayed++;
        if (oe_t_is_verbose()) {
            printf("  - [%2d] %s\n", (int) i, name);
        }
        oe_arena_reset(msg);
        if (oe_str_eq(field(c, "kind"), OE_STR("http"))) {
            replay_http(c, msg, name);
        } else {
            replay_ws(c, msg, name);
        }
    }

    oe_t_case = "the_two_divergences_are_still_checked";
    oe_arena_reset(msg);
    check_openapi_divergence(msg);
    oe_arena_reset(msg);
    check_production_divergence(msg);

    printf("  ------------------------------------------------------------\n");
    printf("  REPLAYED            %3d cases (%d exchanges), byte for byte\n",
           n_replayed, n_exchanges);
    printf("  EXPECTED-DIVERGENT  %3d cases\n", n_divergent);
    printf("  OUT-OF-SCOPE        %3d cases\n", n_out_of_scope);
    printf("  ------------------------------------------------------------\n");

    oe_arena_free(msg);
    oe_arena_free(corpus);
}

/* Every case must land in exactly one bucket, and the buckets must add up. A
 * classifier that quietly dropped a case would otherwise be invisible. */
static void every_case_is_accounted_for(void)
{
    T_EQ_INT(n_replayed + n_divergent + n_out_of_scope, 79);
    T_EQ_INT(n_replayed, 70);
    T_EQ_INT(n_divergent, 5);
    T_EQ_INT(n_out_of_scope, 4);

    /* AND THE EXCHANGES, which is the count that catches a dropped FRAME rather
     * than a dropped CASE. Printing this number and not asserting it left the
     * one hole the case arithmetic above cannot see: a WebSocket case whose
     * frames were skipped still counts as one replayed case. */
    T_EQ_INT(n_exchanges, 82);
}

int main(void)
{
    replay_the_corpus();
    T_RUN(every_case_is_accounted_for);
    T_RUN(capacity_is_refused_after_the_upgrade_not_before);
    T_RUN(an_environment_that_cannot_be_built_is_a_factory_error);
    T_RUN(http_cannot_hold_an_episode_and_the_websocket_can);
    return T_SUMMARY("t_replay");
}
