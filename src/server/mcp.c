/* mcp.c — /mcp on all three of its wires. Not a fourth protocol; see
 * src/server/README.md.
 *
 * WHERE THE INTERESTING PART IS. There is one decision function in
 * src/proto/jsonrpc.c and this file is the twenty lines that stand between it
 * and three different sockets: `POST /mcp` (bare, compact), `WS /mcp` (bare,
 * SPACED), and `{"type":"mcp"}` over `/ws` (wrapped in that transport's
 * envelope, compact). Corpus cases 33, 67 and 68 are the same JSON-RPC value on
 * those three wires, and two of them differ only in the spaces after `:` and
 * `,`.
 *
 * WHY THE SESSION METHODS ARE HERE AND NOT IN proto/. `openenv/session/create`
 * and `openenv/session/close` are answered from a table of live environment
 * instances, and a directory that owns no writable memory cannot hold one. So
 * the dispatcher hands those two BACK, as a `todo`, and this file — which is
 * still a pure function, and still holds no table — answers them the way a
 * server with an empty table has to.
 */

#include "openenv/embed.h"
#include "openenv/openenv.h"
#include "proto/jsonrpc.h"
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

/* One dispatched call, resolved against our session table and written in one
 * framing. The table is empty and always will be, which is the whole of what
 * "resolved" means here. Every writer below returns void and is safe on an
 * exhausted arena, so the single oe_jw_finish at the bottom is this file's whole
 * error surface. */
static oe_err answer(oe_rpc_call *call, oe_rpc_framing framing, oe_buf *out)
{
    oe_jw w;

    /* The resolution the reference performs BEFORE it looks at the method
     * (WART-26 in jsonrpc.c): a request carrying a `session_id` that names
     * nothing is answered about the id, whatever its method was — so
     * `{"method":"foo/bar","params":{"session_id":"zzz"}}` is -32602 "Unknown
     * session_id: zzz" and never -32601. The ordering could not live in
     * src/proto/ because the table it consults cannot. */
    if (call->session_id.n > 0) {
        oe__rpc_fail_unknown_session(call, call->session_id);
    }

    oe__rpc_open(&w, out, framing);

    switch (call->todo) {
    case OE_RPC_DO_ERROR:
        /* Every request a non-MCP environment can be sent lands here, which is
         * every request this project ships an environment for. */
        oe__rpc_write_call(&w, call);
        break;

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
    return oe_jw_finish(&w);
}

oe_err oe__srv_mcp_bytes(const oe_env *env, oe_str doc, oe_rpc_framing framing,
                         oe_arena *a, oe_buf *out)
{
    oe_rpc_call call;
    oe_err      e;

    (void) env;
    if (out == NULL) {
        return OE_EUSAGE;
    }
    e = oe__rpc_dispatch_bytes(a, doc, framing, &call);
    if (e != OE_OK) {
        /* The one failure with no answer: the arena could not hold the
         * document, so it cannot hold a reply either. */
        return e;
    }
    return answer(&call, framing, out);
}

oe_err oe__srv_mcp_value(const oe_env *env, const oe_json *req,
                         oe_rpc_framing framing, oe_arena *a, oe_buf *out)
{
    oe_rpc_call call;

    (void) env;
    if (out == NULL) {
        return OE_EUSAGE;
    }
    oe__rpc_dispatch(a, req, &call);
    return answer(&call, framing, out);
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
