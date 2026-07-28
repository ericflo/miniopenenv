/* =============================================================================
 * encode.c — READ:7 — the two encoders, and the diff between them.
 *
 * WHAT THIS IS      The whole server-to-client direction of OpenEnv, in one
 *                   file, because the interesting thing about it is a
 *                   comparison and a comparison you have to navigate between
 *                   files to see is not a comparison.
 * WHAT THIS IS NOT  Shared code with two flags. oe__encode_obs_http and
 *                   oe__encode_obs_ws share no body on purpose: every attempt
 *                   to merge them produces one function carrying
 *                   coerce_reward / always_emit_metadata / truncate_state, and
 *                   at that point the reader has to run the function in their
 *                   head to find out what a transport does.
 * READ THIS AFTER   src/proto/types.h, then src/proto/encode.h.
 * KEY FACT          Read this file top to bottom and do not skip the block
 *                   comment in the middle. It is the divergence table, it sits
 *                   between the two functions it describes, and crossing it is
 *                   the only way to get from one to the other. That is the
 *                   design, not a formatting accident.
 * EVIDENCE          docs/evidence/REFERENCE-NOTES.md sections 3.3, 3.5, 3.10;
 *                   the corrections appendix of docs/evidence/OBSERVED-WIRE.md;
 *                   corpus cases 3, 12, 18, 48 and 65.
 *
 * The file is in six parts: what the two encoders agree about, the HTTP
 * encoder, THE TABLE, the WebSocket encoder, the two state encoders with the
 * frame envelope after them, and the two tool observations — which are two more
 * pairs, obeying the same two rows of the same table.
 * ========================================================================== */

#include "proto/encode.h"

#include "openenv/openenv.h"
#include "proto/schema.h"
#include "proto/tool.h"
#include "proto/types.h"
#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/err.h"
#include "wire/json.h"
#include "wire/json_write.h"
#include "wire/str.h"

#include <stdbool.h>
#include <stddef.h>

/* =============================================================================
 * PART 1 — what the two transports agree about
 *
 * Three things, and it is worth naming them before the disagreements so that
 * the disagreements look as small as they are:
 *
 *   - the four keys, and their order: observation, reward, done, metadata;
 *   - what is INSIDE `observation`: the environment's own fields, with the
 *     protocol's `metadata` in front of them and the protocol's `reward` and
 *     `done` removed;
 *   - that `metadata` is written twice when it has a member — nested and
 *     hoisted — because it is one value on one object and the reference emits
 *     it from two places.
 *
 * GAP-03: the order of the four keys.
 * unspecified: nothing in the reference states that object key order is
 *              contractual. It falls out of pydantic's declaration order, and
 *              a JSON object is an unordered collection in RFC 8259 section 4.
 * we chose:    insertion order, everywhere, in both the tree and the writer —
 *              which reproduces the captured bytes exactly and is the only
 *              choice under which a byte-for-byte replay is meaningful at all.
 * a different implementer might: sort keys, or emit them in table order, and
 *              no client would break — but every fixture in
 *              tests/fixtures/reference-corpus.json would stop matching, so
 *              the replay could no longer be a byte diff.
 * ========================================================================== */

/* Python truthiness, spelled out because C has no falsy dict. An empty object
 * is falsy, and every place the reference writes `if metadata:` is a place this
 * program has to ask "has at least one member". oe_json_len answers 0 for NULL
 * and for a scalar, so a missing metadata and an empty one are the same fact
 * here, which is what the reference's `Optional[dict] = {}` default makes them.
 *
 * WART-02: the metadata object reaches the wire twice in one body.
 * claim:       a value that a model holds once is encoded once.
 * reference:   the nested copy is the base Observation's own `metadata` field,
 *              dumped alongside the subclass's fields; the hoisted copy is
 *              attached separately by serialization.py:173 under `if
 *              metadata:`. One Python attribute, two writers, neither aware of
 *              the other.
 * observed:    POST /step -> {"observation":{"metadata":{"steps":1},"total":2,
 *              "last_note":"hi"},"reward":2.0,"done":false,
 *              "metadata":{"steps":1}} (corpus case 18), and the same
 *              duplication inside the WebSocket envelope (corpus case 56,
 *              frame 2).
 * honoured-by: write_observation_member below, which always writes the nested
 *              copy, and the two hoisted branches, which both consult this
 *              predicate. A client may read either; MUST 8.B.14 says so.
 *
 * GAP-04: whether an environment can tell "no metadata" from "empty metadata".
 * unspecified: the reference declares `metadata: Optional[dict] = {}` and then
 *              tests it for truth, which collapses None and {} into one case
 *              before either reaches an encoder. Nothing states whether that
 *              collapse is protocol or an artefact of one `if`.
 * we chose:    the same collapse. oe_json_len answers 0 for a NULL pointer and
 *              for an empty object, so oe_obs.metadata has no third state and
 *              an author cannot accidentally create one.
 * a different implementer might: keep them distinct and emit `"metadata":{}`
 *              on HTTP for an explicitly empty object while reserving
 *              `"metadata":null` for an absent one. No captured exchange
 *              distinguishes the two, so nothing would catch it. */
static bool metadata_is_truthy(const oe_json *metadata)
{
    return oe_json_len(metadata) > 0;
}

/* The metadata object itself, or `{}` for an environment that wrote none. Never
 * `null`: inside `observation`, the nested copy is always an object. */
static void write_metadata_object(oe_jw *w, const oe_json *metadata)
{
    if (metadata == NULL) {
        oe_jw_obj_open(w);
        oe_jw_obj_close(w);
        return;
    }
    oe_jw_json(w, metadata);
}

/* The three names an environment's own fields can never put inside
 * `observation`.
 *
 * `reward` and `done` are the reference's own exclusion list: the nested dump
 * is taken with exclude={"reward","done"}, which is what "hoisted" means
 * concretely. The two keys are not copied UP to the top level, they are MOVED
 * there, and a client reading payload.observation.done finds nothing at all —
 * which is why the client contract says to read them from the top level, and
 * why two shipped upstream environments get it wrong. `metadata` joins the
 * exclusion list here for a different reason: it
 * is a single attribute on a single Python object, so it cannot appear twice
 * inside one dump, and we write it ourselves from oe_obs.metadata one line
 * earlier. */
static bool is_hoisted_key(oe_str key)
{
    return oe_str_eq(key, OE_STR(OE_K_REWARD))
        || oe_str_eq(key, OE_STR(OE_K_DONE))
        || oe_str_eq(key, OE_STR(OE_K_METADATA));
}

/* `"observation":{"metadata":{...},<the environment's fields>}`.
 *
 * The nested `metadata` leads because in the reference it is declared on the
 * base Observation and the environment's fields are declared on the subclass,
 * and a pydantic dump is in declaration order with the base class first. Corpus
 * case 12: {"metadata":{},"total":0,"last_note":"reset"}. */
static void write_observation_member(oe_jw *w, const oe_obs *obs)
{
    size_t n = oe_json_len(obs->fields);
    size_t i;

    oe_jw_key(w, OE_STR(OE_K_OBSERVATION));
    oe_jw_obj_open(w);

    oe_jw_key(w, OE_STR(OE_K_METADATA));
    write_metadata_object(w, obs->metadata);

    for (i = 0; i < n; i++) {
        oe_str key;

        if (!oe_json_key_at(obs->fields, i, &key)) {
            continue;
        }
        if (is_hoisted_key(key)) {
            continue;
        }
        oe_jw_key(w, key);
        oe_jw_json(w, oe_json_at(obs->fields, i));
    }

    oe_jw_obj_close(w);
}

/* --- opening a writer, which is already a per-transport decision ----------- */

void oe__encode_begin_http(oe_jw *w, oe_buf *out)
{
    oe_jw_init(w, out, OE_JSON_COMPACT);
}

void oe__encode_begin_ws(oe_jw *w, oe_buf *out)
{
    oe_jw_init(w, out, OE_JSON_COMPACT_LEAN_EXP);
}

/* =============================================================================
 * PART 2 — the HTTP encoder
 *
 * The answer to POST /reset and POST /step. Compare it with the function three
 * screens down; the table between them says what to compare.
 * ========================================================================== */

/* WART-03: the reward is coerced to a float on its way out over HTTP.
 * claim:       an encoder is a function of the value, so one value has one
 *              encoding.
 * reference:   StepResponse.reward is Optional[float] (types.py:162) while
 *              Observation.reward is bool | int | float | None (types.py:82),
 *              so the response model re-types the field the environment set.
 * observed:    an environment returning True yields "reward":1.0 and one
 *              returning 3 yields "reward":3.0
 *              (docs/evidence/REFERENCE-NOTES.md section 3.3, [probed]).
 * honoured-by: this function, which reaches for oe_jw_real in three of four
 *              arms, against oe__encode_obs_ws, which reaches for a different
 *              writer in each.
 *
 * The coercion is float(), not a cast: True becomes 1.0 and not 1. And None is
 * not coerced at all, because Optional[float] admits it — so `null` survives on
 * both transports and is the one arm where nothing happens. */
static void write_reward_http(oe_jw *w, oe_reward reward)
{
    switch (reward.tag) {
    case OE_R_NULL:
        oe_jw_null(w);
        break;
    case OE_R_BOOL:
        oe_jw_real(w, reward.as.b ? 1.0 : 0.0);
        break;
    case OE_R_INT:
        oe_jw_real(w, (double) reward.as.i);
        break;
    case OE_R_REAL:
        oe_jw_real(w, reward.as.d);
        break;
    }
}

void oe__encode_obs_http(oe_jw *w, const oe_obs *obs)
{
    if (obs == NULL) {
        return; /* nothing written; oe_jw_finish reports OE_EUSAGE */
    }

    oe_jw_obj_open(w);

    write_observation_member(w, obs);

    oe_jw_key(w, OE_STR(OE_K_REWARD));
    write_reward_http(w, obs->reward);

    oe_jw_key(w, OE_STR(OE_K_DONE));
    oe_jw_bool(w, obs->done);

    /* WART-04: the key is always here, and its value is null when the metadata
     * is empty.
     * claim:       an empty collection and an absent one encode the same way on
     *              both transports.
     * reference:   ResetResponse and StepResponse dump all four of their fields
     *              unconditionally, so the key exists even when there is
     *              nothing in it; the WebSocket path attaches it only
     *              `if metadata:` (serialization.py:173).
     * observed:    HTTP {"observation":{"metadata":{},...},"reward":null,
     *                    "done":false,"metadata":null}    (corpus case 12)
     *              WS   {"observation":{"metadata":{},...},"reward":null,
     *                    "done":false}                    (corpus case 48/1)
     * honoured-by: this branch and its absence in oe__encode_obs_ws.
     *
     * And `null` rather than `{}`, because the same `if metadata:` runs on
     * this path too: an empty dict is never handed to the response model, so
     * the model dumps its own declared default, which is None. */
    oe_jw_key(w, OE_STR(OE_K_METADATA));
    if (metadata_is_truthy(obs->metadata)) {
        oe_jw_json(w, obs->metadata);
    } else {
        oe_jw_null(w);
    }

    oe_jw_obj_close(w);
}

/* =============================================================================
 *
 *                        T H E   D I V E R G E N C E
 *
 * You have just read the HTTP encoder. Below this comment is the WebSocket
 * encoder. They take the same oe_obs and they do not produce the same bytes.
 *
 * This is not a bug being reproduced grudgingly and it is not an accident of
 * our design: it is what the reference server does, it is observable with one
 * environment and two requests, and a C implementation that produces one
 * encoding is wrong on one of its two transports. The reason there are two is
 * that the reference has two serialisation paths that were never compared with
 * each other — the HTTP path passes the observation through a FastAPI response
 * model, and the WebSocket path dumps the observation object directly.
 *
 * Four rows. The first three are the protocol; the fourth is the two libraries
 * underneath it.
 *
 * -----------------------------------------------------------------------------
 * ROW 1 — reward.                                                     WART-03
 *   HTTP        coerces to a JSON float:  true -> 1.0, false -> 0.0,
 *               3 -> 3.0, 1.5 -> 1.5, null -> null.
 *   WS          passes the value through: true -> true, false -> false,
 *               3 -> 3, 1.5 -> 1.5, null -> null.
 *   reference   types.py:162  StepResponse.reward: Optional[float]
 *               types.py:82   Observation.reward: bool | int | float | None
 *   corpus      cases 12/18 and case 48 pin the two SHAPES, but neither pins
 *               the divergence: probe_env.py returns float(total), and an
 *               integral float is the one value both encoders agree on. The
 *               divergence is [probed] in REFERENCE-NOTES.md section 3.3, and
 *               envs/rewards.c exists to put a bool and a bare int on a live
 *               wire so the difference can be watched rather than read about.
 *
 * -----------------------------------------------------------------------------
 * ROW 2 — metadata, when it is empty.                                 WART-04
 *   HTTP        emits the key, with the value null.
 *   WS          does not emit the key at all.
 *   reference   serialization.py:173, `if metadata:` — attached only when
 *               truthy on the WebSocket path; the HTTP response models dump
 *               every field they declare, so the key cannot go missing there.
 *   corpus      case 12  ...,"done":false,"metadata":null}
 *               case 48 frame 1  ...,"done":false}}
 *               Same environment, same empty dict, two encodings. PROVEN by
 *               the corpus, with no probing required.
 *   (When metadata is NOT empty the two agree: both emit it nested AND
 *    hoisted. Corpus case 18 and case 48 frame 2 are the same bytes there.)
 *
 * -----------------------------------------------------------------------------
 * ROW 3 — state.                                                      WART-05
 *   HTTP        exactly episode_id and step_count, defaulting to null and 0.
 *               A field the environment declared on its State subclass is
 *               silently dropped.
 *   WS          the full dump: the two base fields, then everything else.
 *   reference   http_server.py:1389-1392 registers GET /state with
 *               response_model=State, so FastAPI validates and re-serialises
 *               the returned object through the BASE State model; the
 *               WebSocket handler calls model_dump_json() on the object
 *               itself.
 *   corpus      case 3          {"episode_id":null,"step_count":0}
 *               case 48 frame 4 {"episode_id":"ep-fixed","step_count":2,
 *                                "total":6}
 *               PROVEN by the corpus.
 *   This row is the one with a consequence for users of the protocol rather
 *   than for implementers of it: a non-C client can drive an arbitrary
 *   environment's actions and read its observations, and cannot read its
 *   state. Executed below by oe__encode_state_http and oe__encode_state_ws.
 *
 * -----------------------------------------------------------------------------
 * ROW 4 — how a float is spelled.               (no wart number: this one is
 *                                                not a decision anybody made)
 *   HTTP        CPython's repr: 1e-5 -> 1e-05, 1e-6 -> 1e-06.
 *   WS          pydantic's rule: 1e-5 -> 0.00001, 1e-6 -> 1e-6.
 *   reference   HTTP bodies are json.dumps of a dict; WebSocket frames come
 *               from model_dump_json (http_server.py:1216 and neighbours),
 *               which is a different library with its own float formatter.
 *   corpus      NOTHING pins this. Every captured reward is in the range where
 *               the two rules agree, so this row rests on src/wire/json_write.h
 *               and tests/t_json_write.c rather than on captured traffic, and
 *               saying so is more useful than a citation that does not hold.
 *   Executed by oe__encode_begin_http and oe__encode_begin_ws, above.
 *
 * -----------------------------------------------------------------------------
 * tests/t_encoders.c asserts every row, and its first case is named
 * `the_two_transports_must_disagree`. It is there for the reader who arrives
 * later, sees two functions with similar shapes, feels the pull to unify them,
 * and does it: unifying them is a named test failure and not a silent
 * incompatibility discovered by somebody else's client six months on.
 * ========================================================================== */

/* =============================================================================
 * PART 3 — the WebSocket encoder
 *
 * The `data` of an `observation` frame on WS /ws. This is the transport an
 * episode actually runs on, so these are the bytes that matter most and the
 * ones the reference client reads.
 * ========================================================================== */

/* Four arms, four writers, no coercion. The tag the environment set is the
 * JSON type the peer receives, which is why oe_reward is a tagged union and
 * not a double — a double-only field cannot express three of these four. */
static void write_reward_ws(oe_jw *w, oe_reward reward)
{
    switch (reward.tag) {
    case OE_R_NULL:
        oe_jw_null(w);
        break;
    case OE_R_BOOL:
        oe_jw_bool(w, reward.as.b);
        break;
    case OE_R_INT:
        oe_jw_int(w, reward.as.i);
        break;
    case OE_R_REAL:
        oe_jw_real(w, reward.as.d);
        break;
    }
}

void oe__encode_obs_ws(oe_jw *w, const oe_obs *obs)
{
    if (obs == NULL) {
        return; /* nothing written; oe_jw_finish reports OE_EUSAGE */
    }

    oe_jw_obj_open(w);

    write_observation_member(w, obs);

    oe_jw_key(w, OE_STR(OE_K_REWARD));
    write_reward_ws(w, obs->reward);

    oe_jw_key(w, OE_STR(OE_K_DONE));
    oe_jw_bool(w, obs->done);

    /* Row 2. The whole of the difference is that this key is inside an `if`
     * and the HTTP encoder's is not. */
    if (metadata_is_truthy(obs->metadata)) {
        oe_jw_key(w, OE_STR(OE_K_METADATA));
        oe_jw_json(w, obs->metadata);
    }

    oe_jw_obj_close(w);
}

/* =============================================================================
 * PART 4 — the state payload, twice
 *
 * Row 3 of the table, executed. The two functions below differ by one loop.
 * ========================================================================== */

/* True for the two fields the base State declares. They are the protocol's, not
 * the environment's, which is why both encoders emit them whether or not the
 * environment wrote them and why the WebSocket encoder writes them in this
 * order rather than the order it found them in: in the reference the order
 * comes from class inheritance, not from the environment's code. */
static bool is_base_state_key(oe_str key)
{
    return oe_str_eq(key, OE_STR(OE_K_EPISODE_ID))
        || oe_str_eq(key, OE_STR(OE_K_STEP_COUNT));
}

/* `"episode_id":<string|null>,"step_count":<int>` — the whole of base State.
 *
 * episode_id is Optional[str], so anything that is not a string becomes null;
 * step_count is an int, and oe_json_int refuses to truncate a real, so a
 * non-integer becomes the declared default of 0. Neither case can arise from
 * an environment that uses the documented API; both are here because this is a
 * pure function and a pure function answers every input. */
static void write_base_state(oe_jw *w, const oe_json *state)
{
    const oe_json *episode_id = oe_json_get(state, OE_STR(OE_K_EPISODE_ID));
    const oe_json *step_count = oe_json_get(state, OE_STR(OE_K_STEP_COUNT));
    oe_str         id;

    oe_jw_key(w, OE_STR(OE_K_EPISODE_ID));
    if (oe_json_str(episode_id, &id)) {
        oe_jw_str(w, id);
    } else {
        oe_jw_null(w);
    }

    oe_jw_key(w, OE_STR(OE_K_STEP_COUNT));
    oe_jw_int(w, oe_json_int(step_count, 0));
}

/* WART-05: GET /state describes the base State and never the environment.
 * claim:       the state endpoint reports the environment's state.
 * reference:   http_server.py:1389-1392 registers the route with
 *              response_model=State, so FastAPI re-serialises the returned
 *              object through the base model and a subclass field has nowhere
 *              to go.
 * observed:    GET /state -> {"episode_id":null,"step_count":0} with no
 *              `total` (corpus case 3). A freshly constructed counter
 *              environment has total = 0, not absent, so the key was DROPPED
 *              rather than merely unset — and the WebSocket `state` frame for
 *              the same environment carries it:
 *              {"episode_id":"ep-fixed","step_count":2,"total":6} (case 48,
 *              frame 4). REFERENCE-NOTES.md section 3.5 [probed] the general
 *              case with four fields and lost two of them.
 * honoured-by: this function, which is write_base_state and then a closing
 *              brace — the loop that oe__encode_state_ws has is exactly what
 *              is missing here. */
void oe__encode_state_http(oe_jw *w, const oe_json *state)
{
    oe_jw_obj_open(w);
    write_base_state(w, state);
    oe_jw_obj_close(w);
}

void oe__encode_state_ws(oe_jw *w, const oe_json *state)
{
    size_t n = oe_json_len(state);
    size_t i;

    oe_jw_obj_open(w);
    write_base_state(w, state);

    /* The loop HTTP does not have, and the whole of the difference. */
    for (i = 0; i < n; i++) {
        oe_str key;

        if (!oe_json_key_at(state, i, &key)) {
            continue;
        }
        if (is_base_state_key(key)) {
            continue; /* already written, in the protocol's order */
        }
        oe_jw_key(w, key);
        oe_jw_json(w, oe_json_at(state, i));
    }

    oe_jw_obj_close(w);
}

/* =============================================================================
 * PART 5 — the frame envelope
 *
 * Everything above produces a payload. On HTTP the payload is the body and
 * there is nothing more to do; on WS /ws it is wrapped in two keys, `type`
 * then `data`, and that wrapper is the entire difference between the two
 * transports' framing.
 *
 * One frame per client frame, always, with two exceptions that are both about
 * the connection rather than the message: {"type":"close"} is answered with
 * silence, and a session refused for capacity gets a frame with no request in
 * front of it. Neither is this file's business.
 * ========================================================================== */

/* [WIRE] Declared in proto/types.h; defined here because this is the only file
 * that puts one of these four words on a wire. -Wswitch-enum makes the table
 * exhaustive by construction: a fifth server response type could not be added
 * to the enum without this switch refusing to compile.
 *
 * CONF-14: these four names, `type` before `data`, are the whole of what a
 * server may emit on WS /ws — with `reward` uncoerced and `metadata` omitted
 * when empty, which is what oe__encode_obs_ws above does. */
const char *oe_res_kind_name(oe_res_kind kind)
{
    switch (kind) {
    case OE_RES_OBSERVATION: return "observation";
    case OE_RES_STATE:       return "state";
    case OE_RES_ERROR:       return "error";
    case OE_RES_MCP:         return "mcp";
    }
    return "?"; /* not reachable through the enum; never on a wire */
}

void oe__encode_frame_open(oe_jw *w, oe_res_kind kind)
{
    oe_jw_obj_open(w);
    oe_jw_key(w, OE_STR(OE_K_TYPE));
    oe_jw_str(w, oe_str_cstr(oe_res_kind_name(kind)));
    oe_jw_key(w, OE_STR(OE_K_DATA));
}

void oe__encode_frame_close(oe_jw *w)
{
    oe_jw_obj_close(w);
}

void oe__encode_frame_json(oe_jw *w, oe_res_kind kind, const oe_json *data)
{
    oe__encode_frame_open(w, kind);
    oe_jw_json(w, data);
    oe__encode_frame_close(w);
}

/* =============================================================================
 * PART 6 — the trainer door's two tool observations
 *
 * Two pairs, and they obey rows 1 and 2 of THE TABLE above with the branches
 * already collapsed: metadata is structurally empty in both observations, so
 * row 2 is a constant here rather than an `if`, and row 1 is the same two
 * reward writers PART 2 and PART 3 already own. Nothing in this part is a new
 * rule; it is the two existing rules applied to a third and fourth payload.
 *
 * Read the four functions as two pairs and not as four functions. Each pair is
 * one observation on two transports, and the pair differs in exactly the two
 * lines the table says it should — which is the cheapest possible proof that
 * the divergence is a property of the TRANSPORT and not of the payload.
 * ========================================================================== */

/* `"metadata":{}` — the leading member of every `observation`, and here always
 * an empty object. See the header: neither MCP observation has anywhere for an
 * environment to put a metadata dict, so this is not a shortcut, it is the only
 * value the type can hold. */
static void write_empty_metadata(oe_jw *w)
{
    oe_jw_key(w, OE_STR(OE_K_METADATA));
    oe_jw_obj_open(w);
    oe_jw_obj_close(w);
}

/* `"observation":{"metadata":{},"tools":[…]}` — the whole body of a
 * ListToolsObservation, on either transport. It is shared because the two
 * transports genuinely agree about it: `tools` is a nested document with no
 * float in it, no metadata to hoist and no reward to coerce, so there is
 * nothing for rows 1-4 to disagree about until the envelope resumes. */
static oe_err write_tools_member(oe_jw *w, const oe_env *env, oe_arena *a,
                                 oe_schema_fault *fault)
{
    oe_jw_key(w, OE_STR(OE_K_OBSERVATION));
    oe_jw_obj_open(w);

    write_empty_metadata(w);

    oe_jw_key(w, OE_STR(OE_TK_TOOLS));
    /* OE_TOOL_SNAKE, spelled here and nowhere else on this door. The agent
     * door's OE_TOOL_CAMEL is in src/proto/jsonrpc.c, and neither file can
     * reach the other's constant. */
    return oe__tool_write_table(w, env->tools, OE_TOOL_SNAKE, env, a, fault);
}

/* `"observation":{"metadata":{},"tool_name":…,"result":…,"error":…}`.
 *
 * FOUR KEYS IN DECLARATION ORDER, base class first: `metadata` is
 * `Observation`'s and the other three are `CallToolObservation`'s, declared in
 * this order at mcp_types.py:270-284. A pydantic dump is in declaration order
 * with the base class in front, which is the same rule that puts `metadata`
 * ahead of an environment's own fields in write_observation_member. */
static void write_call_tool_member(oe_jw *w, oe_str tool_name,
                                   const oe_tool_out *out)
{
    oe_jw_key(w, OE_STR(OE_K_OBSERVATION));
    oe_jw_obj_open(w);

    write_empty_metadata(w);

    /* SECTION 4a'S ONE EXCEPTION, STATED WHERE IT IS TAKEN. This is the only
     * peer string in the program that goes back on the wire UNCAPPED, and the
     * `Unknown tool: '…'` sentence beside it in the same answer IS capped, at
     * 64 bytes — so a reader who has internalised errors.h section 4a will not
     * expect this line and should be told.
     *
     * It is not a reflection in section 4a's sense: this field is the
     * reference's own ECHO of what you asked for (`CallToolObservation.
     * tool_name`, mcp_types.py:270-284), and an observation that disagreed with
     * its request would be a worse thing than a long string. A cap here would
     * make the two disagree.
     *
     * AND IT CANNOT AMPLIFY, which is the property section 4a's argument
     * actually turns on. The ratio is 1:1 — measured, a 500,000-byte
     * `tool_name` against build/san/bin/echo_tools returns 500,331 bytes — and
     * the request is already bounded by OE_HTTP_MAX_BODY and
     * OE_WS_MAX_MESSAGE_SERVER at 1 MiB. A mirror, never a megaphone. The
     * escaping is oe_jw_str's and is the same escaper every other string on
     * this door goes through. */
    oe_jw_key(w, OE_STR(OE_TK_TOOL_NAME));
    oe_jw_str(w, tool_name);

    /* `result` and `error` are MUTUALLY EXCLUSIVE by value and not by key
     * presence: both keys are always here, and a failure sends `null` under one
     * of them. That is the opposite of the JSON-RPC rule one file away, where
     * emitting `"error":null` beside a result breaks the real client — and the
     * difference is not ours to smooth over, because a model with two optional
     * fields dumps both and a hand-rolled JSON-RPC serialiser writes one. */
    oe_jw_key(w, OE_STR(OE_TK_RESULT));
    if (out->error != OE_TOOLERR_NONE || out->result == NULL) {
        oe_jw_null(w);
    } else {
        oe_jw_json(w, out->result);
    }

    oe_jw_key(w, OE_STR(OE_TK_ERROR));
    if (out->error == OE_TOOLERR_NONE) {
        oe_jw_null(w);
    } else {
        /* ToolError, two keys, `extra="forbid"` (mcp_types.py:206-215). The
         * word comes from the closed five-member enum and the sentence is the
         * environment's own; corpus case 74 frame 4 is
         * {"error_type":"tool_not_found","message":"Unknown tool: 'nope'"}. */
        oe_jw_obj_open(w);
        oe_jw_key(w, OE_STR(OE_TK_ERROR_TYPE));
        oe_jw_str(w, oe_str_cstr(oe_toolerr_name(out->error)));
        oe_jw_key(w, OE_STR(OE_TK_MESSAGE));
        oe_jw_str(w, oe_str_cstr(out->message));
        oe_jw_obj_close(w);
    }

    oe_jw_obj_close(w);
}

/* --- list_tools, twice ----------------------------------------------------
 *
 * The two differ in one key. Row 2 of the table, with the `if` already decided:
 * the HTTP encoder emits `"metadata":null` and the WebSocket encoder emits
 * nothing at all. Both were measured on the reference's echo environment —
 * POST /step for the first, corpus case 74 frame 2 for the second.
 *
 * `reward` is `null` and `done` is `false` in both, and those are CONSTANTS
 * here rather than parameters, which is divergence 7 in one line: discovery
 * runs no environment code, so there is nothing that could have set them. In
 * the reference `step list_tools` moves `step_count` 0->1 and still returns
 * `"reward":null,"done":false`; ours does not move a counter it never touches.
 * The cost is one number in a trainer's log, and mcp_types.py:10-13's own
 * "does NOT require reset() first" is the argument that the number was never
 * meaningful. */
oe_err oe__encode_tools_http(oe_jw *w, const oe_env *env, oe_arena *a,
                             oe_schema_fault *fault)
{
    oe_err e;

    oe__schema_fault_init(fault);
    if (env == NULL) {
        return OE_EUSAGE;
    }

    oe_jw_obj_open(w);
    e = write_tools_member(w, env, a, fault);
    if (e != OE_OK) {
        return e;
    }
    oe_jw_obj_close(w); /* closes `observation` */

    oe_jw_key(w, OE_STR(OE_K_REWARD));
    oe_jw_null(w);
    oe_jw_key(w, OE_STR(OE_K_DONE));
    oe_jw_bool(w, false);
    oe_jw_key(w, OE_STR(OE_K_METADATA)); /* WART-04, HTTP half */
    oe_jw_null(w);

    oe_jw_obj_close(w);
    return OE_OK;
}

oe_err oe__encode_tools_ws(oe_jw *w, const oe_env *env, oe_arena *a,
                           oe_schema_fault *fault)
{
    oe_err e;

    oe__schema_fault_init(fault);
    if (env == NULL) {
        return OE_EUSAGE;
    }

    oe_jw_obj_open(w);
    e = write_tools_member(w, env, a, fault);
    if (e != OE_OK) {
        return e;
    }
    oe_jw_obj_close(w); /* closes `observation` */

    oe_jw_key(w, OE_STR(OE_K_REWARD));
    oe_jw_null(w);
    oe_jw_key(w, OE_STR(OE_K_DONE));
    oe_jw_bool(w, false);
    /* WART-04, WebSocket half: the key is not here. That absence is the whole
     * of the difference between this function and the one above it. */

    oe_jw_obj_close(w);
    return OE_OK;
}

/* --- call_tool, twice -----------------------------------------------------
 *
 * The two differ in two keys now, because a tool call CAN carry a reward: row 1
 * coerces it to a float over HTTP and passes it through raw on the WebSocket,
 * exactly as an ordinary step's does. An environment that returns
 * `oe_tool_bool(out, true)` and sets `out->reward` to a bool watches the same
 * divergence envs/rewards.c exists to demonstrate, one action type over. */
void oe__encode_call_tool_http(oe_jw *w, oe_str tool_name,
                               const oe_tool_out *out)
{
    if (out == NULL) {
        return; /* nothing written; oe_jw_finish reports OE_EUSAGE */
    }

    oe_jw_obj_open(w);
    write_call_tool_member(w, tool_name, out);

    oe_jw_key(w, OE_STR(OE_K_REWARD));
    write_reward_http(w, out->reward); /* row 1, HTTP half */
    oe_jw_key(w, OE_STR(OE_K_DONE));
    oe_jw_bool(w, out->done);
    oe_jw_key(w, OE_STR(OE_K_METADATA)); /* row 2, HTTP half */
    oe_jw_null(w);

    oe_jw_obj_close(w);
}

void oe__encode_call_tool_ws(oe_jw *w, oe_str tool_name, const oe_tool_out *out)
{
    if (out == NULL) {
        return; /* nothing written; oe_jw_finish reports OE_EUSAGE */
    }

    oe_jw_obj_open(w);
    write_call_tool_member(w, tool_name, out);

    oe_jw_key(w, OE_STR(OE_K_REWARD));
    write_reward_ws(w, out->reward); /* row 1, WebSocket half */
    oe_jw_key(w, OE_STR(OE_K_DONE));
    oe_jw_bool(w, out->done);
    /* row 2, WebSocket half: no key. */

    oe_jw_obj_close(w);
}
