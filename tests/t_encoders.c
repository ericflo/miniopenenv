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

#include "echo_tools_env.h"
#include "t.h"

#include "openenv/openenv.h"
#include "proto/encode.h"
#include "proto/schema.h"
#include "proto/tool.h"
#include "proto/types.h"
#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/json.h"
#include "wire/json_write.h"
#include "wire/str.h"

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

/* =============================================================================
 * The two tool observations — the same four keys, two more payloads
 *
 * ORACLE: corpus case 74, frames 2, 3 and 4, captured off the reference's MCP
 * echo environment on WS /ws, plus the same three actions over POST /step,
 * which I re-ran against the live 8902 for the `"metadata":null` column. Three
 * of the four frames are reproducible byte for byte; the fourth is frame 3's
 * `result` VALUE, which is a FastMCP dataclass and is the one divergence.
 *
 * WHY THE FIXTURE USES `args_schema_json`. The captured `input_schema` orders a
 * property's keys `type, description` and has no `title`, which is FastMCP's
 * pruned schema — pydantic, and therefore src/proto/schema.c, emits
 * `description, title, type` in ASCII order. No generator here can produce the
 * captured bytes, so an environment that replays them hands the schema over as
 * a literal. That is not a defeat: it is precisely why the escape hatch exists,
 * and it makes the fixture honest about whose bytes those are.
 * ========================================================================== */

/* clang-format off */

/* Corpus case 74, frame 2: `echo_message`'s `input_schema`, verbatim. Both
 * tools in that capture publish the identical schema.
 *
 * THE TABLE AND THE LITERAL BOTH COME FROM tests/echo_tools_env.h, which is the
 * same environment tests/t_replay.c replays that case against and a literal port
 * of envs/echo_tools.c. This file used to carry a private copy of both, which
 * made three copies of one capture's bytes and three places for one of them to
 * lose a space. Two is the floor — a file in envs/ is a PROGRAM and cannot be
 * linked into a test — and the header says so at the top. */
#define ECHO_SCHEMA_LITERAL OE_ECHO_TOOLS_SCHEMA

#define CASE_74_FRAME_2                                                        \
    "{\"type\":\"observation\",\"data\":{\"observation\":{\"metadata\":{},"    \
    "\"tools\":[{\"name\":\"echo_message\",\"description\":\"Echo back the "   \
    "provided message.\",\"input_schema\":" ECHO_SCHEMA_LITERAL "},"           \
    "{\"name\":\"echo_with_length\",\"description\":\"Echo back the message "  \
    "with its length.\",\"input_schema\":" ECHO_SCHEMA_LITERAL "}]},"          \
    "\"reward\":null,\"done\":false}}"

#define CASE_74_FRAME_4                                                        \
    "{\"type\":\"observation\",\"data\":{\"observation\":{\"metadata\":{},"    \
    "\"tool_name\":\"nope\",\"result\":null,\"error\":{"                       \
    "\"error_type\":\"tool_not_found\",\"message\":\"Unknown tool: 'nope'\"}},"\
    "\"reward\":null,\"done\":false}}"

/* clang-format on */

/* The env is rebuilt rather than used whole, because these tests call the
 * ENCODERS directly and an encoder reads `name` and `tools` and nothing else. A
 * zeroed struct with two members set is the smallest thing that can be handed to
 * one, and keeping it that way is how a test that grows a dependency on
 * `state_size` or `reset` announces itself. */
static oe_env echo_tools_env(void)
{
    oe_env env;

    memset(&env, 0, sizeof env);
    env.name  = "EchoEnvironment";
    env.tools = OE_ECHO_TOOLS;
    return env;
}

static oe_str ws_tools_frame(oe_arena *a, const oe_env *env)
{
    oe_buf         *b = oe_buf_new(a);
    oe_schema_fault fault;
    oe_jw           w;

    oe__encode_begin_ws(&w, b);
    oe__encode_frame_open(&w, OE_RES_OBSERVATION);
    T_EQ_INT(oe__encode_tools_ws(&w, env, a, &fault), OE_OK);
    oe__encode_frame_close(&w);
    T_EQ_INT(oe_jw_finish(&w), OE_OK);
    return oe_buf_str(b);
}

static oe_str http_tools(oe_arena *a, const oe_env *env)
{
    oe_buf         *b = oe_buf_new(a);
    oe_schema_fault fault;
    oe_jw           w;

    oe__encode_begin_http(&w, b);
    T_EQ_INT(oe__encode_tools_http(&w, env, a, &fault), OE_OK);
    T_EQ_INT(oe_jw_finish(&w), OE_OK);
    return oe_buf_str(b);
}

static oe_str ws_call_frame(oe_arena *a, const char *name,
                            const oe_tool_out *out)
{
    oe_buf *b = oe_buf_new(a);
    oe_jw   w;

    oe__encode_begin_ws(&w, b);
    oe__encode_frame_open(&w, OE_RES_OBSERVATION);
    oe__encode_call_tool_ws(&w, oe_str_cstr(name), out);
    oe__encode_frame_close(&w);
    T_EQ_INT(oe_jw_finish(&w), OE_OK);
    return oe_buf_str(b);
}

static oe_str http_call(oe_arena *a, const char *name, const oe_tool_out *out)
{
    oe_buf *b = oe_buf_new(a);
    oe_jw   w;

    oe__encode_begin_http(&w, b);
    oe__encode_call_tool_http(&w, oe_str_cstr(name), out);
    T_EQ_INT(oe_jw_finish(&w), OE_OK);
    return oe_buf_str(b);
}

/* CORPUS CASE 74 FRAME 2, byte for byte, with no socket and no Python. The
 * snake_case `input_schema` is this door's spelling and the agent door's
 * `inputSchema` is one file away; t_jsonrpc.c asserts that one. */
static void corpus_74_frame_2_is_the_list_tools_observation(void)
{
    oe_arena *a   = arena_new();
    oe_env    env = echo_tools_env();

    T_SLICE_IS(ws_tools_frame(a, &env), CASE_74_FRAME_2);

    /* The same observation over POST /step, re-run against the live 8902
     * before this line was written. Row 2 of THE TABLE: the key is here and
     * its value is null, because discovery produced no metadata. */
    T_SLICE_IS(http_tools(a, &env),
               "{\"observation\":{\"metadata\":{},\"tools\":[{\"name\":"
               "\"echo_message\",\"description\":\"Echo back the provided "
               "message.\",\"input_schema\":" ECHO_SCHEMA_LITERAL "},{\"name\":"
               "\"echo_with_length\",\"description\":\"Echo back the message "
               "with its length.\",\"input_schema\":" ECHO_SCHEMA_LITERAL
               "}]},\"reward\":null,\"done\":false,\"metadata\":null}");

    oe_arena_free(a);
}

/* CORPUS CASE 74 FRAME 4, byte for byte — including the message, which is
 * FastMCP's `f"Unknown tool: {name!r}"` and is reproducible because
 * src/proto/pyrepr.c owns Python's repr. The host composes the sentence; this
 * encoder writes the two-key ToolError around it. */
static void corpus_74_frame_4_is_the_unknown_tool_observation(void)
{
    oe_arena   *a = arena_new();
    oe_tool_out out;

    T_TRUE(oe__tool_out_init(&out, a, true));
    oe_tool_fail(&out, OE_TOOLERR_NOT_FOUND, "Unknown tool: 'nope'");

    T_SLICE_IS(ws_call_frame(a, "nope", &out), CASE_74_FRAME_4);

    /* A handler that wrote a value AND then failed still sends `result:null`:
     * the error wins in tool.c and the encoder nulls the result, which is what
     * the reference's model does with `result=None` beside a populated
     * `error`. */
    oe_tool_str(&out, "a value nobody will see");
    T_SLICE_IS(ws_call_frame(a, "nope", &out), CASE_74_FRAME_4);

    oe_arena_free(a);
}

/* CORPUS CASE 74 FRAME 3 IS THE SHAPE AND NOT THE VALUE, and that sentence is
 * the whole disposition of the case. The observation the reference sent is
 *
 *   {"metadata":{},"tool_name":"echo_message","result":{"content":[…],
 *    "structured_content":{"result":"Hi!"},"meta":{"fastmcp":{…}},
 *    "data":"Hi!","is_error":false},"error":null}
 *
 * and those five result keys are `fastmcp.client.client.CallToolResult`'s
 * `__dataclass_fields__` in declaration order — a third-party dataclass, from
 * the branch of the reference that has a FastMCP client. The branch we emit
 * puts the tool's RETURN VALUE there, and the only OpenEnv client that exists
 * reads `result["data"]` when the result is a dict with a `data` key and
 * otherwise the whole result (mcp_client.py:462-465), so a bare value is what
 * it wants. Everything outside `result` is byte-identical. */
static void corpus_74_frame_3_is_our_shape_with_our_value(void)
{
    oe_arena   *a = arena_new();
    oe_tool_out out;

    T_TRUE(oe__tool_out_init(&out, a, true));
    oe_tool_str(&out, "Hi!");

    T_SLICE_IS(ws_call_frame(a, "echo_message", &out),
               "{\"type\":\"observation\",\"data\":{\"observation\":{"
               "\"metadata\":{},\"tool_name\":\"echo_message\","
               "\"result\":\"Hi!\",\"error\":null},"
               "\"reward\":null,\"done\":false}}");

    /* Any JSON value is legal, because the reference's is: `{"result":42}` is
     * a complete answer on the branch with no FastMCP client. */
    oe_tool_int(&out, 42);
    T_SLICE_IS(ws_call_frame(a, "bump", &out),
               "{\"type\":\"observation\",\"data\":{\"observation\":{"
               "\"metadata\":{},\"tool_name\":\"bump\",\"result\":42,"
               "\"error\":null},\"reward\":null,\"done\":false}}");

    /* And a handler that sets nothing publishes null, which is the default the
     * reference publishes too. */
    T_TRUE(oe__tool_out_init(&out, a, true));
    T_SLICE_IS(ws_call_frame(a, "bump", &out),
               "{\"type\":\"observation\",\"data\":{\"observation\":{"
               "\"metadata\":{},\"tool_name\":\"bump\",\"result\":null,"
               "\"error\":null},\"reward\":null,\"done\":false}}");

    oe_arena_free(a);
}

/* THE DIVERGENCE APPLIES TO A TOOL CALL TOO, and it has to: these are ordinary
 * observations, so rows 1 and 2 of THE TABLE are the same two rules. A tool
 * that sets a bool reward is the sharpest case, because it is the value the two
 * transports cannot both spell — 1.0 over HTTP, `true` on the WebSocket.
 *
 * This is also where `stepwise` earns its place in the header. `reward` and
 * `done` are read HERE, by the trainer door's encoder, and they are not read at
 * all by the agent door's `oe__rpc_write_result`, which has nowhere to put
 * them. The bool is not a condition inside a function; it is which function the
 * host called. */
static void a_tool_call_carries_a_reward_and_the_transports_disagree(void)
{
    oe_arena   *a = arena_new();
    oe_tool_out out;
    oe_str      http;
    oe_str      ws;

    T_TRUE(oe__tool_out_init(&out, a, true));
    oe_tool_str(&out, "done");
    out.reward.tag  = OE_R_BOOL;
    out.reward.as.b = true;
    out.done        = true;

    http = http_call(a, "bump", &out);
    ws   = ws_call_frame(a, "bump", &out);

    T_SLICE_IS(http, "{\"observation\":{\"metadata\":{},\"tool_name\":\"bump\","
                     "\"result\":\"done\",\"error\":null},\"reward\":1.0,"
                     "\"done\":true,\"metadata\":null}");
    T_SLICE_IS(ws, "{\"type\":\"observation\",\"data\":{\"observation\":{"
                   "\"metadata\":{},\"tool_name\":\"bump\",\"result\":\"done\","
                   "\"error\":null},\"reward\":true,\"done\":true}}");

    /* If a future reader unifies the pair, this is the line that says no —
     * exactly as `the_two_transports_must_disagree` says it for an ordinary
     * observation. */
    T_TRUE(http.n != ws.n);

    oe_arena_free(a);
}

/* A MISTAKE IN THE AUTHOR'S TABLE COMES BACK NAMED, THROUGH THE ENCODER. This
 * is the one thing a tool observation can do that no other encoder here can:
 * it embeds a generated document, so it inherits the generator's one failure
 * mode. t_schema.c asserts the fault itself, down to the field; what is checked
 * here is that it travels OUT of an encoder with the tool's name on it instead
 * of becoming a 200 with half a schema in it.
 *
 * Nothing a peer sends can reach this branch. `oe_env.tools` is const, so a
 * table that built one document builds it forever, and src/server/serve.c
 * checks the environment before it takes the port. */
static void a_broken_tool_schema_is_a_named_fault(void)
{
    static const oe_tool BROKEN[] = {
        { "fine", "", NULL, NULL, NULL },
        { "broken", "", NULL, "{oops", NULL },
        OE_TOOLS_END
    };
    oe_arena       *a = arena_new();
    oe_env          env;
    oe_schema_fault fault;
    oe_buf         *b = oe_buf_new(a);
    oe_jw           w;

    memset(&env, 0, sizeof env);
    env.name  = "BrokenEnvironment";
    env.tools = BROKEN;

    oe__encode_begin_ws(&w, b);
    T_EQ_INT(oe__encode_tools_ws(&w, &env, a, &fault), OE_EJSON);
    T_EQ_INT(fault.kind, OE_SCHEMA_FAULT_BAD_LITERAL);
    T_EQ_STR(fault.tool_name, "broken");
    T_EQ_STR(fault.env_name, "BrokenEnvironment");

    /* The buffer holds a prefix and the caller discards it. Asserting that it
     * is a PREFIX rather than empty is the honest claim: an appending writer
     * cannot un-write, which is why the failure has to be a return value. */
    T_TRUE(oe_buf_str(b).n > 0);

    oe_arena_free(a);
}

/* A NULL is our bug and not the peer's, and an empty table is a tool surface
 * with no tools in it — which is a different statement from having no tool
 * surface, and the difference is a -32603 that never reaches this file. */
static void a_tool_encoder_answers_every_input(void)
{
    oe_arena       *a   = arena_new();
    oe_env          env = echo_tools_env();
    oe_schema_fault fault;
    oe_buf         *b   = oe_buf_new(a);
    oe_jw           w;

    oe__encode_begin_ws(&w, b);
    T_EQ_INT(oe__encode_tools_ws(&w, NULL, a, &fault), OE_EUSAGE);

    env.tools = NULL;
    T_SLICE_IS(http_tools(a, &env),
               "{\"observation\":{\"metadata\":{},\"tools\":[]},"
               "\"reward\":null,\"done\":false,\"metadata\":null}");

    /* And the call encoders write nothing at all for a NULL `out`, which
     * oe_jw_finish then reports — the same contract every other encoder in
     * this file has. */
    {
        oe_buf *c = oe_buf_new(a);
        oe_jw   v;

        oe__encode_begin_ws(&v, c);
        oe__encode_call_tool_ws(&v, OE_STR("x"), NULL);
        T_EQ_INT(oe_buf_str(c).n, 0);
        oe__encode_call_tool_http(&v, OE_STR("x"), NULL);
        T_EQ_INT(oe_buf_str(c).n, 0);
    }

    oe_arena_free(a);
}

/* =============================================================================
 * 12. The author-facing read/write helpers the rest of the suite never reached.
 *
 * `make coverage` and tools/check.sh's "every public function executes" rule are
 * what turned "declared, defined, linked, never once run" from an invisible fact
 * into a build-visible one — the WS-reward-encoder blind spot again, this time
 * on the [SDK] value surface. These are pure reads and writes over one arena, so
 * the cost of closing the gap is this one case. Every function named below was a
 * ZERO-execution row until it was.
 * ========================================================================== */
static void the_author_facing_value_helpers_round_trip(void)
{
    oe_arena      *a    = arena_new();
    oe_json       *root = oe_json_obj(a);
    oe_json       *src  = oe_json_obj(a);
    oe_json       *nest;
    oe_json       *arr;
    const oe_json *m;

    /* oe_obj_set_real writes a double; oe_obj_get_real and oe_as_real read it
     * back, both tolerating a missing key or a NULL with the caller's fallback
     * rather than an error path. */
    oe_obj_set_real(root, "temp", 21.5);
    T_TRUE(oe_obj_get_real(root, "temp", -1.0) == 21.5);
    T_TRUE(oe_obj_get_real(root, "absent", -1.0) == -1.0);
    T_TRUE(oe_as_real(oe_obj_get(root, "temp"), -1.0) == 21.5);
    T_TRUE(oe_as_real(NULL, 9.0) == 9.0);

    /* oe_obj_set_obj hands back a nested container that remembers its arena, so
     * the author names none. */
    nest = oe_obj_set_obj(root, "nested");
    T_TRUE(nest != NULL);
    oe_obj_set_real(nest, "x", 3.0);
    T_TRUE(oe_obj_get_real(oe_obj_get(root, "nested"), "x", -1.0) == 3.0);

    /* oe_obj_set_json deep-copies a whole subtree into root's arena, so `src`
     * may die immediately afterwards. */
    oe_obj_set_real(src, "y", 4.0);
    oe_obj_set_json(root, "copy", src);
    T_TRUE(oe_obj_get_real(oe_obj_get(root, "copy"), "y", -1.0) == 4.0);

    /* oe_val_at reaches a member by position; the object preserves insertion
     * order (it is the dict CPython built), so member 0 is the first real set. */
    m = oe_val_at(root, 0);
    T_TRUE(oe_as_real(m, -1.0) == 21.5);
    T_TRUE(oe_val_at(root, 999) == NULL);

    /* oe_at reaches an array element by position, with NULL past the end. */
    arr = oe_obj_set_arr(root, "vals");
    oe_arr_add_real(arr, 7.0);
    oe_arr_add_real(arr, 8.0);
    T_TRUE(oe_as_real(oe_at(arr, 1), -1.0) == 8.0);
    T_TRUE(oe_at(arr, 999) == NULL);

    oe_arena_free(a);
}

/* oe_version() is the one version a C caller reads; rule 21 holds it equal to
 * the Makefile's VERSION, but until now nothing had ever CALLED it. */
static void the_library_reports_a_nonempty_version(void)
{
    const char *v = oe_version();
    T_TRUE(v != NULL);
    T_TRUE(v[0] != '\0');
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

    T_RUN(corpus_74_frame_2_is_the_list_tools_observation);
    T_RUN(corpus_74_frame_4_is_the_unknown_tool_observation);
    T_RUN(corpus_74_frame_3_is_our_shape_with_our_value);
    T_RUN(a_tool_call_carries_a_reward_and_the_transports_disagree);
    T_RUN(a_broken_tool_schema_is_a_named_fault);
    T_RUN(a_tool_encoder_answers_every_input);

    T_RUN(the_author_facing_value_helpers_round_trip);
    T_RUN(the_library_reports_a_nonempty_version);

    return T_SUMMARY("t_encoders");
}
