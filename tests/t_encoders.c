/* t_encoders.c — the two transports must disagree, and here is exactly how.
 *
 * THIS FILE WAS WRITTEN BEFORE src/proto/encode.c EXISTED. That is not a
 * process anecdote, it is the argument: the claim under test is that one
 * observation has two encodings, and a test written after the code can only
 * ever agree with whatever the code happened to do. Written first, it had to
 * be derived from the captured bytes instead — every expected string below was
 * copied out of tests/fixtures/reference-corpus.json or out of a [probed]
 * result in docs/evidence/REFERENCE-NOTES.md, and none of it was copied out of
 * a C function.
 *
 * The headline case is `the_two_transports_must_disagree`. It exists so that a
 * future reader who notices two functions with similar shapes, feels the pull
 * to unify them, and does it, does not get a green suite. Unifying them is a
 * named failure.
 *
 * WHAT PINS WHAT.
 *   metadata  corpus case 12 (HTTP `"metadata":null`) against case 48 frame 1
 *             (WS: the key is simply not there). Same environment, same empty
 *             dict, two encodings — proven by the corpus alone.
 *   state     corpus case 3 (`{"episode_id":null,"step_count":0}`) against
 *             case 48 frame 4 (`{...,"total":6}`). Also proven by the corpus.
 *   reward    NOT proven by the corpus, and saying so is part of the test:
 *             probe_env.py returns float(total), and a float is the one value
 *             the two encoders agree about. The divergence is [probed] in
 *             docs/evidence/REFERENCE-NOTES.md section 3.3 — an environment
 *             returning True gets `"reward":1.0` over HTTP and `true` over the
 *             WebSocket — so the reward cases below are written from that
 *             probe, and envs/rewards.c exists to put the same values on a
 *             live wire.
 */

#include "t.h"

#include "openenv/openenv.h"
#include "proto/encode.h"
#include "proto/types.h"
#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/json.h"
#include "wire/json_write.h"

#include <stddef.h>
#include <string.h>

#define KIB(n) ((size_t) (n) * (size_t) 1024)

#define T_SLICE_IS(sl, want)                                                   \
    do {                                                                       \
        oe_str oe_t_s_ = (sl);                                                 \
        T_EQ_MEM(oe_t_s_.p, oe_t_s_.n, "" want, sizeof(want) - 1);             \
    } while (0)

/* One arena per case, freed at the end of it, so no case can be reading bytes
 * another case wrote and the sanitizer pass sees a genuine lifetime. */
static oe_arena *arena_new(void)
{
    oe_arena *a = oe_arena_new(0, KIB(256));

    T_TRUE(a != NULL);
    return a;
}

/* An observation's fields, its metadata and a state are all just objects, and
 * the clearest way to write one in a test is to write the JSON. It also means
 * every expected string below can be read beside an input in the same
 * notation. */
static oe_json *doc(oe_arena *a, const char *text)
{
    oe_err   st = OE_OK;
    oe_json *v  = oe_json_parse(a, text, strlen(text), &st);

    T_EQ_INT(st, OE_OK);
    T_TRUE(v != NULL);
    return v;
}

/* --- the two encoders, each behind two lines ------------------------------ */

static oe_str http_obs(oe_arena *a, const oe_obs *o)
{
    oe_buf *b = oe_buf_new(a);
    oe_jw   w;

    oe__encode_begin_http(&w, b);
    oe__encode_obs_http(&w, o);
    T_EQ_INT(oe_jw_finish(&w), OE_OK);
    return oe_buf_str(b);
}

static oe_str ws_obs(oe_arena *a, const oe_obs *o)
{
    oe_buf *b = oe_buf_new(a);
    oe_jw   w;

    oe__encode_begin_ws(&w, b);
    oe__encode_obs_ws(&w, o);
    T_EQ_INT(oe_jw_finish(&w), OE_OK);
    return oe_buf_str(b);
}

static oe_str http_state(oe_arena *a, const oe_json *s)
{
    oe_buf *b = oe_buf_new(a);
    oe_jw   w;

    oe__encode_begin_http(&w, b);
    oe__encode_state_http(&w, s);
    T_EQ_INT(oe_jw_finish(&w), OE_OK);
    return oe_buf_str(b);
}

static oe_str ws_state(oe_arena *a, const oe_json *s)
{
    oe_buf *b = oe_buf_new(a);
    oe_jw   w;

    oe__encode_begin_ws(&w, b);
    oe__encode_state_ws(&w, s);
    T_EQ_INT(oe_jw_finish(&w), OE_OK);
    return oe_buf_str(b);
}

/* A whole /ws frame: the envelope, then whichever payload it carries. */
static oe_str ws_obs_frame(oe_arena *a, const oe_obs *o)
{
    oe_buf *b = oe_buf_new(a);
    oe_jw   w;

    oe__encode_begin_ws(&w, b);
    oe__encode_frame_open(&w, OE_RES_OBSERVATION);
    oe__encode_obs_ws(&w, o);
    oe__encode_frame_close(&w);
    T_EQ_INT(oe_jw_finish(&w), OE_OK);
    return oe_buf_str(b);
}

static oe_str ws_state_frame(oe_arena *a, const oe_json *s)
{
    oe_buf *b = oe_buf_new(a);
    oe_jw   w;

    oe__encode_begin_ws(&w, b);
    oe__encode_frame_open(&w, OE_RES_STATE);
    oe__encode_state_ws(&w, s);
    oe__encode_frame_close(&w);
    T_EQ_INT(oe_jw_finish(&w), OE_OK);
    return oe_buf_str(b);
}

/* The observation the reference's probe_env.py produces for `reset`: no
 * reward, not done, empty metadata. It is the shortest observation there is,
 * and it is where the two encoders already disagree. */
static oe_obs reset_obs(oe_arena *a)
{
    oe_obs o;

    o.fields   = doc(a, "{\"total\":0,\"last_note\":\"reset\"}");
    o.metadata = doc(a, "{}");
    o.reward   = OE_REWARD_NULL;
    o.done     = false;
    return o;
}

/* =============================================================================
 * 1. The headline: they are not the same function
 * ========================================================================== */

static void the_two_transports_must_disagree(void)
{
    oe_arena      *a     = arena_new();
    oe_obs         o     = reset_obs(a);
    const oe_json *state = doc(a, "{\"episode_id\":\"ep-fixed\","
                                  "\"step_count\":2,\"total\":6}");
    oe_str         h;
    oe_str         s;

    o.reward = OE_REWARD_BOOL(true);

    h = http_obs(a, &o);
    s = ws_obs(a, &o);

    /* Two disagreements in one observation: the reward is coerced on one
     * transport and not the other, and the empty metadata is a null on one and
     * absent on the other. If this ever passes, one encoder has been deleted
     * and a Python client is reading bytes the reference never sends. */
    T_TRUE(!(h.n == s.n && memcmp(h.p, s.p, h.n) == 0));

    T_SLICE_IS(h, "{\"observation\":{\"metadata\":{},\"total\":0,"
                  "\"last_note\":\"reset\"},\"reward\":1.0,\"done\":false,"
                  "\"metadata\":null}");
    T_SLICE_IS(s, "{\"observation\":{\"metadata\":{},\"total\":0,"
                  "\"last_note\":\"reset\"},\"reward\":true,\"done\":false}");

    /* And the third: the same state, truncated on one transport and whole on
     * the other. */
    h = http_state(a, state);
    s = ws_state(a, state);
    T_TRUE(!(h.n == s.n && memcmp(h.p, s.p, h.n) == 0));
    T_SLICE_IS(h, "{\"episode_id\":\"ep-fixed\",\"step_count\":2}");
    T_SLICE_IS(s, "{\"episode_id\":\"ep-fixed\",\"step_count\":2,\"total\":6}");

    oe_arena_free(a);
}

/* =============================================================================
 * 2. Row one of the divergence table — reward
 * ========================================================================== */

static void http_coerces_every_non_null_reward_to_a_float(void)
{
    oe_arena *a = arena_new();
    oe_obs    o = reset_obs(a);

    /* float(True) is 1.0, not 1: the coercion runs through Python's float(),
     * so a bool comes out with a decimal point on it. */
    o.reward = OE_REWARD_BOOL(true);
    T_SLICE_IS(http_obs(a, &o), "{\"observation\":{\"metadata\":{},\"total\":0,"
                                "\"last_note\":\"reset\"},\"reward\":1.0,"
                                "\"done\":false,\"metadata\":null}");

    o.reward = OE_REWARD_BOOL(false);
    T_SLICE_IS(http_obs(a, &o), "{\"observation\":{\"metadata\":{},\"total\":0,"
                                "\"last_note\":\"reset\"},\"reward\":0.0,"
                                "\"done\":false,\"metadata\":null}");

    o.reward = OE_REWARD_INT(3);
    T_SLICE_IS(http_obs(a, &o), "{\"observation\":{\"metadata\":{},\"total\":0,"
                                "\"last_note\":\"reset\"},\"reward\":3.0,"
                                "\"done\":false,\"metadata\":null}");

    o.reward = OE_REWARD_REAL(1.5);
    T_SLICE_IS(http_obs(a, &o), "{\"observation\":{\"metadata\":{},\"total\":0,"
                                "\"last_note\":\"reset\"},\"reward\":1.5,"
                                "\"done\":false,\"metadata\":null}");

    /* Optional[float]: the None survives, because a coercion to float is not
     * applied to a value that was never there. */
    o.reward = OE_REWARD_NULL;
    T_SLICE_IS(http_obs(a, &o), "{\"observation\":{\"metadata\":{},\"total\":0,"
                                "\"last_note\":\"reset\"},\"reward\":null,"
                                "\"done\":false,\"metadata\":null}");

    oe_arena_free(a);
}

static void ws_puts_the_reward_on_the_wire_as_the_environment_wrote_it(void)
{
    oe_arena *a = arena_new();
    oe_obs    o = reset_obs(a);

    o.reward = OE_REWARD_BOOL(true);
    T_SLICE_IS(ws_obs(a, &o), "{\"observation\":{\"metadata\":{},\"total\":0,"
                              "\"last_note\":\"reset\"},\"reward\":true,"
                              "\"done\":false}");

    o.reward = OE_REWARD_BOOL(false);
    T_SLICE_IS(ws_obs(a, &o), "{\"observation\":{\"metadata\":{},\"total\":0,"
                              "\"last_note\":\"reset\"},\"reward\":false,"
                              "\"done\":false}");

    /* 3, not 3.0. A client with a double-only reward parser reads this frame
     * and reports 3.0, which is a different document. */
    o.reward = OE_REWARD_INT(3);
    T_SLICE_IS(ws_obs(a, &o), "{\"observation\":{\"metadata\":{},\"total\":0,"
                              "\"last_note\":\"reset\"},\"reward\":3,"
                              "\"done\":false}");

    o.reward = OE_REWARD_REAL(1.5);
    T_SLICE_IS(ws_obs(a, &o), "{\"observation\":{\"metadata\":{},\"total\":0,"
                              "\"last_note\":\"reset\"},\"reward\":1.5,"
                              "\"done\":false}");

    o.reward = OE_REWARD_NULL;
    T_SLICE_IS(ws_obs(a, &o), "{\"observation\":{\"metadata\":{},\"total\":0,"
                              "\"last_note\":\"reset\"},\"reward\":null,"
                              "\"done\":false}");

    oe_arena_free(a);
}

/* An integral real is the one reward shape both transports agree on, and it is
 * the only shape the captured corpus contains — which is why the corpus cannot
 * prove the two cases above and this test file says so out loud. */
static void an_integral_float_is_where_the_two_transports_agree(void)
{
    oe_arena *a = arena_new();
    oe_obs    o = reset_obs(a);
    oe_str    h;
    oe_str    s;

    o.reward = OE_REWARD_REAL(2.0);
    h        = http_obs(a, &o);
    s        = ws_obs(a, &o);

    T_SLICE_IS(h, "{\"observation\":{\"metadata\":{},\"total\":0,"
                  "\"last_note\":\"reset\"},\"reward\":2.0,\"done\":false,"
                  "\"metadata\":null}");
    T_SLICE_IS(s, "{\"observation\":{\"metadata\":{},\"total\":0,"
                  "\"last_note\":\"reset\"},\"reward\":2.0,\"done\":false}");

    oe_arena_free(a);
}

/* =============================================================================
 * 3. Row two — metadata, empty and non-empty
 * ========================================================================== */

static void http_always_emits_the_metadata_key_and_ws_omits_it_when_empty(void)
{
    oe_arena *a = arena_new();
    oe_obs    o = reset_obs(a);
    oe_str    h = http_obs(a, &o);
    oe_str    s = ws_obs(a, &o);

    /* Emptiness is Python truthiness: `{}` is falsy. The two transports draw
     * opposite conclusions from the same falsy value. */
    T_TRUE(h.n > s.n);
    T_SLICE_IS(h, "{\"observation\":{\"metadata\":{},\"total\":0,"
                  "\"last_note\":\"reset\"},\"reward\":null,\"done\":false,"
                  "\"metadata\":null}");
    T_SLICE_IS(s, "{\"observation\":{\"metadata\":{},\"total\":0,"
                  "\"last_note\":\"reset\"},\"reward\":null,\"done\":false}");

    /* The NESTED copy is `{}` in both of the strings above: only the hoisted
     * one is conditional, and only its ABSENCE is what the two disagree on. */

    oe_arena_free(a);
}

static void metadata_is_written_twice_when_it_has_a_member(void)
{
    oe_arena *a = arena_new();
    oe_obs    o = reset_obs(a);

    o.fields   = doc(a, "{\"total\":2,\"last_note\":\"hi\"}");
    o.metadata = doc(a, "{\"steps\":1}");
    o.reward   = OE_REWARD_REAL(2.0);

    /* Corpus case 18, verbatim. Note `{"steps":1}` twice in one payload: once
     * nested, once hoisted. It is one value and the reference emits it twice
     * because the nested dump excludes only reward and done. */
    T_SLICE_IS(http_obs(a, &o),
               "{\"observation\":{\"metadata\":{\"steps\":1},\"total\":2,"
               "\"last_note\":\"hi\"},\"reward\":2.0,\"done\":false,"
               "\"metadata\":{\"steps\":1}}");

    /* Corpus case 48, frame 2, with the envelope stripped. */
    T_SLICE_IS(ws_obs(a, &o),
               "{\"observation\":{\"metadata\":{\"steps\":1},\"total\":2,"
               "\"last_note\":\"hi\"},\"reward\":2.0,\"done\":false,"
               "\"metadata\":{\"steps\":1}}");

    oe_arena_free(a);
}

/* =============================================================================
 * 4. The shared structure — hoisting, and the key order
 * ========================================================================== */

static void reward_and_done_are_hoisted_out_of_the_observation(void)
{
    oe_arena *a = arena_new();
    oe_obs    o = reset_obs(a);

    /* An environment that writes `done` and `reward` into its own fields does
     * not get them onto the wire twice: the reference's nested dump excludes
     * exactly those two names, so a client reading payload.observation.done
     * finds nothing there — which is why the client header says to read them
     * from the top level and why two shipped upstream environments are wrong
     * about it. */
    o.fields = doc(a, "{\"reward\":99,\"done\":true,\"total\":0,"
                      "\"last_note\":\"reset\"}");
    o.done   = false;

    T_SLICE_IS(http_obs(a, &o),
               "{\"observation\":{\"metadata\":{},\"total\":0,"
               "\"last_note\":\"reset\"},\"reward\":null,\"done\":false,"
               "\"metadata\":null}");
    T_SLICE_IS(ws_obs(a, &o),
               "{\"observation\":{\"metadata\":{},\"total\":0,"
               "\"last_note\":\"reset\"},\"reward\":null,\"done\":false}");

    oe_arena_free(a);
}

static void the_nested_metadata_comes_before_the_environment_s_own_fields(void)
{
    oe_arena *a = arena_new();
    oe_obs    o = reset_obs(a);

    /* `metadata` is declared on the base Observation and the environment's
     * fields are declared on the subclass, so the base one dumps first. An
     * environment that also writes a key called `metadata` does not get two:
     * in the reference it is one attribute and cannot appear twice. */
    o.fields   = doc(a, "{\"metadata\":\"mine\",\"total\":0,"
                        "\"last_note\":\"reset\"}");
    o.metadata = doc(a, "{\"steps\":1}");

    T_SLICE_IS(ws_obs(a, &o),
               "{\"observation\":{\"metadata\":{\"steps\":1},\"total\":0,"
               "\"last_note\":\"reset\"},\"reward\":null,\"done\":false,"
               "\"metadata\":{\"steps\":1}}");

    oe_arena_free(a);
}

/* =============================================================================
 * 5. Row three — state
 * ========================================================================== */

static void http_state_is_truncated_to_the_two_base_state_fields(void)
{
    oe_arena *a = arena_new();

    /* Corpus case 3: the server has never been reset, so both base fields sit
     * at their defaults. `null` and `0` are what the base State declares. */
    T_SLICE_IS(http_state(a, doc(a, "{}")),
               "{\"episode_id\":null,\"step_count\":0}");

    /* The truncation itself: `total` is declared on the environment's State
     * subclass, FastAPI serialises the response through the BASE State model,
     * and a subclass field is silently dropped. */
    T_SLICE_IS(http_state(a, doc(a, "{\"episode_id\":\"ep-fixed\","
                                    "\"step_count\":2,\"total\":6}")),
               "{\"episode_id\":\"ep-fixed\",\"step_count\":2}");

    oe_arena_free(a);
}

static void ws_state_is_the_whole_dump_with_the_base_fields_first(void)
{
    oe_arena *a = arena_new();

    /* Corpus case 48, frame 4. */
    T_SLICE_IS(ws_state(a, doc(a, "{\"episode_id\":\"ep-fixed\","
                                  "\"step_count\":2,\"total\":6}")),
               "{\"episode_id\":\"ep-fixed\",\"step_count\":2,\"total\":6}");

    /* The base fields lead whatever order the environment wrote them in,
     * because in the reference the order comes from class inheritance and not
     * from the environment's code. So HTTP's answer is literally the first two
     * keys of WS's answer, which is what makes "truncated" the right word. */
    T_SLICE_IS(ws_state(a, doc(a, "{\"total\":6,\"step_count\":2,"
                                  "\"episode_id\":\"ep-fixed\"}")),
               "{\"episode_id\":\"ep-fixed\",\"step_count\":2,\"total\":6}");

    /* An environment with no state at all still owes a client both base
     * fields. */
    T_SLICE_IS(ws_state(a, doc(a, "{}")),
               "{\"episode_id\":null,\"step_count\":0}");
    T_SLICE_IS(ws_state(a, NULL), "{\"episode_id\":null,\"step_count\":0}");

    oe_arena_free(a);
}

/* =============================================================================
 * 6. Row four — the two float rules
 * ========================================================================== */

static void the_two_transports_spell_a_small_float_differently(void)
{
    oe_arena *a = arena_new();
    oe_obs    o = reset_obs(a);

    /* HTTP bodies are json.dumps of a dict — CPython's repr, which pads a
     * one-digit exponent to two. WebSocket frames come from pydantic's
     * model_dump_json, a different library with a different float rule, which
     * stays in fixed notation one decade further down. Same double, same
     * server, two spellings. src/wire/json_write.h has the table. */
    o.reward = OE_REWARD_REAL(1e-5);
    T_SLICE_IS(http_obs(a, &o), "{\"observation\":{\"metadata\":{},\"total\":0,"
                                "\"last_note\":\"reset\"},\"reward\":1e-05,"
                                "\"done\":false,\"metadata\":null}");
    T_SLICE_IS(ws_obs(a, &o), "{\"observation\":{\"metadata\":{},\"total\":0,"
                              "\"last_note\":\"reset\"},\"reward\":0.00001,"
                              "\"done\":false}");

    oe_arena_free(a);
}

/* =============================================================================
 * 7. The envelope
 * ========================================================================== */

static void a_frame_names_its_type_before_its_data(void)
{
    oe_arena *a = arena_new();
    oe_obs    o = reset_obs(a);
    oe_buf   *b = oe_buf_new(a);
    oe_jw     w;

    /* Corpus case 48, frame 1, whole. */
    T_SLICE_IS(ws_obs_frame(a, &o),
               "{\"type\":\"observation\",\"data\":{\"observation\":"
               "{\"metadata\":{},\"total\":0,\"last_note\":\"reset\"},"
               "\"reward\":null,\"done\":false}}");

    /* Corpus case 48, frame 4, whole. */
    T_SLICE_IS(ws_state_frame(a, doc(a, "{\"episode_id\":\"ep-fixed\","
                                        "\"step_count\":2,\"total\":6}")),
               "{\"type\":\"state\",\"data\":{\"episode_id\":\"ep-fixed\","
               "\"step_count\":2,\"total\":6}}");

    /* The other two server types carry a payload somebody else built, so they
     * go through the one-call form. */
    oe__encode_begin_ws(&w, b);
    oe__encode_frame_json(&w, OE_RES_ERROR,
                          doc(a, "{\"message\":\"Unknown message type: bogus\","
                                 "\"code\":\"UNKNOWN_TYPE\"}"));
    T_EQ_INT(oe_jw_finish(&w), OE_OK);
    T_SLICE_IS(oe_buf_str(b),
               "{\"type\":\"error\",\"data\":{\"message\":"
               "\"Unknown message type: bogus\",\"code\":\"UNKNOWN_TYPE\"}}");

    oe_arena_free(a);
}

static void the_four_server_types_are_spelled_the_way_a_client_matches_them(void)
{
    T_EQ_STR(oe_res_kind_name(OE_RES_OBSERVATION), "observation");
    T_EQ_STR(oe_res_kind_name(OE_RES_STATE), "state");
    T_EQ_STR(oe_res_kind_name(OE_RES_ERROR), "error");
    T_EQ_STR(oe_res_kind_name(OE_RES_MCP), "mcp");
}

/* =============================================================================
 * 8. The corpus, replayed
 *
 * These are not new claims; they are the captured bytes, so that a change to
 * any function above fails against reference traffic and not only against a
 * hand-written expectation.
 * ========================================================================== */

static void the_captured_http_bodies_replay_byte_for_byte(void)
{
    oe_arena *a = arena_new();
    oe_obs    o = reset_obs(a);

    /* case 12 — POST /reset {} */
    T_SLICE_IS(http_obs(a, &o),
               "{\"observation\":{\"metadata\":{},\"total\":0,"
               "\"last_note\":\"reset\"},\"reward\":null,\"done\":false,"
               "\"metadata\":null}");

    /* case 18 — POST /step {"action":{"amount":2,"note":"hi"}} */
    o.fields   = doc(a, "{\"total\":2,\"last_note\":\"hi\"}");
    o.metadata = doc(a, "{\"steps\":1}");
    o.reward   = OE_REWARD_REAL(2.0);
    T_SLICE_IS(http_obs(a, &o),
               "{\"observation\":{\"metadata\":{\"steps\":1},\"total\":2,"
               "\"last_note\":\"hi\"},\"reward\":2.0,\"done\":false,"
               "\"metadata\":{\"steps\":1}}");

    /* case 3 — GET /state, before any reset */
    T_SLICE_IS(http_state(a, doc(a, "{}")),
               "{\"episode_id\":null,\"step_count\":0}");

    oe_arena_free(a);
}

static void the_captured_ws_frames_replay_byte_for_byte(void)
{
    oe_arena *a = arena_new();
    oe_obs    o = reset_obs(a);

    /* case 48 frame 1 — {"type":"reset","data":{}} */
    T_SLICE_IS(ws_obs_frame(a, &o),
               "{\"type\":\"observation\",\"data\":{\"observation\":"
               "{\"metadata\":{},\"total\":0,\"last_note\":\"reset\"},"
               "\"reward\":null,\"done\":false}}");

    /* case 48 frame 2 — {"type":"step","data":{"amount":1,"note":"a"}} */
    o.fields   = doc(a, "{\"total\":1,\"last_note\":\"a\"}");
    o.metadata = doc(a, "{\"steps\":1}");
    o.reward   = OE_REWARD_REAL(1.0);
    T_SLICE_IS(ws_obs_frame(a, &o),
               "{\"type\":\"observation\",\"data\":{\"observation\":"
               "{\"metadata\":{\"steps\":1},\"total\":1,\"last_note\":\"a\"},"
               "\"reward\":1.0,\"done\":false,\"metadata\":{\"steps\":1}}}");

    /* case 48 frame 3 — the terminal step. `done` is true at the top level and
     * appears nowhere else. */
    o.fields   = doc(a, "{\"total\":6,\"last_note\":\"b\"}");
    o.metadata = doc(a, "{\"steps\":2}");
    o.reward   = OE_REWARD_REAL(6.0);
    o.done     = true;
    T_SLICE_IS(ws_obs_frame(a, &o),
               "{\"type\":\"observation\",\"data\":{\"observation\":"
               "{\"metadata\":{\"steps\":2},\"total\":6,\"last_note\":\"b\"},"
               "\"reward\":6.0,\"done\":true,\"metadata\":{\"steps\":2}}}");

    /* case 65 frame 2 — raw UTF-8 goes out as bytes, never as \uXXXX. */
    o.fields   = doc(a, "{\"total\":0,\"last_note\":\"h\\u00e9llo\\ud83c\\udf89\"}");
    o.metadata = doc(a, "{\"steps\":1}");
    o.reward   = OE_REWARD_REAL(0.0);
    o.done     = false;
    T_SLICE_IS(ws_obs_frame(a, &o),
               "{\"type\":\"observation\",\"data\":{\"observation\":"
               "{\"metadata\":{\"steps\":1},\"total\":0,"
               "\"last_note\":\"h\xc3\xa9llo\xf0\x9f\x8e\x89\"},"
               "\"reward\":0.0,\"done\":false,\"metadata\":{\"steps\":1}}}");

    oe_arena_free(a);
}

/* =============================================================================
 * 9. Exhaustion writes nothing
 * ========================================================================== */

static void an_exhausted_arena_produces_no_frame_at_all(void)
{
    /* The observation lives in a healthy arena; the reply is built in one whose
     * budget has been spent. The rule the whole memory model rests on is that
     * this yields a REFUSAL and not a short frame — half an observation on a
     * wire is a document a peer will act on — and the refusal arrives at
     * oe_jw_finish, which is the one place any of this is checked. */
    oe_arena *a   = arena_new();
    oe_arena *msg = oe_arena_new(0, KIB(4));
    oe_obs    o   = reset_obs(a);
    oe_buf   *b;
    oe_jw     w;

    T_TRUE(msg != NULL);
    b = oe_buf_new(msg);
    T_TRUE(b != NULL);

    T_TRUE(oe_arena_alloc(msg, KIB(64)) == NULL); /* over budget: latched */
    T_TRUE(!oe_arena_ok(msg));

    oe__encode_begin_ws(&w, b);
    oe__encode_frame_open(&w, OE_RES_OBSERVATION);
    oe__encode_obs_ws(&w, &o);
    oe__encode_frame_close(&w);
    T_EQ_INT(oe_jw_finish(&w), OE_ENOMEM);
    T_EQ_INT((int) oe_buf_len(b), 0);

    oe_arena_free(msg);
    oe_arena_free(a);
}

/* =============================================================================
 * 10. The other half of what an author writes: the array builders.
 *
 * THIS GROUP EXISTS BECAUSE THE CLOSE-OUT SWEEP FOUND SIX PUBLIC FUNCTIONS
 * NOTHING IN THIS TREE HAD EVER CALLED. `oe_arr_add_bool`, `_int`, `_real`,
 * `_str`, `_obj` and `_arr` are declared in include/openenv/openenv.h, defined
 * in src/proto/value.c, indexed in docs/BOUNDARY.md as `[SDK]`, and were
 * exercised by no test, no environment and no example. `tools/check.sh` rule 18
 * proved they LINK, which is a different claim and a much weaker one.
 *
 * They belong in this file because their whole observable behaviour is the
 * bytes they produce, which is what this file is about. The six object setters
 * beside them are already exercised by every case above; these six were the
 * ones with nothing behind them.
 * ========================================================================== */

static void the_author_can_build_an_array_and_it_comes_out_in_order(void)
{
    oe_arena *a   = arena_new();
    oe_json  *o   = oe_json_obj(a);
    oe_json  *arr = oe_obj_set_arr(o, "xs");
    oe_json  *nested;
    oe_json  *inner;
    oe_buf   *b = oe_buf_new(a);
    oe_jw     w;

    /* Insertion order, exactly as GAP-03 says of objects: a JSON array IS
     * ordered, so this one is not a gap at all, and the point of asserting it
     * here is that the six builders share one `append` and a bug in it would
     * transpose or drop rather than crash. */
    oe_arr_add_bool(arr, true);
    oe_arr_add_bool(arr, false);
    oe_arr_add_int(arr, -7);
    oe_arr_add_real(arr, 2.0); /* stays 2.0, as everywhere else in this file */
    oe_arr_add_str(arr, "hi");
    oe_arr_add_str(arr, NULL); /* a NULL string is "", never a crash */

    nested = oe_arr_add_obj(arr);
    oe_obj_set_int(nested, "k", 1);
    inner = oe_arr_add_arr(arr);
    oe_arr_add_int(inner, 9);

    oe__encode_begin_ws(&w, b);
    oe_jw_json(&w, o);
    T_EQ_INT(oe_jw_finish(&w), OE_OK);
    T_SLICE_IS(oe_buf_str(b),
               "{\"xs\":[true,false,-7,2.0,\"hi\",\"\",{\"k\":1},[9]]}");

    /* And the readers agree with the writer about what is in there. */
    T_EQ_INT((int) oe_json_len(arr), 8);
    T_EQ_INT(oe_kind_of(oe_json_at(arr, 0)), OE_BOOL);
    T_EQ_INT(oe_kind_of(oe_json_at(arr, 3)), OE_REAL);
    T_EQ_INT(oe_kind_of(oe_json_at(arr, 7)), OE_ARR);

    oe_arena_free(a);
}

static void an_array_builder_aimed_at_the_wrong_thing_does_nothing(void)
{
    oe_arena *a   = arena_new();
    oe_json  *o   = oe_json_obj(a);
    oe_json  *arr = oe_json_arr(a);

    /* The whole author API tolerates a NULL and a wrong tag and writes nothing,
     * because an environment author has no error branch to put a check in —
     * that is the claim envs/echo.c is the evidence for, and these are the six
     * entry points where nothing had ever tested it. */
    oe_arr_add_bool(NULL, true);
    oe_arr_add_int(NULL, 1);
    oe_arr_add_real(NULL, 1.0);
    oe_arr_add_str(NULL, "x");
    T_TRUE(oe_arr_add_obj(NULL) == NULL);
    T_TRUE(oe_arr_add_arr(NULL) == NULL);

    oe_arr_add_int(o, 1); /* an OBJECT is not an array */
    T_EQ_INT((int) oe_json_len(o), 0);
    T_TRUE(oe_arr_add_obj(o) == NULL);
    T_TRUE(oe_arr_add_arr(o) == NULL);

    /* The array itself is untouched by any of the above. */
    T_EQ_INT((int) oe_json_len(arr), 0);

    oe_arena_free(a);
}

static void an_exhausted_arena_stops_an_array_builder_too(void)
{
    /* The same rule as case 9, one layer up: past the budget the builders are
     * no-ops rather than partial writes, the latch is what says so, and nothing
     * returns a short buffer for a caller to fill. */
    oe_arena *a   = oe_arena_new(0, KIB(4));
    oe_json  *arr;

    T_TRUE(a != NULL);
    arr = oe_json_arr(a);
    T_TRUE(arr != NULL);
    oe_arr_add_int(arr, 1);
    T_EQ_INT((int) oe_json_len(arr), 1);

    T_TRUE(oe_arena_alloc(a, KIB(64)) == NULL); /* over budget: latched */
    T_TRUE(!oe_arena_ok(a));

    oe_arr_add_bool(arr, true);
    oe_arr_add_int(arr, 2);
    oe_arr_add_real(arr, 2.0);
    oe_arr_add_str(arr, "x");
    T_TRUE(oe_arr_add_obj(arr) == NULL);
    T_TRUE(oe_arr_add_arr(arr) == NULL);
    T_EQ_INT((int) oe_json_len(arr), 1);

    oe_arena_free(a);
}

int main(void)
{
    T_RUN(the_two_transports_must_disagree);

    T_RUN(http_coerces_every_non_null_reward_to_a_float);
    T_RUN(ws_puts_the_reward_on_the_wire_as_the_environment_wrote_it);
    T_RUN(an_integral_float_is_where_the_two_transports_agree);

    T_RUN(http_always_emits_the_metadata_key_and_ws_omits_it_when_empty);
    T_RUN(metadata_is_written_twice_when_it_has_a_member);

    T_RUN(reward_and_done_are_hoisted_out_of_the_observation);
    T_RUN(the_nested_metadata_comes_before_the_environment_s_own_fields);

    T_RUN(http_state_is_truncated_to_the_two_base_state_fields);
    T_RUN(ws_state_is_the_whole_dump_with_the_base_fields_first);

    T_RUN(the_two_transports_spell_a_small_float_differently);

    T_RUN(a_frame_names_its_type_before_its_data);
    T_RUN(the_four_server_types_are_spelled_the_way_a_client_matches_them);

    T_RUN(the_captured_http_bodies_replay_byte_for_byte);
    T_RUN(the_captured_ws_frames_replay_byte_for_byte);

    T_RUN(an_exhausted_arena_produces_no_frame_at_all);

    T_RUN(the_author_can_build_an_array_and_it_comes_out_in_order);
    T_RUN(an_array_builder_aimed_at_the_wrong_thing_does_nothing);
    T_RUN(an_exhausted_arena_stops_an_array_builder_too);

    return T_SUMMARY("t_encoders");
}
