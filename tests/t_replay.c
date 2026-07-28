/* t_replay.c — the whole captured reference corpus, through pure functions,
 * with no socket. Not protocol; see docs/TOUR.md.
 *
 * WHAT THIS IS. Eighty-seven cases — a hundred and two exchanges — recorded
 * byte for byte from five real OpenEnv servers, fed back into the four
 * functions of <openenv/embed.h> (`oe_session_open`, `oe_session_frame`,
 * `oe_ws_mcp_frame`, `oe_http_handle`) and diffed against what came out. No
 * port is opened, no clock is read, no Python interpreter exists, and the whole
 * thing finishes in single-digit milliseconds, which is why it runs on every
 * commit rather than ceremonially before a release.
 *
 * THE VERDICT IS PER EXCHANGE AND NOT PER CASE, and that change is the whole
 * of MCP-STORY.md §6 task 9. A WebSocket case is a CONNECTION — up to eight
 * frames of it — and while a case stood or fell whole, one frame of one case
 * could take three others out of the corpus with it. That is exactly what
 * happened: case 74 carries four frames, of which three are OpenEnv's own
 * shapes with OpenEnv's own values, and all four sat in `OUT-OF-SCOPE` behind a
 * single port number. Now each frame is judged on its own bytes, and the one
 * that diverges says WHICH FIELD and names the Python type it declines to be.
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
 * AND THE THIRD THING, WHICH IS NOT A NORMALISATION. Eleven of the hundred and
 * two exchanges are answered deliberately differently, and every one of them is
 * PRINTED with its reason whether it passed or not — and is still DISPATCHED,
 * and still asserted to differ. A divergence that quietly stopped diverging is
 * news, and a skip you cannot see is the one thing that would make this file
 * worthless.
 *
 * NOTHING IS OUT OF SCOPE ANY MORE, and the empty third bucket is printed
 * rather than deleted. It held ten cases until the tool vocabulary landed; the
 * verdict stays in the enum because a corpus that grows a case about a server
 * this is not should be able to say so, and because a zero somebody has to
 * re-earn is worth more than a category nobody can see.
 */

#include "counter_env.h"
#include "echo_tools_env.h"
#include "reward_env.h"
#include "srvonly_env.h"
#include "openenv/embed.h"
#include "proto/routes.h"
#include "proto/tool.h"
#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/json.h"
#include "wire/limits.h"
#include "wire/str.h"
#include "t.h"

#include <stdio.h>
#include <string.h>

#define CORPUS_PATH "tests/fixtures/reference-corpus.json"

/* The reference was captured from five servers on five ports, and which port a
 * case came from is the single most useful fact about it. */
#define PORT_COUNTER    8901 /* interop/probe_env.py, simulation mode */
#define PORT_ECHO_MCP   8902 /* an MCP-backed echo environment        */
#define PORT_PRODUCTION 8903 /* the same counter, production mode     */
#define PORT_REWARD     8905 /* interop/reward_env.py, reward typing   */
#define PORT_SRVONLY    8906 /* interop/mcp_srvonly_env.py, branch 3   */

/* Both session methods at once. The corpus holds `openenv/session/create`; the
 * `close` half is the same refusal for the same reason, and matching the prefix
 * rather than the two names is what stops a future capture of the second one
 * from arriving unclassified. */
#define OE_SESSION_PREFIX "openenv/session/"

/* Which environment a case was captured against. The corpus records the port it
 * came from, so this is a fact about the case and not a guess: replaying a
 * reward_env exchange against the counter would answer `extra_forbidden` on
 * `kind` and look like a protocol bug when it is only the wrong environment.
 *
 * FIVE PORTS, FOUR ENVIRONMENTS — 8901 and 8903 are the same counter behind two
 * server MODES, which is a fact about `create_app` and not about the code below
 * this line. A switch and not an if-chain, so that a sixth port is a compile
 * error in a table rather than a silent fall-through to the counter. */
static const oe_env *env_for_case(const oe_json *c)
{
    switch ((int) oe_json_int(oe_json_get(c, OE_STR("port")), 0)) {
    case PORT_REWARD:   return &OE_REWARD_ENV;
    case PORT_ECHO_MCP: return &OE_ECHO_TOOLS_ENV;
    case PORT_SRVONLY:  return &OE_SRVONLY_ENV;
    default:            return &OE_COUNTER_ENV;
    }
}

/* --- reading a case's request ---------------------------------------------- */

/* Everything after the blank line: the body of an HTTP request or response, and
 * the empty slice for a message that has no blank line in it. Line-oriented and
 * therefore blind to `content-length`, which is what makes it safe to run over
 * a REQUEST — the corpus records those with their bodies attached. */
static oe_str after_headers(oe_str m)
{
    oe_str rest = m;
    size_t at;

    while (oe_str_chr(rest, '\n', &at)) {
        oe_str line = oe_str_of(rest.p, at + 1);

        rest = oe_str_of(rest.p + at + 1, rest.n - at - 1);
        if (line.n <= 2) {
            return rest; /* CRLF, or a bare LF: the blank line */
        }
    }
    return oe_str_empty();
}

/* The JSON-RPC document a request carries, or NULL. An HTTP case keeps it after
 * the headers and a WebSocket frame IS it, and the classifier below wants to
 * ask the same three questions of both. A malformed body answers NULL, which
 * every caller reads as "no method and no name" — corpus case 31 is a
 * deliberate parse error and must not crash the thing that classifies it. */
static const oe_json *rpc_of(oe_str request, oe_arena *a)
{
    oe_str body = after_headers(request);
    oe_err st   = OE_OK;

    if (body.n == 0) {
        body = request; /* a WebSocket frame: no headers to be after */
    }
    return oe_json_parse(a, body.p, body.n, &st);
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

/* EXCHANGES, not cases: one HTTP message or one WebSocket frame each. The case
 * counts below them are derived from these at the end of each case, because a
 * case is now only ever a container for exchanges that were judged separately. */
static int n_replayed;
static int n_divergent;
static int n_out_of_scope;
static int n_exchanges; /* the sum of the three above */

static int n_cases;
static int n_cases_replayed;   /* every exchange in it replayed               */
static int n_cases_unreplayed; /* none of them did                            */
static int n_cases_split;      /* some did and some did not — case 74, alone  */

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

/* True when a step body's `action` carries a key that no tool action has. It is
 * spelled as "outside a set of four" rather than "equals `extra`" because the
 * fact being classified is a general one — our tool sniff bypasses the action
 * model, so ANY key rides along — and a rule that named the one key the capture
 * happens to use would pass for the wrong reason the day a second capture
 * lands. `metadata` is in the set because OpenEnv injects it into every action.
 * A body that is not a tool action at all answers false at the `type` test. */
static bool action_has_extra_key(oe_str request, oe_arena *a)
{
    const oe_json *body = rpc_of(request, a);
    const oe_json *act  = oe_obj_get(body, "action");
    const char    *type = oe_as_str(oe_obj_get(act, "type"), "");
    size_t         i;

    if (strcmp(type, "list_tools") != 0 && strcmp(type, "call_tool") != 0) {
        return false;
    }
    for (i = 0; i < oe_json_len(act); i++) {
        oe_str k = oe_str_empty();

        if (!oe_json_key_at(act, i, &k)) {
            continue;
        }
        if (!oe_str_eq(k, OE_STR("type")) && !oe_str_eq(k, OE_STR("tool_name"))
            && !oe_str_eq(k, OE_STR("arguments"))
            && !oe_str_eq(k, OE_STR("metadata"))) {
            return true;
        }
    }
    return false;
}

/* THE CLASSIFIER, AND IT IS DELIBERATELY MADE OF FACTS ABOUT THE EXCHANGE —
 * which server it came from, which path it names, which JSON-RPC method it
 * calls and whether the tool it names is declared — rather than of a list of
 * case numbers. A hand-maintained skip list drifts into a place to hide a
 * failure; a rule has to be argued for, and every argument is one line below.
 *
 * `request` is THIS EXCHANGE's request: the whole HTTP message for an HTTP
 * case, one frame's text for a WebSocket case. That parameter is the frame
 * granularity — everything else here already worked per case.
 *
 * THE FOUR MCP ROWS ARE THE ONES WORTH READING. Each of them names the exact
 * field that diverges and the exact Python type that produced it, which is a
 * strictly stronger claim than the port number they all used to hide behind:
 * out-of-scope needs only "a different server", a divergence has to be argued
 * down to the key. */
static verdict classify(const oe_json *c, oe_str request, oe_arena *a,
                        const char **why)
{
    oe_str target = http_target(field(c, "request"));
    oe_str path   = field(c, "path");
    int    port   = (int) oe_json_int(oe_json_get(c, OE_STR("port")), 0);

    if (port == PORT_ECHO_MCP) {
        /* The reference's own MCP echo environment, whose `/mcp` answers are
         * branch 2 — `mcp_client` present, so `mcp.types.Tool.model_dump()` and
         * `fastmcp.client.client.CallToolResult`. Everything below distinguishes
         * the bytes that are OpenEnv's from the bytes that are a library's, and
         * only the second kind diverges.
         *
         * The AGENT door is `POST /mcp` and `WS /mcp`; the TRAINER door is
         * `{"type":"step"}` on `/ws`. They disagree about one row, which is the
         * reference's own split and not an inconsistency of ours. */
        const oe_json *rpc  = rpc_of(request, a);
        const char    *m    = oe_as_str(oe_obj_get(rpc, "method"), "");
        bool           mcp  = target_is(target, "/mcp")
                              || oe_str_eq(path, OE_STR("/mcp"));

        if (mcp && strcmp(m, "tools/list") == 0) {
            *why = "the capture is `mcp.types.Tool.model_dump()` — NINE keys in "
                   "model_fields declaration order, from a third-party model, "
                   "with `meta` where the MCP specification says `_meta` "
                   "because http_server.py:936 omits by_alias=True. We emit "
                   "http_server.py:945-958, the reference's own FastMCP-free "
                   "branch: {name, description, inputSchema} and nothing else";
            return V_DIVERGENT;
        }
        if (mcp && strcmp(m, "tools/call") == 0) {
            const oe_json *p    = oe_obj_get(rpc, "params");
            oe_str         name = oe_str_cstr(oe_as_str(oe_obj_get(p, "name"),
                                                        ""));

            if (name.n == 0) {
                /* THE §0 ROW, AND IT REPLAYS. `params.name` is read by the
                 * DISPATCHER (http_server.py:967-975), above the has-tools test
                 * at :977 — so this answer is a fact about params and is the
                 * same on an environment with a tool surface and on one
                 * without. WART-27. Cases 83 and 84 are that pair. */
                *why = "";
                return V_REPLAY;
            }
            if (oe__tool_find(env_for_case(c)->tools, name) != NULL) {
                *why = "only the `result` VALUE diverges: the capture's five "
                       "keys are `fastmcp.client.client.CallToolResult."
                       "__dataclass_fields__` in declaration order, a @dataclass "
                       "serialised through __dict__ (which is why they are "
                       "snake_case where MCP says structuredContent/isError). "
                       "We emit the tool's return value bare, which is what "
                       "http_server.py:1034-1039 emits with no FastMCP client "
                       "in the loop";
                return V_DIVERGENT;
            }
            *why = "the reference's own two branches disagree about this row "
                   "and the corpus caught branch 2: -32603 \"Unknown tool: "
                   "'x'\". We answer branch 3's -32602 \"Tool not found: x\" "
                   "(http_server.py:1020-1025), because we emit branch 3's tool "
                   "SHAPE and one branch's decisions should not be mixed with "
                   "another's";
            return V_DIVERGENT;
        }
        if (mcp && strncmp(m, OE_SESSION_PREFIX, sizeof OE_SESSION_PREFIX - 1)
                       == 0) {
            *why = "GAP-19: the session extension is refused, and the refusal "
                   "is a demonstration. The reference's session table is the "
                   "same table the WebSocket capacity check reads, with no "
                   "timeout and a reaper that returns immediately — eight "
                   "unauthenticated POSTs disable the WS transport while POST "
                   "/reset keeps answering 200. There is no server state in "
                   "which the reference emits our message, so this is a "
                   "divergence in the whole sentence and not in one field";
            return V_DIVERGENT;
        }
        if (!mcp) {
            const oe_json *data = oe_obj_get(rpc, "data");
            oe_str         tool = oe_str_cstr(
                oe_as_str(oe_obj_get(data, "tool_name"), ""));

            /* THE TRAINER DOOR, AND IT DIVERGES IN ONE PLACE ONLY. A
             * `call_tool` naming a DECLARED tool carries the same FastMCP
             * dataclass in `result` that the agent door carries; everything
             * around it — `{"metadata":{},"tool_name":…,"result":…,
             * "error":null}` — is OpenEnv's own CallToolObservation and
             * replays. A `call_tool` naming nothing replays whole, because
             * there the sentence is OpenEnv's ToolError and `Unknown tool:
             * 'nope'` is FastMCP's f-string reproduced through pyrepr.c. */
            if (strcmp(oe_as_str(oe_obj_get(data, "type"), ""), "call_tool") == 0
                && oe__tool_find(env_for_case(c)->tools, tool) != NULL) {
                *why = "only the `result` VALUE diverges, and it is the same "
                       "FastMCP CallToolResult dataclass the agent door "
                       "carries. The shape around it is OpenEnv's own "
                       "CallToolObservation, and the other three frames of "
                       "this case replay byte for byte";
                return V_DIVERGENT;
            }
        }
        /* DIVERGENCE 8, BOTH HALVES. `GET /schema` is the document that tells a
         * consumer what `POST /step` takes; 8902's action model IS
         * `CallToolAction`, so it publishes `type`, `tool_name` and `arguments`
         * as properties AND enforces them. Ours publishes `metadata` alone and
         * enforces nothing on a tool action, because the sniff in
         * src/proto/decode.c runs ahead of the field validator. The pair is
         * captured rather than argued: the schema, and the 422 the reference
         * answers to an extra key our server accepts. */
        if (target_is(target, "/schema")) {
            *why = "divergence 8: the reference's action model here is the "
                   "pydantic CallToolAction, so its 3061 bytes carry `type`, "
                   "`tool_name` and `arguments` and a client can generate a "
                   "tool call from them. Ours is 1234 bytes describing "
                   "`metadata` alone, while the step door takes both tool "
                   "actions anyway — GAP-22's cost, held here as bytes. Case "
                   "88 is the same document on branch 3, and it REPLAYS";
            return V_DIVERGENT;
        }
        if (target_is(target, "/step") && action_has_extra_key(request, a)) {
            *why = "divergence 8, the behaviour half: the reference validates "
                   "a tool action against that model and answers 422 "
                   "extra_forbidden on `extra`. Our tool sniff runs before the "
                   "validator, so for any environment with a tool table the "
                   "two tool shapes bypass the published action model "
                   "entirely — we answer 200 and the full table";
            return V_DIVERGENT;
        }
        /* Everything else on 8902 is an ordinary OpenEnv exchange — a reset, a
         * discovery, an unknown tool — and falls through to REPLAY. */
    }

    /* GAP-21, AND IT IS THE ONE ROW THAT CORRECTED THE GAP'S OWN TEXT. Branch 3
     * does not check the published `inputSchema` — `{"amount":"seven"}` runs
     * and answers `"sevenseven"` — but it is NOT permissive: it reaches the
     * handler through `f(**arguments)`, so CPython refuses a non-mapping
     * `arguments` and any keyword the tool does not declare, before the body
     * runs. The schema is advertisement; the SIGNATURE is enforced. C has no
     * signature, so we enforce neither and answer a result where a conforming
     * server answers an error. */
    if (port == PORT_SRVONLY) {
        const oe_json *rpc  = rpc_of(request, a);
        const oe_json *p    = oe_obj_get(rpc, "params");
        const oe_json *args = oe_obj_get(p, "arguments");

        if (strcmp(oe_as_str(oe_obj_get(rpc, "method"), ""), "tools/call") == 0
            && oe_obj_get(args, "nope") != NULL) {
            *why = "GAP-21: `_bump() got an unexpected keyword argument "
                   "'nope'` is CPython's calling convention refusing an "
                   "undeclared keyword, not a validator and not the schema. "
                   "Nothing here inspects `arguments` at all, so the handler "
                   "runs and we answer {\"result\":2}. One of four rows of the "
                   "same mechanism, tabulated at GAP-21 in src/server/mcp.c";
            return V_DIVERGENT;
        }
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

/* One exchange, compared or contrasted. A REPLAY must match the capture byte
 * for byte; a DIVERGENT must be ANSWERED and must NOT match it.
 *
 * THE SECOND HALF IS NEW AND IT IS THE POINT OF FRAME GRANULARITY. A divergence
 * that quietly stopped diverging — because upstream changed, or because we
 * accidentally grew a FastMCP artefact — would otherwise be invisible: the case
 * would still be printed with its reason, and nothing would be comparing
 * anything. `V_DIVERGENT` now costs an assertion in both directions. */
static void judge(verdict v, const char *name, oe_str got, oe_str want)
{
    switch (v) {
    case V_REPLAY:
        oe_t_mem(__FILE__, __LINE__, name, got.p, got.n, want.p, want.n);
        return;
    case V_DIVERGENT:
        oe_t_true(__FILE__, __LINE__, name,
                  got.n != want.n || memcmp(got.p, want.p, got.n) != 0);
        return;
    case V_OUT_OF_SCOPE:
        /* Nothing is owed: the question was about a server this is not, so
         * neither agreement nor disagreement with the answer means anything. */
        return;
    }
}

static void replay_http(const oe_json *c, oe_arena *a, const char *name,
                        verdict v)
{
    oe_str  request = field(c, "request");
    oe_str  want    = strip_uncomputable_headers(field(c, "response"), a);
    oe_buf *got     = oe_buf_new(a);
    oe_err  e;

    e = oe_http_handle(env_for_case(c), request.p, request.n, a, got);
    oe_t_eqi(__FILE__, __LINE__, name, (long long) e, (long long) OE_OK);
    judge(v, name, oe_buf_str(got), want);
}

/* =============================================================================
 * 3. THE TALLY, AND WHAT IT PRINTS
 *
 * Counted per EXCHANGE, because that is what a verdict is about now. The case
 * count is derived at the end from the frames, so a case with one divergent
 * frame reports as SPLIT rather than as either whole thing — the arithmetic that
 * used to let three good frames leave the corpus with one bad one.
 * ========================================================================== */

/* A frame is printed ONE-INDEXED, matching how MCP-STORY.md §2.8 talks about
 * case 74 ("frames 1, 2 and 4 replay; frame 3 diverges"). The corpus array is
 * zero-indexed and a reader who has to translate is a reader who will
 * eventually translate wrong. */
static void report(const char *kind, int index, int frame, const char *name,
                   const char *why)
{
    if (frame < 0) {
        printf("      %-18s [%2d] %s\n", kind, index, name);
    } else {
        printf("      %-18s [%2d] frame %d of %s\n", kind, index, frame + 1,
               name);
    }
    printf("                            reason: %s\n", why);
}

static void tally(verdict v, int index, int frame, const char *name,
                  const char *why)
{
    n_exchanges++;
    switch (v) {
    case V_REPLAY:
        n_replayed++;
        return;
    case V_DIVERGENT:
        n_divergent++;
        report("EXPECTED-DIVERGENT", index, frame, name, why);
        return;
    case V_OUT_OF_SCOPE:
        n_out_of_scope++;
        report("OUT-OF-SCOPE", index, frame, name, why);
        return;
    }
}

/* =============================================================================
 * 4. WEBSOCKET
 *
 * One case is one connection is one session is one environment instance, and
 * `total` accumulating across the frames of case 48 is the whole difference
 * between this transport and the HTTP one.
 *
 * EVERY FRAME IS SENT, INCLUDING THE DIVERGENT ONES. A session is a state
 * machine and the capture is a recording of one path through it; dropping the
 * third frame of case 74 would leave the fourth being answered by an
 * environment that never ran the third, which is a different experiment. So the
 * verdict decides what is ASSERTED about the answer, never whether the frame
 * happens.
 * ========================================================================== */

static void replay_ws(const oe_json *c, oe_arena *msg, const char *name,
                      int index)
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
        const char    *why    = "";
        verdict        v;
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
         * CORPUS arena, which is a third arena and is never reset at all — and
         * so does the parse the classifier makes of `in`, which is why the
         * verdict is taken AFTER the reset and not before it. */
        oe_arena_reset(msg);
        v = classify(c, in, msg, &why);
        tally(v, index, (int) i, name, why);
        out = oe_buf_new(msg);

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
        judge(v, name, oe_buf_str(out), want);
    }

    oe_session_free(s);
    oe_arena_free(session);
}

/* =============================================================================
 * 5. THE DIVERGENCES, CHECKED RATHER THAN WAVED AT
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

/* THE AGENT DOOR, WHERE FIVE OF THE ELEVEN DIVERGENT EXCHANGES LIVE.
 *
 * `judge` already proves our answer differs from the capture. That is only half
 * of a divergence: "different" is also what a crash, a truncation and a typo
 * look like. So each row below pins the answer we DO give, byte for byte,
 * against the same request the reference was asked — which turns four
 * complaints about somebody else's bytes into four claims about ours.
 *
 * Every expectation here was read off `build/rel/bin/echo_tools` on a live
 * socket before it was typed, and the same four requests appear in the corpus
 * as cases 40, 41, 42 and 85. */
static void check_agent_door_divergence(oe_arena *a)
{
    /* clang-format off */
    static const struct { const char *body; const char *want; } ROWS[] = {
        /* Case 40. Three keys, camelCase, no `title`, no `outputSchema`, no
         * `icons`, no `annotations`, no `meta`, no `execution` — six of the
         * capture's nine keys are a library's and are gone. */
        { "{\"jsonrpc\": \"2.0\", \"method\": \"tools/list\", \"id\": 1}",
          "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"tools\":["
          "{\"name\":\"echo_message\",\"description\":\"Echo back the provided "
          "message.\",\"inputSchema\":" OE_ECHO_TOOLS_SCHEMA "},"
          "{\"name\":\"echo_with_length\",\"description\":\"Echo back the "
          "message with its length.\",\"inputSchema\":" OE_ECHO_TOOLS_SCHEMA
          "}]}}" },

        /* Case 41. The tool's return value, BARE. The capture wraps the same
         * string in five dataclass fields; `mcp_client.py:462-465` unwraps
         * `data` and discards the other four. */
        { "{\"jsonrpc\": \"2.0\", \"method\": \"tools/call\", \"id\": 2, "
          "\"params\": {\"name\": \"echo_message\", \"arguments\": "
          "{\"message\": \"Hello!\"}}}",
          "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":\"Hello!\"}" },

        /* Case 42, GAP-19. The reference's -32000 means "at capacity right
         * now" and carries the two counts; ours means "never supported here".
         * There is no server state in which the reference emits this sentence,
         * which is why the ledger LISTS the divergence instead of matching it. */
        { "{\"jsonrpc\": \"2.0\", \"method\": \"openenv/session/create\", "
          "\"id\": 1}",
          "{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{\"code\":-32000,\"message\":"
          "\"Session creation is not supported on this transport\","
          "\"data\":null}}" },

        /* Case 85. Branch 3's code and branch 3's sentence, because branch 3's
         * shape is what the row above emits. */
        { "{\"jsonrpc\": \"2.0\", \"method\": \"tools/call\", \"id\": 3, "
          "\"params\": {\"name\": \"x\"}}",
          "{\"jsonrpc\":\"2.0\",\"id\":3,\"error\":{\"code\":-32602,\"message\":"
          "\"Tool not found: x\",\"data\":null}}" }
    };
    /* clang-format on */
    size_t i;

    for (i = 0; i < sizeof ROWS / sizeof ROWS[0]; i++) {
        oe_buf *req = oe_buf_new(a);
        oe_buf *out = oe_buf_new(a);
        char    len[32];

        oe_buf_put_str(req, OE_STR("POST /mcp HTTP/1.1\r\nHost: h\r\n"
                                   "Content-Type: application/json\r\n"
                                   "Content-Length: "));
        (void) snprintf(len, sizeof len, "%lu",
                        (unsigned long) strlen(ROWS[i].body));
        oe_buf_put_str(req, oe_str_cstr(len));
        oe_buf_put_str(req, OE_STR("\r\nConnection: close\r\n\r\n"));
        oe_buf_put_str(req, oe_str_cstr(ROWS[i].body));

        T_EQ_INT(oe_http_handle(&OE_ECHO_TOOLS_ENV, oe_buf_str(req).p,
                                oe_buf_len(req), a, out),
                 OE_OK);
        {
            oe_str got = after_headers(oe_buf_str(out));

            T_EQ_MEM(got.p, got.n, ROWS[i].want, strlen(ROWS[i].want));
        }
    }

    /* AND THE ONE THING CASE 79 WAS CAPTURED FOR, which is not a key at all.
     * Every other `WS /mcp` case in the corpus is a flat error object, so until
     * that capture nothing pinned a SPACED NESTED document — and the spacing is
     * `json.dumps`'s default separators, which the reference gets for free and a
     * C writer has to be told about at every depth. The capture's nine keys
     * diverge; its whitespace does not, and this is where that is asserted. */
    {
        static const char *const LIST =
            "{\"jsonrpc\": \"2.0\", \"method\": \"tools/list\", \"id\": 1}";
        static const char *const WANT =
            "{\"jsonrpc\": \"2.0\", \"id\": 1, \"result\": {\"tools\": ["
            "{\"name\": \"echo_message\", \"description\": \"Echo back the "
            "provided message.\", \"inputSchema\": {\"additionalProperties\": "
            "false, \"properties\": {\"message\": {\"type\": \"string\", "
            "\"description\": \"The message to echo back\"}}, \"required\": "
            "[\"message\"], \"type\": \"object\"}}, "
            "{\"name\": \"echo_with_length\", \"description\": \"Echo back the "
            "message with its length.\", \"inputSchema\": "
            "{\"additionalProperties\": false, \"properties\": {\"message\": "
            "{\"type\": \"string\", \"description\": \"The message to echo "
            "back\"}}, \"required\": [\"message\"], \"type\": \"object\"}}]}}";
        oe_buf *out = oe_buf_new(a);

        T_EQ_INT(oe_ws_mcp_frame(&OE_ECHO_TOOLS_ENV, LIST, strlen(LIST), out),
                 OE_OK);
        T_EQ_MEM(oe_buf_str(out).p, oe_buf_len(out), WANT, strlen(WANT));
    }
}

/* =============================================================================
 * 6. THE TWO FRAMES THE CORPUS CANNOT CONTAIN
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
 * 7. THE SENTENCE THE WHOLE PROJECT IS BUILT TO MAKE LITERAL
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
 * 8. THE DUAL API BOUNDARY, AS AN ASSERTION — MCP-STORY.md §4, ORACLE 5
 *
 * The C twin of the eleven-frame transcript in §2.6, which is the sharpest thing
 * this architecture has to show and which nothing here could show until there
 * was a tool to call. ONE SESSION, ONE ENVIRONMENT INSTANCE, six frames:
 *
 *     state                      step_count 0
 *     step  call_tool            the TRAINER door
 *     state                      step_count 1   <- it moved
 *     {"type":"mcp"} tools/call  the AGENT door, same socket, same instance
 *     state                      step_count 1   <- it did not
 *
 * Against the live reference on 8902 that sequence moved `step_count` 0->1->2
 * for two trainer-door calls and then left it at 2 for two agent-door ones,
 * with `episode_id` constant across all of it — which is what makes it a proof
 * rather than a coincidence, and which is why every frame below shares one
 * `oe_session`.
 *
 * TWO THINGS ARE ASSERTED AND THEY ARE NOT THE SAME THING. That whatever the
 * environment counts moved EXACTLY ONCE is the boundary's observable half. That
 * `stepwise` was true and then false inside the handler is its author-facing
 * half — the bool the header promises you can read, read. A framework that
 * counted correctly while lying to the handler would pass the first and fail
 * the second.
 * ========================================================================== */

/* A purpose-built environment, because the claim is about a value only the
 * handler can see. `envs/echo_tools.c` and tests/echo_tools_env.h already count
 * steps the same way; what they cannot do is report the bool back out, and
 * adding a member to a fixture that replays a capture in order to test
 * something else is how a fixture stops being a mirror of the Python. */
typedef struct {
    int64_t calls;         /* every handler entry, either door */
    int64_t steps;         /* only the ones the trainer door made */
    bool    last_stepwise; /* what the handler was told, last time */
} two_door;

static oe_err two_door_tool(void *self, const oe_json *args, oe_tool_out *out)
{
    two_door *d = (two_door *) self;

    (void) args;
    d->calls++;
    d->last_stepwise = out->stepwise;
    if (out->stepwise) {
        d->steps++;
    }
    oe_tool_str(out, "ok");
    return OE_OK;
}

/* clang-format off */
static const oe_tool TWO_DOOR_TOOLS[] = {
    { "ping", "Answer on whichever door you arrived at.", NULL, NULL,
      two_door_tool },
    OE_TOOLS_END
};
/* clang-format on */

static oe_err two_door_reset(void *self, const oe_json *params, oe_obs *out)
{
    (void) params;
    (void) out;
    memset(self, 0, sizeof(two_door));
    return OE_OK;
}

static oe_err two_door_step(void *self, const oe_json *action, oe_obs *out)
{
    (void) self;
    (void) action;
    (void) out;
    return OE_OK;
}

/* `step_count` is the protocol's own field and carries the count that moved;
 * the other two are this environment's, and they exist to be read by the
 * assertions below rather than by any client. */
static oe_err two_door_state(void *self, oe_json *out)
{
    two_door *d = (two_door *) self;

    oe_obj_set_str(out, "episode_id", "ep-fixed");
    oe_obj_set_int(out, "step_count", d->steps);
    oe_obj_set_int(out, "calls", d->calls);
    oe_obj_set_bool(out, "last_stepwise", d->last_stepwise);
    return OE_OK;
}

static const oe_env TWO_DOOR_ENV = {
    .name          = "TwoDoorEnvironment",
    .description   = "TwoDoorEnvironment environment",
    .task_env_name = "two_door_env",
    .tools         = TWO_DOOR_TOOLS,
    .state_size    = sizeof(two_door),
    .reset         = two_door_reset,
    .step          = two_door_step,
    .state         = two_door_state
};

static void the_two_doors_disagree_about_what_a_step_is(void)
{
    static const char *const STATE = "{\"type\":\"state\"}";
    static const char *const TRAINER =
        "{\"type\":\"step\",\"data\":{\"type\":\"call_tool\","
        "\"tool_name\":\"ping\",\"arguments\":{}}}";
    static const char *const AGENT =
        "{\"type\":\"mcp\",\"data\":{\"jsonrpc\":\"2.0\",\"id\":9,"
        "\"method\":\"tools/call\",\"params\":{\"name\":\"ping\","
        "\"arguments\":{}}}}";

    oe_arena   *msg     = oe_arena_new(0, OE_MSG_ARENA_MAX);
    oe_arena   *session = oe_arena_new(0, OE_SESSION_ARENA_MAX);
    oe_session *s       = NULL;
    oe_buf     *out;
    bool        closing = false;

    {
        oe_buf *greet = oe_buf_new(msg);

        T_EQ_INT(oe_session_open(&TWO_DOOR_ENV, 0, 8, session, &s, greet,
                                 &closing),
                 OE_OK);
        T_TRUE(s != NULL && oe_buf_len(greet) == 0);
    }

    /* Frame 1: nothing has happened yet. */
    out = oe_buf_new(msg);
    T_EQ_INT(oe_session_frame(s, STATE, strlen(STATE), out, &closing), OE_OK);
    expect_bytes(out,
                 "{\"type\":\"state\",\"data\":{\"episode_id\":\"ep-fixed\","
                 "\"step_count\":0,\"calls\":0,\"last_stepwise\":false}}");

    /* Frame 2: the TRAINER door. A tool call is a step, and the answer has
     * somewhere to put `reward` and `done` — both null/false here, which is
     * what the reference's echo environment answers for every tool call it has
     * ever been captured answering. */
    out = oe_buf_new(msg);
    T_EQ_INT(oe_session_frame(s, TRAINER, strlen(TRAINER), out, &closing),
             OE_OK);
    expect_bytes(out,
                 "{\"type\":\"observation\",\"data\":{\"observation\":"
                 "{\"metadata\":{},\"tool_name\":\"ping\",\"result\":\"ok\","
                 "\"error\":null},\"reward\":null,\"done\":false}}");

    /* Frame 3: it moved, and the handler was told it was a step. */
    out = oe_buf_new(msg);
    T_EQ_INT(oe_session_frame(s, STATE, strlen(STATE), out, &closing), OE_OK);
    expect_bytes(out,
                 "{\"type\":\"state\",\"data\":{\"episode_id\":\"ep-fixed\","
                 "\"step_count\":1,\"calls\":1,\"last_stepwise\":true}}");

    /* Frame 4: the AGENT door, on the SAME socket and the same instance. The
     * answer is a bare JSON-RPC result with nowhere to put a reward. */
    out = oe_buf_new(msg);
    T_EQ_INT(oe_session_frame(s, AGENT, strlen(AGENT), out, &closing), OE_OK);
    expect_bytes(out,
                 "{\"type\":\"mcp\",\"data\":{\"jsonrpc\":\"2.0\",\"id\":9,"
                 "\"result\":\"ok\"}}");

    /* Frame 5: THE WHOLE POINT. The tool ran — `calls` is 2 — and the step
     * count did not move. `last_stepwise` is the same fact from inside the
     * handler, and it flipped. */
    out = oe_buf_new(msg);
    T_EQ_INT(oe_session_frame(s, STATE, strlen(STATE), out, &closing), OE_OK);
    expect_bytes(out,
                 "{\"type\":\"state\",\"data\":{\"episode_id\":\"ep-fixed\","
                 "\"step_count\":1,\"calls\":2,\"last_stepwise\":false}}");
    T_TRUE(!closing);

    oe_session_free(s);
    oe_arena_free(session);
    oe_arena_free(msg);
}

/* `after_headers` gives a slice and the expectation is a literal; this is the
 * one line that joins them. */
#define T_EQ_MEM_STR(slice, lit)                                               \
    do {                                                                       \
        oe_str oe_t_s_ = (slice);                                              \
        T_EQ_MEM(oe_t_s_.p, oe_t_s_.n, "" lit, sizeof(lit) - 1);               \
    } while (0)

/* THE FIXTURE'S ARITHMETIC IS TOTAL, AND THIS IS THE ROW THAT PROVES IT.
 *
 * `srvonly_env.h`'s `bump` is `amount * 2` over a value an unauthenticated peer
 * chooses and nothing validates (GAP-21). Unsaturated it was signed overflow —
 * undefined behaviour, and under the SAN pass of `make test` an abort rather
 * than a wrap:
 *
 *   tests/srvonly_env.h:79: runtime error: signed integer overflow:
 *       9223372036854775807 * 2 cannot be represented in type 'long int'
 *
 * Nothing reached it: the corpus sends `{"amount":21}` and fuzz_tool.c drives
 * echo_tools_env.h instead, so the whole suite was one capture away from red at
 * a line no reviewer was looking at. This test is that capture, written by hand
 * because the reference cannot supply it — 8906 answers the bignum
 * `18446744073709551614`, which no `int64_t` holds. Divergence 6's family. */
static void the_srvonly_mirror_saturates_where_python_grows(void)
{
    static const char *const REQ =
        "POST /mcp HTTP/1.1\r\nHost: x\r\nContent-Type: application/json\r\n"
        "Content-Length: 114\r\n\r\n"
        "{\"jsonrpc\":\"2.0\",\"method\":\"tools/call\",\"id\":2,\"params\":"
        "{\"name\":\"bump\",\"arguments\":{\"amount\":9223372036854775807}}}";
    static const char *const MIN =
        "POST /mcp HTTP/1.1\r\nHost: x\r\nContent-Type: application/json\r\n"
        "Content-Length: 115\r\n\r\n"
        "{\"jsonrpc\":\"2.0\",\"method\":\"tools/call\",\"id\":3,\"params\":"
        "{\"name\":\"bump\",\"arguments\":{\"amount\":-9223372036854775808}}}";

    oe_arena *a   = oe_arena_new(0, OE_MSG_ARENA_MAX);
    oe_buf   *out = oe_buf_new(a);

    T_EQ_INT(oe_http_handle(&OE_SRVONLY_ENV, REQ, strlen(REQ), a, out), OE_OK);
    T_EQ_MEM_STR(after_headers(oe_buf_str(out)),
                 "{\"jsonrpc\":\"2.0\",\"id\":2,"
                 "\"result\":9223372036854775807}");

    oe_arena_reset(a);
    out = oe_buf_new(a);
    T_EQ_INT(oe_http_handle(&OE_SRVONLY_ENV, MIN, strlen(MIN), a, out), OE_OK);
    T_EQ_MEM_STR(after_headers(oe_buf_str(out)),
                 "{\"jsonrpc\":\"2.0\",\"id\":3,"
                 "\"result\":-9223372036854775808}");

    /* And the ordinary row still answers what the corpus says it answers, so
     * the saturation cannot have moved anything a capture pins. */
    oe_arena_reset(a);
    out = oe_buf_new(a);
    {
        static const char *const OK21 =
            "POST /mcp HTTP/1.1\r\nHost: x\r\nContent-Type: application/json\r\n"
            "Content-Length: 97\r\n\r\n"
            "{\"jsonrpc\":\"2.0\",\"method\":\"tools/call\",\"id\":2,\"params\":"
            "{\"name\":\"bump\",\"arguments\":{\"amount\":21}}}";

        T_EQ_INT(oe_http_handle(&OE_SRVONLY_ENV, OK21, strlen(OK21), a, out),
                 OE_OK);
        T_EQ_MEM_STR(after_headers(oe_buf_str(out)),
                     "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":42}");
    }
    oe_arena_free(a);
}

/* =============================================================================
 * 9. THE RUN
 * ========================================================================== */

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
        const oe_json *c    = oe_json_at(cases, i);
        int            was_r = n_replayed;
        int            was_d = n_divergent;
        int            was_o = n_out_of_scope;
        char           name[160];

        (void) label_of(c, name, sizeof name);
        oe_t_case = name;

        if (oe_t_is_verbose()) {
            printf("  - [%2d] %s\n", (int) i, name);
        }
        oe_arena_reset(msg);
        if (oe_str_eq(field(c, "kind"), OE_STR("http"))) {
            /* One HTTP message is one exchange, so the case and the exchange
             * are the same thing and the verdict is taken here. A WebSocket
             * case takes one verdict per frame, inside replay_ws. */
            const char *why = "";
            verdict     v   = classify(c, field(c, "request"), msg, &why);

            tally(v, (int) i, -1, name, why);
            if (v != V_OUT_OF_SCOPE) {
                replay_http(c, msg, name, v);
            }
        } else {
            replay_ws(c, msg, name, (int) i);
        }

        /* THE CASE-LEVEL ARITHMETIC IS DERIVED AND NEVER DECLARED. A case is
         * whatever its exchanges were, and the third bucket — a case whose
         * frames disagreed — is the one that could not exist before this task.
         * Case 74 is its only member, and naming it a SPLIT rather than
         * rounding it to either whole verdict is the honest report. */
        n_cases++;
        if (n_replayed > was_r
            && (n_divergent > was_d || n_out_of_scope > was_o)) {
            n_cases_split++;
        } else if (n_replayed > was_r) {
            n_cases_replayed++;
        } else {
            n_cases_unreplayed++;
        }
    }

    oe_t_case = "the_divergences_are_still_checked";
    oe_arena_reset(msg);
    check_openapi_divergence(msg);
    oe_arena_reset(msg);
    check_production_divergence(msg);
    oe_arena_reset(msg);
    check_agent_door_divergence(msg);

    printf("  ------------------------------------------------------------\n");
    printf("  REPLAYED            %3d exchanges, byte for byte\n", n_replayed);
    printf("  EXPECTED-DIVERGENT  %3d exchanges\n", n_divergent);
    printf("  OUT-OF-SCOPE        %3d exchanges\n", n_out_of_scope);
    printf("  ------------------------------------------------------------\n");
    printf("  %d cases -> %d exchanges: %d replay whole, %d do not,"
           " %d split\n",
           n_cases, n_exchanges, n_cases_replayed, n_cases_unreplayed,
           n_cases_split);
    printf("  ------------------------------------------------------------\n");

    oe_arena_free(msg);
    oe_arena_free(corpus);
}

/* Every EXCHANGE must land in exactly one bucket, and the buckets must add up.
 * A classifier that quietly dropped one would otherwise be invisible.
 *
 * THE NUMBERS ARE DERIVED FROM THE CORPUS AND THEN WRITTEN DOWN HERE, which is
 * the opposite of choosing them. 66 HTTP cases are 66 exchanges; 25 WebSocket
 * cases carry 40 frames between them; 66 + 40 = 106, and the three buckets have
 * to be that. The individual bucket sizes are what the classifier's rules
 * produce, and the whole value of writing them down is that a rule which
 * silently starts matching one more exchange fails HERE rather than passing
 * quietly with a different corpus underneath it.
 *
 * WHERE THE FOURTEEN COME FROM, so that a future reader can check the
 * arithmetic without re-running anything: /openapi.json twice (cases 4 and 47),
 * the three production 404s (43-45), six MCP rows — 40 and 79's nine-key `Tool`
 * dumps on the two agent doors, 41 and 74's third frame carrying FastMCP's
 * `CallToolResult` in `result`, 42's session extension, and 85's branch-2 error
 * code — and three that arrived with the review of that work: 87 and 89, the
 * two halves of divergence 8 (`GET /schema` does not describe the tool actions,
 * and the extra key the reference refuses on the strength of it), and 90,
 * GAP-21's `f(**arguments)` row.
 *
 * CASE 88 IS THE ONE WORTH NOTICING IN THE OTHER COLUMN. It is `GET /schema` on
 * 8906 — branch 3, the branch whose tool shape we emit — and it REPLAYS byte
 * for byte. So the divergence in 87 is not "our schema generator is worse": it
 * is that the reference's tool actions are pydantic action CLASSES and ours are
 * a sniff, and only an environment whose `action_cls` is one of those two gets
 * them in its document. */
static void every_case_is_accounted_for(void)
{
    T_EQ_INT(n_replayed + n_divergent + n_out_of_scope, n_exchanges);
    T_EQ_INT(n_exchanges, 106);
    T_EQ_INT(n_replayed, 92);
    T_EQ_INT(n_divergent, 14);

    /* AND IT IS ZERO, which is a claim and not an absence. Every exchange in
     * the corpus is now either reproduced byte for byte or answered
     * deliberately differently with the reason named down to the field; nothing
     * is set aside as being about a server this is not. The bucket survives so
     * that a future capture CAN be set aside — and so that doing so costs
     * somebody this line. */
    T_EQ_INT(n_out_of_scope, 0);

    /* The case-level view, derived in the loop and asserted here so that the
     * one SPLIT case cannot quietly become two. 77 + 13 + 1 = 91. */
    T_EQ_INT(n_cases, 91);
    T_EQ_INT(n_cases_replayed, 77);
    T_EQ_INT(n_cases_unreplayed, 13);
    T_EQ_INT(n_cases_split, 1);
    T_EQ_INT(n_cases_replayed + n_cases_unreplayed + n_cases_split, n_cases);
}

int main(void)
{
    replay_the_corpus();
    T_RUN(every_case_is_accounted_for);
    T_RUN(capacity_is_refused_after_the_upgrade_not_before);
    T_RUN(an_environment_that_cannot_be_built_is_a_factory_error);
    T_RUN(http_cannot_hold_an_episode_and_the_websocket_can);
    T_RUN(the_two_doors_disagree_about_what_a_step_is);
    T_RUN(the_srvonly_mirror_saturates_where_python_grows);
    return T_SUMMARY("t_replay");
}
