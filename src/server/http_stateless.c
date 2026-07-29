/* http_stateless.c — READ:11 — POST /reset, POST /step, GET /state.
 * The filename is the lesson; see src/server/README.md.
 *
 * WART-01: these three endpoints cannot hold an episode.
 * claim:       /reset starts an episode and /step advances it, because that is
 *              what the names mean and what every RL API does.
 * reference:   each handler runs `env = self._env_factory()` and then
 *              `finally: env.close()`, so the instance that served the request
 *              is destroyed before the response is written.
 * observed:    three identical POST /step calls with {"amount":2} against the
 *              counter environment return `"total":2` three times, and the
 *              nested metadata reads `{"steps":1}` every time. Over WS /ws the
 *              same two steps reach 2 and then 7.
 * honoured-by: `with_env` below, which constructs and destroys inside one call,
 *              and by this file having no session type in it at all. WS /ws is
 *              not the preferred transport for an episode; it is the only one.
 *
 * WHERE THE INTERESTING PART IS. `with_env` is four lines and is the wart.
 * Everything else is the HTTP side of a divergence that has its own comment in
 * src/proto/encode.c: this file calls oe__encode_obs_http and
 * oe__encode_state_http, and src/server/session.c calls the other two.
 */

#include "openenv/openenv.h"
#include "proto/decode.h"
#include "proto/encode.h"
#include "proto/errors.h"
#include "proto/routes.h"
#include "proto/schema.h"
#include "proto/tool.h"
#include "proto/types.h"
#include "proto/validate.h"
#include "server/handlers.h"
#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/err.h"
#include "wire/http.h"
#include "wire/json.h"
#include "wire/json_write.h"
#include "wire/str.h"

#include <string.h>

/* The environment, for the length of one request.
 *
 * `self` is `state_size` zeroed bytes out of the MESSAGE arena — not a session
 * arena, because there is no session — so the instance dies when the caller
 * resets that arena, whether or not anybody remembers to say so. Returning the
 * pointer rather than a handle is the whole abstraction: there is nothing else
 * to a stateless environment. */
static oe_err with_env(const oe_env *env, oe_arena *a, void **out_self)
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

/* And the other half of the wart, one line later. `fini` is what an environment
 * declared instead of `close()`, and it runs before the response is written for
 * exactly the reason the reference's `finally` does. */
static void without_env(const oe_env *env, void *self)
{
    if (env->fini != NULL) {
        env->fini(self);
    }
}

/* The 422 body, `{"detail":[ ...the validator's items... ]}`.
 *
 * The items are the same objects a WebSocket VALIDATION_ERROR frame carries,
 * produced by the same validator and written by the same function. Two bytes of
 * behaviour separate the two shapes — a `"body"` in front of every `loc`, and
 * whether `url` is present — and both are decided by the report's ORIGIN, which
 * was fixed when the report was initialised and is not inferred here. */
static oe_err write_unprocessable(const oe_diag *d, oe_arena *a,
                                  oe_http_res *res)
{
    oe_buf *body = oe_buf_new(a);
    oe_jw   w;
    oe_err  e;

    if (body == NULL) {
        return OE_ENOMEM;
    }
    oe_jw_init(&w, body, OE_JSON_COMPACT);
    oe__diag_write_detail(&w, d);
    e = oe_jw_finish(&w);
    if (e != OE_OK) {
        return e;
    }
    oe_http_res_json(res, 422, oe_buf_str(body));
    return OE_OK;
}

/* An observation, in the HTTP encoding: `reward` coerced to a JSON float and
 * `metadata` ALWAYS present, as null when it is empty. The WebSocket writes the
 * same oe_obs with neither of those rules. */
static oe_err write_observation(const oe_obs *obs, oe_arena *a,
                                oe_http_res *res)
{
    oe_buf *body = oe_buf_new(a);
    oe_jw   w;
    oe_err  e;

    if (body == NULL) {
        return OE_ENOMEM;
    }
    oe__encode_begin_http(&w, body);
    oe__encode_obs_http(&w, obs);
    /* The observation was composed by the environment, so a writer that refuses
     * one of its strings is reporting OUR fault and not the peer's — see
     * oe__srv_our_fault in server/handlers.h. */
    e = oe__srv_our_fault(oe_jw_finish(&w));
    if (e != OE_OK) {
        return e;
    }
    oe_http_res_json(res, 200, oe_buf_str(body));
    return OE_OK;
}

/* The envelope every environment callback writes into. Both objects are
 * pre-created so an author's first line can be a set. */
static bool obs_init(oe_obs *obs, oe_arena *a)
{
    memset(obs, 0, sizeof *obs);
    obs->fields   = oe_json_obj(a);
    obs->metadata = oe_json_obj(a);
    return obs->fields != NULL && obs->metadata != NULL;
}

/* --- POST /reset ----------------------------------------------------------- */

/* Validated here and NOT over the WebSocket: `seed` is declared `ge=0` on
 * FastAPI's ResetRequest, which exists on this path and on no other. Corpus 17
 * is this 422 and corpus 52 is the same value succeeding one transport away.
 *
 * CONF-08: an absent body, `{}` and `{"seed":n,"episode_id":s,…}` are all
 * accepted; the answer is the four-key envelope in that key order with
 * `metadata` always present; `seed < 0` and a non-JSON content type are 422. */
static oe_err do_reset(const oe_env *env, oe_str body, oe_str content_type,
                       oe_arena *a, oe_http_res *res)
{
    oe_http_decoded dec;
    oe_obs          obs;
    void           *self = NULL;
    oe_err          e;

    e = oe__decode_reset_http(a, body, content_type, &dec);
    if (e == OE_EVALID) {
        return write_unprocessable(&dec.errors, a, res);
    }
    if (e != OE_OK) {
        return e;
    }
    /* Checked BEFORE the environment is constructed, so that the one exit that
     * skips `without_env` is the one where there is nothing to tear down. A
     * missing callback is an author's mistake and the router renders it as the
     * 500 of WART-19. */
    if (env->reset == NULL) {
        return OE_EUSAGE;
    }
    if (!obs_init(&obs, a)) {
        return OE_ENOMEM;
    }
    e = with_env(env, a, &self);
    if (e != OE_OK) {
        return e;
    }
    e = env->reset(self, dec.body, &obs);
    without_env(env, self);
    if (e != OE_OK) {
        return e;
    }
    return write_observation(&obs, a, res);
}

/* --- POST /step, when the action is one of the two tool actions ------------
 *
 * The SAME question, asked of the SAME object, as the one src/server/session.c
 * asks — `oe__decode_tool_action` is one function and both step doors call it,
 * which is the point of it being a function at all (WART-16 wraps the action
 * differently on the two doors and this is what comes after the unwrapping).
 * What differs below is only what always differs between these two files: the
 * HTTP encoders, and the fact that the environment here lives for one request.
 *
 * `stepwise` is TRUE here too. It says which DOOR the call arrived on, not
 * whether anything can accumulate — and on this door nothing can, because
 * WART-01 destroys the instance before the response is written. An environment
 * that returns a reward from a tool called over `POST /step` gets that reward
 * in the answer and gets a fresh state block next time, exactly as `POST /step`
 * already behaves for an ordinary action. */
static oe_err do_list_tools(const oe_env *env, oe_arena *a, oe_http_res *res)
{
    oe_buf         *body = oe_buf_new(a);
    oe_schema_fault fault;
    oe_jw           w;
    oe_err          e;

    if (body == NULL) {
        return OE_ENOMEM;
    }
    oe__encode_begin_http(&w, body);
    e = oe__encode_tools_http(&w, env, a, &fault);
    if (e != OE_OK) {
        return oe__srv_our_fault(e); /* the author's table; serve.c saw it first */
    }
    /* Composed from the environment's own const table, so a refused string is
     * OUR fault and not the peer's — the same rule write_observation applies to
     * an observation the environment composed. */
    e = oe__srv_our_fault(oe_jw_finish(&w));
    if (e != OE_OK) {
        return e;
    }
    oe_http_res_json(res, 200, oe_buf_str(body));
    return OE_OK;
}

/* GAP-21 is stated at the twin of this line in src/server/mcp.c. This is the
 * HTTP trainer door, so `arguments` reaches the handler exactly as the peer sent
 * it and the `input_schema` this environment publishes enforces nothing — the
 * AGENT door's key-set gate (mcp.c, item 8(b)) does not run here, the same split
 * the WebSocket twin in src/server/session.c carries. */
static oe_err do_call_tool(const oe_env *env, const oe_tool_action *act,
                           oe_arena *a, oe_http_res *res)
{
    const oe_tool *tool = oe__tool_find(env->tools, act->tool_name);
    oe_buf        *body = oe_buf_new(a);
    oe_tool_out    out;
    oe_tool_msg    msg;
    void          *self = NULL;
    oe_jw          w;
    oe_err         e;

    if (body == NULL) {
        return OE_ENOMEM;
    }
    if (!oe__tool_out_init(&out, a, true)) {
        return OE_ENOMEM;
    }

    if (tool == NULL) {
        oe_tool_fail(&out, OE_TOOLERR_NOT_FOUND,
                     oe__tool_unknown_message(&msg, act->tool_name));
    } else if (tool->call == NULL) {
        return OE_EUSAGE; /* before with_env; see the note in do_reset */
    } else {
        e = with_env(env, a, &self);
        if (e != OE_OK) {
            return e;
        }
        if (tool->call(self, act->arguments, &out) != OE_OK
            && out.error == OE_TOOLERR_NONE) {
            oe_tool_fail(&out, OE_TOOLERR_EXECUTION, NULL);
        }
        without_env(env, self);
    }

    oe__encode_begin_http(&w, body);
    oe__encode_call_tool_http(&w, act->tool_name, &out);
    e = oe__srv_our_fault(oe_jw_finish(&w));
    if (e != OE_OK) {
        return e;
    }
    oe_http_res_json(res, 200, oe_buf_str(body));
    return OE_OK;
}

/* --- POST /step ------------------------------------------------------------ */

/* TWO validators run here, in this order, and their outputs differ on the wire.
 * The envelope's report was built with OE_ERRS_HTTP_ENVELOPE — `loc` prefixed
 * with "body", no `url` — and the action's with OE_ERRS_PYDANTIC — no prefix,
 * `url` present. Corpus cases 21 and 20 are one endpoint answering with both
 * shapes, and getting that from the shape of `loc` instead of from the code
 * path produces the wrong bytes for a WebSocket `loc:["data"]`.
 *
 * CONF-09: the action arrives WRAPPED under `"action"` here (WART-16), the
 * optional `timeout_s` and `request_id` are accepted beside it, and the answer
 * is the same four-key envelope with `reward` coerced to a number or null. */
static oe_err do_step(const oe_env *env, oe_str body, oe_str content_type,
                      oe_arena *a, oe_http_res *res)
{
    const oe_json  *validated = NULL;
    oe_http_decoded dec;
    oe_tool_action  act;
    oe_diag         d;
    oe_obs          obs;
    void           *self = NULL;
    oe_err          e;

    e = oe__decode_step_http(a, body, content_type, &dec);
    if (e == OE_EVALID) {
        return write_unprocessable(&dec.errors, a, res);
    }
    if (e != OE_OK) {
        return e;
    }

    /* After the envelope's validator and before the action's, for the reason
     * session.c gives at the same line: the two tool actions are the protocol's
     * shapes and not this environment's, so `action_fields` has nothing to say
     * about them. An environment with no tool table never sees a non-NONE
     * verdict here (GAP-22, at the sniff in src/proto/decode.c). The sniff DOES
     * check each tool shape against its own fixed field set, so a forbidden key
     * is OE_TOOL_ACTION_INVALID and `d` is the 422 (GAP-22(b)). `d` is inited
     * here for the sniff and the action validator both. */
    oe__diag_init(&d, OE_ERRS_PYDANTIC);
    switch (oe__decode_tool_action(env, dec.action, &d, &act)) {
    case OE_TOOL_ACTION_LIST:
        return do_list_tools(env, a, res);
    case OE_TOOL_ACTION_CALL:
        return do_call_tool(env, &act, a, res);
    case OE_TOOL_ACTION_INVALID:
        return write_unprocessable(&d, a, res);
    case OE_TOOL_ACTION_NONE:
        break;
    }

    e = oe__validate_action(a, dec.action, env->action_fields, &d, &validated);
    if (e == OE_EVALID) {
        return write_unprocessable(&d, a, res);
    }
    if (e != OE_OK) {
        return e;
    }

    if (env->step == NULL) {
        return OE_EUSAGE; /* before with_env; see the note in do_reset */
    }
    if (!obs_init(&obs, a)) {
        return OE_ENOMEM;
    }
    e = with_env(env, a, &self);
    if (e != OE_OK) {
        return e;
    }
    e = env->step(self, validated, &obs);
    without_env(env, self);
    if (e != OE_OK) {
        return e;
    }
    return write_observation(&obs, a, res);
}

/* --- GET /state ------------------------------------------------------------ */

/* WART-05: this answer is truncated to the base State and the WebSocket's is
 * not.
 * claim:       /state describes the environment's state.
 * reference:   the route declares `State` as its response_model, and FastAPI
 *              serialises through the DECLARED model, so every field the base
 *              class did not declare is dropped — including the ones the
 *              environment's own State subclass exists to carry.
 * observed:    {"episode_id":null,"step_count":0} from an environment whose
 *              state object also holds `total`, against the WebSocket's
 *              {"episode_id":"ep-fixed","step_count":2,"total":6}.
 * honoured-by: oe__encode_state_http, called one line below, against
 *              oe__encode_state_ws in src/server/session.c. Together with the
 *              hardcoded base-State schema at GET /schema this is why a
 *              non-Python client can drive an arbitrary environment's actions
 *              and observations but not read its state.
 *
 * CONF-10: a flat object carrying at least `episode_id` (string or null) and
 * `step_count` (a non-negative integer). Here it carries exactly those two,
 * which is the wart above and is also the whole of the requirement. */
static oe_err do_state(const oe_env *env, oe_arena *a, oe_http_res *res)
{
    oe_json *state = oe_json_obj(a);
    oe_buf  *body  = oe_buf_new(a);
    void    *self  = NULL;
    oe_jw    w;
    oe_err   e;

    if (state == NULL || body == NULL) {
        return OE_ENOMEM;
    }
    e = with_env(env, a, &self);
    if (e != OE_OK) {
        return e;
    }
    if (env->state != NULL) {
        e = env->state(self, state);
        if (e != OE_OK) {
            without_env(env, self);
            return e;
        }
    }
    without_env(env, self);

    oe__encode_begin_http(&w, body);
    oe__encode_state_http(&w, state);
    /* Composed by the environment's `state`, so the same rule applies. */
    e = oe__srv_our_fault(oe_jw_finish(&w));
    if (e != OE_OK) {
        return e;
    }
    oe_http_res_json(res, 200, oe_buf_str(body));
    return OE_OK;
}

/* --- the three rows -------------------------------------------------------- */

oe_err oe__srv_stateless_route(const oe_env *env, const oe_route *row,
                               const oe_http_req *req, oe_arena *a,
                               oe_http_res *res)
{
    oe_str content_type = oe_str_empty();

    if (env == NULL || row == NULL || req == NULL || a == NULL || res == NULL) {
        return OE_EUSAGE;
    }
    /* WART-18 lives in src/proto/decode.c and this line is what feeds it: the
     * Content-Type decides whether the bytes in the body count as a body at
     * all, so an absent header is a value the decoder must be given rather than
     * a case it must guess. */
    (void) oe_http_header_get(req, OE_STR("content-type"), &content_type);

    switch (row->id) {
    case OE_ROUTE_RESET:
        return do_reset(env, req->body, content_type, a, res);
    case OE_ROUTE_STEP:
        return do_step(env, req->body, content_type, a, res);
    case OE_ROUTE_STATE:
        return do_state(env, a, res);

    /* Every other row belongs to another file. Listing them is what
     * -Wswitch-enum buys: a seventeenth route cannot be added to the table
     * without every dispatcher in the program being made to say where it
     * goes. */
    case OE_ROUTE_NONE:
    case OE_ROUTE_OPENAPI:
    case OE_ROUTE_LIST_ENVIRONMENTS:
    case OE_ROUTE_SPLITS:
    case OE_ROUTE_TASKS:
    case OE_ROUTE_NUM_TASKS:
    case OE_ROUTE_TASK:
    case OE_ROUTE_TASK_RANGE:
    case OE_ROUTE_WS_MCP:
    case OE_ROUTE_METADATA:
    case OE_ROUTE_HEALTH:
    case OE_ROUTE_SCHEMA:
    case OE_ROUTE_MCP:
    case OE_ROUTE_WS:
        break;
    }
    return OE_EUSAGE;
}
