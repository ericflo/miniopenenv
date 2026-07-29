/* mcp.c — /mcp on all three of its wires. Not a fourth protocol; see
 * src/server/README.md.
 *
 * WHERE THE INTERESTING PART IS. There is one decision function in
 * src/proto/jsonrpc.c and this file is what stands between it and three
 * different sockets: `POST /mcp` (bare, compact), `WS /mcp` (bare, SPACED), and
 * `{"type":"mcp"}` over `/ws` (wrapped in that transport's envelope, compact).
 * Corpus cases 33, 67 and 68 are the same JSON-RPC value on those three wires,
 * and two of them differ only in the spaces after `:` and `,`. It used to be
 * twenty lines of framing; the rest of it arrived with tools, because a tool
 * call is the one thing on this door that a pure function cannot answer.
 *
 * WHY THE SESSION METHODS ARE HERE AND NOT IN proto/. `openenv/session/create`
 * and `openenv/session/close` are answered from a table of live environment
 * instances, and a directory that owns no writable memory cannot hold one. So
 * the dispatcher hands those two BACK, as a `todo`, and this file — which is
 * still a pure function, and still holds no table — answers them the way a
 * server with an empty table has to.
 *
 * AND WHY `tools/call` IS HERE FOR THE SAME REASON, WITH ONE MORE. It needs a
 * `self` — a live block of an environment's state — which is the thing a
 * directory with no writable memory cannot own either. But `tools/call` also
 * RUNS AUTHOR CODE, and that is the line src/proto/ does not cross: everything
 * there is a pure function of the bytes that arrived, and a function pointer out
 * of an author's const table is not. `tools/list` stays in the dispatcher
 * precisely because listing needs neither.
 *
 * THIS IS THE AGENT DOOR, AND `stepwise` IS FALSE ON EVERY LINE OF IT. A tool
 * called here answers a bare JSON-RPC `result` — there is nowhere in that
 * document to put a reward or a `done`, which is the reference's shape and not
 * our omission. src/server/session.c is the same tool table through the other
 * door, where both mean something. MCP-STORY §2.6 measured the asymmetry on one
 * socket: two calls on the trainer door moved `step_count` 0->1->2, and two more
 * on this one left it at 2.
 */

#include "openenv/embed.h"
#include "openenv/openenv.h"
#include "proto/jsonrpc.h"
#include "proto/tool.h"
#include "proto/types.h"
#include "server/handlers.h"
#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/err.h"
#include "wire/http.h"
#include "wire/json.h"
#include "wire/json_write.h"
#include "wire/str.h"

/* GAP-19: creating a session from a transport that holds none.
 * unspecified: the reference answers `openenv/session/create` by constructing
 *              an environment, storing it under a fresh UUID and returning the
 *              id — so the answer is a function of a table, a random source and
 *              a clock, and this seam has none of the three. WART-17 in
 *              PROTOCOL.md records that those sessions then consume the /ws
 *              capacity budget and leak until closed, which is the reference's
 *              own hazard and not a thing to reproduce blind.
 * we chose:    -32000, the reference's own server-error slot for a create that
 *              did not happen, with `data:null`. The two `data` shapes it uses
 *              there — {"active_sessions":N,"max_sessions":M} for capacity and
 *              {"factory_name":"..."} for a failed factory — both describe
 *              something that was attempted, and nothing was attempted here, so
 *              sending either would be a false report in a machine-readable
 *              field.
 * a different implementer might: hold the table in the host and pass it in, at
 *              the cost of a seam that is no longer a pure function of its
 *              arguments. `oe_serve` is where that table belongs, and this is
 *              the answer until a caller supplies one. */
#define OE_MCP_NO_SESSIONS "Session creation is not supported on this transport"

/* WHOSE `self` THE HANDLER RUNS AGAINST — the whole of the door asymmetry, as
 * two members.
 *
 * `{"type":"mcp"}` on `/ws` arrives with a session behind it, so the handler
 * gets that session's live state block and sees exactly what the connection's
 * `step`s have been doing to it. That is the reference's behaviour and it is
 * what makes the eleven-frame transcript in MCP-STORY §2.6 a proof rather than a
 * coincidence: `episode_id` is constant across all of it.
 *
 * `POST /mcp` and `WS /mcp` have no session at all, so a tool call there gets an
 * environment built for that one message and destroyed before the answer is
 * written. On HTTP that is WART-01 exactly — the same three lines
 * http_stateless.c calls `with_env` — and it is the reference's own behaviour
 * for a request with no `session_id` (http_server.py:871-873). On `WS /mcp` it
 * is OURS and it is a divergence: the reference gives that socket a session for
 * its lifetime (http_server.py:1170), and src/server/conn.c decided long before
 * tools existed that `/mcp` "creates no environment instance and holds no
 * state", because a socket that consumed a session slot without being counted as
 * one is what the connection cap could not bound. The cost is stated where it is
 * paid: two `tools/call`s on one `WS /mcp` socket accumulate nothing. */
typedef struct {
    void *live;      /* the session's block, on the one door that has one   */
    bool  construct; /* build one for this message, run it, destroy it      */
} host_self;

/* The per-message environment, and it is `with_env` in http_stateless.c with a
 * different comment above it. `self` is `state_size` zeroed bytes out of the
 * MESSAGE arena, so the instance dies when the caller resets that arena whether
 * or not anybody remembers to say so.
 *
 * A construction failure is NOT a JSON-RPC error. Nothing about the request was
 * wrong, so answering `-32603` would blame the peer for our factory; the caller
 * gets a non-OK return, discards the partial document, and the router renders
 * WART-19's 500 — which is what `POST /step` does for the same failure. */
static oe_err build_self(const oe_env *env, oe_arena *a, void **out_self)
{
    void *self = NULL;

    if (env->state_size > 0) {
        self = oe_arena_alloc_zero(a, env->state_size);
        if (self == NULL) {
            return OE_ENOMEM;
        }
    }
    if (env->init != NULL) {
        oe_err e = env->init(self);

        if (e != OE_OK) {
            return e;
        }
    }
    *out_self = self;
    return OE_OK;
}

/* THE FIVE ROWS OF `tools/call`, OF WHICH FOUR ARE THIS FUNCTION'S, captured
 * live from the reference's `mcp_server`-only branch on 8908 before any of this
 * was written:
 *
 *   params                              answer
 *   ----------------------------------  ---------------------------------------
 *   {}                                  -32602 Missing 'name' in params
 *   {"name":"nope"}, no table           -32603 Environment does not support MCP
 *   {"name":"nope"}, table without it   -32602 Tool not found: nope
 *   the handler failed                  -32603 <the handler's own sentence>
 *   {"name":"bump","arguments":{…}}     the return value, BARE
 *
 * Row 1 is the dispatcher's (WART-27) and never reaches here. The other four are
 * this function, and every sentence in them is spelled by src/proto/jsonrpc.c —
 * a server that composes its own JSON-RPC prose is a server whose prose drifts.
 *
 * GAP-21: whether `arguments` is validated against the published `inputSchema`.
 * unspecified: no document says, and the reference's two branches DISAGREE:
 *              the FastMCP branch validates through pydantic, and the branch
 *              whose tool shape we emit does not check the schema at all.
 *              Measured on 8908 against a tool declaring `amount: integer`:
 *                {"name":"bump","arguments":{"amount":"seven"}}
 *                -> {"jsonrpc":"2.0","id":5,"result":"sevenseven"}
 *              A declared integer accepted a string and the tool RAN. The TYPE
 *              is never checked, and that half of the gap is STILL OPEN here:
 *              `amount` is a declared key, so the gate below passes it, and our
 *              `int` getter's fallback then answers 2. KEY SET ONLY means exactly
 *              that — we gate on WHICH arguments a tool declares, never on their
 *              types.
 *
 *              WHAT THE BRANCH DOES ENFORCE IS ITS SIGNATURE, through
 *              `f(**arguments)`: CPython's calling convention rejects two input
 *              classes before the body runs — `arguments` that is not a mapping,
 *              and any key the tool does not declare. Four rows, live against
 *              8906 (interop/mcp_srvonly_env.py, checked in). The `ours` column
 *              is what THIS AGENT DOOR answers now that it reproduces that gate
 *              (the block just below tool_call):
 *
 *                arguments             reference 8906              ours
 *                --------------------  --------------------------  --------------
 *                null                  -32603 "…argument after **  -32603 "Tool
 *                                      must be a mapping, not       arguments must
 *                                      NoneType"                    be an object"
 *                [1]                   -32603 "…must be a          -32603 (same
 *                                      mapping, not list"           sentence)
 *                {"nope":1}            -32603 "_bump() got an      -32603 "Tool
 *                                      unexpected keyword           called with an
 *                                      argument 'nope'"             undeclared
 *                                                                   argument"
 *                cat {"x":1}           -32603 "_cat() got an       -32603 (same
 *                                      unexpected keyword           undeclared
 *                                      argument 'x'"                sentence)
 *
 *              The DECISION now matches on all four — an error where we used to
 *              answer a result — but the SENTENCE does not and cannot: the
 *              reference's is a leaked CPython TypeError naming a Python function
 *              and an interpreter internal. So corpus case 90 ({"nope":1}) STAYS
 *              a divergence, reclassified from "we answer {"result":2}" to
 *              UNREPRODUCIBLE — same code, our own prose
 *              (oe__rpc_fail_args_not_object / oe__rpc_fail_arg_undeclared,
 *              jsonrpc.c). The key set we gate on is the PUBLISHED SCHEMA's
 *              (oe__tool_arg_undeclared), not the handler's actual reads: the
 *              approximation that stands in for the signature C does not have,
 *              and it agrees with the signature for every environment here.
 *
 *              THE TRAINER DOOR IS A DIFFERENT STORY AND STILL DIVERGES. It does
 *              not go through `**` at all: 8902 validates the call with pydantic
 *              and answers `error_type:"invalid_args"` where WE STILL answer a
 *              result, because the step-door `call_tool` (src/proto/decode.c,
 *              src/server/session.c) hands `arguments` to the handler unvalidated
 *              once its field set passes.
 *                {"type":"call_tool","tool_name":"echo_message",
 *                 "arguments":{"message":"x","z":1}}
 *                8902 -> …"error":{"error_type":"invalid_args","message":
 *                        "1 validation error for call[echo_message]\nz\n
 *                         Unexpected keyword argument …"}
 *                ours -> …"result":"x","error":null
 *              OE_TOOLERR_INVALID_ARGS exists because the reference emits it;
 *              this framework never raises it, and an author who wants those
 *              bytes calls oe_tool_fail(out, OE_TOOLERR_INVALID_ARGS, …).
 * we chose:    on THIS agent door, the `**` KEY SET half and nothing more:
 *              refuse a non-mapping `arguments` and any undeclared key with
 *              -32603, no type check and no JSON Schema validator (the reference
 *              runs neither on this branch). When the gate passes,
 *              `call->arguments` still reaches the handler exactly as the peer
 *              sent it — NULL for an absent key, `params.get("arguments", {})`
 *              one language over — so a declared key with a surprising VALUE
 *              costs an author nothing: every getter in section 3 of
 *              <openenv/openenv.h> takes a fallback, and `{"amount":"seven"}`
 *              reaches `oe_obj_get_int(args,"amount",1)` and gets the 1. On the
 *              TRAINER door and the step-door `call_tool`, no argument gate at
 *              all — that divergence stands and is named above.
 * a different implementer might: also check the TYPES against the schema they
 *              published, and would then reject traffic a conforming server
 *              accepts — the GAP-01 failure mode in a new place, and the reason
 *              we stopped at the key set. Or gate the TRAINER door too, at the
 *              cost of a second refusal path whose sentence is FastMCP's and not
 *              the interpreter's. An earlier revision of this comment said we
 *              took NONE of the `**` half, "because the key set a C tool declares
 *              is whatever its handler reads, and nothing in struct oe_tool knows
 *              it"; we now take it on the strength of the PUBLISHED schema, and
 *              the gap between advertised keys and read keys is the divergence
 *              that remains rather than the one that stopped us. */
static oe_err tool_call(const oe_env *env, const host_self *hs,
                        oe_rpc_call *call, oe_arena *a, oe_jw *w)
{
    const oe_tool *tool;
    oe_tool_out    tout;
    void          *self = hs->live;
    oe_str         name = oe_str_empty();
    oe_err         e;

    if (env->tools == NULL) {
        /* Still the whole answer for envs/echo.c, envs/counter.c and
         * envs/rewards.c, and it always will be: a tool table is opt-in per
         * environment and this is the reference's own terminal answer for one
         * that declined. */
        oe__rpc_fail_no_mcp(call);
        oe__rpc_write_call(w, call);
        return OE_OK;
    }

    /* The name is taken as a STRING and a non-string finds nothing, which is
     * the same answer the reference reaches by a different route: its guard is
     * Python's `if not tool_name:`, so `{"name":5}` sails past and is answered
     * "Tool not found: 5". The raw node is kept in the call so the sentence can
     * still spell what arrived. */
    (void) oe_json_str(call->tool_name, &name);
    tool = oe__tool_find(env->tools, name);
    if (tool == NULL) {
        oe__rpc_fail_tool_not_found(call, call->tool_name, a);
        oe__rpc_write_call(w, call);
        return OE_OK;
    }
    if (tool->call == NULL) {
        /* A declared tool with no function is a mistake in the environment's
         * own const table, not a message from a peer — the same class as a
         * missing `step`, and answered the same way: no JSON-RPC error at all,
         * because none of the six codes means "the author of this server
         * forgot something". */
        return OE_EUSAGE;
    }
    /* GAP-21's `**arguments` gate, KEY SET ONLY, on this the AGENT door. The
     * reference reaches the handler as `f(**arguments)`, which refuses a
     * non-mapping `arguments` and any key the tool does not declare BEFORE the
     * body runs — the four measured rows in the banner above. We reproduce the
     * two DECISIONS (a -32603 each, jsonrpc.c) and not the sentences, which are
     * leaked CPython TypeErrors: case 90 stays a divergence, but an honest one.
     * An ABSENT `arguments` is NULL here and means `{}` one language over, so it
     * passes; an explicit null, a list or a scalar is a non-mapping and does
     * not. The key set is the published schema's, not the handler's actual
     * reads — the approximation oe__tool_arg_undeclared names. */
    if (call->arguments != NULL) {
        if (!oe_json_is_obj(call->arguments)) {
            oe__rpc_fail_args_not_object(call);
            oe__rpc_write_call(w, call);
            return OE_OK;
        }
        if (oe__tool_arg_undeclared(tool, call->arguments, a)) {
            oe__rpc_fail_arg_undeclared(call);
            oe__rpc_write_call(w, call);
            return OE_OK;
        }
    }
    /* false: the agent door. See the banner — there is nowhere in a bare
     * `result` to put a reward, so the handler is told so and the two members
     * it might have filled are never read.
     *
     * CHECKED, AS session.c AND http_stateless.c BOTH CHECK IT. It used to be
     * `(void)`, on the argument that an exhausted arena would be caught by
     * `oe_jw_finish` further down — which is true today, and was verified by
     * sweeping the message-arena hard limit byte by byte looking for a budget
     * where this door answers `"result":null` to a real call, and finding
     * none. It was still the wrong line to leave alone. On failure
     * `tout.result` is NULL, every setter becomes a silent no-op, and the
     * handler would RUN anyway — against `hs->live`, the caller's real session
     * state, on the `{"type":"mcp"}` route. That is side effects nobody can see
     * followed by an answer that was thrown away, and the reachability argument
     * that makes it survivable lives in a different function. Three
     * near-identical call sites disagreeing about a return value is how a real
     * one gets introduced later, so all three now say the same thing.
     *
     * IT IS ABOVE `build_self` RATHER THAN BELOW IT, and that is the whole
     * reason the order changed: `build_self` is paired with the `env->fini`
     * below, and a `return` between them would skip the author's teardown. It
     * depends on nothing but the arena, so hoisting it costs nothing and leaves
     * the construct/fini pair with no early exit inside it. */
    if (!oe__tool_out_init(&tout, a, false)) {
        return OE_ENOMEM;
    }
    if (hs->construct) {
        e = build_self(env, a, &self);
        if (e != OE_OK) {
            return e;
        }
    }
    e = tool->call(self, call->arguments, &tout);
    if (hs->construct && env->fini != NULL) {
        env->fini(self);
    }

    if (e != OE_OK || tout.error != OE_TOOLERR_NONE) {
        /* EITHER of those is a failure, and the second is how a handler reports
         * one it wants to describe. An empty message is legal and means the
         * environment said nothing — which is the honest report for a handler
         * that returned non-OK without calling oe_tool_fail, and for one whose
         * sentence the arena could not hold. */
        oe__rpc_fail_tool_error(call, oe_str_cstr(tout.message));
        oe__rpc_write_call(w, call);
        return OE_OK;
    }

    /* THE WHOLE OF A SUCCESSFUL tools/call ON THIS DOOR. No content array, no
     * structuredContent, no isError: `{"jsonrpc":"2.0","id":2,"result":"Hello!"}`
     * is the complete answer, because the branch of the reference we emit has
     * none of those either and the only client that exists reads `result` (or
     * `result["data"]` when it happens to be a dict with that key). */
    oe__rpc_write_result(w, call->id, tout.result);
    return OE_OK;
}

/* One dispatched call, resolved against our session table and written in one
 * framing. The table is empty and always will be, which is the whole of what
 * "resolved" means here. Every writer below returns void and is safe on an
 * exhausted arena, so the single oe_jw_finish at the bottom is this file's whole
 * error surface — plus the two calls that can report a fault in the
 * environment's own const table, which is not an answer any peer is owed. */
static oe_err answer(const oe_env *env, const host_self *hs, oe_rpc_call *call,
                     oe_rpc_framing framing, oe_arena *a, oe_buf *out)
{
    oe_jw w;

    /* The resolution the reference performs BEFORE it looks at the method
     * (WART-26 in jsonrpc.c): a request carrying a `session_id` that names
     * nothing is answered about the id, whatever its method was — so
     * `{"method":"foo/bar","params":{"session_id":"zzz"}}` is -32602 "Unknown
     * session_id: zzz" and never -32601. The ordering could not live in
     * src/proto/ because the table it consults cannot. */
    if (env == NULL || call == NULL) {
        return OE_EUSAGE;
    }
    if (call->session_id.n > 0) {
        oe__rpc_fail_unknown_session(call, call->session_id);
    }

    oe__rpc_open(&w, out, framing);

    /* THE ONE SUBSTITUTION, AND ITS ORDER IS LOAD-BEARING. `tools/list` is
     * answered by the dispatcher with `-32603 "Environment does not support
     * MCP"` — the right answer for every environment that declares no table —
     * and an environment WITH one replaces it here. Asking
     * oe__rpc_wants_tool_table rather than `call->method == OE_RPC_TOOLS_LIST`
     * is what keeps WART-26 intact: the session resolution three lines above
     * can have turned this very method into "Unknown session_id: zzz", and that
     * is a real answer about a real question, not something a tool table gets
     * to overwrite. */
    if (env->tools != NULL && oe__rpc_wants_tool_table(call)) {
        oe_schema_fault fault;
        oe_err          e = oe__rpc_write_tools_list(&w, call->id, env, a,
                                                     &fault);

        if (e != OE_OK) {
            /* A mistake in the author's own const table, already named down to
             * the tool and the field. src/server/serve.c writes every tool
             * schema once at boot and refuses to bind on a fault, so a server
             * that started cannot reach this line — and a caller that embeds
             * the protocol without that check gets a discarded document rather
             * than a half-written one. */
            return oe__srv_our_fault(e);
        }
        oe__rpc_close(&w, framing);
        /* WHOSE FAULT A REFUSED STRING IS, and this is the first answer in this
         * dialect where it is not the peer's. Every other document here is
         * composed from constants and from the peer's own bytes, which the
         * parser has already validated as UTF-8; a tool row's `name` and
         * `description` come out of the environment's const table instead, so a
         * writer that refuses one is reporting OUR fault. Unwrapped, that
         * answers `400 There was an error parsing the body` to a request whose
         * body was perfect — the exact failure oe__srv_our_fault exists for. */
        return oe__srv_our_fault(oe_jw_finish(&w));
    }

    switch (call->todo) {
    case OE_RPC_DO_ERROR:
        /* Every request a non-MCP environment can be sent lands here, which is
         * every request the three environments this project shipped before
         * tools existed can be sent. */
        oe__rpc_write_call(&w, call);
        break;

    case OE_RPC_DO_TOOL_CALL: {
        oe_err e = tool_call(env, hs, call, a, &w);

        if (e != OE_OK) {
            return e; /* a prefix; the caller discards the whole document */
        }
        break;
    }

    case OE_RPC_DO_SESSION_CREATE:
        oe__rpc_write_error(&w, call->id, OE_RPC_SERVER_ERROR,
                            OE_STR(OE_MCP_NO_SESSIONS), NULL);
        break;

    case OE_RPC_DO_SESSION_CLOSE:
        /* Unreachable as the code stands: the dispatcher only asks for a close
         * when `session_id` is non-empty, and the block above has already
         * turned every non-empty id into the -32602 an empty table owes it. The
         * arm is written out rather than left to a default because
         * -Wswitch-enum requires it and because an answer that depends on a
         * reachability argument staying true is an answer waiting to be
         * wrong. */
        oe__rpc_fail_unknown_session(call, call->session_id);
        oe__rpc_write_call(&w, call);
        break;
    }

    oe__rpc_close(&w, framing);
    /* The same rule as the tool-table branch above, for the same reason: a
     * successful `tools/call` puts an ENVIRONMENT'S value in this document. */
    return oe__srv_our_fault(oe_jw_finish(&w));
}

oe_err oe__srv_mcp_bytes(const oe_env *env, oe_str doc, oe_rpc_framing framing,
                         oe_arena *a, oe_buf *out)
{
    /* The two doors with no session behind them. `construct` is what that
     * sentence costs: a tool called here runs against an environment that was
     * built for this message and is gone before the answer is written. */
    host_self   hs = { NULL, true };
    oe_rpc_call call;
    oe_err      e;

    if (out == NULL) {
        return OE_EUSAGE;
    }
    e = oe__rpc_dispatch_bytes(a, doc, framing, &call);
    if (e != OE_OK) {
        /* The one failure with no answer: the arena could not hold the
         * document, so it cannot hold a reply either. */
        return e;
    }
    return answer(env, &hs, &call, framing, a, out);
}

oe_err oe__srv_mcp_value(const oe_env *env, void *self, const oe_json *req,
                         oe_rpc_framing framing, oe_arena *a, oe_buf *out)
{
    /* The one door that arrives with an environment instance already open, and
     * therefore the one place on this side of the boundary where a tool sees
     * the state a trainer's `step`s have been building. */
    host_self   hs = { NULL, false };
    oe_rpc_call call;

    if (out == NULL) {
        return OE_EUSAGE;
    }
    hs.live = self;
    oe__rpc_dispatch(a, req, &call);
    return answer(env, &hs, &call, framing, a, out);
}

oe_err oe__srv_mcp_route(const oe_env *env, const oe_http_req *req, oe_arena *a,
                         oe_http_res *res)
{
    oe_buf *body;
    oe_err  e;

    if (env == NULL || req == NULL || a == NULL || res == NULL) {
        return OE_EUSAGE;
    }
    body = oe_buf_new(a);
    if (body == NULL) {
        return OE_ENOMEM;
    }
    /* No Content-Type gate on this route, and that is not an omission: WART-18
     * belongs to FastAPI's request-body machinery, and this handler takes the
     * raw request rather than a model. The evidence is corpus case 36 — a batch
     * ARRAY, which is well-formed JSON and a valid body, answered -32700 rather
     * than 422. A route behind a pydantic model could not have produced that. */
    e = oe__srv_mcp_bytes(env, req->body, OE_RPC_FRAMING_HTTP, a, body);
    if (e != OE_OK) {
        return e;
    }
    /* CONF-19: every JSON-RPC error, including a parse error, is HTTP 200. The
     * status line describes the HTTP exchange and the `error` member describes
     * the RPC — conflating them is how a client ends up retrying a malformed
     * request forever. */
    oe_http_res_json(res, 200, oe_buf_str(body));
    return OE_OK;
}

oe_err oe_ws_mcp_frame(const oe_env *env, const char *in_json, size_t in_len,
                       oe_buf *out)
{
    if (env == NULL || out == NULL || out->a == NULL) {
        return OE_EUSAGE;
    }
    /* WART-13: this one route is serialised with spaces.
     * claim:       a server has an output encoding, not several.
     * reference:   the WS /mcp handler sends json.dumps(...) at its DEFAULT
     *              separators while every other path uses compact ones.
     * observed:    corpus 68 {"jsonrpc": "2.0", "id": 1, "error": {"code":
     *              -32603, ...}} against corpus 67's
     *              {"type":"mcp","data":{"jsonrpc":"2.0","id":1,...}} — the
     *              same value, one wire apart.
     * honoured-by: this framing argument, which is the only consumer of
     *              OE_JSON_SPACED in the entire program. */
    return oe__srv_mcp_bytes(env, oe_str_of(in_json, in_len),
                             OE_RPC_FRAMING_WS_BARE, out->a, out);
}
