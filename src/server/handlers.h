/* handlers.h — the seam between the HTTP router and the four kinds of answer it
 * can give. Not the protocol itself; see src/server/README.md.
 *
 * WHAT THIS IS. One function shape, implemented four times, so that
 * `oe_http_handle` can be a router and nothing else: it decides WHICH row of the
 * route table a request landed on, and one of these decides what that row says.
 *
 * THE SHAPE, AND WHY IT IS THE SAME FOR ALL OF THEM.
 *   Every handler fills in an `oe_http_res` — status, content type, body — and
 *   the router writes it. A handler that needs to build bytes builds them in the
 *   message arena and points `res->body` at them, so the response struct stays a
 *   description of an answer rather than a copy of one, and there is exactly one
 *   place in the program that turns a description into a status line.
 *
 * THE RETURN VALUE IS NARROW ON PURPOSE.
 *   OE_OK means `*res` is a complete answer, INCLUDING every 4xx a peer can
 *   cause: a 422 carries the validator's own items, so the handler that owns
 *   those items renders it and returns OE_OK. A non-OK return means the handler
 *   could not compose an answer at all, and the router renders the row that
 *   `oe__http_error` gives for it — which for an exhausted arena or a failed
 *   environment is the 500 of WART-19, and is not JSON.
 */
#ifndef OE_SERVER_HANDLERS_H
#define OE_SERVER_HANDLERS_H

#include "openenv/openenv.h"
#include "proto/jsonrpc.h"
#include "proto/routes.h"
#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/err.h"
#include "wire/http.h"
#include "wire/json_write.h"
#include "wire/str.h"

/* [SDK] The constant surface: /health, /metadata, /schema, /openapi.json, and
 * the six Task API rows. "Constant" is true of the first four — the answer is a
 * function of the environment's const tables and cannot change while the process
 * runs, which is why a real server builds them once at startup and memcpy's them
 * forever. It is not true of the Task API, whose answer depends on the name in
 * the path, and that row is here anyway because it is the same kind of answer:
 * one this environment can give without being instantiated.
 *
 * `env_name` is the first path segment on a templated row and is ignored on
 * every other. It is attacker-controlled and reaches the response only as a
 * JSON string node handed to the writer.
 *
 * `production` reaches only one of these rows — GET /openapi.json, whose `paths`
 * omits /reset, /step and /state in production mode. Every other answer here is
 * a function of the environment alone and the same in both modes; the flag is
 * threaded through rather than consulted so the seam has exactly one shape. */
oe_err oe__srv_const_route(const oe_env *env, const oe_route *row,
                           oe_str env_name, const oe_http_req *req,
                           bool production, oe_arena *a, oe_http_res *res);

/* [SDK] The stateless mirror: POST /reset, POST /step, GET /state. Each one
 * constructs an environment, runs one call and destroys it. See WART-01 at the
 * top of http_stateless.c — the filename is the lesson. */
oe_err oe__srv_stateless_route(const oe_env *env, const oe_route *row,
                               const oe_http_req *req, oe_arena *a,
                               oe_http_res *res);

/* [SDK] POST /mcp. Not a fourth handler shape: it is the same JSON-RPC
 * dispatcher WS /mcp and `{"type":"mcp"}` use, in the third of its three
 * framings, so it lives in src/server/mcp.c beside the other two rather than
 * with the routes it happens to share a table row with. */
oe_err oe__srv_mcp_route(const oe_env *env, const oe_http_req *req, oe_arena *a,
                         oe_http_res *res);

/* [SDK] The JSON-RPC exchange itself, in whichever framing the caller arrived
 * in. One complete response is appended to `out`; both forms return OE_OK for
 * every outcome the dialect has a code for, and non-OK only when there was not
 * enough memory to compose one.
 *
 * TWO ENTRY POINTS, BECAUSE THE THREE FRAMINGS DO NOT ALL ARRIVE THE SAME WAY.
 * `POST /mcp` and `WS /mcp` receive BYTES, so an unparseable document is a
 * -32700 they have to be able to produce; `{"type":"mcp"}` on `/ws` receives a
 * VALUE that decode.c has already parsed and already refused if it was not an
 * object. Handing the enveloped path a re-serialised document to re-parse would
 * be inventing a second parse of bytes that were only ever parsed once.
 *
 * `env` IS CONSULTED NOW, AND FOR EXACTLY ONE THING: `env->tools`. An
 * environment that declares no table answers `tools/list` and `tools/call` with
 * the same -32603 it always did, and one that declares a table has its rows
 * published and its handlers run.
 *
 * THE SECOND ARGUMENT OF THE SECOND FORM IS THE DUAL API BOUNDARY. `self` is
 * the session's live state block, and only `{"type":"mcp"}` on `/ws` has one to
 * pass — which is why only that form takes it. The two byte-taking doors have
 * no session, so a tool called there runs against an environment built for that
 * one message: WART-01 on HTTP, and on `WS /mcp` a divergence stated at
 * `host_self` in src/server/mcp.c. A tool call NEVER goes through `env->step`
 * on either door. */
oe_err oe__srv_mcp_bytes(const oe_env *env, oe_str doc, oe_rpc_framing framing,
                         oe_arena *a, oe_buf *out);
oe_err oe__srv_mcp_value(const oe_env *env, void *self, const oe_json *req,
                         oe_rpc_framing framing, oe_arena *a, oe_buf *out);

/* [SDK] `{"detail":"<text>"}` — Starlette's shape for a plain HTTP error,
 * inferred from the two the corpus pins (`{"detail":"Not Found"}` and
 * `{"detail":"Method Not Allowed"}`) and applied to the three bodies this
 * program composes: the reason phrase of a status the corpus does not contain,
 * the Task API's second 404, and its 501.
 *
 * `text` reaches the output only as a JSON string node handed to the writer, so
 * a reflected path segment cannot forge a key or a header. */
void oe__srv_detail_body(oe_jw *w, oe_str text);

/* [SDK] WHOSE FAULT WAS IT — the one thing an error code cannot say on its own.
 *
 * `oe_jw_str` answers OE_EUTF8 when it refuses a string, and
 * src/proto/errors.c maps OE_EUTF8 to `400 {"detail":"There was an error
 * parsing the body"}`. That is exactly right when the string came out of a
 * request body — the one path where the peer really did send bytes that are not
 * UTF-8 — and exactly wrong when it came out of `oe_env`, because then the
 * fault is the environment author's and the peer is being blamed for a body it
 * may not even have sent. Measured before this existed: one stray byte in
 * `env.name` made `GET /metadata` — a request WITH NO BODY AT ALL — answer
 * `400 There was an error parsing the body`, forever, and fail the official
 * validator's criteria 3 and 4 while every log read it as a client error.
 *
 * So the ORIGIN is applied where the origin is known, which is the call site.
 * Wrap the result of any writer whose input came from the environment: a
 * server-side OE_EUTF8 becomes OE_EUSAGE, which errors.c already renders as
 * WART-19's 500. Every other status passes through untouched. */
oe_err oe__srv_our_fault(oe_err e);

/* [SDK] THE ONE ANSWER THAT CAN STILL BE COMPOSED WHEN NOTHING ELSE CAN.
 *
 * oe_http_handle builds its response in the same arena it parses into, so a
 * request whose parse tree exhausts OE_CONN_MSG_MAX leaves the buffer LATCHED:
 * oe_buf_clear resets the length and not the `ok` flag, so the 500 that
 * src/proto/errors.c has ready for exactly this case cannot be written into it
 * either. Measured, before this existed: a POST /step with a 100 KB body got
 * zero bytes back and a closed socket, where wire/limits.h promised "a defined
 * refusal (500 on HTTP, 1011 on the WebSocket)".
 *
 * So the caller throws the round away — resets the message arena, re-inits the
 * output buffer on it — and calls this, which composes WART-19's 500 out of
 * CONSTANTS ONLY. It re-parses the request head for one reason: HEAD takes the
 * same answer without the body, and this layer is a function of bytes, so the
 * method comes from the bytes rather than from state a failed round may have
 * corrupted. `req` lives in the CONNECTION arena and not the message arena,
 * which is what makes it still readable after that reset.
 *
 * OE_ENOMEM if even this does not fit, and then there really is nothing to
 * send. */
oe_err oe__srv_http_refusal(const char *req, size_t req_len, oe_buf *out);

#endif /* OE_SERVER_HANDLERS_H */
