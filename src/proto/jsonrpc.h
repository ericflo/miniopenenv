/* =============================================================================
 * jsonrpc.h — /mcp: JSON-RPC 2.0, four methods, six codes, three framings.
 *
 * WHAT THIS IS      The whole of OpenEnv's `/mcp` surface. One decision
 *                   function turns a request into an answer, three framings
 *                   put that answer on three different wires, and every
 *                   message format a peer can be told lives in the .c file
 *                   beside it.
 * WHAT THIS IS NOT  MCP. RFC 003 declares this transport deliberately
 *                   non-conformant: there is no `initialize`, no session
 *                   header, no SSE, no resources, no prompts and no capability
 *                   negotiation. It is also not a session table and not a tool
 *                   RUNTIME — nothing here remembers anything and nothing here
 *                   runs anything, so the two session methods and `tools/call`
 *                   are handed BACK to the caller rather than answered here.
 *                   And it is not a router: which of the three framings applies
 *                   is decided by the socket the request arrived on, which this
 *                   file cannot see.
 * READ THIS AFTER   src/proto/types.h section 7, which is this dialect stated
 *                   as vocabulary: the four method names, the six codes, and
 *                   why `result` is emitted even when it is null.
 * KEY FACT          THE TWO TOOL METHODS ARE ANSWERED FROM A CONST TABLE, AND
 *                   AN ENVIRONMENT WITHOUT ONE STILL ANSWERS `-32603
 *                   "Environment does not support MCP"` — which is not a stub
 *                   and never was. It is byte-identical to what the reference
 *                   emits for every environment with no tool surface, it is
 *                   what envs/echo.c, envs/counter.c and envs/rewards.c say
 *                   today, and it is a legitimate terminal answer in the
 *                   reference's own model. What changed is that `oe_env.tools`
 *                   can now be non-NULL, and when it is, this file publishes
 *                   ONE of the reference's three `tools/list` shapes: the
 *                   camelCase three-key row its own FastMCP-free branch writes
 *                   at `http_server.py:945-958`. The other two shapes are a
 *                   third-party model dump and the trainer door's snake_case
 *                   twin; refusing the first and spelling the second on the
 *                   door it belongs to is the decision.
 *
 *                   THE PARAMS ARE READ BEFORE THE TABLE IS. An earlier version
 *                   of this paragraph said the two methods answer the same
 *                   bytes unconditionally, and that was measurably wrong: the
 *                   reference reads `params["name"]` FIRST and answers `-32602
 *                   "Missing 'name' in params"` whether or not the environment
 *                   has tools. Refusing tool tables never licensed refusing to
 *                   read the params, and WART-27 in the .c file is the branch
 *                   and the transcript. A refusal that is not examined at the
 *                   byte level it claims for itself is not a refusal, it is a
 *                   stub with an argument attached.
 * EVIDENCE          docs/evidence/REFERENCE-NOTES.md sections 3.9 and 3.11;
 *                   corpus cases 31-38 (POST /mcp), 67 (`{"type":"mcp"}` over
 *                   /ws) and 68-69 (WS /mcp) in
 *                   tests/fixtures/reference-corpus.json; and, for the four
 *                   tool rows, the live `mcp_server`-only branch on 8908
 *                   transcribed at the `tools/call` arm in the .c file.
 *
 * THREE FRAMINGS, THREE JSON ENCODERS, ONE DIALECT.
 *
 *   POST /mcp                 bare, compact           HTTP 200 even for errors
 *   WS /mcp                   bare, SPACED            `{"jsonrpc": "2.0", ...`
 *   {"type":"mcp"} on /ws     enveloped, compact      `{"type":"mcp","data":{...}}`
 *
 *   The middle row is not a typo and not our formatting preference. The
 *   reference serialises that one route with `json.dumps` at its DEFAULT
 *   separators and every other route with compact ones; corpus cases 67 and 68
 *   carry identical values and differ in exactly those spaces. This is the
 *   only consumer of OE_JSON_SPACED in the entire program.
 *
 * HOW A CALLER USES IT — the whole shape, in one screen:
 *
 *     oe_rpc_call call;
 *     oe_jw       w;
 *
 *     if (oe__rpc_dispatch_bytes(msg_arena, body, framing, &call) != OE_OK) {
 *         return OE_ENOMEM;          <- the ONE failure that has no answer
 *     }
 *     if (call.session_id.n > 0 && !your_table_holds(call.session_id)) {
 *         oe__rpc_fail_unknown_session(&call, call.session_id);   <- WART-26
 *     }
 *     oe__rpc_open(&w, out, framing);
 *     if (call.todo == OE_RPC_DO_ERROR) {
 *         oe__rpc_write_call(&w, &call);
 *     } else {
 *         ... consult YOUR session table, then one of the writers below ...
 *     }
 *     oe__rpc_close(&w, framing);
 *     return oe_jw_finish(&w);
 *
 * THAT THIRD LINE IS NOT DEFENSIVE PROGRAMMING, IT IS AN ORDERING. The
 * reference resolves `params["session_id"]` against its session table BEFORE
 * it looks at the method, so an unrecognised method carrying an unknown id is
 * answered `-32602 "Unknown session_id: ..."` and never `-32601`. The check
 * therefore comes before the `todo` switch and applies to every method, which
 * is WART-26 at the line that fills the field.
 *
 * WHY THE TWO SESSION METHODS COME BACK TO YOU. A session is a live
 * environment instance with a lifetime, a capacity budget and an idle timer.
 * None of those is a function of the request, so none of them can be decided
 * in a directory that owns no writable memory and cannot read a clock
 * (tools/check.sh rule 14). This file therefore decides everything the REQUEST
 * determines — including that a `openenv/session/close` with no `session_id`
 * is `-32602`, which is a fact about the params — and reports the rest as a
 * `todo`. The messages for what you find in your table are still here, so a
 * server never spells a JSON-RPC sentence of its own.
 * ========================================================================== */
#ifndef OE_PROTO_JSONRPC_H
#define OE_PROTO_JSONRPC_H

#include "openenv/openenv.h"
#include "proto/schema.h"
#include "proto/types.h"
#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/err.h"
#include "wire/json.h"
#include "wire/json_write.h"
#include "wire/str.h"

#include <stdbool.h>
#include <stddef.h>

/* [POLICY] The longest `message` this file will compose, in bytes.
 *
 * It exists because one of the six codes carries prose rather than a constant:
 * `-32600` reproduces pydantic's own `ValidationError.__str__`, which embeds
 * the peer's document in the sentence. The reference's message is therefore as
 * long as the peer wants it to be, and ours is not.
 *
 * SAFETY: the composer fills this buffer and stops, then moves the cut back to
 * a UTF-8 character boundary, so an over-long message reaches the peer as a
 * PREFIX of the right message rather than as an invalid string that would cost
 * the whole frame (RFC 6455 section 8.1). The longest message the corpus pins
 * is 352 bytes, so a kibibyte is threefold slack and still a fixed member of a
 * struct a caller declares on its stack.
 *
 * IT IS A SECOND-ORDER BACKSTOP, NOT THE PRIMARY BOUND, AND THE SIZE WAS
 * MEASURED RATHER THAN GUESSED. pydantic cuts its own `input_value` at fifty
 * bytes and src/proto/pyrepr.c reproduces that, so a peer's VALUE can no longer
 * stretch a message at all. What is left that can is the NUMBER of complaints
 * and the length of a `loc`, neither of which pydantic truncates — and this
 * model can produce five complaints from its four declared fields alone,
 * because `id` is a union and a union fails once per arm.
 *
 * Five maximal paragraphs plus the headline is about 1,450 bytes, so a kibibyte
 * was not slack at all: a differential run of 1,198 rejected requests against
 * pydantic 2.13.4 found 16% of them longer than 1,024 bytes and NONE longer
 * than 1,492. Four kibibytes therefore makes the declared model exact for every
 * input, and leaves what is genuinely unboundable — an arbitrary number of
 * undeclared keys, each one its own paragraph — as the only way to reach the
 * cap. That matters because reaching it means sending a PREFIX of the right
 * sentence, one that has lost the documentation URL every captured -32600 ends
 * with. */
#define OE_RPC_MSG_MAX ((size_t) 4096)

/* =============================================================================
 * 1. WHICH WIRE
 *
 * The three rows of the table above, as a value. It selects two things at once
 * — the JSON encoder, and whether the response is wrapped in the `/ws` frame
 * envelope — because in the reference those two are one decision: they are
 * both consequences of which handler function received the bytes.
 * ========================================================================== */
typedef enum {                  /* [WIRE] */
    OE_RPC_FRAMING_HTTP = 0,    /* POST /mcp: bare, compact                   */
    OE_RPC_FRAMING_WS_BARE,     /* WS /mcp:   bare, SPACED                    */
    OE_RPC_FRAMING_WS_ENVELOPE  /* /ws:       {"type":"mcp","data":{...}}     */
} oe_rpc_framing;

/* =============================================================================
 * 2. WHAT THE DISPATCHER DECIDED
 *
 * Four outcomes, and three of them are the same sentence: "this needs something
 * only you have." Two need a session table; the third needs a live environment
 * instance to run a tool against.
 *
 * `tools/list` is NOT among them, and the asymmetry is the point. Listing tools
 * needs nothing but the const table an author declared, so a caller that has
 * one calls oe__rpc_write_tools_list and a caller that does not gets the
 * dispatcher's own -32603. Calling one needs `self`, a heap block whose
 * lifetime a directory with no writable memory cannot own — exactly the reason
 * the two session methods come back too.
 * ========================================================================== */
typedef enum {                  /* [SDK] */
    /* The answer is complete. `code` and the composed message are the whole of
     * it, and oe__rpc_write_call emits it. Every request an environment with no
     * tool table can be sent lands here, which is every request the three
     * environments this project shipped before tools existed can be sent. */
    OE_RPC_DO_ERROR = 0,

    /* `tools/call`: `tool_name` below is `params.name`, already known to be
     * TRUTHY in Python's sense (WART-27), and `arguments` is `params.arguments`
     * or NULL. Look the name up in your environment's table and:
     *   no table at all      -> oe__rpc_fail_no_mcp, then oe__rpc_write_call
     *   no row of that name  -> oe__rpc_fail_tool_not_found, then write_call
     *   the handler failed   -> oe__rpc_fail_tool_error, then write_call
     *   it returned a value  -> oe__rpc_write_result with the value, BARE
     * The last row is the whole of a successful `tools/call` answer on this
     * door: `{"jsonrpc":"2.0","id":2,"result":"Hello!"}`. There is no content
     * array, no structuredContent and no isError, because the branch of the
     * reference we emit has none of those either. */
    OE_RPC_DO_TOOL_CALL,

    /* `openenv/session/create`: make a session, then call
     * oe__rpc_write_session_created — or, if you cannot, answer -32000 with
     * whichever of the two `data` shapes applies. */
    OE_RPC_DO_SESSION_CREATE,

    /* `openenv/session/close`: `session_id` below is a validated, non-empty
     * string. Close it and call oe__rpc_write_session_closed, or report an
     * unknown id with oe__rpc_fail_unknown_session. */
    OE_RPC_DO_SESSION_CLOSE
} oe_rpc_todo;

/* [SDK] One dispatched request. Declare it on the stack; it owns no memory and
 * needs no teardown.
 *
 * Three members are BORROWED SLICES into the parse tree — `raw_method`, `id`,
 * `params`, `session_id` — so this struct is exactly as valid as the arena the
 * request was parsed into, and not one call longer. That is the memory rule in
 * CONVENTIONS.md section 2, applied to a struct that looks like it copies. */
typedef struct {                /* [SDK] */
    oe_rpc_todo   todo;
    oe_rpc_method method;     /* OE_RPC_UNKNOWN unless the request validated  */
    oe_str        raw_method; /* as sent; echoed into "Method not found: <m>" */

    /* The `id` to echo, or NULL for `null`. It is NULL for a request that
     * failed validation too, and that is not a shortcut: the reference never
     * extracts the id before validating, so a client's correlation id is lost
     * on exactly the errors it would most like to correlate. WART-25. */
    const oe_json *id;

    /* The `params` object, or NULL when the key was absent. Never a non-object:
     * a non-object `params` is a validation failure, not a value. */
    const oe_json *params;

    /* params["session_id"] when the request carried a non-empty string one,
     * FOR ANY METHOD — see WART-26 and the ordering note above. Empty when it
     * did not, which for `openenv/session/close` is itself the -32602 the
     * dispatcher has already composed. */
    oe_str session_id;

    /* OE_RPC_DO_TOOL_CALL only: `params.name` and `params.arguments`, both
     * BORROWED slices into the parse tree like the three above.
     *
     * `tool_name` IS THE RAW NODE AND NOT A STRING, and that is measured rather
     * than defensive. The dispatcher's guard is Python's `if not tool_name:`,
     * so a truthy non-string sails past it, and the reference then interpolates
     * whatever it got into an f-string. Live, on the `mcp_server`-only branch:
     *   {"name": 5}    -> -32602 "Tool not found: 5"
     *   {"name": true} -> -32602 "Tool not found: True"
     * Keeping the node is what lets oe__rpc_fail_tool_not_found spell those.
     * For the LOOKUP, ask oe_json_str for a string and accept the empty slice
     * when it is not one: no row can be named "", so a non-string name finds
     * nothing, which is the same answer the reference reaches by a different
     * route.
     *
     * `arguments` is NULL when the key was absent, which the reference defaults
     * to `{}` (`params.get("arguments", {})`) — and every getter an author uses
     * takes a fallback, so a NULL costs a handler nothing. */
    const oe_json *tool_name;
    const oe_json *arguments;

    int code; /* OE_RPC_DO_ERROR only: one of the six OE_RPC_* codes */

    /* The composed message. Read it with oe__rpc_message; the buffer is here
     * rather than on an arena so that composing an out-of-memory answer does
     * not need memory. `msg_capped` is true when the prose did not fit, which a
     * server may log and a peer cannot see. */
    size_t msg_n;
    bool   msg_capped;
    char   msg[OE_RPC_MSG_MAX];
} oe_rpc_call;

/* [SDK] The composed message as a slice. Valid UTF-8, never NUL-terminated. */
oe_str oe__rpc_message(const oe_rpc_call *call);

/* =============================================================================
 * 3. DECIDING
 *
 * Both entry points zero `*call` first, so a caller that ignores the return
 * value still reads a well-formed refusal rather than its own stack.
 * ========================================================================== */

/* [WIRE] Dispatch one already-parsed request. `req` may be any JSON value: a
 * value that is not an object is `-32700`, not `-32600`, which is WART-23 and
 * is explained where it is executed.
 *
 * `a` is scratch, used for one thing only — spelling a number inside the
 * `-32600` prose, where pydantic prints the offending value with Python's
 * `repr` and CPython's float repr is the JSON writer's. Nothing allocated
 * there outlives the call. A NULL arena is tolerated and costs only that
 * spelling. */
void oe__rpc_dispatch(oe_arena *a, const oe_json *req, oe_rpc_call *call);

/* [WIRE] Parse `doc` and dispatch it. The framing is needed for one byte of
 * behaviour: a document that is not JSON answers the bare `"Parse error"` over
 * HTTP and `"Parse error: <CPython's diagnostic>"` on WS /mcp, because the two
 * handlers in the reference construct that message differently.
 *
 * Returns OE_OK for every outcome that HAS an answer, including every way the
 * document can be wrong — those are in `*call`, not in the return value. The
 * only non-OK return is OE_ENOMEM, which means the arena could not hold the
 * parse tree and therefore no answer can be composed at all. */
oe_err oe__rpc_dispatch_bytes(oe_arena *a, oe_str doc, oe_rpc_framing framing,
                              oe_rpc_call *call);

/* [WIRE] Turn a dispatched session-close into the `-32602` the reference emits
 * for an id its table does not hold: `"Unknown session_id: <id>"`. Afterwards
 * `call->todo` is OE_RPC_DO_ERROR and oe__rpc_write_call emits it.
 *
 * SAFETY: the id is the peer's own bytes coming back, capped at OE_REFLECT_MAX
 * on a character boundary, and it reaches the wire only as a JSON string node
 * handed to the writer. */
void oe__rpc_fail_unknown_session(oe_rpc_call *call, oe_str session_id);

/* =============================================================================
 * 3a. THE THREE ANSWERS A TOOL TABLE DECIDES
 *
 * Each turns a dispatched call into an OE_RPC_DO_ERROR the caller then emits
 * with oe__rpc_write_call, exactly as oe__rpc_fail_unknown_session does. They
 * are here and not in the host for the reason the header banner gives: a server
 * never spells a JSON-RPC sentence of its own. All three were captured from the
 * `mcp_server`-only branch of the reference, live, before they were written.
 * ========================================================================== */

/* [WIRE] `-32603 "Environment does not support MCP"` — the answer for an
 * environment whose `tools` member is NULL, reached by a `tools/call` that
 * carried a name. `tools/list` needs no call: the dispatcher has already
 * composed exactly these bytes for it, because a list needs no params. */
void oe__rpc_fail_no_mcp(oe_rpc_call *call);

/* [WIRE] `-32602 "Tool not found: <name>"`, with `name` rendered as Python's
 * `str()` renders it inside an f-string — bare for a string, `5` for an int,
 * `True` for a bool. `a` is the arena oe__pyrepr_str spells a number with; a
 * NULL one costs only that spelling.
 *
 * TWO SENTENCES, TWO DOORS, AND THE SPLIT IS THE REFERENCE'S. The branch we
 * emit answers `-32602 "Tool not found: nope"` (http_server.py:1020-1025);
 * the FastMCP branch answers `-32603 "Unknown tool: 'nope'"` — different code,
 * different verb, different Python formatting. Both were measured here. We take
 * this one because we emit this branch's tool SHAPE, and mixing one branch's
 * shape with another's error codes would be a dialect no reference speaks.
 * (The trainer door does say `Unknown tool: 'nope'`, because there the sentence
 * comes from the environment's own ToolError and not from the dispatcher —
 * corpus case 74 frame 4.)
 *
 * SAFETY: the name is the peer's own bytes coming back inside a sentence,
 * capped at OE_REFLECT_MAX on a character boundary, exactly like the two
 * reflections above it. */
void oe__rpc_fail_tool_not_found(oe_rpc_call *call, const oe_json *name,
                                 oe_arena *a);

/* [WIRE] `-32603 "<message>"` — a tool that ran and failed. The message is the
 * environment's own, verbatim, because the reference's is: every exception the
 * handler path raises is caught by one `except Exception as e` and reported as
 * `str(e)`.
 *
 * WHAT REACHES IT HERE is a handler that returned non-OK or called
 * `oe_tool_fail`, and nothing else:
 *
 *   oe_tool_fail(out, OE_TOOLERR_EXECUTION, "the file was not there");
 *   <- {"code":-32603,"message":"the file was not there","data":null}
 *
 * The sentence goes out as written and is NOT reflected — it is the
 * environment's own prose and not a peer's bytes, so errors.h section 4a's cap
 * does not apply to it. docs/SECURITY.md says what that costs.
 *
 * THE UNDECLARED-ARGUMENT CAPTURE IS NOT THIS FUNCTION'S, THOUGH IT LOOKS LIKE
 * IT. `{"name":"bump","arguments":{"nope":1}}` answered `-32603 "_bump() got an
 * unexpected keyword argument 'nope'"` on 8908/8906 (corpus case 90) — genuine,
 * and GAP-21's evidence: the reference refusing an undeclared argument through
 * `f(**arguments)` BEFORE any handler body runs. The AGENT door now reproduces
 * that DECISION, but through oe__rpc_fail_arg_undeclared below and with OUR own
 * sentence, because the reference's is a leaked CPython TypeError no server that
 * is not the interpreter can forge — so case 90 stays a divergence even now.
 * This function is for a handler that RAN and failed, whose sentence is the
 * environment's own; that is a different -32603 and the two must not be confused.
 *
 * An empty message is legal and means the environment said nothing, which is
 * the honest report when oe_tool_fail could not copy one. */
void oe__rpc_fail_tool_error(oe_rpc_call *call, oe_str message);

/* [WIRE] -32603 for a `tools/call` whose `arguments` the tool's KEY SET refuses:
 * a non-mapping `arguments` (`oe__rpc_fail_args_not_object`), or a mapping
 * carrying a key the tool does not declare (`oe__rpc_fail_arg_undeclared`). Both
 * reproduce the reference's `f(**arguments)` gate — GAP-21's four measured rows —
 * as a DECISION; src/server/mcp.c calls them after `oe__tool_arg_undeclared`.
 *
 * THESE ARE THE ONE PLACE THIS FILE SPELLS A SENTENCE IT DID NOT CAPTURE, and it
 * is deliberate rather than drift. The reference's sentences here are leaked
 * CPython TypeErrors — `argument after ** must be a mapping, not NoneType`,
 * `_bump() got an unexpected keyword argument 'nope'` (case 90) — naming a Python
 * function and an interpreter internal we are not. So we match the reference's
 * CODE, the -32603 a client branches on, and spell our OWN honest sentence for
 * the human; that is exactly why case 90 STAYS UNREPRODUCIBLE even though we now
 * answer an error where we used to answer a result. The sentences live behind
 * this door, and not at the call site, for the same reason every other sentence
 * in this file does: a host that composes its own JSON-RPC prose is a host whose
 * prose drifts, and the one exception the evidence forces is still kept here. */
void oe__rpc_fail_args_not_object(oe_rpc_call *call);
void oe__rpc_fail_arg_undeclared(oe_rpc_call *call);

/* [WIRE] True when `call` is a `tools/list` still carrying the dispatcher's own
 * "no tool surface" answer, and therefore the one request a caller WITH a table
 * should answer differently.
 *
 * IT EXISTS TO PROTECT AN ORDERING, and the ordering is WART-26's. A caller
 * resolves `session_id` first, and that resolution can turn any method —
 * including this one — into `-32602 "Unknown session_id: zzz"`. A host that
 * tested `call.method == OE_RPC_TOOLS_LIST` on its own would overwrite that
 * answer with a tool table, which is a real request the reference answers about
 * the session. Asking here instead means the test is written once, beside the
 * -32603 it is asking about, and a caller cannot get the order wrong:
 *
 *     if (call.session_id.n > 0) { oe__rpc_fail_unknown_session(...); }
 *     ...
 *     if (env->tools != NULL && oe__rpc_wants_tool_table(&call)) {
 *         oe__rpc_write_tools_list(&w, call.id, env, a, &fault);
 *     } else switch (call.todo) { ... } */
bool oe__rpc_wants_tool_table(const oe_rpc_call *call);

/* =============================================================================
 * 4. WRITING
 *
 * Every function below returns void and is safe on an exhausted arena, exactly
 * like the encoders: one oe_jw_finish at the end is the whole error surface.
 *
 * THE KEY ORDER IS THE PROTOCOL. `jsonrpc`, then `id`, then EXACTLY ONE of
 * `error` or `result` — and `result` is emitted even when it is null, while
 * `error` always carries all three of `code`, `message` and `data`, with
 * `data: null` when there is nothing to say. The reference hand-rolls that
 * serialisation rather than dumping a model, which is why it is this specific
 * and why nothing here sorts anything.
 * ========================================================================== */

/* [WIRE] Open a writer in this framing's style, and for the enveloped framing
 * write `{"type":"mcp","data":` as well. */
void oe__rpc_open(oe_jw *w, oe_buf *out, oe_rpc_framing framing);

/* [WIRE] Close whatever oe__rpc_open opened. A no-op for the two bare
 * framings, which is why it exists: the caller writes the same five lines for
 * all three wires. */
void oe__rpc_close(oe_jw *w, oe_rpc_framing framing);

/* [WIRE] `{"jsonrpc":"2.0","id":<id>,"error":{"code":<c>,"message":<m>,
 * "data":<d>}}`. `id` NULL emits `null`; `data` NULL emits `null`. */
void oe__rpc_write_error(oe_jw *w, const oe_json *id, int code, oe_str message,
                         const oe_json *data);

/* [WIRE] The same, for a call the dispatcher already decided. */
void oe__rpc_write_call(oe_jw *w, const oe_rpc_call *call);

/* [WIRE] `{"jsonrpc":"2.0","id":<id>,"result":<result>}`. A NULL result emits
 * `"result":null` and is a legal response, not an omission. */
void oe__rpc_write_result(oe_jw *w, const oe_json *id, const oe_json *result);

/* [WIRE] The two session results, spelled here so that a server never writes a
 * JSON-RPC key of its own:
 *   create -> {"session_id":"<id>"}
 *   close  -> {"session_id":"<id>","closed":true}
 * `closed` is always true, because a close that failed is one of the errors
 * above rather than a result with a false in it. */
void oe__rpc_write_session_created(oe_jw *w, const oe_json *id, oe_str session_id);
void oe__rpc_write_session_closed(oe_jw *w, const oe_json *id, oe_str session_id);

/* [WIRE] The whole of a successful `tools/list`:
 *
 *   {"jsonrpc":"2.0","id":1,"result":{"tools":[
 *     {"name":"echo_message","description":"Echo back the provided message.",
 *      "inputSchema":{ … }}]}}
 *
 * A PURE FUNCTION OF `env->tools`, and the ONLY writer here that returns an
 * oe_err. Both facts have the same cause: a row embeds an argument schema, and
 * a schema can be a mistake in the author's own const table — a `json_default`
 * that is not JSON, an `args_schema_json` that is not an object. That is not
 * the peer's fault and not an out-of-memory, so it cannot be reported as either
 * one; it comes back as the same `oe_schema_fault` GET /schema reports, with
 * the tool's name stamped on it. A server that checked its tables at boot
 * (src/server/serve.c) can never see a non-OK return from this call.
 *
 * `inputSchema`, camelCase, is not a parameter: this is the agent door and the
 * agent door has one spelling. src/proto/tool.h argues why that is a
 * correctness rule and not a style choice, and it is the only place in the
 * program where the value can be chosen. */
oe_err oe__rpc_write_tools_list(oe_jw *w, const oe_json *id, const oe_env *env,
                                oe_arena *a, oe_schema_fault *fault);

#endif /* OE_PROTO_JSONRPC_H */
