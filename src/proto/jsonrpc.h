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
 *                   header, no SSE, no resources, no prompts, no capability
 *                   negotiation and no tool execution. It is also not a
 *                   session table — nothing here remembers anything, so the
 *                   two session methods are handed BACK to the caller rather
 *                   than answered here. And it is not a router: which of the
 *                   three framings applies is decided by the socket the
 *                   request arrived on, which this file cannot see.
 * READ THIS AFTER   src/proto/types.h section 7, which is this dialect stated
 *                   as vocabulary: the four method names, the six codes, and
 *                   why `result` is emitted even when it is null.
 * KEY FACT          THE TWO TOOL METHODS ANSWER `-32603 "Environment does not
 *                   support MCP"`, AND THAT IS THE FINISHED FEATURE. It is
 *                   byte-identical to what the reference emits for every
 *                   environment that has no tool surface, and this project
 *                   ships no other kind. Implementing tool execution would
 *                   mean choosing between the reference's THREE mutually
 *                   incompatible `tools/list` result shapes — see
 *                   docs/evidence/REFERENCE-NOTES.md section 3.9 — and
 *                   stamping the choice "OpenEnv". Declining is the decision.
 * EVIDENCE          docs/evidence/REFERENCE-NOTES.md sections 3.9 and 3.11;
 *                   corpus cases 31-38 (POST /mcp), 67 (`{"type":"mcp"}` over
 *                   /ws) and 68-69 (WS /mcp) in
 *                   tests/fixtures/reference-corpus.json.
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
 * Three outcomes, and two of them are the same sentence: "this needs a session
 * table, which you have and I do not."
 * ========================================================================== */
typedef enum {                  /* [SDK] */
    /* The answer is complete. `code` and the composed message are the whole of
     * it, and oe__rpc_write_call emits it. Every request a non-MCP environment
     * can be sent lands here, which is every request this project ships. */
    OE_RPC_DO_ERROR = 0,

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

#endif /* OE_PROTO_JSONRPC_H */
