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
 * WHAT IS DELIBERATELY NOT HERE. Corpus cases 40-42 are `tools/list`,
 * `tools/call` and `openenv/session/create` against the reference's echo
 * environment, which exposes a FastMCP tool surface. This project ships no
 * such environment and refuses to invent one — see the KEY FACT in
 * src/proto/jsonrpc.h — so the first two are answered by
 * `the_two_tool_methods_are_finished_and_not_stubbed` below and the third by
 * `a_session_method_comes_back_to_the_caller`. Corpus case 39 is `GET /mcp` ->
 * 405, which is decided by the route table's method mask and is asserted in
 * t_routes.c.
 */

#include "t.h"

#include "proto/jsonrpc.h"
#include "proto/openapi.h"
#include "proto/routes.h"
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

/* Dispatch and write, which is the five-line shape the header documents and
 * the shape src/server/ will use. It asserts the two things a caller may
 * assume: that a protocol failure is reported inside the call rather than as a
 * return value, and that the writer finished a complete document. */
static oe_str answer(oe_arena *a, const char *doc, oe_rpc_framing framing)
{
    oe_buf     *out = oe_buf_new(a);
    oe_rpc_call call;
    oe_jw       w;

    T_EQ_INT(oe__rpc_dispatch_bytes(a, oe_str_cstr(doc), framing, &call), OE_OK);
    T_EQ_INT(call.todo, OE_RPC_DO_ERROR);

    oe__rpc_open(&w, out, framing);
    oe__rpc_write_call(&w, &call);
    oe__rpc_close(&w, framing);
    T_EQ_INT(oe_jw_finish(&w), OE_OK);

    return oe_buf_str(out);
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

    T_EQ_INT(oe__openapi_build(b), OE_OK);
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
    T_RUN(an_unknown_method_is_echoed_back);
    T_RUN(a_reflected_method_name_is_capped);
    T_RUN(an_over_long_message_is_a_prefix_and_still_valid_utf8);
    T_RUN(an_over_long_input_value_is_cut_in_the_middle);
    T_RUN(the_cut_never_lands_inside_a_character);
    T_RUN(a_huge_value_costs_a_bounded_amount_of_arena);
    T_RUN(an_id_is_a_string_or_an_integer_and_nothing_else);
    T_RUN(a_union_id_fails_once_per_arm);
    T_RUN(one_dialect_three_framings_and_the_spacing_is_the_difference);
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
