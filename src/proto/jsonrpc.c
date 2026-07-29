/* =============================================================================
 * jsonrpc.c — the four-method dialect, and the three wires it speaks on.
 *
 * WHAT THIS IS      One decision function and six writers. Between them they
 *                   are every byte `/mcp` can ever put on a socket, on all
 *                   three of its framings.
 * WHAT THIS IS NOT  A tool runtime, a session table, or a router. Nothing here
 *                   executes anything, remembers anything, or knows which
 *                   socket it is answering.
 * READ THIS AFTER   src/proto/jsonrpc.h, which is the API and the argument for
 *                   its shape. Read the parts in order: the four names, the
 *                   message composer, THE PYDANTIC RENDERER, the request
 *                   model, the dispatcher, the writers.
 * KEY FACT          Part 3 reproduces a Python exception's `str()`. That is
 *                   not a joke at the reference's expense — it is a captured
 *                   fact about the wire. `-32600` carries
 *                   `str(ValidationError)`, complete with the documentation
 *                   URL pydantic appends, and corpus cases 32, 35 and 38 pin
 *                   three of them byte for byte. A server that answers
 *                   "Invalid request" and stops is a server whose replay
 *                   fails, so the renderer is protocol and not decoration.
 * EVIDENCE          docs/evidence/REFERENCE-NOTES.md sections 3.9 and 3.11;
 *                   corpus cases 31-38, 67, 68 and 69.
 *
 * Six parts: the four names, the composer, the pydantic renderer, the request
 * model, the dispatcher, and the writers.
 * ========================================================================== */

#include "proto/jsonrpc.h"

#include "openenv/openenv.h"
#include "proto/encode.h"
#include "proto/errors.h"
#include "proto/pyrepr.h"
#include "proto/schema.h"
#include "proto/tool.h"
#include "proto/types.h"
#include "proto/validate.h"
#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/err.h"
#include "wire/json.h"
#include "wire/json_write.h"
#include "wire/limits.h"
#include "wire/str.h"
#include "wire/utf8.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Every key this file can put on a wire, named once. `grep -n OE_RK_
 * src/proto/jsonrpc.c` is the complete list, and it is twelve names long.
 *
 * OE_RK_NAME is the odd one: it is the only key here this file READS and never
 * WRITES. `tools/call` looks `params.name` up to decide between two codes
 * (WART-27) and hands the value BACK to the caller in `oe_rpc_call` rather than
 * putting it on a wire. The peer's `name` does reach a wire eventually — inside
 * "Tool not found: <it>", reflected and capped — but under no key of ours. It
 * is spelled here rather than as tool.h's OE_TK_TOOL_NAME because it is a
 * different four letters: this door names a tool `name` and the trainer door
 * names it `tool_name`, which is the protocol having two spellings and not this
 * file having two constants.
 *
 * OE_RK_DATA is spelled here rather than reused from proto/types.h even though
 * the bytes are identical: `data` on a `/ws` frame is the payload of an
 * envelope and `data` inside an `error` is JSON-RPC's own optional detail
 * member. Two facts that happen to share four letters are two constants. And
 * `tools` is NOT here at all, for the mirror-image reason: it is the tool
 * vocabulary's key, spelled once as OE_TK_TOOLS in src/proto/tool.h, because
 * the trainer door writes the same one. */
/* clang-format off */
#define OE_RK_JSONRPC    "jsonrpc"
#define OE_RK_METHOD     "method"
#define OE_RK_PARAMS     "params"
#define OE_RK_ID         "id"
#define OE_RK_ERROR      "error"
#define OE_RK_RESULT     "result"
#define OE_RK_CODE       "code"
#define OE_RK_MESSAGE    "message"
#define OE_RK_DATA       "data"
#define OE_RK_SESSION_ID "session_id"
#define OE_RK_CLOSED     "closed"
#define OE_RK_NAME       "name"
/* clang-format on */

/* The one literal `jsonrpc` may hold, and the model's name as it appears
 * inside the -32600 prose. Both are on the wire; neither is a choice. */
#define OE_RPC_VERSION    "2.0"
#define OE_RPC_MODEL_NAME "JsonRpcRequest"

/* =============================================================================
 * PART 1 — THE FOUR NAMES
 *
 * A closed set. Two of them this program answers itself, two it hands back to
 * a caller with a session table, and everything else is -32601.
 * ========================================================================== */

/* [WIRE] Declared in proto/types.h; defined here because this is the only file
 * that compares one of these four strings. -Wswitch-enum makes the table
 * exhaustive by construction: a fifth method could not join the enum without
 * this switch refusing to compile. */
const char *oe_rpc_method_name(oe_rpc_method m)
{
    switch (m) {
    case OE_RPC_UNKNOWN:        return "";
    case OE_RPC_TOOLS_LIST:     return "tools/list";
    case OE_RPC_TOOLS_CALL:     return "tools/call";
    case OE_RPC_SESSION_CREATE: return "openenv/session/create";
    case OE_RPC_SESSION_CLOSE:  return "openenv/session/close";
    }
    return ""; /* not reachable through the enum */
}

/* [WIRE] Exact byte match, and nothing else. The reference compares Python
 * strings, which fold nothing and trim nothing, so "Tools/List" and
 * "tools/list " are both unknown methods and both get -32601 with their own
 * spelling echoed back. */
oe_rpc_method oe_rpc_method_of(oe_str name)
{
    if (oe_str_eq(name, OE_STR("tools/list"))) {
        return OE_RPC_TOOLS_LIST;
    }
    if (oe_str_eq(name, OE_STR("tools/call"))) {
        return OE_RPC_TOOLS_CALL;
    }
    if (oe_str_eq(name, OE_STR("openenv/session/create"))) {
        return OE_RPC_SESSION_CREATE;
    }
    if (oe_str_eq(name, OE_STR("openenv/session/close"))) {
        return OE_RPC_SESSION_CLOSE;
    }
    return OE_RPC_UNKNOWN;
}

/* =============================================================================
 * PART 2 — THE MESSAGE COMPOSER
 *
 * A fixed buffer inside the caller's own oe_rpc_call, filled by appending
 * pieces. It differs from the composer in errors.c in one deliberate way, and
 * the difference is worth the paragraph:
 *
 *   errors.c drops an over-long piece WHOLE, because there the substitution IS
 *   the message and half of it says something else.
 *
 *   here the message is a structured document — a headline, then one paragraph
 *   per complaint — so a prefix of it is still the beginning of the right
 *   answer. So this composer fills the buffer, latches, and moves the final cut
 *   back to a character boundary once at the end.
 *
 * Both rules exist to keep the result valid UTF-8, because a text frame
 * carrying malformed UTF-8 obliges the peer to drop the connection
 * (RFC 6455 section 8.1) and one truncated word must never cost a session.
 * ========================================================================== */

static void put(oe_rpc_call *c, oe_str s)
{
    size_t room;

    if (c->msg_capped || s.n == 0) {
        return;
    }
    /* By subtraction, so the comparison itself cannot overflow. */
    room = sizeof c->msg - c->msg_n;
    if (s.n > room) {
        memcpy(c->msg + c->msg_n, s.p, room);
        c->msg_n     = sizeof c->msg;
        c->msg_capped = true;
        return;
    }
    memcpy(c->msg + c->msg_n, s.p, s.n);
    c->msg_n += s.n;
}

static void put_cstr(oe_rpc_call *c, const char *z)
{
    put(c, oe_str_cstr(z));
}

/* Decimal, for the error count in the headline and for an integer inside a
 * repr. Unsigned only: neither caller can produce a negative. */
static void put_uint(oe_rpc_call *c, uint64_t v)
{
    char   digits[20];
    char   ordered[20];
    size_t n = 0;
    size_t i;

    do {
        digits[n] = (char) ('0' + (int) (v % 10u));
        n++;
        v /= 10u;
    } while (v != 0u && n < sizeof digits);

    for (i = 0; i < n; i++) {
        ordered[i] = digits[n - 1 - i];
    }
    put(c, oe_str_of(ordered, n));
}

/* Begin a message. Every composed message starts here, so `msg_capped` cannot
 * survive from one composition into the next. */
static void msg_begin(oe_rpc_call *c)
{
    c->msg_n      = 0;
    c->msg_capped = false;
}

/* End one. The single cut that keeps the buffer valid UTF-8. */
static void msg_end(oe_rpc_call *c)
{
    if (c->msg_capped) {
        c->msg_n = oe_utf8_truncate(c->msg, c->msg_n);
    }
}

/* SAFETY: the two places this file echoes a peer's bytes back INSIDE a
 * sentence rather than as a value of its own — an unknown method name, and an
 * unknown session id. Capped at OE_REFLECT_MAX, the same cap the Task API's
 * reflected environment name gets, with the cut moved back to a character
 * boundary. Everything else in a message is ours.
 *
 * The cap AND the marker come from oe__reflect, which errors.h section 4a
 * argues once for all three sites that apply it — two of them are here. */
static void put_reflected(oe_rpc_call *c, oe_str s)
{
    bool   cut  = false;
    oe_str kept = oe__reflect(s, &cut);

    put(c, kept);
    if (cut) {
        put(c, OE_STR(OE_REFLECT_MARK));
    }
}

oe_str oe__rpc_message(const oe_rpc_call *call)
{
    if (call == NULL) {
        return oe_str_empty();
    }
    return oe_str_of(call->msg, call->msg_n);
}

/* =============================================================================
 * PART 3 — THE PYDANTIC RENDERER
 *
 * `-32600` does not carry a message this project wrote. It carries
 *
 *     "Invalid request: " + str(pydantic.ValidationError)
 *
 * and `str(ValidationError)` has a fixed shape:
 *
 *     <n> validation error[s] for JsonRpcRequest
 *     <loc>
 *       <msg> [type=<slug>, input_value=<repr, cut at 50 bytes>,
 *              input_type=<python type>]
 *         For further information visit https://errors.pydantic.dev/2.13/v/<slug>
 *
 * repeated once per complaint, newline-separated, with no trailing newline.
 * Corpus case 32 is two of those paragraphs and case 35 is one; both are
 * asserted byte for byte in tests/t_jsonrpc.c.
 *
 * `input_value` is where it gets interesting, twice over. pydantic prints the
 * offending value with Python's `repr`, so a C server owes the wire a Python
 * repr of a JSON value — and then it CUTS that repr in the middle if it runs
 * past fifty bytes, keeping both ends with `...` between them. Both halves live
 * in src/proto/pyrepr.c, which is the only file in this program that knows how
 * Python spells anything; this part is what the sentence around it looks like.
 *
 * The cut is protocol, not prudence. Corpus cases 32 and 35 pin two-byte and
 * five-byte values, which is exactly why the corpus alone cannot see it: a
 * realistic payload is longer than fifty bytes essentially always, so a server
 * that emits the whole repr disagrees with the reference on the majority of
 * reachable inputs — and past OE_RPC_MSG_MAX it disagrees by emitting a mangled
 * prefix that has lost the documentation URL every captured -32600 ends with.
 * ========================================================================== */

/* The name Python gives the type of a value that came out of `json.loads`.
 * These seven strings are on the wire, inside `input_type=`. */
static oe_str python_type_name(const oe_json *v)
{
    switch (oe_json_kind_of(v)) {
    case OE_NULL: return OE_STR("NoneType");
    case OE_BOOL: return OE_STR("bool");
    case OE_INT:  return OE_STR("int");
    case OE_REAL: return OE_STR("float");
    case OE_STR:  return OE_STR("str");
    case OE_ARR:  return OE_STR("list");
    case OE_OBJ:  return OE_STR("dict");
    }
    return OE_STR("NoneType"); /* not reachable through the enum */
}

/* One complaint, in pydantic's four-line shape. Every one of the seven slugs
 * this model can produce goes through here, so the shape is stated once. */
static void put_item(oe_rpc_call *c, oe_arena *a, oe_str loc, oe_str slug,
                     oe_str msg, const oe_json *input)
{
    oe_pyrepr value;

    /* Once the buffer has latched, every put() below writes nothing — so the
     * WALK below is the only thing left, and it is proportional to a tree the
     * peer chose the size of. Stopping here is byte-identical by construction
     * and is the difference between a bounded refusal and a request whose
     * answer costs more to compose than to have accepted. */
    if (c->msg_capped) {
        return;
    }

    put(c, OE_STR("\n"));
    put(c, loc);
    put(c, OE_STR("\n  "));
    put(c, msg);
    put(c, OE_STR(" [type="));
    put(c, slug);
    put(c, OE_STR(", input_value="));
    put(c, oe__pyrepr_input(&value, input, a)); /* already cut at 50 bytes */
    put(c, OE_STR(", input_type="));
    put(c, python_type_name(input));
    put(c, OE_STR("]\n    For further information visit " OE_PYDANTIC_URL_BASE));
    put(c, slug);
}

/* =============================================================================
 * PART 4 — THE REQUEST MODEL
 *
 * `JsonRpcRequest` is four declared fields and `extra="forbid"`:
 *
 *     jsonrpc  Literal["2.0"]      required
 *     method   str                 required
 *     params   dict                optional, default {}
 *     id       str | int | None    optional
 *
 * pydantic checks them in DECLARATION ORDER, collects every complaint rather
 * than stopping at the first, and reports undeclared keys last. The walk below
 * is that order, and it runs TWICE — once to count, once to render — because
 * the count is in the headline and a composer that fills a fixed buffer
 * forwards cannot go back and write it.
 *
 * `id` IS THE ONLY UNION IN THE MODEL, and a union fails ONCE PER ARM: a float
 * id produces two paragraphs, at `id.str` and `id.int`, and both count towards
 * the headline. Probed against pydantic 2.13.4 —
 *
 *     "id":true      accepted, and echoed as 1     (lax bool -> int)
 *     "id":1.0       accepted, and echoed as 1     (an integral float is an int)
 *     "id":1.5       id.str string_type + id.int int_from_float
 *     "id":[1]       id.str string_type + id.int int_type
 *
 * — so the arms are not new machinery: the `str` arm is "is it a string", and
 * the `int` arm is the lax integer coercion validate.c already owns, reached
 * through the same oe__validate_coerce every action field goes through. The one
 * consequence beyond the bytes is that the id we ECHO is the coerced one, which
 * is why an id is validated before it is stored. */

/* True when the value is exactly the string "2.0". Anything else — a different
 * string, a number, null, an object — is one `literal_error`, because a
 * pydantic Literal reports a mismatch and never a type. */
static bool is_version_2_0(const oe_json *v)
{
    oe_str s;
    return oe_json_str(v, &s) && oe_str_eq(s, OE_STR(OE_RPC_VERSION));
}

/* The `id` union, both arms, and the value the reference would echo.
 *
 * Returns false when NEITHER arm accepts, in which case `*int_slug` is the int
 * arm's own refusal — `int_from_float` for a fractional number, `int_type` for
 * everything else — and the caller emits one paragraph per arm.
 *
 * `*echo` is what a response carries. It is the ARRIVING node for a string and
 * for null, and the COERCED node otherwise, because `true` is echoed as `1`:
 * the reference reads `request.id` off the validated model, never off the
 * document. An exhausted arena leaves the arriving node in place, which is the
 * right bytes for every id except a bool. */
static bool rpc_id_check(oe_arena *a, const oe_json *id, const oe_json **echo,
                         oe_verr_slug *int_slug)
{
    oe_json *made = NULL;

    *echo     = id;
    *int_slug = OE_VERR_INT_TYPE;

    /* Optional[...] is checked before the union, so absent and null are one
     * fact and neither reaches an arm. */
    if (id == NULL || oe_json_is_null(id) || oe_json_is_str(id)) {
        return true;
    }
    if (oe__validate_coerce(a, OE_F_INT, id, &made, int_slug)) {
        if (made != NULL) {
            *echo = made;
        }
        return true;
    }
    return false;
}

/* True for a key the model declares. Used only to find the ones it does not. */
static bool is_declared_key(oe_str key)
{
    return oe_str_eq(key, OE_STR(OE_RK_JSONRPC))
        || oe_str_eq(key, OE_STR(OE_RK_METHOD))
        || oe_str_eq(key, OE_STR(OE_RK_PARAMS))
        || oe_str_eq(key, OE_STR(OE_RK_ID));
}

/* The walk. Returns the number of complaints; writes them only when `emit`.
 *
 * `input_value` is the WHOLE REQUEST for a missing field and the FIELD'S OWN
 * VALUE for everything else, which is not an inconsistency: a field that is
 * absent has no value to print, so pydantic prints what it was looking in.
 * Corpus case 32 pins it — `input_value={}` for both complaints about `{}`. */
static unsigned scan_request(oe_rpc_call *c, oe_arena *a, const oe_json *req,
                             bool emit)
{
    const oe_json *jsonrpc = oe_json_get(req, OE_STR(OE_RK_JSONRPC));
    const oe_json *method  = oe_json_get(req, OE_STR(OE_RK_METHOD));
    const oe_json *params  = oe_json_get(req, OE_STR(OE_RK_PARAMS));
    const oe_json *id      = oe_json_get(req, OE_STR(OE_RK_ID));
    const oe_json *echo    = NULL;
    oe_verr_slug   int_slug = OE_VERR_INT_TYPE;
    unsigned       n       = 0;
    size_t         members = oe_json_len(req);
    size_t         i;

    if (jsonrpc == NULL) {
        n++;
        if (emit) {
            put_item(c, a, OE_STR(OE_RK_JSONRPC), OE_STR("missing"),
                     OE_STR("Field required"), req);
        }
    } else if (!is_version_2_0(jsonrpc)) {
        n++;
        if (emit) {
            /* The one message in this file that names a value: pydantic
             * formats the Literal's own member into the sentence, and this
             * model's Literal has exactly one member. */
            put_item(c, a, OE_STR(OE_RK_JSONRPC), OE_STR("literal_error"),
                     OE_STR("Input should be '" OE_RPC_VERSION "'"), jsonrpc);
        }
    }

    if (method == NULL) {
        n++;
        if (emit) {
            put_item(c, a, OE_STR(OE_RK_METHOD), OE_STR("missing"),
                     OE_STR("Field required"), req);
        }
    } else if (!oe_json_is_str(method)) {
        /* pydantic 2 does NOT coerce a number to a string in lax mode — that
         * was version 1 — so a numeric method is a type error and never a
         * method named "7". */
        n++;
        if (emit) {
            put_item(c, a, OE_STR(OE_RK_METHOD), OE_STR("string_type"),
                     OE_STR("Input should be a valid string"), method);
        }
    }

    /* WART-24: a `params` that is not an object is INVALID REQUEST, not
     * INVALID PARAMS.
     * claim:       -32602 exists for a request whose params are wrong.
     * reference:   http_server.py:751-756 has an `isinstance(params, dict)`
     *              guard that answers -32602 and is DEAD CODE: the model is
     *              validated at :1460 before the guard is reached, and
     *              pydantic rejects a non-dict first.
     * observed:    POST /mcp {"jsonrpc":"2.0","method":"tools/list",
     *              "params":[1],"id":1} -> -32600, "params  Input should be a
     *              valid dictionary [type=dict_type, input_value=[1],
     *              input_type=list]" (corpus case 38).
     * honoured-by: this branch, which raises the code the model raises rather
     *              than the code the method dispatcher would have. */
    if (params != NULL && !oe_json_is_obj(params)) {
        n++;
        if (emit) {
            put_item(c, a, OE_STR(OE_RK_PARAMS), OE_STR("dict_type"),
                     OE_STR("Input should be a valid dictionary"), params);
        }
    }

    /* The union. Two paragraphs or none, and they sit here — after `params`,
     * before the extras — because that is where `id` is declared. */
    if (!rpc_id_check(a, id, &echo, &int_slug)) {
        n += 2u;
        if (emit) {
            put_item(c, a, OE_STR(OE_RK_ID ".str"),
                     oe__verr_type(OE_VERR_STRING_TYPE),
                     oe__verr_msg(OE_VERR_STRING_TYPE), id);
            put_item(c, a, OE_STR(OE_RK_ID ".int"), oe__verr_type(int_slug),
                     oe__verr_msg(int_slug), id);
        }
    }


    /* extra="forbid", reported after every declared field. A duplicate key is
     * not an extra one: CPython builds a dict from the document, so the second
     * `"id"` overwrites the first and the model sees one member. Our parse tree
     * keeps both (GAP-03), so `is_declared_key` — not a uniqueness test — is
     * what decides. */
    for (i = 0; i < members; i++) {
        oe_str key;

        if (!oe_json_key_at(req, i, &key)) {
            continue;
        }
        if (is_declared_key(key)) {
            continue;
        }
        n++;
        if (emit) {
            put_item(c, a, key, OE_STR("extra_forbidden"),
                     OE_STR("Extra inputs are not permitted"),
                     oe_json_at(req, i));
        }
    }

    return n;
}

/* The whole `-32600` message: the headline, then the walk again.
 *
 * CONF-06: POST /mcp with the body `{}` answers HTTP 200 with a JSON-RPC
 * payload — never 4xx. This function composes that payload, and the status is
 * the caller's: an error in this dialect is a 200 carrying an `error` member,
 * which is the criterion the official validator checks and the one place
 * OpenEnv's HTTP surface refuses to use HTTP's own error channel. */
static void fail_invalid_request(oe_rpc_call *c, oe_arena *a, const oe_json *req)
{
    unsigned n = scan_request(c, a, req, false);

    c->todo = OE_RPC_DO_ERROR;
    c->code = OE_RPC_INVALID_REQUEST;

    msg_begin(c);
    put_cstr(c, "Invalid request: ");
    put_uint(c, (uint64_t) n);
    put(c, n == 1u ? OE_STR(" validation error for ")
                   : OE_STR(" validation errors for "));
    put_cstr(c, OE_RPC_MODEL_NAME);
    (void) scan_request(c, a, req, true);
    msg_end(c);
}

/* =============================================================================
 * PART 5 — THE DISPATCHER
 *
 * Five outcomes for five kinds of request, in the order the reference reaches
 * them. Nothing below allocates, nothing below remembers, and every branch is
 * one sentence of the protocol.
 * ========================================================================== */

static void call_init(oe_rpc_call *c)
{
    c->todo       = OE_RPC_DO_ERROR;
    c->method     = OE_RPC_UNKNOWN;
    c->raw_method = oe_str_empty();
    c->id         = NULL;
    c->params     = NULL;
    c->session_id = oe_str_empty();
    c->tool_name  = NULL;
    c->arguments  = NULL;
    c->code       = OE_RPC_INTERNAL_ERROR;
    c->msg_n      = 0;
    c->msg_capped = false;
}

/* WART-23: a batch array is a PARSE ERROR.
 * claim:       JSON-RPC 2.0 section 6 defines batches, so a server that does
 *              not support them answers -32600 Invalid Request.
 * reference:   http_server.py:1460 constructs the model as
 *              `JsonRpcRequest(**payload)`. The `**` splat of a list is a
 *              TypeError, not a ValidationError, so it falls past the model's
 *              own handler into the blanket `except Exception` at :1476, which
 *              answers PARSE_ERROR.
 * observed:    POST /mcp [{"jsonrpc":"2.0","method":"tools/list","id":1}]
 *              -> {"jsonrpc":"2.0","id":null,"error":{"code":-32700,
 *                  "message":"Parse error","data":null}}   (corpus case 36),
 *              and the same answer for `5`, `""` and `"hi"`.
 * honoured-by: this function, which is reached for every JSON value that is
 *              not an object and never consults the request model.
 *
 * `detail` is CPython's own diagnostic and is empty on two of the three
 * framings: the reference's HTTP handler builds this message with no detail at
 * all, and a well-formed non-object has no syntax error to describe. */
static void fail_parse_error(oe_rpc_call *c, oe_str detail)
{
    c->todo = OE_RPC_DO_ERROR;
    c->code = OE_RPC_PARSE_ERROR;

    msg_begin(c);
    put_cstr(c, "Parse error");
    if (detail.n > 0) {
        put_cstr(c, ": ");
        put(c, detail);
    }
    msg_end(c);
}

static void fail_simple(oe_rpc_call *c, int code, const char *message)
{
    c->todo = OE_RPC_DO_ERROR;
    c->code = code;

    msg_begin(c);
    put_cstr(c, message);
    msg_end(c);
}

void oe__rpc_fail_unknown_session(oe_rpc_call *call, oe_str session_id)
{
    if (call == NULL) {
        return;
    }
    call->todo = OE_RPC_DO_ERROR;
    call->code = OE_RPC_INVALID_PARAMS;

    msg_begin(call);
    put_cstr(call, "Unknown session_id: ");
    put_reflected(call, session_id);
    msg_end(call);
}

/* --- the three answers a tool table decides -------------------------------
 *
 * All three are fail_simple or one line more, and they are exported rather than
 * left to the host for one reason: a server that spells its own JSON-RPC
 * sentence is a server whose sentences drift. jsonrpc.h's banner has said so
 * since the two session methods were handed back, and these are the same
 * argument applied to three more rows. */

void oe__rpc_fail_no_mcp(oe_rpc_call *call)
{
    if (call == NULL) {
        return;
    }
    fail_simple(call, OE_RPC_INTERNAL_ERROR, "Environment does not support MCP");
}

void oe__rpc_fail_tool_not_found(oe_rpc_call *call, const oe_json *name,
                                 oe_arena *a)
{
    oe_pyrepr rendered;

    if (call == NULL) {
        return;
    }
    call->todo = OE_RPC_DO_ERROR;
    call->code = OE_RPC_INVALID_PARAMS;

    msg_begin(call);
    put_cstr(call, "Tool not found: ");
    /* `f"Tool not found: {tool_name}"` — an f-string, so `str()` and not
     * `repr()`, which is why a name that IS a string comes back bare and one
     * that is not comes back as Python would print it. Measured on 8908:
     * `{"name": 5}` -> "Tool not found: 5", `{"name": true}` -> "... True".
     * oe__pyrepr_str is that rule, already owned for the `Unknown message type`
     * sentence, and put_reflected then applies this file's own cap. */
    put_reflected(call, oe__pyrepr_str(&rendered, name, a));
    msg_end(call);
}

void oe__rpc_fail_tool_error(oe_rpc_call *call, oe_str message)
{
    if (call == NULL) {
        return;
    }
    call->todo = OE_RPC_DO_ERROR;
    call->code = OE_RPC_INTERNAL_ERROR;

    msg_begin(call);
    /* NOT reflected, and the difference from the two above is worth a line: a
     * session id and a tool name are the PEER'S bytes coming back, and this is
     * the ENVIRONMENT'S own sentence. Capping an author's diagnostic at
     * sixty-four bytes would lose the half that says what went wrong. The
     * composer's own OE_RPC_MSG_MAX is still the backstop, and it cuts on a
     * character boundary. */
    put(call, message);
    msg_end(call);
}

/* The two argument-gate refusals. Their sentences are OURS — jsonrpc.h explains
 * why this door breaks its own rule here, and why case 90 stays UNREPRODUCIBLE
 * even though the DECISION now matches. A fixed sentence and not a reflected one:
 * naming the offending key would echo a peer string for no fidelity, since we
 * cannot match the reference's bytes regardless. */
void oe__rpc_fail_args_not_object(oe_rpc_call *call)
{
    if (call == NULL) {
        return;
    }
    fail_simple(call, OE_RPC_INTERNAL_ERROR, "Tool arguments must be an object");
}

void oe__rpc_fail_arg_undeclared(oe_rpc_call *call)
{
    if (call == NULL) {
        return;
    }
    fail_simple(call, OE_RPC_INTERNAL_ERROR,
                "Tool called with an undeclared argument");
}

bool oe__rpc_wants_tool_table(const oe_rpc_call *call)
{
    return call != NULL && call->todo == OE_RPC_DO_ERROR
        && call->method == OE_RPC_TOOLS_LIST
        && call->code == OE_RPC_INTERNAL_ERROR;
}

/* `if not x:` — CPython's truth test, over a parsed JSON value.
 *
 * This exists for exactly one caller, `tools/call`, whose guard in the
 * reference is `if not tool_name:` and not `if tool_name is None:` or
 * `isinstance(tool_name, str)`. The difference is observable, so it is
 * reproduced rather than approximated: eight distinct documents take the
 * `-32602` arm and three that a stricter reading would also reject do not.
 *
 * The rule is CPython's, per type, and the reference venv answers it:
 *
 *   falsy      absent   None   False   0   0.0   ""   []   {}
 *   truthy     True     5      -1      0.5      "x"      [0]      {"a":1}
 *
 * Two consequences are worth naming because a reader will not expect them.
 * `{"name": 5}` is TRUTHY, so it passes this gate and is answered by whatever
 * is downstream — `-32603` on an environment with no tools, and a pydantic
 * `string_type` complaint on one that has them (measured, §6 of this file's
 * evidence). And `{"name": {"a": 1}}` is truthy too: a dict is not a tool name
 * in any sense, and the reference does not look.
 *
 * NaN is truthy in Python and `x != 0.0` is true for NaN in C, so the two
 * agree without a special case. JSON cannot spell NaN, so no document reaches
 * it — the agreement is free, and it is why this is a comparison and not a
 * classification. */
static bool py_truthy(const oe_json *v)
{
    oe_str s;

    switch (oe_json_kind_of(v)) {
    case OE_NULL:
        /* Both `None` and an absent key: `params.get("name")` cannot tell them
         * apart either, and `oe_json_kind_of(NULL)` is OE_NULL by contract. */
        return false;

    case OE_BOOL:
        return oe_json_bool(v, false);

    case OE_INT:
    case OE_REAL:
        /* `-0.0 != 0.0` is false in C and `not -0.0` is true in Python: the
         * two negative zeros agree, and neither needs to be mentioned. */
        return oe_json_real(v, 0.0) != 0.0;

    case OE_STR:
        /* Bytes, not characters. `"\x00"` is one byte and Python calls it
         * truthy, which is what this measures (GAP-11). */
        return oe_json_str(v, &s) && s.n > 0;

    case OE_ARR:
    case OE_OBJ:
        return oe_json_len(v) > 0;
    }

    return false; /* unreachable: -Wswitch-enum proves the seven above */
}

void oe__rpc_dispatch(oe_arena *a, const oe_json *req, oe_rpc_call *call)
{
    oe_str method_name = oe_str_empty();

    if (call == NULL) {
        return;
    }
    call_init(call);

    /* Step 1. Not an object at all. WART-23, above. */
    if (!oe_json_is_obj(req)) {
        fail_parse_error(call, oe_str_empty());
        return;
    }

    /* Step 2. The request model. Note what is NOT read before this line: the
     * id. WART-25 is that omission, and it is the reference's, not ours. */
    if (scan_request(call, a, req, false) != 0u) {
        fail_invalid_request(call, a, req);
        return;
    }

    /* WART-25: a request that fails validation is answered with `"id":null`,
     * even when it carried a perfectly good id.
     * claim:       a JSON-RPC server echoes the id it was given, so a client
     *              can match answers to questions.
     * reference:   http_server.py:1460-1474 validates the model first and only
     *              reads `request.id` from the VALIDATED object, so a request
     *              that did not validate has no id to read.
     * observed:    POST /mcp {"jsonrpc":"1.0","method":"tools/list","id":1}
     *              -> {"jsonrpc":"2.0","id":null,...}      (corpus case 35)
     * honoured-by: this assignment, which is BELOW the validation branch above
     *              and not above it. */
    {
        oe_verr_slug unused = OE_VERR_INT_TYPE;

        /* Always true here: scan_request above already accepted the union, and
         * this second call is what turns `true` into the `1` a response
         * carries. Reading the id off the VALIDATED value rather than off the
         * document is the reference's own shape, and it is the same reason the
         * two lines are below the branch and not above it. */
        (void) rpc_id_check(a, oe_json_get(req, OE_STR(OE_RK_ID)), &call->id,
                            &unused);
    }
    call->params = oe_json_get(req, OE_STR(OE_RK_PARAMS));

    (void) oe_json_str(oe_json_get(req, OE_STR(OE_RK_METHOD)), &method_name);
    call->raw_method = method_name;
    call->method     = oe_rpc_method_of(method_name);

    /* Step 3. The session id, for EVERY method and not only the two that are
     * about sessions.
     *
     * WART-26: an unrecognised method that carries a bad session id is
     * answered about the session, not about the method.
     * claim:       a server that does not have a method says so first.
     * reference:   http_server.py:845-871 resolves `params["session_id"]`
     *              against the session table BEFORE the method dispatch at
     *              :873, so an id that names nothing returns from the
     *              resolution step and the method is never looked at.
     * observed:    POST /mcp {"jsonrpc":"2.0","method":"foo/bar",
     *              "params":{"session_id":"zzz"},"id":7}
     *              -> -32602 "Unknown session_id: zzz", NOT -32601
     *              (docs/evidence/REFERENCE-NOTES.md section 3.9, [probed]).
     * honoured-by: this block, which fills `session_id` whatever the method
     *              is, and the contract in jsonrpc.h that says a caller
     *              resolves it before it acts on `todo`. The ORDER cannot live
     *              here, because the table it consults cannot. */
    {
        oe_str sid;

        if (oe_json_str(oe_json_get(call->params, OE_STR(OE_RK_SESSION_ID)),
                        &sid)
            && sid.n > 0) {
            call->session_id = sid;
        }
    }

    /* Step 4. Four methods, and everything else.
     *
     * CONF-19: POST /mcp and WS /mcp implement tools/list, tools/call,
     * openenv/session/create and openenv/session/close; anything else is
     * -32601 "Method not found: <m>". */
    switch (call->method) {
    case OE_RPC_TOOLS_LIST:
        /* The answer for an environment with no tool surface, which is what
         * every environment this project shipped before tools existed has.
         * The reference emits these exact bytes for the same case. Corpus
         * cases 33, 37, 67 and 68 are all this one line, on three different
         * wires — and a caller WITH a table replaces it, which is what
         * oe__rpc_wants_tool_table above is for.
         *
         * `tools/list` has NO params to read — the reference's arm goes
         * straight to the `mcp_client is None and mcp_server is None` test at
         * http_server.py:899 — which is why it is one line and the arm below
         * is four. The asymmetry is the reference's, not a tidiness lapse, and
         * it is the whole reason listing is answered here while calling is
         * handed back: a list is a function of a const table, and a call is a
         * function of a live environment instance. */
        fail_simple(call, OE_RPC_INTERNAL_ERROR, "Environment does not support MCP");
        break;

    case OE_RPC_TOOLS_CALL:
        /* WART-27: `tools/call` answers about its PARAMS before it answers
         * about the environment, so an environment with no tools at all still
         * complains about a missing name.
         * claim:       an environment that supports no tools can answer every
         *              tools/call the same way, because there is nothing a
         *              name could have selected.
         * reference:   http_server.py:967 reads `params.get("name")` and
         *              returns INVALID_PARAMS "Missing 'name' in params" at
         *              :970-975 — ABOVE the `mcp_client is None and
         *              mcp_server is None` test at :977 that produces
         *              "Environment does not support MCP". The tool-surface
         *              question is never reached by a request with no name.
         * observed:    reference interop/probe_env.py (no tool surface) on
         *              8901, POST /mcp:
         *                {"jsonrpc":"2.0","method":"tools/call","id":2,
         *                 "params":{}}
         *                -> {"jsonrpc":"2.0","id":2,"error":{"code":-32602,
         *                    "message":"Missing 'name' in params",
         *                    "data":null}}
         *                {"jsonrpc":"2.0","method":"tools/call","id":3,
         *                 "params":{"name":"x"}}
         *                -> {"jsonrpc":"2.0","id":3,"error":{"code":-32603,
         *                    "message":"Environment does not support MCP",
         *                    "data":null}}
         *              Ours, build/rel/bin/counter on 8994, answered the FIRST
         *              request with the SECOND answer until this branch
         *              existed: one input, one wrong code, one wrong message.
         *              Both `-32602` rows re-measured on all three framings
         *              (POST /mcp, WS /mcp, `{"type":"mcp"}` on /ws) against
         *              8901 and 8902 before this line was written.
         * honoured-by: this arm, whose ORDER is the whole of it. The name test
         *              is first and the tool-surface answer is second, which is
         *              the reference's source order and is the reason
         *              `tools/list` above cannot share the branch.
         *
         * The session id is resolved before EITHER of these, by the caller and
         * not here — `{"params":{"session_id":"zzz"}}` with no name answers
         * "Unknown session_id: zzz" and not "Missing 'name' in params", which
         * is WART-26 measured on this very method. Three orderings, one
         * request; this file owns the second and third.
         *
         * WHAT COMES AFTER THE NAME TEST IS NOT A DECISION THIS FILE CAN MAKE.
         * The four rows below all begin here and end somewhere else, because
         * three of them need something a pure function of the request does not
         * have — a const table, or an environment instance to run a handler
         * against. Captured live from the `mcp_server`-only branch on 8908,
         * which is the branch whose tool SHAPE we emit:
         *
         *   params                              answer
         *   ----------------------------------  --------------------------------
         *   {}                                  -32602 Missing 'name' in params
         *   {"name":"nope"}, no table           -32603 Environment does not …
         *   {"name":"nope"}, table without it   -32602 Tool not found: nope
         *   {"name":"bump","arguments":{…}} and
         *     the handler raised                -32603 _bump() got an unexpected
         *                                              keyword argument 'nope'
         *   {"name":"bump","arguments":{…}}     result, BARE: {"…","result":2}
         *
         * Row 1 is here. Rows 2-4 are oe__rpc_fail_no_mcp,
         * oe__rpc_fail_tool_not_found and oe__rpc_fail_tool_error, called by
         * whoever holds the table. */
        if (!py_truthy(oe_json_get(call->params, OE_STR(OE_RK_NAME)))) {
            fail_simple(call, OE_RPC_INVALID_PARAMS, "Missing 'name' in params");
            break;
        }
        /* Both members are BORROWED slices into the request's parse tree, like
         * `params` and `id` above them, so this struct stays exactly as valid
         * as the arena the request was parsed into and not one call longer. */
        call->tool_name = oe_json_get(call->params, OE_STR(OE_RK_NAME));
        call->arguments = oe_json_get(call->params, OE_STR(OE_TK_ARGUMENTS));
        call->todo      = OE_RPC_DO_TOOL_CALL;
        break;

    case OE_RPC_SESSION_CREATE:
        /* WART-17: a session created here spends the WebSocket's capacity
         * budget, and nothing in the answer says so.
         * claim:       two transports that do not share a message do not share
         *              a resource either.
         * reference:   http_server.py:845-871 stores the environment it builds
         *              in the same `_sessions` table that the `/ws` upgrade
         *              path consults for its `active >= max` test, and the
         *              entry is removed only by `openenv/session/close` — no
         *              timeout, no connection to hang up, no reaper.
         * observed:    {"jsonrpc": "2.0", "method": "openenv/session/create",
         *              "id": 1} is answered
         *              {"jsonrpc":"2.0","id":1,"result":{"session_id":
         *              "7f919318-7327-42b3-8578-0d0e73c83380"}} (corpus case
         *              42). The reply carries a uuid and nothing else: no
         *              lifetime, no active/max pair, no hint that the next
         *              WebSocket upgrade is one slot poorer.
         * honoured-by: this arm, which does not decide. It sets `todo` and
         *              hands the fact to whoever owns a session table — and
         *              the host this project ships owns none, so
         *              src/server/mcp.c answers -32000 instead and states why
         *              at GAP-19. The hazard is named here and reproduced
         *              nowhere. */
        call->todo = OE_RPC_DO_SESSION_CREATE;
        break;

    case OE_RPC_SESSION_CLOSE:
        /* The one method for which the id is REQUIRED rather than optional,
         * and that too is a fact about the request: whether an id is present
         * is readable here, whether it NAMES anything is not. */
        if (call->session_id.n == 0) {
            fail_simple(call, OE_RPC_INVALID_PARAMS,
                        "Invalid params - 'session_id' is required");
            break;
        }
        call->todo = OE_RPC_DO_SESSION_CLOSE;
        break;

    case OE_RPC_UNKNOWN:
        call->todo = OE_RPC_DO_ERROR;
        call->code = OE_RPC_METHOD_NOT_FOUND;
        msg_begin(call);
        put_cstr(call, "Method not found: ");
        put_reflected(call, method_name);
        msg_end(call);
        break;
    }
}

oe_err oe__rpc_dispatch_bytes(oe_arena *a, oe_str doc, oe_rpc_framing framing,
                              oe_rpc_call *call)
{
    oe_json_diag diag;
    oe_json     *req = NULL;
    oe_err       e;

    if (call == NULL) {
        return OE_EUSAGE;
    }
    call_init(call);

    e = oe_json_parse_diag(a, doc.p, doc.n, &req, &diag);
    if (e != OE_OK) {
        /* The one failure with no answer: there is no arena left to hold the
         * document, so there is none to hold a reply either. Every other way
         * the bytes can be wrong is a -32700 the peer is owed. */
        if (e == OE_ENOMEM) {
            return OE_ENOMEM;
        }

        /* WART-13's smaller sibling: the two bare framings disagree about this
         * message as well as about their separators. The reference's HTTP
         * handler calls its error helper with no message and takes the
         * default; the WebSocket handler formats CPython's exception into it
         * (http_server.py:1467-1470 against :1194-1199).
         *
         *   POST /mcp  "notjson" -> "Parse error"                (case 31)
         *   WS   /mcp  "notjson" -> "Parse error: Expecting value:
         *                            line 1 column 1 (char 0)"   (case 69)
         *
         * Same server, same bytes in, two sentences out. */
        switch (framing) {
        case OE_RPC_FRAMING_WS_BARE:
            fail_parse_error(call, oe_json_diag_text(&diag));
            break;
        case OE_RPC_FRAMING_HTTP:
        case OE_RPC_FRAMING_WS_ENVELOPE:
            fail_parse_error(call, oe_str_empty());
            break;
        }
        return OE_OK;
    }

    oe__rpc_dispatch(a, req, call);
    return OE_OK;
}

/* =============================================================================
 * PART 6 — THE WRITERS
 *
 * WART-13: WS /mcp frames are SPACED and every other byte this server emits is
 * compact.
 * claim:       one server serialises JSON one way.
 * reference:   mcp_types.py:146-150 defines JsonRpcResponse.model_dump_json as
 *              `json.dumps(self.model_dump())` — CPython's DEFAULT separators,
 *              which are ", " and ": ". The /ws frame models are dumped by
 *              pydantic's own encoder, which is compact, and POST /mcp returns
 *              a dict that FastAPI re-serialises compactly.
 * observed:    case 67  {"type":"mcp","data":{"jsonrpc":"2.0","id":1,...}}
 *              case 68  {"jsonrpc": "2.0", "id": 1, "error": {"code": -32603,
 *                        "message": "Environment does not support MCP",
 *                        "data": null}}
 *              Identical values, captured from the same process, differing in
 *              exactly those spaces.
 * honoured-by: oe__rpc_open below, whose three arms are the only place in this
 *              program that OE_JSON_SPACED is ever selected.
 * ========================================================================== */

void oe__rpc_open(oe_jw *w, oe_buf *out, oe_rpc_framing framing)
{
    switch (framing) {
    case OE_RPC_FRAMING_HTTP:
        /* CPython's `json`, compact: FastAPI re-serialises the returned dict. */
        oe_jw_init(w, out, OE_JSON_COMPACT);
        break;

    case OE_RPC_FRAMING_WS_BARE:
        /* CPython's `json` at its defaults. The whole of WART-13. */
        oe_jw_init(w, out, OE_JSON_SPACED);
        break;

    case OE_RPC_FRAMING_WS_ENVELOPE:
        /* pydantic's encoder, because here the JSON-RPC object is a member of
         * a /ws frame model and is dumped with it. */
        oe__encode_begin_ws(w, out);
        oe__encode_frame_open(w, OE_RES_MCP);
        break;
    }
}

void oe__rpc_close(oe_jw *w, oe_rpc_framing framing)
{
    switch (framing) {
    case OE_RPC_FRAMING_HTTP:
    case OE_RPC_FRAMING_WS_BARE:
        break; /* the response object IS the whole message */

    case OE_RPC_FRAMING_WS_ENVELOPE:
        oe__encode_frame_close(w);
        break;
    }
}

/* `{"jsonrpc":"2.0","id":<id>,` and nothing more. Both response shapes begin
 * with these two keys, in this order, and the third key is what distinguishes
 * them — which is why this is a function and the two callers below are four
 * lines each. */
static void write_head(oe_jw *w, const oe_json *id)
{
    oe_jw_obj_open(w);

    oe_jw_key(w, OE_STR(OE_RK_JSONRPC));
    oe_jw_str(w, OE_STR(OE_RPC_VERSION));

    /* WART-12: a notification is answered.
     * claim:       JSON-RPC 2.0 section 4.1 — "The Server MUST NOT reply to a
     *              Notification, including those that are within a batch
     *              request." A request with no `id` is a Notification.
     * reference:   mcp_types.py:89-105 declares `id` as an ordinary optional
     *              field defaulting to None, and http_server.py:1460-1474 has
     *              no branch that suppresses a response; the id simply arrives
     *              as None and is serialised.
     * observed:    POST /mcp {"jsonrpc":"2.0","method":"tools/list"}
     *              -> 200 {"jsonrpc":"2.0","id":null,"error":{"code":-32603,
     *                 "message":"Environment does not support MCP",
     *                 "data":null}}                          (corpus case 37)
     * honoured-by: this arm, and by the branch that is NOT anywhere in this
     *              file: nothing here asks whether an id was present, because
     *              answering does not depend on it. A client should send one
     *              anyway — it gets a frame either way, and on WS /mcp an
     *              unexpected frame is a desynchronised session. */
    oe_jw_key(w, OE_STR(OE_RK_ID));
    if (id == NULL) {
        oe_jw_null(w);
    } else {
        oe_jw_json(w, id);
    }
}

void oe__rpc_write_error(oe_jw *w, const oe_json *id, int code, oe_str message,
                         const oe_json *data)
{
    write_head(w, id);

    oe_jw_key(w, OE_STR(OE_RK_ERROR));
    oe_jw_obj_open(w);

    oe_jw_key(w, OE_STR(OE_RK_CODE));
    oe_jw_int(w, (int64_t) code);

    oe_jw_key(w, OE_STR(OE_RK_MESSAGE));
    oe_jw_str(w, message);

    /* All three keys, always. `data` is the one JSON-RPC 2.0 calls optional
     * and the reference's hand-rolled serialiser emits unconditionally, as
     * null when there is nothing to say — every captured error object has
     * exactly these three members. */
    oe_jw_key(w, OE_STR(OE_RK_DATA));
    if (data == NULL) {
        oe_jw_null(w);
    } else {
        oe_jw_json(w, data);
    }

    oe_jw_obj_close(w);
    oe_jw_obj_close(w);
}

void oe__rpc_write_call(oe_jw *w, const oe_rpc_call *call)
{
    if (call == NULL) {
        return; /* nothing written; oe_jw_finish reports OE_EUSAGE */
    }
    oe__rpc_write_error(w, call->id, call->code, oe__rpc_message(call), NULL);
}

void oe__rpc_write_result(oe_jw *w, const oe_json *id, const oe_json *result)
{
    write_head(w, id);

    /* Emitted even when it is null. A response with neither `error` nor
     * `result` is not a JSON-RPC response, and the reference's serialiser
     * writes whichever of the two is set — so a null result is a result. */
    oe_jw_key(w, OE_STR(OE_RK_RESULT));
    if (result == NULL) {
        oe_jw_null(w);
    } else {
        oe_jw_json(w, result);
    }

    oe_jw_obj_close(w);
}

void oe__rpc_write_session_created(oe_jw *w, const oe_json *id, oe_str session_id)
{
    write_head(w, id);

    oe_jw_key(w, OE_STR(OE_RK_RESULT));
    oe_jw_obj_open(w);
    oe_jw_key(w, OE_STR(OE_RK_SESSION_ID));
    oe_jw_str(w, session_id);
    oe_jw_obj_close(w);

    oe_jw_obj_close(w);
}

void oe__rpc_write_session_closed(oe_jw *w, const oe_json *id, oe_str session_id)
{
    write_head(w, id);

    oe_jw_key(w, OE_STR(OE_RK_RESULT));
    oe_jw_obj_open(w);
    oe_jw_key(w, OE_STR(OE_RK_SESSION_ID));
    oe_jw_str(w, session_id);
    oe_jw_key(w, OE_STR(OE_RK_CLOSED));
    oe_jw_bool(w, true);
    oe_jw_obj_close(w);

    oe_jw_obj_close(w);
}

/* The one writer here that can fail, and the one whose answer is longer than a
 * sentence. Both facts come from the same place: `tools` is the only `result`
 * in this dialect that is GENERATED rather than echoed, so the generator's
 * fault has to travel back out.
 *
 * THE SPACING RIDES ALONG FOR FREE, and that is worth watching. Every writer
 * below the caller's `oe_jw` inherits its style, so a `tools/list` answered on
 * WS /mcp comes out with CPython's default separators all the way down into the
 * nested `properties` object — `{"jsonrpc": "2.0", …, "inputSchema":
 * {"additionalProperties": false, …` — which is the first SPACED NESTED
 * document this program has ever had to produce. I checked it against the real
 * 8902 before writing the call: the reference's own WS /mcp frame spaces the
 * schema too, because it is one json.dumps of one dict. */
oe_err oe__rpc_write_tools_list(oe_jw *w, const oe_json *id, const oe_env *env,
                                oe_arena *a, oe_schema_fault *fault)
{
    oe_err e;

    oe__schema_fault_init(fault);
    if (env == NULL) {
        return OE_EUSAGE;
    }

    write_head(w, id);

    oe_jw_key(w, OE_STR(OE_RK_RESULT));
    oe_jw_obj_open(w);
    oe_jw_key(w, OE_STR(OE_TK_TOOLS));
    /* OE_TOOL_CAMEL, spelled here and nowhere else on this door. §2.5 of the
     * design note has four independent citations for it; the sharpest is that
     * the reference's own agent-side converter (llm_client.py:462-463) reads
     * `inputSchema` with no snake fallback, so an agent handed the trainer
     * door's payload is told every tool takes no arguments. */
    e = oe__tool_write_table(w, env->tools, OE_TOOL_CAMEL, env, a, fault);
    if (e != OE_OK) {
        return e; /* a prefix; the caller discards the whole document */
    }
    oe_jw_obj_close(w);

    oe_jw_obj_close(w);
    return OE_OK;
}
