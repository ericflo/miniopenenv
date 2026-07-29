/* t_jsonrpc.c — /mcp answers the captured bytes, on all three of its wires.
 *
 * THE ORACLE IS CORPUS CASES 31-38 (POST /mcp), 67 (`{"type":"mcp"}` over
 * /ws) and 68-69 (WS /mcp). Every expected string below was copied out of
 * tests/fixtures/reference-corpus.json and none was copied out of a C
 * function.
 *
 * The case that earns this file its place is
 * `one_dialect_three_framings_and_the_spacing_is_the_difference`: cases 67 and
 * 68 are the same request, answered by the same process, in the same second,
 * and their bytes differ in exactly the spaces after `:` and `,`. A reader who
 * has just been told there are three JSON encoders in this program can watch
 * two of them disagree about one object.
 *
 * THE SECOND ORACLE IS NOT IN THE CORPUS AT ALL, and saying so is part of the
 * test. Corpus cases 40-42 are `tools/list`, `tools/call` and
 * `openenv/session/create` against the reference's echo environment, which
 * exposes a FastMCP tool surface — so cases 40 and 41 are `mcp.types.Tool`'s
 * nine-key `model_dump()` and `fastmcp.client.client.CallToolResult`'s five
 * fields, two third-party models we decline to be. What we emit instead is the
 * reference's OWN FastMCP-free branch (`http_server.py:945-958` and
 * `:1010-1021`), which nothing in the capture recorded because no captured
 * environment took it. So I ran one: an `mcp_server`-only environment on
 * 127.0.0.1:8908, declaring the same two tools this file declares, and the
 * transcript is quoted in full above `a_tool_table_is_three_keys_and_camelCase`.
 * Every tool expectation below was written from THAT and not from a C function.
 *
 * Case 42 is still `a_session_method_comes_back_to_the_caller` and GAP-19; case
 * 39 is `GET /mcp` -> 405, which is decided by the route table's method mask
 * and is asserted in t_routes.c.
 */

#include "t.h"

#include "openenv/openenv.h"
#include "proto/jsonrpc.h"
#include "proto/openapi.h"
#include "proto/routes.h"
#include "proto/schema.h"
#include "proto/tool.h"
#include "proto/types.h"
#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/err.h"
#include "wire/json.h"
#include "wire/json_write.h"
#include "wire/str.h"
#include "wire/utf8.h"

#include <stddef.h>
#include <string.h>

#define KIB(n) ((size_t) (n) * (size_t) 1024)

/* =============================================================================
 * The captured bytes
 * ========================================================================== */

/* clang-format off */

/* Corpus case 31: POST /mcp, body "notjson". */
#define CASE_31 \
    "{\"jsonrpc\":\"2.0\",\"id\":null," \
    "\"error\":{\"code\":-32700,\"message\":\"Parse error\",\"data\":null}}"

/* Corpus case 32: POST /mcp, body {}. The message is pydantic's own
 * ValidationError rendering, and it is on the wire. */
#define CASE_32 \
    "{\"jsonrpc\":\"2.0\",\"id\":null,\"error\":{\"code\":-32600,\"message\":" \
    "\"Invalid request: 2 validation errors for JsonRpcRequest" \
    "\\njsonrpc\\n  Field required [type=missing, input_value={}, " \
    "input_type=dict]\\n    For further information visit " \
    "https://errors.pydantic.dev/2.13/v/missing" \
    "\\nmethod\\n  Field required [type=missing, input_value={}, " \
    "input_type=dict]\\n    For further information visit " \
    "https://errors.pydantic.dev/2.13/v/missing\",\"data\":null}}"

/* Corpus case 33: tools/list on a non-MCP environment. */
#define CASE_33 \
    "{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{\"code\":-32603," \
    "\"message\":\"Environment does not support MCP\",\"data\":null}}"

/* Corpus case 34: an unknown method, echoed back. */
#define CASE_34 \
    "{\"jsonrpc\":\"2.0\",\"id\":3,\"error\":{\"code\":-32601," \
    "\"message\":\"Method not found: foo/bar\",\"data\":null}}"

/* Corpus case 35: jsonrpc "1.0". Note the id: the request carried 1. */
#define CASE_35 \
    "{\"jsonrpc\":\"2.0\",\"id\":null,\"error\":{\"code\":-32600,\"message\":" \
    "\"Invalid request: 1 validation error for JsonRpcRequest" \
    "\\njsonrpc\\n  Input should be '2.0' [type=literal_error, " \
    "input_value='1.0', input_type=str]\\n    For further information visit " \
    "https://errors.pydantic.dev/2.13/v/literal_error\",\"data\":null}}"

/* Corpus case 37: a notification — no id — answered anyway. */
#define CASE_37 \
    "{\"jsonrpc\":\"2.0\",\"id\":null,\"error\":{\"code\":-32603," \
    "\"message\":\"Environment does not support MCP\",\"data\":null}}"

/* Corpus case 38: "params":[1]. -32600, and not -32602. */
#define CASE_38 \
    "{\"jsonrpc\":\"2.0\",\"id\":null,\"error\":{\"code\":-32600,\"message\":" \
    "\"Invalid request: 1 validation error for JsonRpcRequest" \
    "\\nparams\\n  Input should be a valid dictionary [type=dict_type, " \
    "input_value=[1], input_type=list]\\n    For further information visit " \
    "https://errors.pydantic.dev/2.13/v/dict_type\",\"data\":null}}"

/* Corpus case 67: the same JSON-RPC object, wrapped in a /ws frame. COMPACT. */
#define CASE_67 \
    "{\"type\":\"mcp\",\"data\":{\"jsonrpc\":\"2.0\",\"id\":1," \
    "\"error\":{\"code\":-32603," \
    "\"message\":\"Environment does not support MCP\",\"data\":null}}}"

/* Corpus case 68: the same object again, on WS /mcp. SPACED. */
#define CASE_68 \
    "{\"jsonrpc\": \"2.0\", \"id\": 1, \"error\": {\"code\": -32603, " \
    "\"message\": \"Environment does not support MCP\", \"data\": null}}"

/* Corpus case 69: WS /mcp, body "notjson". The message the HTTP path does not
 * have. */
#define CASE_69 \
    "{\"jsonrpc\": \"2.0\", \"id\": null, \"error\": {\"code\": -32700, " \
    "\"message\": \"Parse error: Expecting value: line 1 column 1 (char 0)\", " \
    "\"data\": null}}"

/* ORACLE 3 (MCP-STORY.md section 4), and it is not a corpus case yet — the
 * re-capture that gives it a number is a later task. These bytes were taken by
 * hand from the LIVE reference and the commands are here so the next reader can
 * take them again:
 *
 *   $ curl -s -X POST 127.0.0.1:8901/mcp -H 'Content-Type: application/json' \
 *       -d '{"jsonrpc":"2.0","id":1,"method":"tools/call","params":{}}'
 *   {"jsonrpc":"2.0","id":1,"error":{"code":-32602,
 *    "message":"Missing 'name' in params","data":null}}
 *
 * 8901 is `interop/probe_env.py`, which has NO tool surface — it is the twin of
 * `envs/counter.c`. That is the whole point of the row: the reference reads
 * `params["name"]` before it asks whether tools exist, so the environment that
 * supports nothing still answers about the params. The same bytes came back
 * from 8902 (`echo_env`, which HAS a FastMCP tool surface), from `WS /mcp` and
 * from `{"type":"mcp"}` on `/ws`. Five measurements, one sentence. */
#define MISSING_NAME_HTTP \
    "{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{\"code\":-32602," \
    "\"message\":\"Missing 'name' in params\",\"data\":null}}"

/* The same object on WS /mcp — WART-13's spaces, and nothing else. */
#define MISSING_NAME_WS_BARE \
    "{\"jsonrpc\": \"2.0\", \"id\": 1, \"error\": {\"code\": -32602, " \
    "\"message\": \"Missing 'name' in params\", \"data\": null}}"

/* And inside a /ws frame. Compact again. */
#define MISSING_NAME_WS_ENVELOPE \
    "{\"type\":\"mcp\",\"data\":{\"jsonrpc\":\"2.0\",\"id\":1," \
    "\"error\":{\"code\":-32602," \
    "\"message\":\"Missing 'name' in params\",\"data\":null}}}"

/* WART-12 again, on the new branch: no id, answered anyway, id null. Taken
 * from 8901 with the id member simply omitted from the request. */
#define MISSING_NAME_HTTP_NOTIFICATION \
    "{\"jsonrpc\":\"2.0\",\"id\":null,\"error\":{\"code\":-32602," \
    "\"message\":\"Missing 'name' in params\",\"data\":null}}"

/* The requests, verbatim from the same cases. The reference client sends
 * SPACED JSON — these are exactly the bytes the capture recorded. */
#define REQ_TOOLS_LIST "{\"jsonrpc\": \"2.0\", \"method\": \"tools/list\", \"id\": 1}"

/* clang-format on */

/* =============================================================================
 * Scaffolding
 * ========================================================================== */

static oe_arena *arena_new(void)
{
    oe_arena *a = oe_arena_new(0, KIB(256));

    T_TRUE(a != NULL);
    return a;
}

#define T_SLICE_IS(sl, want)                                                   \
    do {                                                                       \
        oe_str oe_t_s_ = (sl);                                                 \
        T_EQ_MEM(oe_t_s_.p, oe_t_s_.n, "" want, sizeof(want) - 1);             \
    } while (0)

/* --- the environment this file answers as ---------------------------------
 *
 * Two tools, and they are the two the reference's own `mcp_server`-only branch
 * served on 8908 when the four error rows below were captured: one with a
 * described, defaulted argument and one with no description and no arguments
 * at all. The second is WART-28 in a fixture — `"description":""` and
 * `"inputSchema":{}` are what `or ""` and `or {}` produce, and a table with
 * only well-documented tools in it would never have shown that.
 *
 * The handler is the whole author contract in six lines: read an argument with
 * a fallback, put a value in the answer, return. Nothing validated `args`, and
 * `oe_obj_get_int`'s fallback is why that costs the author nothing (GAP-21). */
static oe_err t_bump(void *self, const oe_json *args, oe_tool_out *out)
{
    int64_t amount = oe_obj_get_int(args, "amount", 1);

    (void) self;
    if (amount < 0) {
        oe_tool_fail(out, OE_TOOLERR_EXECUTION, "amount must not be negative");
        return OE_EVALID;
    }
    oe_tool_int(out, amount * 2);
    return OE_OK;
}

static oe_err t_cat(void *self, const oe_json *args, oe_tool_out *out)
{
    (void) self;
    (void) args;
    oe_tool_str(out, "meow");
    return OE_OK;
}

static const oe_field BUMP_ARGS[] = {
    { "amount", OE_F_INT, "1", "How much" },
    OE_FIELDS_END
};

static const oe_tool PROBE_TOOLS[] = {
    { "bump", "Double the amount.", BUMP_ARGS, NULL, t_bump },
    { "cat", NULL, NULL, NULL, t_cat },
    OE_TOOLS_END
};

static oe_env probe_env(bool with_tools)
{
    oe_env env;

    memset(&env, 0, sizeof env);
    env.name  = "ProbeEnvironment";
    env.tools = with_tools ? PROBE_TOOLS : NULL;
    return env;
}

/* THE MINI-HOST, AND IT IS THE POINT OF THE FILE.
 *
 * Dispatch, resolve, write — the shape jsonrpc.h documents and src/server/mcp.c
 * uses, with a tool table added and a session table still absent. Every byte
 * asserted below comes out of this function, so the ORDER in it is under test
 * as much as the writers are: the session resolution is first (WART-26), the
 * tool-table substitution asks oe__rpc_wants_tool_table rather than testing the
 * method itself, and the four `tools/call` rows are a switch that -Wswitch-enum
 * keeps exhaustive.
 *
 * `env` may have no tools, which is the state every environment this project
 * shipped before now is in, and then the answers are byte for byte the ones the
 * corpus recorded. It asserts the two things a caller may assume: that a
 * protocol failure is reported inside the call rather than as a return value,
 * and that the writer finished a complete document. */
static void run_tool_call(oe_arena *a, const oe_env *env, oe_rpc_call *call,
                          oe_jw *w)
{
    const oe_tool *tool;
    oe_tool_out    out;
    oe_str         name = oe_str_empty();

    if (env->tools == NULL) {
        oe__rpc_fail_no_mcp(call);
        oe__rpc_write_call(w, call);
        return;
    }
    (void) oe_json_str(call->tool_name, &name);
    tool = oe__tool_find(env->tools, name);
    if (tool == NULL) {
        oe__rpc_fail_tool_not_found(call, call->tool_name, a);
        oe__rpc_write_call(w, call);
        return;
    }

    /* false: this is the AGENT door. The answer is a bare JSON-RPC result with
     * nowhere to put a reward, so `reward` and `done` are not read. */
    T_TRUE(oe__tool_out_init(&out, a, false));
    if (tool->call(NULL, call->arguments, &out) != OE_OK
        || out.error != OE_TOOLERR_NONE) {
        oe__rpc_fail_tool_error(call, oe_str_cstr(out.message));
        oe__rpc_write_call(w, call);
        return;
    }
    oe__rpc_write_result(w, call->id, out.result);
}

static oe_str answer_slice(oe_arena *a, oe_str doc, oe_rpc_framing framing,
                           const oe_env *env)
{
    oe_buf     *out = oe_buf_new(a);
    oe_rpc_call call;
    oe_jw       w;

    T_EQ_INT(oe__rpc_dispatch_bytes(a, doc, framing, &call), OE_OK);

    if (call.session_id.n > 0) {
        oe__rpc_fail_unknown_session(&call, call.session_id);
    }

    oe__rpc_open(&w, out, framing);

    if (env->tools != NULL && oe__rpc_wants_tool_table(&call)) {
        oe_schema_fault fault;

        T_EQ_INT(oe__rpc_write_tools_list(&w, call.id, env, a, &fault), OE_OK);
    } else {
        switch (call.todo) {
        case OE_RPC_DO_ERROR:
            oe__rpc_write_call(&w, &call);
            break;
        case OE_RPC_DO_TOOL_CALL:
            run_tool_call(a, env, &call, &w);
            break;
        case OE_RPC_DO_SESSION_CREATE:
        case OE_RPC_DO_SESSION_CLOSE:
            /* No session table here either, which is what src/server/mcp.c
             * says too. The two cases that reach these arms assert on `todo`
             * themselves and never on bytes. */
            oe__rpc_write_error(&w, call.id, OE_RPC_SERVER_ERROR,
                                OE_STR("no sessions"), NULL);
            break;
        }
    }

    oe__rpc_close(&w, framing);
    T_EQ_INT(oe_jw_finish(&w), OE_OK);

    return oe_buf_str(out);
}

static oe_str answer_env(oe_arena *a, const char *doc, oe_rpc_framing framing,
                         const oe_env *env)
{
    return answer_slice(a, oe_str_cstr(doc), framing, env);
}

/* The environment every case written before tool tables existed answers as. */
static oe_str answer(oe_arena *a, const char *doc, oe_rpc_framing framing)
{
    oe_env env = probe_env(false);

    return answer_env(a, doc, framing, &env);
}

static oe_str http_answer(oe_arena *a, const char *doc)
{
    return answer(a, doc, OE_RPC_FRAMING_HTTP);
}

/* =============================================================================
 * The dialect
 * ========================================================================== */

static void the_four_method_names_are_a_closed_set(void)
{
    T_EQ_STR(oe_rpc_method_name(OE_RPC_TOOLS_LIST), "tools/list");
    T_EQ_STR(oe_rpc_method_name(OE_RPC_TOOLS_CALL), "tools/call");
    T_EQ_STR(oe_rpc_method_name(OE_RPC_SESSION_CREATE), "openenv/session/create");
    T_EQ_STR(oe_rpc_method_name(OE_RPC_SESSION_CLOSE), "openenv/session/close");

    T_EQ_INT(oe_rpc_method_of(OE_STR("tools/list")), OE_RPC_TOOLS_LIST);
    T_EQ_INT(oe_rpc_method_of(OE_STR("openenv/session/close")),
             OE_RPC_SESSION_CLOSE);

    /* Exact bytes: the reference compares Python strings, which fold nothing
     * and trim nothing. Each of these is a -32601 with its own spelling
     * echoed back, not a method. */
    T_EQ_INT(oe_rpc_method_of(OE_STR("Tools/List")), OE_RPC_UNKNOWN);
    T_EQ_INT(oe_rpc_method_of(OE_STR("tools/list ")), OE_RPC_UNKNOWN);
    T_EQ_INT(oe_rpc_method_of(OE_STR("tools")), OE_RPC_UNKNOWN);
    T_EQ_INT(oe_rpc_method_of(OE_STR("")), OE_RPC_UNKNOWN);
    T_EQ_INT(oe_rpc_method_of(OE_STR("initialize")), OE_RPC_UNKNOWN);
}

/* WART-23. A batch is legal JSON-RPC 2.0 and is answered PARSE ERROR here,
 * because `JsonRpcRequest(**payload)` splats a list and raises TypeError into
 * a blanket except. Every non-object document takes the same path. */
static void anything_that_is_not_an_object_is_a_parse_error(void)
{
    oe_arena *a = arena_new();

    T_SLICE_IS(http_answer(a, "notjson"), CASE_31);                  /* case 31 */
    T_SLICE_IS(http_answer(a, "[{\"jsonrpc\": \"2.0\", \"method\": "
                              "\"tools/list\", \"id\": 1}]"),
               CASE_31);                                             /* case 36 */
    T_SLICE_IS(http_answer(a, "5"), CASE_31);
    T_SLICE_IS(http_answer(a, "\"hi\""), CASE_31);
    T_SLICE_IS(http_answer(a, "null"), CASE_31);
    T_SLICE_IS(http_answer(a, ""), CASE_31);
    T_SLICE_IS(http_answer(a, "   "), CASE_31);

    oe_arena_free(a);
}

/* The bare message and the positioned one are two code paths in the reference
 * and two branches here. Same bytes in; two sentences out. */
static void the_parse_error_message_differs_by_transport(void)
{
    oe_arena *a = arena_new();

    T_SLICE_IS(http_answer(a, "notjson"), CASE_31);
    T_SLICE_IS(answer(a, "notjson", OE_RPC_FRAMING_WS_BARE), CASE_69);

    oe_arena_free(a);
}

/* The renderer that reproduces a Python exception's str(). Three captured
 * messages, three different slugs. */
static void an_invalid_request_carries_pydantics_own_prose(void)
{
    oe_arena *a = arena_new();

    T_SLICE_IS(http_answer(a, "{}"), CASE_32);
    T_SLICE_IS(http_answer(a, "{\"jsonrpc\": \"1.0\", \"method\": "
                              "\"tools/list\", \"id\": 1}"),
               CASE_35);
    /* WART-24: the model rejects a non-object `params` before any method is
     * looked at, so this is -32600 and never -32602. */
    T_SLICE_IS(http_answer(a, "{\"jsonrpc\": \"2.0\", \"method\": "
                              "\"tools/list\", \"params\": [1], \"id\": 1}"),
               CASE_38);

    oe_arena_free(a);
}

/* WART-25. Cases 35 and 38 both carry `"id": 1` and both come back with
 * `"id":null`, because the reference reads the id off the VALIDATED object and
 * an invalid request never produces one. The two assertions above already
 * prove it; this one names it, so a future reader who "fixes" the id sees a
 * test called after the reason. */
static void a_failed_validation_loses_the_clients_correlation_id(void)
{
    oe_arena   *a = arena_new();
    oe_rpc_call call;

    T_EQ_INT(oe__rpc_dispatch_bytes(a, OE_STR("{\"jsonrpc\": \"1.0\", "
                                              "\"method\": \"tools/list\", "
                                              "\"id\": 7}"),
                                    OE_RPC_FRAMING_HTTP, &call),
             OE_OK);
    T_EQ_INT(call.code, OE_RPC_INVALID_REQUEST);
    T_TRUE(call.id == NULL);

    /* ...while a request that DOES validate keeps it, even when the answer is
     * an error. Corpus case 34: id 3, code -32601. */
    T_EQ_INT(oe__rpc_dispatch_bytes(a, OE_STR("{\"jsonrpc\": \"2.0\", "
                                              "\"method\": \"foo/bar\", "
                                              "\"id\": 3}"),
                                    OE_RPC_FRAMING_HTTP, &call),
             OE_OK);
    T_EQ_INT(call.code, OE_RPC_METHOD_NOT_FOUND);
    T_TRUE(call.id != NULL);
    T_EQ_INT(oe_json_int(call.id, -1), 3);

    oe_arena_free(a);
}

/* An extra key is one more complaint, reported after every declared field.
 * Not in the corpus; the shape is [probed] in REFERENCE-NOTES.md section 3.9
 * and the slug and message come from the same table validate.c uses. */
static void an_undeclared_key_is_forbidden_and_reported_last(void)
{
    oe_arena *a = arena_new();

    T_SLICE_IS(
        http_answer(a, "{\"jsonrpc\": \"2.0\", \"method\": \"tools/list\", "
                       "\"_meta\": {}}"),
        "{\"jsonrpc\":\"2.0\",\"id\":null,\"error\":{\"code\":-32600,"
        "\"message\":\"Invalid request: 1 validation error for JsonRpcRequest"
        "\\n_meta\\n  Extra inputs are not permitted "
        "[type=extra_forbidden, input_value={}, input_type=dict]"
        "\\n    For further information visit "
        "https://errors.pydantic.dev/2.13/v/extra_forbidden\",\"data\":null}}");

    oe_arena_free(a);
}

/* Python's repr is not json.dumps, and the differences are all on the wire:
 * True rather than true, None rather than null, a space after every comma and
 * after the colon in a dict, and single quotes around a string. */
static void the_input_value_is_rendered_as_python_would_print_it(void)
{
    oe_arena *a = arena_new();

    /* A dict with members, reached by omitting `jsonrpc`: the `missing`
     * complaint echoes the whole request. */
    T_SLICE_IS(
        http_answer(a, "{\"method\": \"tools/list\", \"id\": null}"),
        "{\"jsonrpc\":\"2.0\",\"id\":null,\"error\":{\"code\":-32600,"
        "\"message\":\"Invalid request: 1 validation error for JsonRpcRequest"
        "\\njsonrpc\\n  Field required [type=missing, "
        "input_value={'method': 'tools/list', 'id': None}, input_type=dict]"
        "\\n    For further information visit "
        "https://errors.pydantic.dev/2.13/v/missing\",\"data\":null}}");

    /* A boolean, a float and a nested list, all inside one `params`. */
    T_SLICE_IS(
        http_answer(a, "{\"jsonrpc\": \"2.0\", \"method\": \"x\", "
                       "\"params\": [true, 1.5, [null]]}"),
        "{\"jsonrpc\":\"2.0\",\"id\":null,\"error\":{\"code\":-32600,"
        "\"message\":\"Invalid request: 1 validation error for JsonRpcRequest"
        "\\nparams\\n  Input should be a valid dictionary [type=dict_type, "
        "input_value=[True, 1.5, [None]], input_type=list]"
        "\\n    For further information visit "
        "https://errors.pydantic.dev/2.13/v/dict_type\",\"data\":null}}");

    /* The quote rule: Python switches to double quotes rather than escaping a
     * single one, and escapes a tab as \t. */
    T_SLICE_IS(
        http_answer(a, "{\"jsonrpc\": \"it's\\t2.0\", \"method\": \"x\"}"),
        "{\"jsonrpc\":\"2.0\",\"id\":null,\"error\":{\"code\":-32600,"
        "\"message\":\"Invalid request: 1 validation error for JsonRpcRequest"
        "\\njsonrpc\\n  Input should be '2.0' [type=literal_error, "
        "input_value=\\\"it's\\\\t2.0\\\", input_type=str]"
        "\\n    For further information visit "
        "https://errors.pydantic.dev/2.13/v/literal_error\",\"data\":null}}");

    oe_arena_free(a);
}

/* Not a stub. This IS the answer for every environment this project ships, and
 * it is byte-identical to what the reference emits for every environment that
 * has no tool surface. */
static void the_two_tool_methods_are_finished_and_not_stubbed(void)
{
    oe_arena *a = arena_new();

    T_SLICE_IS(http_answer(a, REQ_TOOLS_LIST), CASE_33);           /* case 33 */
    T_SLICE_IS(http_answer(a, "{\"jsonrpc\": \"2.0\", \"method\": "
                              "\"tools/call\", \"params\": {\"name\": \"echo\"},"
                              " \"id\": 1}"),
               CASE_33);

    /* WART-12: a notification — no id — gets a full response anyway, with
     * id null. JSON-RPC 2.0 section 4.1 says a server MUST NOT reply to one.
     * Corpus case 37. */
    T_SLICE_IS(http_answer(a, "{\"jsonrpc\": \"2.0\", \"method\": "
                              "\"tools/list\"}"),
               CASE_37);

    oe_arena_free(a);
}

/* ORACLE 3 — MCP-STORY.md section 4, and the defect that reopened the whole
 * question. Four rows, one table.
 *
 * The refusal in jsonrpc.h claimed its `-32603` was byte-identical to the
 * reference's answer for an environment with no tool surface. For `tools/list`
 * that was true. For `tools/call` it was FALSE, and it was false in the single
 * case the refusal cited as its own proof: the reference reads `params["name"]`
 * FIRST and answers `-32602 "Missing 'name' in params"` whether or not the
 * environment has tools (http_server.py:967-975, above the tool-surface test at
 * :977). WART-27 in src/proto/jsonrpc.c is the branch and the transcript.
 *
 *   params            no tool surface (8901)        tool surface (8902)
 *   ----------------  ----------------------------  ----------------------------
 *   {}                -32602 Missing 'name' ...     -32602 Missing 'name' ...
 *   {"name":"x"}      -32603 Environment does ...   -32603 Unknown tool: 'x'
 *
 * ROWS 1 AND 2 ARE ONE ASSERTION HERE, AND THAT IS THE FINDING, NOT A GAP IN
 * THE TEST. `oe__rpc_dispatch` is a pure function of the request and cannot see
 * a tool table; the reference's `-32602` is emitted above the line where the
 * tool table is first consulted. So "with tools" and "without tools" are the
 * same code path in the reference and the same code path here, and one
 * assertion is honestly both rows. Row 4 belongs to the environment that HAS
 * tools and is asserted in `the_four_tool_call_rows` below.
 *
 * A CORRECTION TO A CORRECTION, AND IT IS WORTH THE PARAGRAPH BECAUSE IT IS THE
 * SAME MISTAKE TWICE. An earlier version of this comment reported that
 * MCP-STORY was wrong about row 4 — that the answer is `-32603 "Unknown tool:
 * 'x'"` and not `-32602 "Tool not found: x"` — and quoted 8902 for it. The
 * quotation is real and the conclusion was wrong: 8902 is the FastMCP echo
 * environment, so it takes the `mcp_client` branch, and that branch is the one
 * whose nine-key tool dump this project refuses. The branch we DO emit is
 * `mcp_server`-only, and I ran one on 8908:
 *
 *   $ curl -s -X POST 127.0.0.1:8908/mcp -H 'Content-Type: application/json' \
 *       -d '{"jsonrpc":"2.0","id":2,"method":"tools/call",
 *            "params":{"name":"nope"}}'
 *   {"jsonrpc":"2.0","id":2,"error":{"code":-32602,
 *    "message":"Tool not found: nope","data":null}}
 *
 * `-32602`, `Tool not found: nope`, exactly as the document said. Both
 * measurements are of the live reference; they disagree because the reference
 * ships two answers and a port number chooses between them. THE LESSON IS THE
 * ONE THE §0 DEFECT ALREADY TAUGHT: measuring the right server is half of
 * measuring, and "the live reference wins" is only a rule if you can say which
 * branch of it you reached. We emit branch 3's SHAPE, so we emit branch 3's
 * CODES. */
static void tools_call_answers_about_its_params_before_its_environment(void)
{
    oe_arena *a = arena_new();

    /* ROWS 1 AND 2. No `name`, so no tool-surface question is ever asked. */
    T_SLICE_IS(http_answer(a, "{\"jsonrpc\": \"2.0\", \"method\": "
                              "\"tools/call\", \"params\": {}, \"id\": 1}"),
               MISSING_NAME_HTTP);

    /* `params` absent entirely. The model defaults it to `{}`
     * (mcp_types.py:101-103), so `params.get("name")` is None either way and
     * the answer is the same bytes. */
    T_SLICE_IS(http_answer(a, "{\"jsonrpc\": \"2.0\", \"method\": "
                              "\"tools/call\", \"id\": 1}"),
               MISSING_NAME_HTTP);

    /* `params` present with something else in it. Same. */
    T_SLICE_IS(http_answer(a, "{\"jsonrpc\": \"2.0\", \"method\": "
                              "\"tools/call\", \"params\": "
                              "{\"arguments\": {}}, \"id\": 1}"),
               MISSING_NAME_HTTP);

    /* ROW 3. A name, and NOW the environment gets to answer. This is the row
     * that was already right, and it is here so the pair reads as a pair. */
    T_SLICE_IS(http_answer(a, "{\"jsonrpc\": \"2.0\", \"method\": "
                              "\"tools/call\", \"params\": {\"name\": \"x\"},"
                              " \"id\": 1}"),
               CASE_33);

    /* WART-12 rides along: a notification takes the new branch too. */
    T_SLICE_IS(http_answer(a, "{\"jsonrpc\": \"2.0\", \"method\": "
                              "\"tools/call\", \"params\": {}}"),
               MISSING_NAME_HTTP_NOTIFICATION);

    oe_arena_free(a);
}

/* ALL THREE FRAMINGS AGREE, and they agree the way every other message in this
 * dialect does: one decision, three encoders. If the `-32602` had been placed
 * in a server file rather than in the dispatcher, this test is what would have
 * caught it — two of the three wires would have kept the old answer.
 *
 * The three expectations below were captured from 8901, not composed:
 * `POST /mcp` by curl, `WS /mcp` and `{"type":"mcp"}` on `/ws` by a
 * `websockets` client from the reference venv. */
static void the_missing_name_answer_is_the_same_on_all_three_wires(void)
{
    oe_arena  *a = arena_new();
    const char req[] = "{\"jsonrpc\": \"2.0\", \"method\": \"tools/call\", "
                       "\"params\": {}, \"id\": 1}";

    T_SLICE_IS(answer(a, req, OE_RPC_FRAMING_HTTP), MISSING_NAME_HTTP);
    T_SLICE_IS(answer(a, req, OE_RPC_FRAMING_WS_BARE), MISSING_NAME_WS_BARE);
    T_SLICE_IS(answer(a, req, OE_RPC_FRAMING_WS_ENVELOPE),
               MISSING_NAME_WS_ENVELOPE);

    oe_arena_free(a);
}

/* WART-27's guard is `if not tool_name:`, which is CPython's truth test and not
 * a null check and not a type check. The difference is on the wire, so it is a
 * test: every row below was run against the reference on 8901 before it was
 * written here, and the two columns of the table in src/proto/jsonrpc.c are
 * these two blocks.
 *
 * THE UNCOMFORTABLE ROW IS `{"name": 5}`. Python says a nonzero int is truthy,
 * so the reference sails past its own guard with a name that is not a string —
 * and answers `-32603`, on both kinds of environment, for two entirely
 * different reasons. 8901 says "Environment does not support MCP" because it
 * has no tools; 8902 says
 *
 *   1 validation error for CallToolRequestParams\nname\n  Input should be a
 *   valid string [type=string_type, input_value=5, input_type=int] ...
 *
 * because pydantic gets it next. A stricter gate here — `name must be a
 * string` — would answer `-32602` and be wrong on both servers. Reproducing
 * Python's `not` is the only way to be right, which is why the predicate in
 * jsonrpc.c is a switch over seven kinds and not an `is_str` call. */
/* `{"jsonrpc": "2.0", "method": "tools/call", "id": 1, "params": <p>}`. The
 * table below varies exactly one sub-document, so exactly one sub-document is
 * spelled in it. */
static void tools_call_with_params(oe_buf *doc, const char *params)
{
#define PUT(lit) oe_buf_put(doc, "" lit, sizeof(lit) - 1)
    PUT("{\"jsonrpc\": \"2.0\", \"method\": \"tools/call\", "
        "\"id\": 1, \"params\": ");
    oe_buf_put(doc, params, strlen(params));
    PUT("}");
#undef PUT
}

static void the_name_guard_is_pythons_truth_test_and_not_a_null_check(void)
{
    oe_arena *a = arena_new();
    size_t    i;

    /* clang-format off */
    static const char *const falsy[] = {
        "{}",                      /* absent            */
        "{\"name\": null}",        /* None              */
        "{\"name\": false}",       /* False             */
        "{\"name\": 0}",           /* 0                 */
        "{\"name\": 0.0}",         /* 0.0               */
        "{\"name\": -0.0}",        /* -0.0, still falsy */
        "{\"name\": \"\"}",        /* ""                */
        "{\"name\": []}",          /* []                */
        "{\"name\": {}}"           /* {}                */
    };
    /* Each truthy name, and the sentence a server WITH a tool table answers it
     * with. The reference builds that sentence as `f"Tool not found:
     * {tool_name}"`, so the rendering is Python's `str()` — bare for a string,
     * `True` for a bool, `{'a': 1}` for a dict — which is the same rule
     * src/proto/pyrepr.c already owns for "Unknown message type: <it>".
     *
     * ROW 8 IS A DIVERGENCE AND IT IS NOT OURS TO FIX. Live on 8908 the
     * reference answers `{"name":{"a":1}}` with `-32603 "unhashable type:
     * 'dict'"` — its `tool_name in server_tools` raises before the f-string is
     * ever reached, because a dict cannot be a dict key. That is a CPython
     * container detail leaking through a missing type check, not a decision
     * about the protocol, and reproducing it would mean spelling a third
     * Python exception in a C server. We answer the sentence the same code
     * would have produced one line later. */
    static const char *const truthy[] = {
        "{\"name\": true}",        /* True              */
        "{\"name\": 5}",           /* nonzero int       */
        "{\"name\": -1}",
        "{\"name\": 0.5}",
        "{\"name\": \"x\"}",       /* non-empty str     */
        "{\"name\": \" \"}",       /* one space IS one byte */
        "{\"name\": [0]}",         /* [0] — non-empty, and 0 is not looked at */
        "{\"name\": {\"a\": 1}}"
    };
    static const char *const not_found[] = {
        "Tool not found: True",
        "Tool not found: 5",
        "Tool not found: -1",
        "Tool not found: 0.5",
        "Tool not found: x",       /* BARE: str() of a str is that str */
        "Tool not found:  ",       /* two spaces, and the second is the name */
        "Tool not found: [0]",
        "Tool not found: {'a': 1}"
    };
    /* clang-format on */

    for (i = 0; i < sizeof falsy / sizeof falsy[0]; i++) {
        oe_buf     *doc = oe_buf_new(a);
        oe_rpc_call call;

        tools_call_with_params(doc, falsy[i]);

        T_EQ_INT(oe__rpc_dispatch_bytes(a, oe_buf_str(doc),
                                        OE_RPC_FRAMING_HTTP, &call),
                 OE_OK);
        T_EQ_INT(call.code, OE_RPC_INVALID_PARAMS);
        T_SLICE_IS(oe__rpc_message(&call), "Missing 'name' in params");
    }

    for (i = 0; i < sizeof truthy / sizeof truthy[0]; i++) {
        oe_buf     *doc     = oe_buf_new(a);
        oe_env      with    = probe_env(true);
        oe_env      without = probe_env(false);
        oe_rpc_call call;
        oe_str      msg;

        tools_call_with_params(doc, truthy[i]);

        /* The dispatcher no longer ANSWERS these: a truthy name is a request
         * that is complete and an answer that is not, so it comes back as a
         * todo. That is the whole of what the fourth `oe_rpc_todo` is. */
        T_EQ_INT(oe__rpc_dispatch_bytes(a, oe_buf_str(doc),
                                        OE_RPC_FRAMING_HTTP, &call),
                 OE_OK);
        T_EQ_INT(call.todo, OE_RPC_DO_TOOL_CALL);
        T_TRUE(call.tool_name != NULL);

        /* Row 2 of the table: no tool surface at all. Every environment this
         * project shipped before now is in this column, and not one of its
         * bytes has moved. */
        T_SLICE_IS(answer_slice(a, oe_buf_str(doc), OE_RPC_FRAMING_HTTP,
                                &without),
                   "{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{\"code\":-32603,"
                   "\"message\":\"Environment does not support MCP\","
                   "\"data\":null}}");

        /* Row 3: a table that holds neither `bump` nor `cat` under any of
         * these names — including seven that are not strings at all, which is
         * exactly why the lookup takes the empty slice and the MESSAGE takes
         * the node. */
        oe__rpc_fail_tool_not_found(&call, call.tool_name, a);
        T_EQ_INT(call.code, OE_RPC_INVALID_PARAMS);
        msg = oe__rpc_message(&call);
        T_EQ_MEM(msg.p, msg.n, not_found[i], strlen(not_found[i]));

        (void) with;
    }

    oe_arena_free(a);
}

/* THE ORDER IS THREE DEEP, AND ONLY THE MIDDLE ONE IS NEW. WART-26 puts the
 * session lookup above the method dispatch; WART-27 puts the name test above
 * the tool-surface answer. A `tools/call` carrying an unknown session and no
 * name is therefore answered about the SESSION, and the reference agrees:
 *
 *   $ curl -s -X POST 127.0.0.1:8901/mcp -H 'Content-Type: application/json' \
 *       -d '{"jsonrpc":"2.0","id":1,"method":"tools/call",
 *            "params":{"session_id":"zzz"}}'
 *   {"jsonrpc":"2.0","id":1,"error":{"code":-32602,
 *    "message":"Unknown session_id: zzz","data":null}}
 *
 * "Unknown session_id: zzz", not "Missing 'name' in params". The dispatcher
 * cannot own that ordering — it has no session table — so it reports the id
 * and the caller checks it FIRST, exactly as jsonrpc.h's five-line shape says.
 * This test asserts the half that is ours: the field is filled, and the
 * caller's overwrite wins. */
static void a_session_id_outranks_the_missing_name(void)
{
    oe_arena   *a = arena_new();
    oe_rpc_call call;

    T_EQ_INT(oe__rpc_dispatch_bytes(a, OE_STR("{\"jsonrpc\": \"2.0\", "
                                              "\"method\": \"tools/call\", "
                                              "\"params\": {\"session_id\": "
                                              "\"zzz\"}, \"id\": 1}"),
                                    OE_RPC_FRAMING_HTTP, &call),
             OE_OK);

    /* What this file decided, on its own evidence: no name. */
    T_EQ_INT(call.code, OE_RPC_INVALID_PARAMS);
    T_SLICE_IS(oe__rpc_message(&call), "Missing 'name' in params");

    /* And the id is reported anyway, so the caller can outrank it. */
    T_SLICE_IS(call.session_id, "zzz");

    oe__rpc_fail_unknown_session(&call, call.session_id);
    T_EQ_INT(call.code, OE_RPC_INVALID_PARAMS);
    T_SLICE_IS(oe__rpc_message(&call), "Unknown session_id: zzz");

    oe_arena_free(a);
}

static void an_unknown_method_is_echoed_back(void)
{
    oe_arena *a = arena_new();

    T_SLICE_IS(http_answer(a, "{\"jsonrpc\": \"2.0\", \"method\": "
                              "\"foo/bar\", \"id\": 3}"),
               CASE_34);

    /* The three JSON-RPC methods OpenEnv does NOT have, so a reader can see
     * that "/mcp is not MCP" is a fact and not an attitude. */
    T_SLICE_IS(http_answer(a, "{\"jsonrpc\": \"2.0\", \"method\": "
                              "\"initialize\", \"id\": 3}"),
               "{\"jsonrpc\":\"2.0\",\"id\":3,\"error\":{\"code\":-32601,"
               "\"message\":\"Method not found: initialize\",\"data\":null}}");

    oe_arena_free(a);
}

/* SAFETY: the method name is the peer's bytes coming back inside a sentence,
 * so it is capped and the cut lands on a character boundary. */
static void a_reflected_method_name_is_capped(void)
{
    oe_arena   *a = arena_new();
    oe_rpc_call call;
    oe_str      msg;

    /* Eight U+2022, three bytes each. Four of these is a 96-byte method name:
     * over the 64-byte cap, and 64 is not a multiple of 3, so the cap lands
     * inside a character and the cut has to step back. */
#define BULLET8                                                                \
    "\xe2\x80\xa2\xe2\x80\xa2\xe2\x80\xa2\xe2\x80\xa2"                         \
    "\xe2\x80\xa2\xe2\x80\xa2\xe2\x80\xa2\xe2\x80\xa2"

    T_EQ_INT(oe__rpc_dispatch_bytes(
                 a,
                 OE_STR("{\"jsonrpc\":\"2.0\",\"method\":\"" BULLET8 BULLET8
                        BULLET8 BULLET8 "\"}"),
                 OE_RPC_FRAMING_HTTP, &call),
             OE_OK);
    T_EQ_INT(call.code, OE_RPC_METHOD_NOT_FOUND);

    msg = oe__rpc_message(&call);
    /* "Method not found: " is 18 bytes, and 64 bytes of the name is 21 whole
     * characters plus one, so the reflection stops at 63. A message that ended
     * mid-character would be invalid UTF-8 and would cost the whole frame.
     *
     * Then THREE MORE BYTES, and they are the point of the case: the reference
     * has no cap here, so a bare 63-byte reflection is indistinguishable from a
     * peer that really sent 63 bytes. The marker is how the peer can tell. */
    T_EQ_INT((int) msg.n, 18 + 63 + 3);
    T_EQ_MEM(msg.p + msg.n - 3, (size_t) 3, "...", (size_t) 3);
    T_TRUE(oe_utf8_valid(msg.p, msg.n));

    /* And a name that FITS carries no marker, so the two cases cannot be
     * confused by a client reading the sentence. */
    T_EQ_INT(oe__rpc_dispatch_bytes(
                 a, OE_STR("{\"jsonrpc\":\"2.0\",\"method\":\"foo/bar\"}"),
                 OE_RPC_FRAMING_HTTP, &call),
             OE_OK);
    msg = oe__rpc_message(&call);
    T_SLICE_IS(msg, "Method not found: foo/bar");

#undef BULLET8

    oe_arena_free(a);
}

/* SAFETY: the -32600 prose embeds the peer's own document, so its length is
 * the peer's choice and the buffer's is not. An over-long message goes out as
 * a PREFIX of the right message, cut on a character boundary — never as
 * malformed UTF-8, which RFC 6455 section 8.1 obliges the peer to answer by
 * dropping the connection.
 *
 * WHAT REACHES THE CAP HAS CHANGED, and the change is worth the sentence: since
 * `input_value` is now cut at fifty bytes the way pydantic cuts it, a single
 * complaint can no longer overflow a kibibyte however large the value is. What
 * still can is a `loc`, which pydantic does NOT truncate — so the vector below
 * is a two-thousand-character KEY NAME, and OE_RPC_MSG_MAX has become a
 * second-order backstop rather than the primary bound. */
static void an_over_long_message_is_a_prefix_and_still_valid_utf8(void)
{
    oe_arena   *a = arena_new();
    size_t      i;
    oe_rpc_call call;
    oe_str      msg;
    oe_buf     *doc;

    /* One extra key whose NAME is eight thousand ASCII bytes. The headline is
     * 53 bytes and the newline is one, so the `loc` piece is what overflows and
     * it overflows exactly: every byte is a character, so nothing steps back. */
    doc = oe_buf_new(a);
    oe_buf_put_cstr(doc, "{\"jsonrpc\":\"2.0\",\"method\":\"x\",\"");
    for (i = 0; i < 8000; i++) {
        oe_buf_put_char(doc, 'a');
    }
    oe_buf_put_cstr(doc, "\":1}");

    T_EQ_INT(oe__rpc_dispatch_bytes(a, oe_buf_str(doc), OE_RPC_FRAMING_HTTP,
                                    &call),
             OE_OK);
    T_EQ_INT(call.code, OE_RPC_INVALID_REQUEST);
    T_TRUE(call.msg_capped);
    msg = oe__rpc_message(&call);
    T_EQ_INT((int) msg.n, (int) OE_RPC_MSG_MAX);
    T_TRUE(oe_utf8_valid(msg.p, msg.n));
    T_EQ_MEM(msg.p, (size_t) 54,
             "Invalid request: 1 validation error for JsonRpcRequest\n",
             (size_t) 54);

    /* The same shape in three-byte characters, with one ASCII byte in front so
     * that the room left over is not a multiple of three: the cut then lands
     * INSIDE a character and msg_end has to step back. Which is the whole
     * point — a message that ended mid-character is invalid UTF-8, and RFC 6455
     * section 8.1 obliges the peer to answer that by hanging up. */
    doc = oe_buf_new(a);
    oe_buf_put_cstr(doc, "{\"jsonrpc\":\"2.0\",\"method\":\"x\",\"a");
    for (i = 0; i < 8000; i++) {
        oe_buf_put_cstr(doc, "\xe2\x80\xa2");
    }
    oe_buf_put_cstr(doc, "\":1}");

    T_EQ_INT(oe__rpc_dispatch_bytes(a, oe_buf_str(doc), OE_RPC_FRAMING_HTTP,
                                    &call),
             OE_OK);
    T_TRUE(call.msg_capped);
    msg = oe__rpc_message(&call);
    T_TRUE(msg.n < OE_RPC_MSG_MAX);
    T_TRUE(msg.n > OE_RPC_MSG_MAX - 3);
    T_TRUE(oe_utf8_valid(msg.p, msg.n));

    oe_arena_free(a);
}

/* =============================================================================
 * pydantic's own truncation of `input_value`
 *
 * THE FOUR PROBES, against pydantic 2.13.4 — the version the reference ran.
 * The 48/49 pair is the one that makes the rule falsifiable: one byte of input
 * either side of the threshold, two entirely different sentences out.
 * ========================================================================== */

/* The first offset at which `needle` occurs, or s.n. wire/str.h has no
 * substring search because nothing below this layer needs one; four lines
 * here beat a function nothing else would call. */
static size_t find_at(oe_str s, oe_str needle)
{
    size_t i;

    for (i = 0; needle.n <= s.n && i + needle.n <= s.n; i++) {
        if (oe_str_eq(oe_str_of(s.p + i, needle.n), needle)) {
            return i;
        }
    }
    return s.n;
}

/* The `params` complaint, whose input_value is whatever `params` was. */
static oe_str params_input_value(oe_arena *a, oe_str json_value)
{
    oe_rpc_call call;
    oe_buf     *doc = oe_buf_new(a);
    oe_str      msg;
    size_t      at;

    oe_buf_put_cstr(doc, "{\"jsonrpc\":\"2.0\",\"method\":\"x\",\"params\":");
    oe_buf_put_str(doc, json_value);
    oe_buf_put_cstr(doc, "}");

    T_EQ_INT(oe__rpc_dispatch_bytes(a, oe_buf_str(doc), OE_RPC_FRAMING_HTTP,
                                    &call),
             OE_OK);
    msg = oe__rpc_message(&call);

    /* Everything between "input_value=" and ", input_type=", COPIED: the
     * message lives inside `call`, which is this function's stack frame. */
    at = find_at(msg, OE_STR("input_value="));
    if (at == msg.n) {
        return oe_str_empty();
    }
    msg = oe_str_of(msg.p + at + 12, msg.n - at - 12);
    at  = find_at(msg, OE_STR(", input_type="));
    {
        oe_buf *kept = oe_buf_new(a);

        oe_buf_put_str(kept, oe_str_of(msg.p, at));
        return oe_buf_str(kept);
    }
}

static void an_over_long_input_value_is_cut_in_the_middle(void)
{
    oe_arena *a = arena_new();
    oe_buf   *s48;
    oe_buf   *s49;
    size_t    i;

    /* 'A'*48 -> repr is fifty bytes with its quotes, which is the threshold
     * exactly, so it passes through WHOLE. */
    s48 = oe_buf_new(a);
    oe_buf_put_cstr(s48, "\"");
    for (i = 0; i < 48; i++) {
        oe_buf_put_char(s48, 'A');
    }
    oe_buf_put_cstr(s48, "\"");
    T_SLICE_IS(params_input_value(a, oe_buf_str(s48)),
               "'AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA'");

    /* 'A'*49 -> fifty-one bytes, one over, so 25 + "..." + 24. */
    s49 = oe_buf_new(a);
    oe_buf_put_cstr(s49, "\"");
    for (i = 0; i < 49; i++) {
        oe_buf_put_char(s49, 'A');
    }
    oe_buf_put_cstr(s49, "\"");
    T_SLICE_IS(params_input_value(a, oe_buf_str(s49)),
               "'AAAAAAAAAAAAAAAAAAAAAAAA...AAAAAAAAAAAAAAAAAAAAAAA'");

    /* list(range(30)) — the tail is kept, so both ends of the list are
     * legible. Note the space after the ellipsis: it is the last byte of the
     * ", " separator that happened to fall inside the tail. */
    T_SLICE_IS(params_input_value(a, OE_STR("[0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,"
                                     "16,17,18,19,20,21,22,23,24,25,26,27,28,"
                                     "29]")),
               "[0, 1, 2, 3, 4, 5, 6, 7, ... 24, 25, 26, 27, 28, 29]");

    /* A dict, so the cut runs through a nested repr rather than a flat one. */
    T_SLICE_IS(params_input_value(a, OE_STR("[{\"k\":\"vvvvvvvvvvvvvvvvvvvvvvvvvvvvvv"
                                     "vvvvvvvvvvvvvvvvvvvvvvvvvvvvvv\"}]")),
               "[{'k': 'vvvvvvvvvvvvvvvvv...vvvvvvvvvvvvvvvvvvvvv'}]");

    oe_arena_free(a);
}

/* THE CUT IS BYTE-BASED AND THEN MOVED TO A CHARACTER BOUNDARY, in both
 * directions: the head backwards, the tail forwards past the continuation
 * bytes of a character whose lead byte was already lost. Sixty U+00E9 is 122
 * bytes of repr, and pydantic answers with twelve of them, "...", and eleven. */
static void the_cut_never_lands_inside_a_character(void)
{
    oe_arena *a   = arena_new();
    oe_buf   *doc = oe_buf_new(a);
    oe_str    got;
    size_t    i;

    oe_buf_put_cstr(doc, "\"");
    for (i = 0; i < 60; i++) {
        oe_buf_put_cstr(doc, "\xc3\xa9");
    }
    oe_buf_put_cstr(doc, "\"");

    got = params_input_value(a, oe_buf_str(doc));
    T_SLICE_IS(got,
               "'\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9"
               "\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9"
               "..."
               "\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9"
               "\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9'");
    T_TRUE(oe_utf8_valid(got.p, got.n));

    oe_arena_free(a);
}

/* And the arena cost of composing that answer is bounded by the ANSWER rather
 * than by the walk: the repr of twenty thousand integers is 52 bytes, and the
 * scratch buffer that spells each of them is cleared and reused. */
static void a_huge_value_costs_a_bounded_amount_of_arena(void)
{
    /* Not arena_new(): the parse TREE for twenty thousand integers is the
     * point of comparison, and it does not fit in this file's usual budget. */
    oe_arena   *a   = oe_arena_new(0, KIB(8192));
    oe_buf     *doc;
    oe_rpc_call call;
    size_t      after_parse;
    size_t      after_dispatch;
    size_t      i;

    T_TRUE(a != NULL);
    doc = oe_buf_new(a);
    oe_buf_put_cstr(doc, "{\"jsonrpc\":\"2.0\",\"method\":\"x\",\"params\":[");
    for (i = 0; i < 20000; i++) {
        if (i > 0) {
            oe_buf_put_char(doc, ',');
        }
        oe_buf_put_i64(doc, (int64_t) i);
    }
    oe_buf_put_cstr(doc, "]}");

    {
        oe_str   text = oe_buf_str(doc);
        oe_err   st   = OE_OK;
        oe_json *tree = oe_json_parse(a, text.p, text.n, &st);

        T_EQ_INT(st, OE_OK);
        after_parse = oe_arena_used(a);

        oe__rpc_dispatch(a, tree, &call);
        after_dispatch = oe_arena_used(a);
    }

    T_EQ_INT(call.code, OE_RPC_INVALID_REQUEST);
    /* One scratch buffer, not one per number: the answer costs kilobytes, not
     * a hundred times the size of the request. */
    T_TRUE(after_dispatch - after_parse < KIB(64));

    oe_arena_free(a);
}

/* =============================================================================
 * `id` is a union, not "any JSON value"
 * ========================================================================== */

static void an_id_is_a_string_or_an_integer_and_nothing_else(void)
{
    oe_arena   *a = arena_new();
    oe_rpc_call call;

    /* Lax coercion, both directions of it: a bool is an int, and so is an
     * integral float. The ECHO is the coerced value, because the reference
     * reads request.id off the validated model. */
    T_EQ_INT(oe__rpc_dispatch_bytes(
                 a, OE_STR("{\"jsonrpc\":\"2.0\",\"method\":\"foo\",\"id\":true}"),
                 OE_RPC_FRAMING_HTTP, &call),
             OE_OK);
    T_EQ_INT(call.code, OE_RPC_METHOD_NOT_FOUND);
    T_EQ_INT(oe_json_kind_of(call.id), OE_INT);
    T_EQ_INT(oe_json_int(call.id, -1), 1);

    T_EQ_INT(oe__rpc_dispatch_bytes(
                 a, OE_STR("{\"jsonrpc\":\"2.0\",\"method\":\"foo\",\"id\":1.0}"),
                 OE_RPC_FRAMING_HTTP, &call),
             OE_OK);
    T_EQ_INT(oe_json_kind_of(call.id), OE_INT);
    T_EQ_INT(oe_json_int(call.id, -1), 1);

    /* A string is a string: the str arm wins before the int arm is tried, so
     * "42" is NOT coerced to 42 the way an action field would be. */
    T_EQ_INT(oe__rpc_dispatch_bytes(
                 a, OE_STR("{\"jsonrpc\":\"2.0\",\"method\":\"foo\",\"id\":\"42\"}"),
                 OE_RPC_FRAMING_HTTP, &call),
             OE_OK);
    T_EQ_INT(oe_json_kind_of(call.id), OE_STR);

    oe_arena_free(a);
}

/* A union fails once per ARM, so one bad id is two paragraphs — and the
 * response id is null under WART-25, because the request never validated. */
static void a_union_id_fails_once_per_arm(void)
{
    oe_arena *a = arena_new();

    T_SLICE_IS(
        http_answer(a, "{\"jsonrpc\": \"2.0\", \"method\": \"x\", \"id\": 1.5}"),
        "{\"jsonrpc\":\"2.0\",\"id\":null,\"error\":{\"code\":-32600,"
        "\"message\":\"Invalid request: 2 validation errors for JsonRpcRequest"
        "\\nid.str\\n  Input should be a valid string "
        "[type=string_type, input_value=1.5, input_type=float]"
        "\\n    For further information visit "
        "https://errors.pydantic.dev/2.13/v/string_type"
        "\\nid.int\\n  Input should be a valid integer, got a number with a "
        "fractional part "
        "[type=int_from_float, input_value=1.5, input_type=float]"
        "\\n    For further information visit "
        "https://errors.pydantic.dev/2.13/v/int_from_float\",\"data\":null}}");

    /* A list and a dict take the other int-arm slug, and the id is NOT echoed
     * back — which is also what stops POST /mcp being a 1:1 reflector for an
     * arbitrary subtree of attacker JSON. */
    T_SLICE_IS(
        http_answer(a, "{\"jsonrpc\": \"2.0\", \"method\": \"x\", "
                       "\"id\": {\"a\": 1}}"),
        "{\"jsonrpc\":\"2.0\",\"id\":null,\"error\":{\"code\":-32600,"
        "\"message\":\"Invalid request: 2 validation errors for JsonRpcRequest"
        "\\nid.str\\n  Input should be a valid string "
        "[type=string_type, input_value={'a': 1}, input_type=dict]"
        "\\n    For further information visit "
        "https://errors.pydantic.dev/2.13/v/string_type"
        "\\nid.int\\n  Input should be a valid integer "
        "[type=int_type, input_value={'a': 1}, input_type=dict]"
        "\\n    For further information visit "
        "https://errors.pydantic.dev/2.13/v/int_type\",\"data\":null}}");

    oe_arena_free(a);
}

/* =============================================================================
 * The three framings
 * ========================================================================== */

/* How the /ws path really reaches this file: the frame is decoded elsewhere
 * and only its `data` member — an already-parsed subtree — is dispatched.
 * There is no second parse and therefore no second chance at a parse error,
 * which is why the enveloped framing never emits the positioned message. */
static void the_envelope_path_dispatches_an_already_parsed_subtree(void)
{
    static const char frame[] =
        "{\"type\": \"mcp\", \"data\": {\"jsonrpc\": \"2.0\", "
        "\"method\": \"tools/list\", \"id\": 1}}";
    oe_arena   *a   = arena_new();
    oe_buf     *out = oe_buf_new(a);
    oe_json    *req = oe_json_parse(a, frame, sizeof frame - 1, NULL);
    oe_rpc_call call;
    oe_jw       w;

    T_TRUE(req != NULL);
    oe__rpc_dispatch(a, oe_json_get(req, OE_STR("data")), &call);
    T_EQ_INT(call.todo, OE_RPC_DO_ERROR);

    oe__rpc_open(&w, out, OE_RPC_FRAMING_WS_ENVELOPE);
    oe__rpc_write_call(&w, &call);
    oe__rpc_close(&w, OE_RPC_FRAMING_WS_ENVELOPE);
    T_EQ_INT(oe_jw_finish(&w), OE_OK);

    T_SLICE_IS(oe_buf_str(out), CASE_67); /* corpus case 67, frame for frame */

    oe_arena_free(a);
}

/* The case this file exists for. */
static void one_dialect_three_framings_and_the_spacing_is_the_difference(void)
{
    oe_arena *a       = arena_new();
    oe_str    http    = answer(a, REQ_TOOLS_LIST, OE_RPC_FRAMING_HTTP);
    oe_str    ws_bare = answer(a, REQ_TOOLS_LIST, OE_RPC_FRAMING_WS_BARE);
    oe_str    ws_env  = answer(a, REQ_TOOLS_LIST, OE_RPC_FRAMING_WS_ENVELOPE);

    T_SLICE_IS(http, CASE_33);    /* corpus case 33: compact, bare   */
    T_SLICE_IS(ws_env, CASE_67);  /* corpus case 67: compact, framed */
    T_SLICE_IS(ws_bare, CASE_68); /* corpus case 68: SPACED, bare    */

    /* One request, one process, three answers, and no two of them are the same
     * bytes. If a future reader unifies the three framings, this is the line
     * that says no. */
    T_TRUE(http.n != ws_bare.n);
    T_TRUE(http.n != ws_env.n);
    T_TRUE(ws_bare.n != ws_env.n);

    /* And the spacing is genuinely the whole of the bare pair's difference:
     * WART-13 is `json.dumps` at its default separators against compact ones,
     * so the longer answer is the shorter one with `, ` and `: ` in it. */
    T_EQ_INT((int) (ws_bare.n - http.n), 10); /* six colons and four commas */

    oe_arena_free(a);
}

/* =============================================================================
 * The tool table on the agent door
 *
 * ORACLE: the reference's own `mcp_server`-only branch (http_server.py:945-958
 * for the list, :1010-1021 for the four call rows), run live on 127.0.0.1:8908
 * from an environment declaring the SAME two tools this file declares. Every
 * expectation below was written from that transcript and not from a C function.
 * The transcript, in full:
 *
 *   tools/list       -> {"jsonrpc":"2.0","id":1,"result":{"tools":[
 *                        {"name":"bump","description":"Double the amount.",
 *                         "inputSchema":{"additionalProperties":false,
 *                           "properties":{"amount":{"type":"integer",
 *                             "description":"How much","default":1,
 *                             "title":"Amount"}},"type":"object"}},
 *                        {"name":"cat","description":"","inputSchema":{}}]}}
 *   name absent      -> -32602 "Missing 'name' in params"
 *   name "nope"      -> -32602 "Tool not found: nope"
 *   arguments wrong  -> -32603 "_bump() got an unexpected keyword argument
 *                               'nope'"
 *   name "bump"      -> {"jsonrpc":"2.0","id":9,"result":2}
 *
 * TWO ROWS OF THAT TRANSCRIPT ARE NOT REPRODUCED HERE, and neither is a defect.
 *
 * ONE IS INSIDE A PROPERTY, and it is the reason `oe_tool.args_schema_json`
 * exists. FastMCP prunes and re-orders a property's keywords (`type,
 * description, default, title`); a pydantic model — and so this generator —
 * emits them in ASCII order (`default, description, title, type`). Same keys,
 * same values, same envelope, different order, and no generator here can
 * produce the other one. A fixture that must replay those bytes hands the
 * schema over as a literal, which is what the escape hatch is for and is
 * tested in t_schema.c.
 *
 * THE OTHER IS THE `arguments wrong` ROW, and it is GAP-21. That -32603 is
 * CPython refusing an undeclared keyword before `_bump`'s body runs. C has no
 * such convention, so the identical request reaches our handler, succeeds, and
 * answers `{"jsonrpc":"2.0","id":2,"result":2}`. It is kept in the transcript
 * because a transcript with a row removed is a transcript a reader cannot
 * check against the server, and nothing below asserts it. GAP-21 in
 * src/server/mcp.c has the four measured rows of that family.
 * ========================================================================== */

/* clang-format off */

/* `bump`'s argument schema, ours. Four keywords in the envelope minus
 * `required` — `amount` has a default, so nothing is required and the keyword
 * is omitted entirely, exactly as the reference's is. */
#define BUMP_SCHEMA                                                            \
    "{\"additionalProperties\":false,\"properties\":{\"amount\":{"             \
    "\"default\":1,\"description\":\"How much\",\"title\":\"Amount\","         \
    "\"type\":\"integer\"}},\"type\":\"object\"}"

#define TOOLS_ARRAY                                                            \
    "[{\"name\":\"bump\",\"description\":\"Double the amount.\","              \
    "\"inputSchema\":" BUMP_SCHEMA "},"                                        \
    "{\"name\":\"cat\",\"description\":\"\",\"inputSchema\":{}}]"

#define TOOLS_LIST_HTTP                                                        \
    "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"tools\":" TOOLS_ARRAY "}}"

#define TOOLS_LIST_WS_ENVELOPE "{\"type\":\"mcp\",\"data\":" TOOLS_LIST_HTTP "}"

/* The same value with CPython's DEFAULT separators, all the way down into the
 * nested `properties` object. This is the first SPACED NESTED document in the
 * suite: every captured WS /mcp case is a flat error object, so nothing before
 * now pinned what happens to a sub-object three levels in. It inherits the
 * style because oe__schema_write_tool_args appends to the CALLER'S oe_jw, and
 * the reference's own WS /mcp frame spaces its schema for the same reason —
 * one json.dumps of one dict, checked against the real 8902. */
#define TOOLS_LIST_WS_BARE                                                     \
    "{\"jsonrpc\": \"2.0\", \"id\": 1, \"result\": {\"tools\": "               \
    "[{\"name\": \"bump\", \"description\": \"Double the amount.\", "          \
    "\"inputSchema\": {\"additionalProperties\": false, \"properties\": "      \
    "{\"amount\": {\"default\": 1, \"description\": \"How much\", "            \
    "\"title\": \"Amount\", \"type\": \"integer\"}}, \"type\": \"object\"}}, " \
    "{\"name\": \"cat\", \"description\": \"\", \"inputSchema\": {}}]}}"

/* clang-format on */

/* The three-key row, on all three wires. The keys are `name`, `description`
 * and `inputSchema` and there is no fourth: `title`, `outputSchema`, `icons`,
 * `annotations`, `meta`, `execution` and `x-fastmcp-wrap-result` are what the
 * FastMCP branch adds (corpus case 40 has all seven), and the only client that
 * exists — `mcp_client.py:75-81` reading into a model with `extra="forbid"` —
 * would refuse the table if we sent them. */
static void a_tool_table_is_three_keys_and_camelCase(void)
{
    oe_arena *a   = arena_new();
    oe_env    env = probe_env(true);

    T_SLICE_IS(answer_env(a, REQ_TOOLS_LIST, OE_RPC_FRAMING_HTTP, &env),
               TOOLS_LIST_HTTP);
    T_SLICE_IS(answer_env(a, REQ_TOOLS_LIST, OE_RPC_FRAMING_WS_ENVELOPE, &env),
               TOOLS_LIST_WS_ENVELOPE);
    T_SLICE_IS(answer_env(a, REQ_TOOLS_LIST, OE_RPC_FRAMING_WS_BARE, &env),
               TOOLS_LIST_WS_BARE);

    /* WART-28, both halves, is the second row of TOOLS_ARRAY above and needs
     * no assertion of its own: `cat` declares neither a description nor an
     * argument table and publishes `"description":""` and `"inputSchema":{}`
     * rather than omitting either key. Both are `or`s in the reference
     * (http_server.py:951-952) and both were measured on 8908.
     *
     * An environment with no table answers what it always answered, on the
     * same three wires. The substitution is a fact about the ENVIRONMENT and
     * the dispatcher's -32603 is still the default. */
    T_SLICE_IS(answer(a, REQ_TOOLS_LIST, OE_RPC_FRAMING_HTTP), CASE_33);

    oe_arena_free(a);
}

/* A `tools/list` carrying an unknown session id is answered about the SESSION,
 * even by a server that has a tool table to send. That ordering is WART-26 and
 * it is the reason the substitution asks oe__rpc_wants_tool_table instead of
 * testing `call.method` — a host that tested the method would answer this
 * request with a tool table and lose the -32602 the reference sends. */
static void an_unknown_session_outranks_a_tool_table(void)
{
    oe_arena *a   = arena_new();
    oe_env    env = probe_env(true);

    T_SLICE_IS(answer_env(a, "{\"jsonrpc\": \"2.0\", \"method\": "
                             "\"tools/list\", \"params\": "
                             "{\"session_id\": \"zzz\"}, \"id\": 1}",
                          OE_RPC_FRAMING_HTTP, &env),
               "{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{\"code\":-32602,"
               "\"message\":\"Unknown session_id: zzz\",\"data\":null}}");

    oe_arena_free(a);
}

/* THE FOUR ROWS OF SECTION 2.5, AS FOUR ASSERTIONS, on the environment that
 * has the table. Row 1 is decided by the dispatcher (WART-27) and rows 2-4 by
 * the host, which is why they are all here: this file is the only place the
 * two halves are the same program. */
static void the_four_tool_call_rows(void)
{
    oe_arena *a       = arena_new();
    oe_env    with    = probe_env(true);
    oe_env    without = probe_env(false);

    /* ROW 1 — no name, and the table is never consulted. Same bytes on both
     * environments, which is the finding that reopened all of this. */
    T_SLICE_IS(answer_env(a, "{\"jsonrpc\": \"2.0\", \"method\": "
                             "\"tools/call\", \"params\": {}, \"id\": 1}",
                          OE_RPC_FRAMING_HTTP, &with),
               MISSING_NAME_HTTP);
    T_SLICE_IS(answer_env(a, "{\"jsonrpc\": \"2.0\", \"method\": "
                             "\"tools/call\", \"params\": {}, \"id\": 1}",
                          OE_RPC_FRAMING_HTTP, &without),
               MISSING_NAME_HTTP);

    /* ROW 2 — a name, and no table at all. */
    T_SLICE_IS(answer_env(a, "{\"jsonrpc\": \"2.0\", \"method\": "
                             "\"tools/call\", \"params\": {\"name\": \"bump\"},"
                             " \"id\": 1}",
                          OE_RPC_FRAMING_HTTP, &without),
               CASE_33);

    /* ROW 3 — a table, and a name it does not hold. -32602 and `Tool not
     * found: nope`, which is the branch we emit; the FastMCP branch says
     * -32603 `Unknown tool: 'nope'` and we do not mix the two. */
    T_SLICE_IS(answer_env(a, "{\"jsonrpc\": \"2.0\", \"method\": "
                             "\"tools/call\", \"params\": {\"name\": \"nope\"},"
                             " \"id\": 2}",
                          OE_RPC_FRAMING_HTTP, &with),
               "{\"jsonrpc\":\"2.0\",\"id\":2,\"error\":{\"code\":-32602,"
               "\"message\":\"Tool not found: nope\",\"data\":null}}");

    /* ROW 4 — the handler ran and failed. The sentence is the environment's
     * own, verbatim and uncapped, because the reference's is `str(e)`. */
    T_SLICE_IS(answer_env(a, "{\"jsonrpc\": \"2.0\", \"method\": "
                             "\"tools/call\", \"params\": {\"name\": \"bump\","
                             " \"arguments\": {\"amount\": -3}}, \"id\": 3}",
                          OE_RPC_FRAMING_HTTP, &with),
               "{\"jsonrpc\":\"2.0\",\"id\":3,\"error\":{\"code\":-32603,"
               "\"message\":\"amount must not be negative\",\"data\":null}}");

    oe_arena_free(a);
}

/* THE RESULT IS THE TOOL'S RETURN VALUE, BARE. No `content` array, no
 * `structuredContent`, no `isError` — `{"jsonrpc":"2.0","id":9,"result":2}` is
 * a complete answer and it is what the branch with no FastMCP client emits
 * (http_server.py:1034-1039). Corpus case 41's five-key envelope is
 * `fastmcp.client.client.CallToolResult`, a third-party dataclass, and the only
 * OpenEnv client that exists reads `result["data"]` if the result is a dict
 * with a `data` key and otherwise the whole result (mcp_client.py:462-465) — so
 * a bare value is exactly what it wants. */
static void a_tool_call_answers_the_value_bare(void)
{
    oe_arena *a   = arena_new();
    oe_env    env = probe_env(true);

    T_SLICE_IS(answer_env(a, "{\"jsonrpc\": \"2.0\", \"method\": "
                             "\"tools/call\", \"params\": {\"name\": \"bump\","
                             " \"arguments\": {\"amount\": 21}}, \"id\": 9}",
                          OE_RPC_FRAMING_HTTP, &env),
               "{\"jsonrpc\":\"2.0\",\"id\":9,\"result\":42}");

    /* GAP-21: `arguments` is not validated against the published schema, and
     * the reference's branch does not validate it either — `{"amount":"seven"}`
     * on 8908 returned `"sevenseven"`, the tool having run with a string. Here
     * the declared `integer` gets a string, oe_obj_get_int takes its fallback,
     * and the tool runs. Neither server refuses. */
    T_SLICE_IS(answer_env(a, "{\"jsonrpc\": \"2.0\", \"method\": "
                             "\"tools/call\", \"params\": {\"name\": \"bump\","
                             " \"arguments\": {\"amount\": \"seven\"}},"
                             " \"id\": 9}",
                          OE_RPC_FRAMING_HTTP, &env),
               "{\"jsonrpc\":\"2.0\",\"id\":9,\"result\":2}");

    /* `arguments` absent entirely is `{}`, which the reference spells
     * `params.get("arguments", {})` and we spell as a NULL every getter
     * tolerates. On 8908 the same request answered `{"…","result":2}`. */
    T_SLICE_IS(answer_env(a, "{\"jsonrpc\": \"2.0\", \"method\": "
                             "\"tools/call\", \"params\": {\"name\": \"bump\"},"
                             " \"id\": 9}",
                          OE_RPC_FRAMING_HTTP, &env),
               "{\"jsonrpc\":\"2.0\",\"id\":9,\"result\":2}");

    /* And a tool that takes no arguments at all, on the spaced wire, so the
     * pair proves the framing reaches a `result` that is not an object. */
    T_SLICE_IS(answer_env(a, "{\"jsonrpc\": \"2.0\", \"method\": "
                             "\"tools/call\", \"params\": {\"name\": \"cat\"},"
                             " \"id\": 4}",
                          OE_RPC_FRAMING_WS_BARE, &env),
               "{\"jsonrpc\": \"2.0\", \"id\": 4, \"result\": \"meow\"}");

    oe_arena_free(a);
}

/* =============================================================================
 * The two session methods
 * ========================================================================== */

/* A session is a live environment instance with a capacity budget and an idle
 * timer, so it cannot be decided in a directory that owns no memory and reads
 * no clock. The dispatcher says so, and the result writers are still here. */
static void a_session_method_comes_back_to_the_caller(void)
{
    oe_arena   *a   = arena_new();
    oe_buf     *out = oe_buf_new(a);
    oe_rpc_call call;
    oe_jw       w;

    T_EQ_INT(oe__rpc_dispatch_bytes(a, OE_STR("{\"jsonrpc\": \"2.0\", "
                                              "\"method\": "
                                              "\"openenv/session/create\", "
                                              "\"id\": 1}"),
                                    OE_RPC_FRAMING_HTTP, &call),
             OE_OK);
    T_EQ_INT(call.todo, OE_RPC_DO_SESSION_CREATE);
    T_EQ_INT(call.method, OE_RPC_SESSION_CREATE);

    /* Corpus case 42's result shape, with the reference's own captured id. */
    oe__rpc_open(&w, out, OE_RPC_FRAMING_HTTP);
    oe__rpc_write_session_created(&w, call.id,
                                  OE_STR("b60108ca-b7f8-47da-933d-20ca995c9a01"));
    oe__rpc_close(&w, OE_RPC_FRAMING_HTTP);
    T_EQ_INT(oe_jw_finish(&w), OE_OK);
    T_SLICE_IS(oe_buf_str(out),
               "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"session_id\":"
               "\"b60108ca-b7f8-47da-933d-20ca995c9a01\"}}");

    oe_arena_free(a);
}

static void closing_a_session_needs_an_id_and_the_check_is_the_requests(void)
{
    oe_arena   *a   = arena_new();
    oe_buf     *out = oe_buf_new(a);
    oe_rpc_call call;
    oe_jw       w;

    /* No params at all, and params without the key, are the same complaint. */
    T_SLICE_IS(http_answer(a, "{\"jsonrpc\": \"2.0\", \"method\": "
                              "\"openenv/session/close\", \"id\": 3}"),
               "{\"jsonrpc\":\"2.0\",\"id\":3,\"error\":{\"code\":-32602,"
               "\"message\":\"Invalid params - 'session_id' is required\","
               "\"data\":null}}");
    T_SLICE_IS(http_answer(a, "{\"jsonrpc\": \"2.0\", \"method\": "
                              "\"openenv/session/close\", \"params\": {\"x\": 1},"
                              " \"id\": 3}"),
               "{\"jsonrpc\":\"2.0\",\"id\":3,\"error\":{\"code\":-32602,"
               "\"message\":\"Invalid params - 'session_id' is required\","
               "\"data\":null}}");

    /* With one, the id is validated and handed over. */
    T_EQ_INT(oe__rpc_dispatch_bytes(a, OE_STR("{\"jsonrpc\": \"2.0\", "
                                              "\"method\": "
                                              "\"openenv/session/close\", "
                                              "\"params\": {\"session_id\": "
                                              "\"zzz\"}, \"id\": 3}"),
                                    OE_RPC_FRAMING_HTTP, &call),
             OE_OK);
    T_EQ_INT(call.todo, OE_RPC_DO_SESSION_CLOSE);
    T_SLICE_IS(call.session_id, "zzz");

    /* What the caller's table says next is the caller's, and both of its two
     * answers are spelled in jsonrpc.c so a server writes no JSON-RPC prose. */
    oe__rpc_fail_unknown_session(&call, call.session_id);
    T_EQ_INT(call.todo, OE_RPC_DO_ERROR);
    T_EQ_INT(call.code, OE_RPC_INVALID_PARAMS);
    T_SLICE_IS(oe__rpc_message(&call), "Unknown session_id: zzz");

    oe__rpc_open(&w, out, OE_RPC_FRAMING_HTTP);
    oe__rpc_write_session_closed(&w, call.id, OE_STR("zzz"));
    oe__rpc_close(&w, OE_RPC_FRAMING_HTTP);
    T_EQ_INT(oe_jw_finish(&w), OE_OK);
    T_SLICE_IS(oe_buf_str(out),
               "{\"jsonrpc\":\"2.0\",\"id\":3,\"result\":{\"session_id\":"
               "\"zzz\",\"closed\":true}}");

    oe_arena_free(a);
}

/* WART-26. The reference resolves the session before it dispatches the method,
 * so the id is reported for EVERY method and a caller checks it first. Getting
 * that order wrong answers -32601 where the reference answers -32602. */
static void a_session_id_is_reported_whatever_the_method_is(void)
{
    oe_arena   *a = arena_new();
    oe_rpc_call call;

    T_EQ_INT(oe__rpc_dispatch_bytes(a, OE_STR("{\"jsonrpc\": \"2.0\", "
                                              "\"method\": \"foo/bar\", "
                                              "\"params\": {\"session_id\": "
                                              "\"zzz\"}, \"id\": 7}"),
                                    OE_RPC_FRAMING_HTTP, &call),
             OE_OK);

    /* On its own the dispatcher has nothing to check the id against, so it
     * reports the method it could not find... */
    T_EQ_INT(call.code, OE_RPC_METHOD_NOT_FOUND);
    T_SLICE_IS(call.session_id, "zzz");

    /* ...and a caller that has a table applies its own answer first, which is
     * the reference's order and the reference's bytes. */
    oe__rpc_fail_unknown_session(&call, call.session_id);
    T_EQ_INT(call.code, OE_RPC_INVALID_PARAMS);
    T_SLICE_IS(oe__rpc_message(&call), "Unknown session_id: zzz");

    /* A method with no session id at all leaves the field empty, so the check
     * at the call site is one comparison and never a special case. */
    T_EQ_INT(oe__rpc_dispatch_bytes(a, OE_STR(REQ_TOOLS_LIST),
                                    OE_RPC_FRAMING_HTTP, &call),
             OE_OK);
    T_EQ_INT((int) call.session_id.n, 0);

    oe_arena_free(a);
}

/* `result` is emitted even when it is null, and `error` always carries all
 * three of code, message and data. Neither is optional in the reference's
 * hand-rolled serialiser, and a response with neither key is not a response. */
static void a_null_result_is_still_a_result(void)
{
    oe_arena *a   = arena_new();
    oe_buf   *out = oe_buf_new(a);
    oe_jw     w;

    oe__rpc_open(&w, out, OE_RPC_FRAMING_HTTP);
    oe__rpc_write_result(&w, NULL, NULL);
    oe__rpc_close(&w, OE_RPC_FRAMING_HTTP);
    T_EQ_INT(oe_jw_finish(&w), OE_OK);
    T_SLICE_IS(oe_buf_str(out), "{\"jsonrpc\":\"2.0\",\"id\":null,\"result\":null}");

    oe_arena_free(a);
}

/* -32000 is the reference's server-defined slot, and the only code whose
 * `data` is ever anything but null: a capacity refusal carries the two session
 * counts. No path this project ships emits one, so the writer is exercised
 * here rather than in a dispatcher case. */
static void an_error_may_carry_data_and_usually_does_not(void)
{
    static const char counts[] = "{\"active_sessions\":1,\"max_sessions\":1}";
    oe_arena         *a    = arena_new();
    oe_buf           *out  = oe_buf_new(a);
    oe_json          *data = oe_json_parse(a, counts, sizeof counts - 1, NULL);
    oe_jw             w;

    T_TRUE(data != NULL);

    oe__rpc_open(&w, out, OE_RPC_FRAMING_HTTP);
    oe__rpc_write_error(&w, NULL, OE_RPC_SERVER_ERROR, OE_STR("Server at capacity"),
                        data);
    oe__rpc_close(&w, OE_RPC_FRAMING_HTTP);
    T_EQ_INT(oe_jw_finish(&w), OE_OK);
    T_SLICE_IS(oe_buf_str(out),
               "{\"jsonrpc\":\"2.0\",\"id\":null,\"error\":{\"code\":-32000,"
               "\"message\":\"Server at capacity\",\"data\":"
               "{\"active_sessions\":1,\"max_sessions\":1}}}");

    oe_arena_free(a);
}

/* =============================================================================
 * GET /openapi.json
 *
 * The validator reads two things and this file asserts both, plus the third
 * fact that makes the second one interesting: no WebSocket route is in here.
 * ========================================================================== */

static oe_str openapi(oe_arena *a)
{
    oe_buf *b = oe_buf_new(a);

    T_EQ_INT(oe__openapi_build(b, false), OE_OK);
    return oe_buf_str(b);
}

static void the_document_reports_the_only_version_openenv_has(void)
{
    oe_arena      *a    = arena_new();
    oe_str         body = openapi(a);
    oe_json       *doc  = oe_json_parse(a, body.p, body.n, NULL);
    const oe_json *info;
    oe_str         version;

    /* CONF-03. The validator turns "1.0.0" into the profile string
     * "openenv-http/1.x" by taking the first segment, which is why the leading
     * "1." matters and the rest does not. */
    T_TRUE(doc != NULL);
    info = oe_json_get(doc, OE_STR("info"));
    T_TRUE(oe_json_str(oe_json_get(info, OE_STR("version")), &version));
    T_SLICE_IS(version, "1.0.0");

    T_TRUE(oe_json_str(oe_json_get(doc, OE_STR("openapi")), &version));
    T_SLICE_IS(version, "3.1.0");

    oe_arena_free(a);
}

static void the_published_paths_are_the_route_tables_published_rows(void)
{
    oe_arena      *a     = arena_new();
    oe_str         body  = openapi(a);
    oe_json       *doc   = oe_json_parse(a, body.p, body.n, NULL);
    const oe_json *paths = oe_json_get(doc, OE_STR("paths"));
    size_t         count = 0;
    const oe_route *table = oe__routes(&count);
    size_t         i;
    size_t         k     = 0;

    /* Same set, same ORDER. The captured document's key order is the
     * reference's registration order, and t_routes.c already checks that our
     * table reproduces it; this checks that the generator does not reorder it
     * on the way out. */
    for (i = 0; i < count; i++) {
        oe_str key;

        if (!table[i].in_openapi) {
            continue;
        }
        T_TRUE(oe_json_key_at(paths, k, &key));
        T_EQ_MEM(key.p, key.n, table[i].path.p, table[i].path.n);
        k++;
    }
    T_EQ_INT((int) k, 13);
    T_EQ_INT((int) oe_json_len(paths), 13);

    oe_arena_free(a);
}

static void no_websocket_route_can_appear_in_an_openapi_document(void)
{
    oe_arena      *a     = arena_new();
    oe_str         body  = openapi(a);
    oe_json       *doc   = oe_json_parse(a, body.p, body.n, NULL);
    const oe_json *paths = oe_json_get(doc, OE_STR("paths"));

    /* "/ws" is absent outright; "/mcp" is present as the HTTP row and says
     * `post`, which is the whole of what OpenAPI can express about a path that
     * is also a WebSocket route. */
    T_TRUE(oe_json_get(paths, OE_STR("/ws")) == NULL);
    T_TRUE(oe_json_get(paths, OE_STR("/mcp")) != NULL);
    T_TRUE(oe_json_get(oe_json_get(paths, OE_STR("/mcp")), OE_STR("post")) != NULL);
    T_TRUE(oe_json_get(oe_json_get(paths, OE_STR("/mcp")), OE_STR("get")) == NULL);

    /* And the document cannot describe itself. */
    T_TRUE(oe_json_get(paths, OE_STR("/openapi.json")) == NULL);

    oe_arena_free(a);
}

/* CONF-07. The criterion the second captured openapi case exists for: a
 * production-mode server publishes none of these three and a simulation-mode
 * one publishes all three. We serve simulation mode, so all three are here. */
static void the_three_simulation_routes_appear_together(void)
{
    oe_arena      *a     = arena_new();
    oe_str         body  = openapi(a);
    oe_json       *doc   = oe_json_parse(a, body.p, body.n, NULL);
    const oe_json *paths = oe_json_get(doc, OE_STR("paths"));

    T_TRUE(oe_json_get(paths, OE_STR("/reset")) != NULL);
    T_TRUE(oe_json_get(paths, OE_STR("/step")) != NULL);
    T_TRUE(oe_json_get(paths, OE_STR("/state")) != NULL);

    /* The four the validator's other criteria fetch. */
    T_TRUE(oe_json_get(paths, OE_STR("/health")) != NULL);
    T_TRUE(oe_json_get(paths, OE_STR("/metadata")) != NULL);
    T_TRUE(oe_json_get(paths, OE_STR("/schema")) != NULL);
    T_TRUE(oe_json_get(paths, OE_STR("/mcp")) != NULL);

    oe_arena_free(a);
}

/* A path template with no matching path parameter is an invalid OpenAPI
 * document, and this endpoint's whole job is to be read by a validator. */
static void a_templated_path_declares_its_parameter(void)
{
    oe_arena      *a     = arena_new();
    oe_str         body  = openapi(a);
    oe_json       *doc   = oe_json_parse(a, body.p, body.n, NULL);
    const oe_json *paths = oe_json_get(doc, OE_STR("paths"));
    const oe_json *op;
    const oe_json *params;
    oe_str         name;

    op     = oe_json_get(oe_json_get(paths, OE_STR("/{env_name}/splits")),
                         OE_STR("get"));
    params = oe_json_get(op, OE_STR("parameters"));
    T_EQ_INT((int) oe_json_len(params), 1);
    T_TRUE(oe_json_str(oe_json_get(oe_json_at(params, 0), OE_STR("name")), &name));
    T_SLICE_IS(name, "env_name");

    /* A fixed path declares none: there is nothing to bind. */
    op = oe_json_get(oe_json_get(paths, OE_STR("/health")), OE_STR("get"));
    T_TRUE(oe_json_get(op, OE_STR("parameters")) == NULL);

    oe_arena_free(a);
}

/* The document is constant, so two builds are the same bytes. That is what
 * lets the server build it once into the permanent arena and memcpy it
 * forever, and it is only true because src/proto/ owns no writable state. */
static void the_document_is_the_same_bytes_every_time(void)
{
    oe_arena *a      = arena_new();
    oe_str    first  = openapi(a);
    oe_str    second = openapi(a);

    T_EQ_MEM(first.p, first.n, second.p, second.n);
    T_TRUE(first.p != second.p);

    oe_arena_free(a);
}

int main(void)
{
    T_RUN(the_four_method_names_are_a_closed_set);
    T_RUN(anything_that_is_not_an_object_is_a_parse_error);
    T_RUN(the_parse_error_message_differs_by_transport);
    T_RUN(an_invalid_request_carries_pydantics_own_prose);
    T_RUN(a_failed_validation_loses_the_clients_correlation_id);
    T_RUN(an_undeclared_key_is_forbidden_and_reported_last);
    T_RUN(the_input_value_is_rendered_as_python_would_print_it);
    T_RUN(the_two_tool_methods_are_finished_and_not_stubbed);
    T_RUN(tools_call_answers_about_its_params_before_its_environment);
    T_RUN(the_missing_name_answer_is_the_same_on_all_three_wires);
    T_RUN(the_name_guard_is_pythons_truth_test_and_not_a_null_check);
    T_RUN(a_session_id_outranks_the_missing_name);
    T_RUN(an_unknown_method_is_echoed_back);
    T_RUN(a_reflected_method_name_is_capped);
    T_RUN(an_over_long_message_is_a_prefix_and_still_valid_utf8);
    T_RUN(an_over_long_input_value_is_cut_in_the_middle);
    T_RUN(the_cut_never_lands_inside_a_character);
    T_RUN(a_huge_value_costs_a_bounded_amount_of_arena);
    T_RUN(an_id_is_a_string_or_an_integer_and_nothing_else);
    T_RUN(a_union_id_fails_once_per_arm);
    T_RUN(one_dialect_three_framings_and_the_spacing_is_the_difference);
    T_RUN(a_tool_table_is_three_keys_and_camelCase);
    T_RUN(an_unknown_session_outranks_a_tool_table);
    T_RUN(the_four_tool_call_rows);
    T_RUN(a_tool_call_answers_the_value_bare);
    T_RUN(the_envelope_path_dispatches_an_already_parsed_subtree);
    T_RUN(a_session_method_comes_back_to_the_caller);
    T_RUN(closing_a_session_needs_an_id_and_the_check_is_the_requests);
    T_RUN(a_session_id_is_reported_whatever_the_method_is);
    T_RUN(a_null_result_is_still_a_result);
    T_RUN(an_error_may_carry_data_and_usually_does_not);
    T_RUN(the_document_reports_the_only_version_openenv_has);
    T_RUN(the_published_paths_are_the_route_tables_published_rows);
    T_RUN(no_websocket_route_can_appear_in_an_openapi_document);
    T_RUN(the_three_simulation_routes_appear_together);
    T_RUN(a_templated_path_declares_its_parameter);
    T_RUN(the_document_is_the_same_bytes_every_time);
    return T_SUMMARY("t_jsonrpc");
}
