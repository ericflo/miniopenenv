/* session.c — READ:10 — one connection is one session is one environment instance.
 * The stateful half of the protocol; see src/server/README.md.
 *
 * WHERE THE INTERESTING PART IS. `oe_session_frame` is the whole of it, and it
 * is four screens long because it is the protocol: decode, dispatch on one of
 * five message types, call the environment, encode one frame. Everything above
 * it is the two ways a session can fail to exist, and everything below it is the
 * one helper that turns an environment's answer into an observation frame.
 *
 * THIS FILE MAKES NO SYSCALL. It is in src/server/ because it holds state that
 * outlives a message, which src/proto/ is not allowed to; it touches no socket,
 * no clock and no allocator, so tests/t_replay.c drives every WebSocket case in
 * the captured corpus through it with no network at all.
 *
 * WHAT IS DELIBERATELY ABSENT: an episode state machine. `step` before `reset`
 * is legal, `step` after `done` is legal, two `reset`s in a row are legal. The
 * reference tracks no episode phase, so neither does this — inventing one would
 * reject traffic a conforming server accepts, and corpus case 51 is exactly
 * that traffic.
 */

#include "openenv/embed.h"
#include "proto/decode.h"
#include "proto/encode.h"
#include "proto/errors.h"
#include "proto/jsonrpc.h"
#include "proto/schema.h"
#include "proto/tool.h"
#include "proto/types.h"
#include "proto/validate.h"
#include "server/handlers.h"
#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/err.h"
#include "wire/json.h"
#include "wire/json_write.h"
#include "wire/str.h"

#include <string.h>

/* One session, and there is not much to it: the protocol's whole notion of
 * per-connection state is "the environment instance this socket is talking to".
 * No episode counter, no phase, no last-message-type, no deadline — a field for
 * any of those would be a field the protocol does not have.
 *
 * CONF-15: this pointer, held across frames, is the whole of "maintain
 * per-connection session state". Two `step`s on one connection see accumulated
 * state because they see the same `self`, and no `reset` is required first.
 *
 * GAP-01: whether `reset` must precede `step`.
 * unspecified: no document says. The reference has no phase to check and no
 *              place to check it, so the question was never asked upstream.
 * we chose:    it must not. A `step` on a fresh connection runs against the
 *              zeroed state block and answers with an observation, which is
 *              what corpus case 59 records the reference doing and what the
 *              side-by-side probe in docs/evidence/OBSERVED-WIRE.md shows the
 *              two servers doing byte for byte.
 * a different implementer might: refuse a `step` before a `reset` with
 *              VALIDATION_ERROR, and would then reject traffic a conforming
 *              server accepts — including traffic in the captured corpus.
 *
 * GAP-02: whether `done: true` fences further steps.
 * unspecified: `done` is a field on an observation and there is nothing else
 *              in the protocol that reads it. No frame ends an episode, and
 *              there is no episode object for one to end.
 * we chose:    it fences nothing. An environment that keeps mutating after it
 *              said `done` keeps being stepped, which is the reference's
 *              behaviour: two further steps past `done:true` reach `total` 4
 *              and 5 with `done` still true, on the reference and on this
 *              server identically. docs/evidence/OBSERVED-WIRE.md has both
 *              transcripts.
 * a different implementer might: refuse a `step` after `done` until a `reset`
 *              arrives. Nothing on the wire would distinguish that server from
 *              this one until a client did it, at which point the two behave
 *              differently with no way for the client to have known. */
struct oe_session {
    const oe_env *env;

    /* `state_size` bytes, zeroed, out of the session arena. It is the `self`
     * pointer every callback receives, and the environment never allocates or
     * frees it — which is what makes N concurrent sessions cost an environment
     * author no thought at all. NULL when the environment declared no state. */
    void *self;

    /* True once oe_session_free has run `fini`. A frame after that is a bug in
     * the caller rather than a message from a peer, so it is OE_EUSAGE and not
     * an error frame. */
    bool finished;
};

/* =============================================================================
 * PART 1 — OPENING, AND THE TWO FRAMES THAT ANSWER NOTHING
 * ========================================================================== */

/* Compose one terminal greeting into `greeting` and say so. Both callers are
 * refusals, and both leave *out NULL, so a caller that forgets to check the
 * session pointer still has a frame to send and a socket to close. */
static oe_err refuse_open(oe_buf *greeting, bool *should_close,
                          const oe_wserr_frame *f)
{
    oe_jw w;

    *should_close = true;
    oe__encode_begin_ws(&w, greeting);
    oe__error_write_frame(&w, f);
    return oe_jw_finish(&w);
}

oe_err oe_session_open(const oe_env *env, int active, int max,
                       oe_arena *session_arena, oe_session **out,
                       oe_buf *greeting, bool *should_close)
{
    oe_wserr_frame f;
    oe_session    *s;

    if (env == NULL || session_arena == NULL || out == NULL || greeting == NULL
        || should_close == NULL) {
        return OE_EUSAGE;
    }
    *out          = NULL;
    *should_close = false;
    memset(&f, 0, sizeof f);

    /* WART-10: the upgrade is ACCEPTED and then refused.
     * claim:       a server that cannot serve a connection declines the
     *              handshake, which is what HTTP status codes are for.
     * reference:   the WebSocket handler calls websocket.accept() before it
     *              consults the session table, so the capacity test happens
     *              after the peer is already speaking RFC 6455.
     * observed:    HTTP/1.1 101 Switching Protocols, then one text frame
     *              {"type":"error","data":{"message":"Server at capacity: 8/8
     *              sessions active. Cannot accept new connections.","code":
     *              "CAPACITY_REACHED","active_sessions":8,"max_sessions":8}},
     *              then close.
     * honoured-by: this function existing at all. A design with only
     *              oe_session_frame could not emit a frame that answers no
     *              client message.
     *
     * CONF-17: capacity is reported in a frame, not in the handshake. */
    if (max > 0 && active >= max) {
        f.code            = OE_WSERR_CAPACITY_REACHED;
        f.active_sessions = active;
        f.max_sessions    = max;
        return refuse_open(greeting, should_close, &f);
    }

    /* POLICY: what "the factory failed" means in C.
     * The reference's factory is a Python callable that can raise for any
     * reason. Ours is an allocation and an optional `init` callback, so those
     * are the two things that can fail, and both are the same fact to a peer:
     * this server could not construct the environment you connected to. The
     * name in the message is the environment's own, which is what the reference
     * interpolates too. */
    s = oe_arena_alloc_zero(session_arena, sizeof *s);
    if (s != NULL && env->state_size > 0) {
        s->self = oe_arena_alloc_zero(session_arena, env->state_size);
    }
    if (s == NULL || (env->state_size > 0 && s->self == NULL)
        || (env->init != NULL && env->init(s->self) != OE_OK)) {
        f.code   = OE_WSERR_FACTORY_ERROR;
        f.detail = (env->name != NULL) ? oe_str_cstr(env->name)
                                       : oe_str_empty();
        return refuse_open(greeting, should_close, &f);
    }

    s->env = env;
    *out   = s;
    return OE_OK;
}

void oe_session_free(oe_session *s)
{
    if (s == NULL || s->finished) {
        return;
    }
    s->finished = true;
    if (s->env->fini != NULL) {
        s->env->fini(s->self);
    }
}

/* =============================================================================
 * PART 2 — ONE FRAME
 *
 * The dispatch below is in the order the reference asks its questions, and the
 * order is observable: decode.c answers "is this JSON / is it an object / which
 * type is it / is the envelope legal", in that sequence, before this file sees
 * anything. What is left here is the five arms and the environment call.
 * ========================================================================== */

/* Every refusal in this file is one of these: fill in the frame the peer is
 * owed, report whether the socket survives it, and write it.
 *
 * The four recoverable codes leave the connection open, which is the single
 * most useful thing to know about OpenEnv's error model: a validation failure
 * is a bad MESSAGE, not a bad session, and a client may simply send another. */
static oe_err write_error(oe_buf *out, bool *should_close,
                          const oe_wserr_frame *f)
{
    oe_jw w;

    *should_close = oe_wserr_terminal(f->code);
    oe__encode_begin_ws(&w, out);
    oe__error_write_frame(&w, f);
    return oe_jw_finish(&w);
}

/* An environment callback returned non-OK. `last_error` goes on the wire
 * verbatim as the message, which is why the callbacks return oe_err at all: a
 * void-returning step() would make EXECUTION_ERROR unreachable and leave a whole
 * branch of the protocol untestable.
 *
 * oe__wserr_of decides recoverability: OE_EENV is EXECUTION_ERROR and the
 * session continues; an exhausted arena or a bug of ours is SESSION_ERROR and
 * it does not. */
static oe_err write_env_failure(const oe_env *env, oe_err e, oe_buf *out,
                                bool *should_close)
{
    oe_wserr_frame f;

    memset(&f, 0, sizeof f);
    f.code   = oe__wserr_of(e);
    f.detail = (env->last_error != NULL) ? oe_str_cstr(env->last_error)
                                         : oe_str_empty();
    return write_error(out, should_close, &f);
}

/* Prepare the envelope an environment writes into, so that
 * `oe_obj_set_int(out->fields, "total", n)` is safe on the first line of every
 * callback anybody ever writes. Both objects are pre-created and neither is
 * ever NULL: an author's code has no null checks in it because there is nothing
 * for one to protect against. */
static bool obs_init(oe_obs *obs, oe_arena *a)
{
    memset(obs, 0, sizeof *obs);
    obs->fields   = oe_json_obj(a);
    obs->metadata = oe_json_obj(a);
    return obs->fields != NULL && obs->metadata != NULL;
}

/* `{"type":"observation","data":{ ...the four-key envelope... }}`, in the
 * WebSocket encoding — raw `reward`, and `metadata` omitted when empty. The
 * HTTP mirror of this call is in http_stateless.c and reaches for the OTHER
 * encoder; the divergence table is the comment between them in
 * src/proto/encode.c. */
static oe_err write_observation(oe_buf *out, const oe_obs *obs)
{
    oe_jw w;

    oe__encode_begin_ws(&w, out);
    oe__encode_frame_open(&w, OE_RES_OBSERVATION);
    oe__encode_obs_ws(&w, obs);
    oe__encode_frame_close(&w);
    return oe_jw_finish(&w);
}

/* --- the five arms -------------------------------------------------------- */

/* WART-08: a reset over the WebSocket is not validated.
 * claim:       one protocol, one set of rules for the arguments of a call.
 * reference:   the WebSocket handler forwards `message.data` as reset()
 *              keyword arguments; the `seed >= 0` bound lives on FastAPI's
 *              ResetRequest, and no ResetRequest exists on this path.
 * observed:    corpus 52 sends {"type":"reset","data":{"seed":-1}} and gets an
 *              observation frame; the same value over POST /reset is corpus
 *              17's 422 `greater_than_equal`.
 * honoured-by: this function, which hands `data` to the environment untouched.
 *              The HTTP twin is oe__decode_reset_http, which checks both. */
static oe_err do_reset(oe_session *s, const oe_json *data, oe_arena *a,
                       oe_buf *out, bool *should_close)
{
    oe_obs  obs;
    oe_err  e;

    /* A missing callback is a mistake in the environment's own declaration, not
     * a message from a peer — but the peer is still owed a frame, and
     * oe__wserr_of turns OE_EUSAGE into a terminal SESSION_ERROR. A server that
     * simply dropped the connection here would leave a client retrying into
     * silence. */
    if (s->env->reset == NULL) {
        return write_env_failure(s->env, OE_EUSAGE, out, should_close);
    }
    if (!obs_init(&obs, a)) {
        return OE_ENOMEM;
    }
    /* An absent or null `data` is an empty params object, because the field is
     * declared Optional with a default: `{"type":"reset"}` and
     * `{"type":"reset","data":{}}` are the same message (corpus case 50). */
    if (!oe_json_is_obj(data)) {
        data = oe_json_obj(a);
    }
    e = s->env->reset(s->self, data, &obs);
    if (e != OE_OK) {
        return write_env_failure(s->env, e, out, should_close);
    }
    return write_observation(out, &obs);
}

/* --- the two tool actions, which are steps and are not `step` --------------
 *
 * `{"type":"list_tools"}` and `{"type":"call_tool",…}` arrive inside an
 * ordinary `{"type":"step"}` frame and are answered with an ordinary
 * observation frame. Nothing about the envelope changes; what changes is that
 * `s->env->step` is never called, because the tool table exists precisely so
 * that an environment does not have to dispatch its own tools.
 *
 * THIS IS THE TRAINER DOOR, SO `stepwise` IS TRUE AND `reward`/`done` ARE READ.
 * The same table through `{"type":"mcp"}` on this same socket answers a bare
 * JSON-RPC result with nowhere to put either — MCP-STORY §2.6 is eleven frames on
 * one WebSocket showing exactly that, and src/server/mcp.c is the other half. */

/* `{"type":"observation","data":{"observation":{"metadata":{},"tools":[…]},
 *   "reward":null,"done":false}}` — corpus case 74 frame 2.
 *
 * DIVERGENCE: DISCOVERY DOES NOT ADVANCE ANYTHING. In the reference `step
 * list_tools` moved `step_count` 0->1, because its list arrives through the
 * environment's own `step()`. Ours is a pure function of the const table and
 * calls no environment code at all, so a trainer that counts steps sees one
 * fewer per discovery call. The alternative is routing discovery through
 * `env->step`, which would require every environment to know that tools exist —
 * the exact coupling the table removes — and `mcp_types.py:10-13` says
 * discovery "does NOT require reset() first", so counting it was arguably the
 * reference contradicting itself. */
static oe_err do_list_tools(oe_session *s, oe_arena *a, oe_buf *out)
{
    oe_schema_fault fault;
    oe_jw           w;
    oe_err          e;

    oe__encode_begin_ws(&w, out);
    oe__encode_frame_open(&w, OE_RES_OBSERVATION);
    e = oe__encode_tools_ws(&w, s->env, a, &fault);
    if (e != OE_OK) {
        /* A fault in the environment's own tool table. src/server/serve.c
         * writes every tool schema once at boot and refuses to bind on one, so
         * a server that started cannot reach this line; an embedder that
         * skipped that check gets a discarded frame and a closed socket, which
         * is what the non-OK return of oe_session_frame means.
         *
         * NOT wrapped in oe__srv_our_fault, and the asymmetry with the HTTP
         * twin of this function is deliberate: over there the code picks a
         * STATUS, so blaming the peer's body for the author's table is a real
         * defect. Here every non-OK ends in the same 1011 close and the code
         * reaches only a log line, where the more specific one is worth more.
         * write_observation above takes the same view of the same question. */
        return e;
    }
    oe__encode_frame_close(&w);
    return oe_jw_finish(&w);
}

/* `{"type":"observation","data":{"observation":{"metadata":{},"tool_name":…,
 *   "result":…,"error":…},"reward":…,"done":…}}` — corpus case 74 frames 3
 * (the value diverges) and 4 (byte for byte).
 *
 * The argument path is GAP-21, stated in full at the same line in
 * src/server/mcp.c. On THIS trainer door the handler receives `act->arguments`
 * as the peer sent it, NULL and all, and nothing between the socket and the
 * author's function looks at the schema this environment publishes — so an
 * undeclared argument runs the handler here where the reference's pydantic model
 * answers `invalid_args`. The AGENT door does now refuse a non-mapping or
 * undeclared `arguments` (mcp.c), which is the one place the two doors decide
 * differently; item 8(b) scoped that gate to the agent door, where the
 * reference's `**arguments` evidence is, and left this one as GAP-21 names it. */
static oe_err do_call_tool(oe_session *s, const oe_tool_action *act,
                           oe_arena *a, oe_buf *out, bool *should_close)
{
    const oe_tool *tool = oe__tool_find(s->env->tools, act->tool_name);
    oe_tool_out    tout;
    oe_tool_msg    msg;
    oe_jw          w;

    /* true: the trainer door. This is the bool an author can print, and the
     * only place in the program that sets it to true. */
    if (!oe__tool_out_init(&tout, a, true)) {
        return OE_ENOMEM;
    }

    if (tool == NULL) {
        /* No handler ran, and the framework — not an environment — is what
         * says so. The sentence is composed in src/proto/tool.c because it is a
         * captured byte, quoting rules and all. */
        oe_tool_fail(&tout, OE_TOOLERR_NOT_FOUND,
                     oe__tool_unknown_message(&msg, act->tool_name));
    } else if (tool->call == NULL) {
        /* A declared tool with no function is a mistake in the environment's
         * own declaration rather than a message from a peer — the same class as
         * a missing `step` two functions up, and answered the same way. */
        return write_env_failure(s->env, OE_EUSAGE, out, should_close);
    } else if (tool->call(s->self, act->arguments, &tout) != OE_OK
               && tout.error == OE_TOOLERR_NONE) {
        /* A handler that failed without saying anything still failed, and the
         * observation has one field for the fact and one for the sentence. The
         * word is the framework's guess and the sentence stays empty, because
         * inventing prose on an author's behalf is how a diagnostic becomes a
         * lie. A handler that calls oe_tool_fail chooses both. */
        oe_tool_fail(&tout, OE_TOOLERR_EXECUTION, NULL);
    }

    oe__encode_begin_ws(&w, out);
    oe__encode_frame_open(&w, OE_RES_OBSERVATION);
    oe__encode_call_tool_ws(&w, act->tool_name, &tout);
    oe__encode_frame_close(&w);
    return oe_jw_finish(&w);
}

/* The action arrives BARE here — `data` IS the action — where HTTP wraps the
 * same object under an "action" key. WART-16 is at the line in each decoder
 * that reads it; this one is downstream of both and sees only the object.
 *
 * The validated object, not the peer's, goes to the environment: corpus case 25
 * sends `{"amount":"42"}` and the counter reaches 42, so the string really does
 * become an integer before step() sees it. */
static oe_err do_step(oe_session *s, const oe_json *action, oe_arena *a,
                      oe_buf *out, bool *should_close)
{
    const oe_json *validated = NULL;
    oe_tool_action act;
    oe_wserr_frame f;
    oe_diag        d;
    oe_obs         obs;
    oe_err         e;

    /* THE SNIFF COMES BEFORE THE VALIDATOR, and it is the whole of GAP-22 on
     * this door: an environment with `tools == NULL` never gets here with
     * anything but OE_TOOL_ACTION_NONE, so its bytes are unchanged, and one
     * with a table spends two values of `type` on the two tool actions.
     * Neither tool action is validated against `action_fields` — they are not
     * this environment's action, they are the protocol's — but the sniff DOES
     * check each against its own FIXED FIELD SET (GAP-22(b)), so a tool shape
     * with a forbidden key is OE_TOOL_ACTION_INVALID and the `d` it filled is
     * this frame's VALIDATION_ERROR. `d` is inited here, once, for the sniff and
     * the validator both: a NONE verdict leaves it empty for the validator. */
    oe__diag_init(&d, OE_ERRS_PYDANTIC);
    switch (oe__decode_tool_action(s->env, action, &d, &act)) {
    case OE_TOOL_ACTION_LIST:
        return do_list_tools(s, a, out);
    case OE_TOOL_ACTION_CALL:
        return do_call_tool(s, &act, a, out, should_close);
    case OE_TOOL_ACTION_INVALID:
        memset(&f, 0, sizeof f);
        f.code   = OE_WSERR_VALIDATION_ERROR;
        f.errors = &d;
        return write_error(out, should_close, &f);
    case OE_TOOL_ACTION_NONE:
        break;
    }

    e = oe__validate_action(a, action, s->env->action_fields, &d, &validated);
    if (e == OE_EVALID) {
        memset(&f, 0, sizeof f);
        f.code   = OE_WSERR_VALIDATION_ERROR;
        f.errors = &d;
        return write_error(out, should_close, &f);
    }
    if (e != OE_OK) {
        return e;
    }
    if (s->env->step == NULL) {
        return write_env_failure(s->env, OE_EUSAGE, out, should_close);
    }
    if (!obs_init(&obs, a)) {
        return OE_ENOMEM;
    }
    e = s->env->step(s->self, validated, &obs);
    if (e != OE_OK) {
        return write_env_failure(s->env, e, out, should_close);
    }
    return write_observation(out, &obs);
}

/* WART-05: this transport shows the WHOLE state and GET /state shows two keys.
 * claim:       one state object, one rendering of it.
 * reference:   the WebSocket handler calls model_dump() on the environment's
 *              State subclass, while the HTTP route declares `State` as its
 *              response model and FastAPI drops every field the base class did
 *              not declare.
 * observed:    WS   {"type":"state","data":{"episode_id":"ep-fixed",
 *                    "step_count":2,"total":6}}
 *              HTTP {"episode_id":null,"step_count":0}
 * honoured-by: this call to oe__encode_state_ws against the
 *              oe__encode_state_http one screen away in http_stateless.c. Six
 *              lines of difference, and it is why the README can say: can a
 *              non-Python client drive an arbitrary environment? Yes for
 *              actions and observations, no for state. */
static oe_err do_state(oe_session *s, oe_arena *a, oe_buf *out,
                       bool *should_close)
{
    oe_json *state = oe_json_obj(a);
    oe_jw    w;
    oe_err   e;

    if (state == NULL) {
        return OE_ENOMEM;
    }
    if (s->env->state != NULL) {
        e = s->env->state(s->self, state);
        if (e != OE_OK) {
            return write_env_failure(s->env, e, out, should_close);
        }
    }
    /* An environment with no state callback still answers: `episode_id` and
     * `step_count` are the base State's fields, not the environment's, and the
     * encoder emits their declared defaults. */
    oe__encode_begin_ws(&w, out);
    oe__encode_frame_open(&w, OE_RES_STATE);
    oe__encode_state_ws(&w, state);
    oe__encode_frame_close(&w);
    return oe_jw_finish(&w);
}

oe_err oe_session_frame(oe_session *s, const char *in_json, size_t in_len,
                        oe_buf *out, bool *should_close)
{
    oe_ws_decoded dec;
    oe_arena     *a;

    if (s == NULL || out == NULL || should_close == NULL || s->finished
        || (in_json == NULL && in_len > 0)) {
        return OE_EUSAGE;
    }
    *should_close = false;

    /* The message arena is the one behind the caller's buffer, and that is the
     * whole of this function's memory model: the parse tree, the validated
     * action, the observation and the reply all come out of it, and the caller
     * resets it between frames. Nothing here outlives the frame it belongs to
     * except the environment's own state block, which lives in the other
     * arena. */
    a = out->a;
    if (a == NULL) {
        return OE_EUSAGE;
    }

    if (!oe__decode_ws(a, oe_str_of(in_json, in_len), &dec)) {
        return write_error(out, should_close, &dec.err);
    }

    switch (dec.msg.kind) {
    case OE_MSG_RESET:
        return do_reset(s, dec.msg.data, a, out, should_close);

    case OE_MSG_STEP:
        return do_step(s, dec.msg.data, a, out, should_close);

    case OE_MSG_STATE:
        return do_state(s, a, out, should_close);

    case OE_MSG_CLOSE:
        /* CONF-18: a close message is answered with silence, not a frame.
         *
         * WART-11: nothing is sent back, and the reference client does not wait
         * for anything.
         * claim:       a request gets a response; that is what lock-step means.
         * reference:   the WebSocket handler breaks out of its receive loop on
         *              `close` without writing, then closes with code 1000.
         * observed:    corpus case 48's last exchange sends {"type":"close"}
         *              and receives only the close frame, payload 0x03E8.
         * honoured-by: this arm, which appends nothing at all. An
         *              acknowledgement here would desynchronise a client that
         *              is no longer reading — and one dependency-free server in
         *              the reference tree does send one, which is how we know
         *              clients do not read it. */
        *should_close = true;
        return OE_OK;

    case OE_MSG_MCP:
        /* The same dispatcher POST /mcp and WS /mcp use, in the framing that
         * wraps its answer in this transport's envelope and encodes it compact.
         * Corpus cases 67 and 68 are the identical JSON-RPC value on two wires,
         * differing in exactly the spaces.
         *
         * `s->self` IS THE INTERESTING ARGUMENT, AND IT IS THE ONE SOCKET WHERE
         * BOTH DOORS MEET. A tool called through this envelope runs against the
         * very same state block the `step`s above have been mutating — and
         * answers a bare JSON-RPC result, with no reward and no `done`, and
         * advances nothing this session counts. That is the dual API boundary
         * in one line, and MCP-STORY §2.6 is the eleven frames that measured it. */
        return oe__srv_mcp_value(s->env, s->self, dec.msg.data,
                                 OE_RPC_FRAMING_WS_ENVELOPE, a, out);

    case OE_MSG_UNKNOWN:
        /* Not reachable: decode.c refuses an unknown type three steps earlier
         * and never returns one. The arm exists because -Wswitch-enum makes it
         * exist, and it answers with the same code that decoder would have. */
        return OE_EUSAGE;
    }
    return OE_EUSAGE; /* not reachable through the enum */
}
