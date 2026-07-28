/* t_schema.c — the field table produces the captured schema, sub-object by
 * sub-object.
 *
 * THE ORACLE IS CORPUS CASE 2, `GET /schema`, 1468 bytes, captured from the
 * reference server running fixtures/probe_env.py. Every expected string below
 * was copied out of tests/fixtures/reference-corpus.json; none was copied out
 * of a C function, and the field tables at the top of this file are a
 * transcription of probe_env.py's three model classes and nothing else.
 *
 * WHY THREE COMPARISONS AND NOT ONE. The document is three independent
 * sub-objects, and a single 1468-byte diff reports the first byte that differs
 * — which, for a document whose parts are built by different code, is a poor
 * name for the thing that broke. Diffing `action`, `observation` and `state`
 * separately means a failure says which generator disagrees before it says
 * where. The whole-document case runs last and mostly proves the three keys
 * are in the right order.
 *
 * The second oracle is the EchoAction schema [probed] in
 * docs/evidence/REFERENCE-NOTES.md section 3.7. The corpus cannot pin
 * `required`, because both of probe_env.py's action fields have defaults and
 * pydantic then omits the keyword entirely; the echo probe is a model with one
 * field and no default, and it is the only evidence anywhere of what `required`
 * looks like on this wire.
 *
 * THE THIRD ORACLE, AND THE ONE PART 8 IS ABOUT, is corpus case 74's
 * `input_schema` — a tool's argument schema, captured off the reference's own
 * `/ws` from the MCP echo environment. Part 8 makes two claims about it and
 * they pull in opposite directions, which is why both are tested here:
 *
 *   the ENVELOPE is ours to generate — four keywords, no title, no injected
 *   `metadata` — and the field writer inside it is the SAME ONE the action
 *   model uses, unchanged, which the shared P_* macros below prove by
 *   construction: one string literal, two expectations;
 *
 *   the captured PROPERTY cannot be generated at all. FastMCP prunes `title`
 *   and emits `{"type": …, "description": …}`, while pydantic — and therefore
 *   this generator — emits `description, title, type` in ASCII order. So the
 *   fixture environment that replays case 74 must hand the schema over as a
 *   literal, and the literal hatch is tested against the captured bytes.
 */

#include "t.h"

#include "openenv/openenv.h"
#include "proto/encode.h"
#include "proto/schema.h"
#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/err.h"
#include "wire/json_write.h"
#include "wire/str.h"

#include <stddef.h>
#include <string.h>

#define KIB(n) ((size_t) (n) * (size_t) 1024)

/* =============================================================================
 * The environment under test: fixtures/probe_env.py, transcribed
 *
 *     class CounterAction(Action):        amount: int = 1
 *                                         note: str = ""
 *     class CounterObservation(Observation):
 *                                         total: int = 0
 *                                         last_note: str = ""
 *
 * The three protocol-owned fields those classes inherit — metadata on the
 * action, done/reward/metadata on the observation — are deliberately NOT here.
 * If they appear in the output it is because src/proto/schema.c put them there,
 * which is the point of the first two cases.
 * ========================================================================== */

static const oe_field COUNTER_ACTION[] = {
    { "amount", OE_F_INT, "1",    NULL },
    { "note",   OE_F_STR, "\"\"", NULL },
    OE_FIELDS_END
};

static const oe_field COUNTER_OBSERVATION[] = {
    { "total",     OE_F_INT, "0",    NULL },
    { "last_note", OE_F_STR, "\"\"", NULL },
    OE_FIELDS_END
};

/* --- the captured bytes ---------------------------------------------------- */

#define EXPECT_ACTION                                                          \
    "{\"additionalProperties\":false,\"properties\":{"                         \
    "\"metadata\":{\"additionalProperties\":true,\"description\":\"Additional " \
    "metadata for the action\",\"title\":\"Metadata\",\"type\":\"object\"},"    \
    "\"amount\":{\"default\":1,\"title\":\"Amount\",\"type\":\"integer\"},"     \
    "\"note\":{\"default\":\"\",\"title\":\"Note\",\"type\":\"string\"}},"      \
    "\"title\":\"CounterAction\",\"type\":\"object\"}"

#define EXPECT_OBSERVATION                                                     \
    "{\"additionalProperties\":false,\"properties\":{"                         \
    "\"done\":{\"default\":false,\"description\":\"Whether the episode has "    \
    "terminated\",\"title\":\"Done\",\"type\":\"boolean\"},"                    \
    "\"reward\":{\"anyOf\":[{\"type\":\"boolean\"},{\"type\":\"integer\"},"     \
    "{\"type\":\"number\"},{\"type\":\"null\"}],\"default\":null,"              \
    "\"description\":\"Reward signal from the last action\","                   \
    "\"title\":\"Reward\"},"                                                    \
    "\"metadata\":{\"additionalProperties\":true,\"description\":\"Additional " \
    "metadata for the observation\",\"title\":\"Metadata\","                    \
    "\"type\":\"object\"},"                                                     \
    "\"total\":{\"default\":0,\"title\":\"Total\",\"type\":\"integer\"},"       \
    "\"last_note\":{\"default\":\"\",\"title\":\"Last Note\","                  \
    "\"type\":\"string\"}},"                                                    \
    "\"title\":\"CounterObservation\",\"type\":\"object\"}"

#define EXPECT_STATE                                                           \
    "{\"additionalProperties\":true,\"description\":\"Base class for "          \
    "environment state.\\n\\nRepresents internal environment state, separate "  \
    "from observations.\",\"properties\":{"                                     \
    "\"episode_id\":{\"anyOf\":[{\"type\":\"string\"},{\"type\":\"null\"}],"    \
    "\"default\":null,\"description\":\"Unique identifier for the current "     \
    "episode\",\"title\":\"Episode Id\"},"                                      \
    "\"step_count\":{\"default\":0,\"description\":\"Number of steps taken in " \
    "the current episode\",\"minimum\":0,\"title\":\"Step Count\","             \
    "\"type\":\"integer\"}},"                                                   \
    "\"title\":\"State\",\"type\":\"object\"}"

#define EXPECT_BODY                                                            \
    "{\"action\":" EXPECT_ACTION ",\"observation\":" EXPECT_OBSERVATION        \
    ",\"state\":" EXPECT_STATE "}"

/* --- one property, written once and expected twice --------------------------
 * These two macros are the whole of the "same field writer, different
 * envelope" claim, and they are worth more as macros than as two spelled-out
 * strings: an expectation that is one string literal used in an ACTION
 * expectation and in a TOOL expectation cannot be satisfied by two field
 * writers that agree today. If write_declared_field ever grows a branch on
 * which envelope it is inside, one of the two cases below fails. */
#define P_MESSAGE                                                              \
    "\"message\":{\"description\":\"The message to echo back\","               \
    "\"title\":\"Message\",\"type\":\"string\"}"

#define P_METADATA_ACTION                                                      \
    "\"metadata\":{\"additionalProperties\":true,\"description\":\"Additional " \
    "metadata for the action\",\"title\":\"Metadata\",\"type\":\"object\"}"

/* Corpus case 74, the `list_tools` frame, `echo_message`'s `input_schema`,
 * copied out of tests/fixtures/reference-corpus.json. Note the property's
 * keys: `type` BEFORE `description`, which is not ASCII order and is not what
 * any pydantic model produces — it is FastMCP's pruned schema, and it is the
 * reason the literal hatch exists. */
#define EXPECT_CAPTURED_TOOL_SCHEMA                                            \
    "{\"additionalProperties\":false,\"properties\":{\"message\":{"            \
    "\"type\":\"string\",\"description\":\"The message to echo back\"}},"      \
    "\"required\":[\"message\"],\"type\":\"object\"}"

/* =============================================================================
 * Scaffolding
 * ========================================================================== */

static oe_arena *arena_new(void)
{
    oe_arena *a = oe_arena_new(0, KIB(256));

    T_TRUE(a != NULL);
    return a;
}

/* An environment is seventeen members and every test below cares about four of
 * them, so it is zeroed and then filled in. A NULL callback here is not a
 * shortcut: nothing in this file runs an episode, and the schema generator can
 * only ever read the const table. */
static oe_env env_of(const char *name, const oe_field *action,
                     const oe_field *observation)
{
    oe_env e;

    memset(&e, 0, sizeof e);
    e.name               = name;
    e.action_fields      = action;
    e.observation_fields = observation;
    return e;
}

static oe_env counter_env(void)
{
    return env_of("CounterEnvironment", COUNTER_ACTION, COUNTER_OBSERVATION);
}

/* The three sub-objects and the whole body, each as a slice. The writer is
 * opened with encode.h's HTTP opener rather than oe_jw_init, because which JSON
 * style an HTTP body is written in is a decision src/proto/ owns and a test
 * that made its own would stop noticing if that decision changed. */
static oe_str action_schema(oe_arena *a, const oe_env *env, oe_err *out_err,
                            oe_schema_fault *fault)
{
    oe_buf *b = oe_buf_new(a);
    oe_jw   w;

    oe__schema_fault_init(fault);
    oe__encode_begin_http(&w, b);
    *out_err = oe__schema_write_action(&w, env, a, fault);
    if (*out_err == OE_OK) {
        *out_err = oe_jw_finish(&w);
    }
    return oe_buf_str(b);
}

static oe_str observation_schema(oe_arena *a, const oe_env *env,
                                 oe_err *out_err, oe_schema_fault *fault)
{
    oe_buf *b = oe_buf_new(a);
    oe_jw   w;

    oe__schema_fault_init(fault);
    oe__encode_begin_http(&w, b);
    *out_err = oe__schema_write_observation(&w, env, a, fault);
    if (*out_err == OE_OK) {
        *out_err = oe_jw_finish(&w);
    }
    return oe_buf_str(b);
}

static oe_str state_schema(oe_arena *a)
{
    oe_buf *b = oe_buf_new(a);
    oe_jw   w;

    oe__encode_begin_http(&w, b);
    oe__schema_write_state(&w);
    T_EQ_INT(oe_jw_finish(&w), OE_OK);
    return oe_buf_str(b);
}

/* One tool's argument schema. The environment reaches the generator for fault
 * diagnostics only — the same way it reaches write_declared_field — so the
 * cases below hand it one that declares nothing. */
static oe_str tool_args_schema(oe_arena *a, const oe_env *env,
                               const oe_tool *tool, oe_err *out_err,
                               oe_schema_fault *fault)
{
    oe_buf *b = oe_buf_new(a);
    oe_jw   w;

    oe__schema_fault_init(fault);
    oe__encode_begin_http(&w, b);
    *out_err = oe__schema_write_tool_args(&w, tool, env, a, fault);
    if (*out_err == OE_OK) {
        *out_err = oe_jw_finish(&w);
    }
    return oe_buf_str(b);
}

#define T_SLICE_IS(sl, want)                                                   \
    do {                                                                       \
        oe_str oe_t_s_ = (sl);                                                 \
        T_EQ_MEM(oe_t_s_.p, oe_t_s_.n, "" want, sizeof(want) - 1);             \
    } while (0)

/* For the two cases that assert about one END of a document rather than all of
 * it. `sizeof(lit) - 1` and never a hand-counted length: a literal knows how
 * long it is, and a test that miscounts fails for a reason that is not the one
 * it is about. */
#define T_STARTS_WITH(sl, want)                                                \
    do {                                                                       \
        oe_str oe_t_s_ = (sl);                                                 \
        size_t oe_t_n_ = sizeof(want) - 1;                                     \
        T_TRUE(oe_t_s_.n >= oe_t_n_);                                          \
        if (oe_t_s_.n >= oe_t_n_) {                                            \
            T_EQ_MEM(oe_t_s_.p, oe_t_n_, "" want, oe_t_n_);                    \
        }                                                                      \
    } while (0)

#define T_ENDS_WITH(sl, want)                                                  \
    do {                                                                       \
        oe_str oe_t_s_ = (sl);                                                 \
        size_t oe_t_n_ = sizeof(want) - 1;                                     \
        T_TRUE(oe_t_s_.n >= oe_t_n_);                                          \
        if (oe_t_s_.n >= oe_t_n_) {                                            \
            T_EQ_MEM(oe_t_s_.p + oe_t_s_.n - oe_t_n_, oe_t_n_, "" want,        \
                     oe_t_n_);                                                 \
        }                                                                      \
    } while (0)

/* =============================================================================
 * 1. The three sub-objects, one comparison each
 * ========================================================================== */

static void the_action_schema_is_the_captured_one(void)
{
    oe_arena       *a   = arena_new();
    oe_env          env = counter_env();
    oe_schema_fault fault;
    oe_err          e = OE_OK;
    oe_str          s = action_schema(a, &env, &e, &fault);

    T_EQ_INT(e, OE_OK);
    T_SLICE_IS(s, EXPECT_ACTION);

    /* Three properties for a table that declares two: `metadata` is the
     * protocol's, it was injected by schema.c, and it leads. */
    oe_arena_free(a);
}

static void the_observation_schema_is_the_captured_one(void)
{
    oe_arena       *a   = arena_new();
    oe_env          env = counter_env();
    oe_schema_fault fault;
    oe_err          e = OE_OK;
    oe_str          s = observation_schema(a, &env, &e, &fault);

    T_EQ_INT(e, OE_OK);
    T_SLICE_IS(s, EXPECT_OBSERVATION);
    oe_arena_free(a);
}

static void the_state_schema_is_the_captured_one(void)
{
    oe_arena *a = arena_new();

    T_SLICE_IS(state_schema(a), EXPECT_STATE);
    oe_arena_free(a);
}

/* WART-06. The environment that produced the capture declares
 * `class CounterState(State): total: int = 0`, and no trace of `total` reaches
 * this object. The function that writes it takes no environment argument, so
 * this case cannot fail while that stays true — which is the point of writing
 * it that way, and this case is what makes the signature load-bearing rather
 * than a convention. */
static void the_state_schema_describes_no_environment_ever(void)
{
    oe_arena *a = arena_new();
    oe_str    once;
    oe_str    twice;

    once  = state_schema(a);
    twice = state_schema(a);
    T_EQ_MEM(once.p, once.n, twice.p, twice.n);

    /* And it says `"additionalProperties":true` where a model says false: the
     * base State is not extra="forbid", so this object forbids nothing and
     * describes nothing. */
    T_STARTS_WITH(once, "{\"additionalProperties\":true,");
    oe_arena_free(a);
}

/* =============================================================================
 * 2. The whole document
 * ========================================================================== */

static void the_whole_document_is_the_captured_one(void)
{
    oe_arena       *a   = arena_new();
    oe_env          env = counter_env();
    oe_buf         *b   = oe_buf_new(a);
    oe_schema_fault fault;
    oe_err          e = oe__schema_build(&env, a, b, &fault);

    T_EQ_INT(e, OE_OK);
    T_EQ_INT(fault.kind, OE_SCHEMA_FAULT_NONE);
    T_SLICE_IS(oe_buf_str(b), EXPECT_BODY);

    /* The captured response carried `content-length: 1468`. Ours is the same
     * document, so it is the same length — and a length that agrees while the
     * bytes do not would mean two errors that cancel, which is worth one line
     * to rule out. */
    T_EQ_INT((long long) oe_buf_len(b), 1468);
    oe_arena_free(a);
}

/* Building it twice gives the same bytes, which is the claim that lets the
 * server build it ONCE at startup and memcpy it forever. It holds because the
 * generator reads nothing but a const table — no clock, no counter, no cache,
 * and no file-scope memory anywhere in src/proto/ (tools/check.sh rule 14). */
static void the_document_never_changes(void)
{
    oe_arena       *a   = arena_new();
    oe_env          env = counter_env();
    oe_buf         *first  = oe_buf_new(a);
    oe_buf         *second = oe_buf_new(a);
    oe_schema_fault fault;

    T_EQ_INT(oe__schema_build(&env, a, first, &fault), OE_OK);
    T_EQ_INT(oe__schema_build(&env, a, second, &fault), OE_OK);
    T_EQ_MEM(oe_buf_str(first).p, oe_buf_len(first), oe_buf_str(second).p,
             oe_buf_len(second));
    oe_arena_free(a);
}

/* =============================================================================
 * 3. The two ordering regimes
 * ========================================================================== */

/* Keywords sorted, members not. The table below is declared in an order no sort
 * would produce, and the fields are chosen so that every keyword this generator
 * can emit appears at least once. */
static void keywords_are_sorted_and_members_are_not(void)
{
    static const oe_field OUT_OF_ORDER[] = {
        { "zulu",  OE_F_STR,  "\"z\"", "the last letter" },
        { "alpha", OE_F_BOOL, "true",  NULL },
        { "bag",   OE_F_OBJ,  NULL,    NULL },
        /* An array, so `items` appears — and appears BETWEEN `description` and
         * `title`, which is where ASCII order puts it and where the three
         * keyword lists in schema.c say it goes. */
        { "list",  OE_F_ARR,  "[]",    "a list of anything" },
        OE_FIELDS_END
    };
    oe_arena       *a   = arena_new();
    oe_env          env = env_of("OrderEnvironment", OUT_OF_ORDER, NULL);
    oe_schema_fault fault;
    oe_err          e = OE_OK;
    oe_str          s = action_schema(a, &env, &e, &fault);

    T_EQ_INT(e, OE_OK);
    T_SLICE_IS(
        s,
        "{\"additionalProperties\":false,\"properties\":{"
        "\"metadata\":{\"additionalProperties\":true,\"description\":"
        "\"Additional metadata for the action\",\"title\":\"Metadata\","
        "\"type\":\"object\"},"
        "\"zulu\":{\"default\":\"z\",\"description\":\"the last letter\","
        "\"title\":\"Zulu\",\"type\":\"string\"},"
        "\"alpha\":{\"default\":true,\"title\":\"Alpha\",\"type\":\"boolean\"},"
        "\"bag\":{\"additionalProperties\":true,\"title\":\"Bag\","
        "\"type\":\"object\"},"
        "\"list\":{\"default\":[],\"description\":\"a list of anything\","
        "\"items\":{},\"title\":\"List\",\"type\":\"array\"}},"
        "\"required\":[\"bag\"],"
        "\"title\":\"OrderAction\",\"type\":\"object\"}");
    oe_arena_free(a);
}

/* pydantic's rule, and the two cases that catch a naive one: an underscore
 * becomes a space AND starts a new word, and `id` becomes "Id" rather than the
 * "ID" a human would write. */
static void a_title_is_the_field_name_in_title_case(void)
{
    char   out[32];
    size_t n = 0;

    T_TRUE(oe__schema_title(OE_STR("last_note"), out, sizeof out, &n));
    T_EQ_MEM(out, n, "Last Note", 9);

    T_TRUE(oe__schema_title(OE_STR("episode_id"), out, sizeof out, &n));
    T_EQ_MEM(out, n, "Episode Id", 10);

    T_TRUE(oe__schema_title(OE_STR("total"), out, sizeof out, &n));
    T_EQ_MEM(out, n, "Total", 5);

    /* Already capitalised, and mid-word capitals are folded: `.title()` lowers
     * every cased character that follows another one. */
    T_TRUE(oe__schema_title(OE_STR("HTTPStatus"), out, sizeof out, &n));
    T_EQ_MEM(out, n, "Httpstatus", 10);

    /* A digit is uncased, so it separates words exactly as `_` does. */
    T_TRUE(oe__schema_title(OE_STR("x2y"), out, sizeof out, &n));
    T_EQ_MEM(out, n, "X2Y", 3);

    T_TRUE(oe__schema_title(OE_STR("a__b"), out, sizeof out, &n));
    T_EQ_MEM(out, n, "A  B", 4);

    /* `.strip()` — the third step of pydantic/json_schema.py:2170, and the one
     * a reader deriving the rule from `.title().replace()` alone leaves out. A
     * trailing underscore is a legal identifier and the conventional way to
     * spell a reserved word, so `class_` is a name an author really writes; the
     * space it becomes is stripped, and the INTERIOR run above is not. */
    T_TRUE(oe__schema_title(OE_STR("trailing_"), out, sizeof out, &n));
    T_EQ_MEM(out, n, "Trailing", 8);

    T_TRUE(oe__schema_title(OE_STR("class_"), out, sizeof out, &n));
    T_EQ_MEM(out, n, "Class", 5);

    T_TRUE(oe__schema_title(OE_STR("a_"), out, sizeof out, &n));
    T_EQ_MEM(out, n, "A", 1);

    T_TRUE(oe__schema_title(OE_STR("_lead"), out, sizeof out, &n));
    T_EQ_MEM(out, n, "Lead", 4);

    /* A name that is nothing BUT underscores strips to nothing, which is a
     * legal (if useless) title and not a failure. */
    T_TRUE(oe__schema_title(OE_STR("__"), out, sizeof out, &n));
    T_EQ_INT((int) n, 0);

    /* Nothing is truncated: a name that does not fit is refused whole. */
    T_TRUE(!oe__schema_title(OE_STR("abc"), out, 2, &n));
    T_TRUE(!oe__schema_title(oe_str_empty(), out, sizeof out, &n));
}

/* =============================================================================
 * 4. `required`, which is derived and sometimes absent
 * ========================================================================== */

/* The second oracle: `class EchoAction(Action): message: str`, [probed] in
 * docs/evidence/REFERENCE-NOTES.md section 3.7, which carries the whole
 * document the probe returned. One field, no default, so `required` exists —
 * and it sorts between `properties` and `title`, which is the one position in
 * the document that a hand-written generator gets wrong. */
static void required_holds_the_fields_that_have_no_default(void)
{
    static const oe_field ECHO_ACTION[] = {
        { "message", OE_F_STR, NULL, NULL },
        OE_FIELDS_END
    };
    oe_arena       *a   = arena_new();
    oe_env          env = env_of("EchoEnvironment", ECHO_ACTION, NULL);
    oe_schema_fault fault;
    oe_err          e = OE_OK;
    oe_str          s = action_schema(a, &env, &e, &fault);

    T_EQ_INT(e, OE_OK);
    T_SLICE_IS(s,
               "{\"additionalProperties\":false,\"properties\":{"
               "\"metadata\":{\"additionalProperties\":true,\"description\":"
               "\"Additional metadata for the action\",\"title\":\"Metadata\","
               "\"type\":\"object\"},"
               "\"message\":{\"title\":\"Message\",\"type\":\"string\"}},"
               "\"required\":[\"message\"],"
               "\"title\":\"EchoAction\",\"type\":\"object\"}");
    oe_arena_free(a);
}

/* And when every field has a default the keyword is ABSENT, not empty. Corpus
 * case 2 is the evidence — `"properties":{...},"title":"CounterAction"` with
 * nothing between them — and `"required":[]` would be a different document. */
static void required_is_omitted_entirely_when_nothing_is_required(void)
{
    oe_arena       *a   = arena_new();
    oe_env          env = counter_env();
    oe_schema_fault fault;
    oe_err          e = OE_OK;
    oe_str          s = action_schema(a, &env, &e, &fault);

    T_EQ_INT(e, OE_OK);
    T_TRUE(strstr(EXPECT_ACTION, "\"required\"") == NULL);
    T_EQ_INT(e, OE_OK);
    T_SLICE_IS(s, EXPECT_ACTION);
    oe_arena_free(a);
}

/* =============================================================================
 * 5. The protocol's fields belong to the protocol
 * ========================================================================== */

/* An author who declares `done`, `reward` or `metadata` is describing a field
 * the base class already has. The protocol's declaration wins and the author's
 * row is skipped, because emitting both would produce an object with a
 * duplicate key — legal JSON whose meaning depends on which parser reads it. */
static void an_author_cannot_redeclare_a_protocol_field(void)
{
    static const oe_field COLLIDING[] = {
        { "reward",   OE_F_REAL, "0.0",  NULL },
        { "done",     OE_F_BOOL, "true", NULL },
        { "metadata", OE_F_OBJ,  "{}",   NULL },
        { "total",    OE_F_INT,  "0",    NULL },
        OE_FIELDS_END
    };
    oe_arena       *a   = arena_new();
    oe_env          env = env_of("CounterEnvironment", NULL, COLLIDING);
    oe_schema_fault fault;
    oe_err          e = OE_OK;
    oe_str          s = observation_schema(a, &env, &e, &fault);

    T_EQ_INT(e, OE_OK);
    T_SLICE_IS(
        s,
        "{\"additionalProperties\":false,\"properties\":{"
        "\"done\":{\"default\":false,\"description\":\"Whether the episode has "
        "terminated\",\"title\":\"Done\",\"type\":\"boolean\"},"
        "\"reward\":{\"anyOf\":[{\"type\":\"boolean\"},{\"type\":\"integer\"},"
        "{\"type\":\"number\"},{\"type\":\"null\"}],\"default\":null,"
        "\"description\":\"Reward signal from the last action\","
        "\"title\":\"Reward\"},"
        "\"metadata\":{\"additionalProperties\":true,\"description\":"
        "\"Additional metadata for the observation\",\"title\":\"Metadata\","
        "\"type\":\"object\"},"
        "\"total\":{\"default\":0,\"title\":\"Total\",\"type\":\"integer\"}},"
        "\"title\":\"CounterObservation\",\"type\":\"object\"}");

    /* `metadata` is an action field too, and `done`/`reward` are not: an action
     * that happens to carry a key called `done` is an ordinary field. */
    env = env_of("CounterEnvironment", COLLIDING, NULL);
    s   = action_schema(a, &env, &e, &fault);
    T_EQ_INT(e, OE_OK);
    T_TRUE(strstr(EXPECT_ACTION, "\"done\"") == NULL);
    T_SLICE_IS(
        s,
        "{\"additionalProperties\":false,\"properties\":{"
        "\"metadata\":{\"additionalProperties\":true,\"description\":"
        "\"Additional metadata for the action\",\"title\":\"Metadata\","
        "\"type\":\"object\"},"
        "\"reward\":{\"default\":0.0,\"title\":\"Reward\","
        "\"type\":\"number\"},"
        "\"done\":{\"default\":true,\"title\":\"Done\",\"type\":\"boolean\"},"
        "\"total\":{\"default\":0,\"title\":\"Total\",\"type\":\"integer\"}},"
        "\"title\":\"CounterAction\",\"type\":\"object\"}");
    oe_arena_free(a);
}

/* =============================================================================
 * 6. A wrong table is a named boot failure, never a broken 200
 * ========================================================================== */

static void a_malformed_default_names_the_environment_and_the_field(void)
{
    static const oe_field BAD[] = {
        { "amount", OE_F_INT, "1",       NULL },
        { "note",   OE_F_STR, "\"oops",  NULL }, /* unterminated string */
        OE_FIELDS_END
    };
    oe_arena       *a   = arena_new();
    oe_env          env = env_of("CounterEnvironment", BAD, NULL);
    oe_schema_fault fault;
    oe_err          e = OE_OK;

    (void) action_schema(a, &env, &e, &fault);

    T_EQ_INT(e, OE_EJSON);
    T_EQ_INT(fault.kind, OE_SCHEMA_FAULT_BAD_DEFAULT);
    T_EQ_STR(fault.env_name, "CounterEnvironment");
    T_EQ_STR(fault.field_name, "note");

    /* The diagnostic is our JSON parser's, which is CPython's: the same text a
     * client would see in an INVALID_JSON frame, here in a log line at boot. */
    T_TRUE(fault.diag.len > 0);
    T_EQ_MEM(fault.diag.text, 27, "Unterminated string starting", 27);
    oe_arena_free(a);
}

/* Sixteen a's, nine times: 144 bytes, past OE_SCHEMA_NAME_MAX. A name this long
 * is not an attack — it is a const string in the author's own binary — so the
 * cap exists to keep the Title Case derivation inside a fixed stack buffer, and
 * refusing whole is what keeps a truncated name off the wire. */
#define A16 "aaaaaaaaaaaaaaaa"
#define A144 A16 A16 A16 A16 A16 A16 A16 A16 A16

static void an_unrenderable_name_is_refused_whole(void)
{
    static const oe_field LONG_NAME[] = {
        { A144, OE_F_INT, "0", NULL },
        OE_FIELDS_END
    };
    static const oe_field NO_NAME[] = {
        { "", OE_F_INT, "0", NULL },
        OE_FIELDS_END
    };
    oe_arena       *a   = arena_new();
    oe_env          env = env_of("CounterEnvironment", LONG_NAME, NULL);
    oe_schema_fault fault;
    oe_err          e = OE_OK;

    (void) action_schema(a, &env, &e, &fault);
    T_EQ_INT(e, OE_EUSAGE);
    T_EQ_INT(fault.kind, OE_SCHEMA_FAULT_NAME_TOO_LONG);
    T_EQ_STR(fault.field_name, A144);

    /* An EMPTY name is a typo and not a terminator: the table ends at the first
     * row whose name is NULL, so this row is real and it is a mistake. */
    env = env_of("CounterEnvironment", NO_NAME, NULL);
    (void) action_schema(a, &env, &e, &fault);
    T_EQ_INT(e, OE_EUSAGE);
    T_EQ_INT(fault.kind, OE_SCHEMA_FAULT_NO_NAME);

    /* An environment with no name at all cannot title its models. */
    env = env_of(NULL, COUNTER_ACTION, NULL);
    (void) action_schema(a, &env, &e, &fault);
    T_EQ_INT(e, OE_EUSAGE);
    T_EQ_INT(fault.kind, OE_SCHEMA_FAULT_NO_NAME);
    oe_arena_free(a);
}

/* =============================================================================
 * 7. The escape hatch
 * ========================================================================== */

static void a_literal_schema_replaces_the_generated_model(void)
{
    oe_arena       *a   = arena_new();
    oe_env          env = counter_env();
    oe_schema_fault fault;
    oe_err          e = OE_OK;
    oe_str          s;

    /* An author's own schema goes out as written — no injected `metadata`, no
     * derived title — but it goes through our parser first, so the whitespace
     * is normalised and a syntax error is a boot failure. */
    env.action_schema_json = "{ \"type\": \"object\", \"title\": \"Mine\" }";
    s                      = action_schema(a, &env, &e, &fault);
    T_EQ_INT(e, OE_OK);
    T_SLICE_IS(s, "{\"type\":\"object\",\"title\":\"Mine\"}");

    /* JSON that is not an object fails the conformance validator's fourth
     * criterion, so it is refused here instead of at boot-plus-one-request. */
    env.action_schema_json = "42";
    (void) action_schema(a, &env, &e, &fault);
    T_EQ_INT(e, OE_EVALID);
    T_EQ_INT(fault.kind, OE_SCHEMA_FAULT_BAD_LITERAL);

    env.action_schema_json = "{\"type\":}";
    (void) action_schema(a, &env, &e, &fault);
    T_EQ_INT(e, OE_EJSON);
    T_EQ_INT(fault.kind, OE_SCHEMA_FAULT_BAD_LITERAL);
    T_EQ_STR(fault.env_name, "CounterEnvironment");
    T_TRUE(fault.field_name == NULL); /* the fault is the model's, not a field's */
    oe_arena_free(a);
}

/* An environment that declares no fields at all is legal: the protocol's own
 * fields are still injected, and `properties` is never empty. */
static void an_environment_with_no_fields_still_has_the_protocols(void)
{
    oe_arena       *a   = arena_new();
    oe_env          env = env_of("BareEnvironment", NULL, NULL);
    oe_schema_fault fault;
    oe_err          e = OE_OK;
    oe_str          s = action_schema(a, &env, &e, &fault);

    T_EQ_INT(e, OE_OK);
    T_SLICE_IS(s,
               "{\"additionalProperties\":false,\"properties\":{"
               "\"metadata\":{\"additionalProperties\":true,\"description\":"
               "\"Additional metadata for the action\",\"title\":\"Metadata\","
               "\"type\":\"object\"}},"
               "\"title\":\"BareAction\",\"type\":\"object\"}");
    oe_arena_free(a);
}

/* GAP-13, stated as a test so the derivation is visible: the model title is the
 * environment name with a trailing "Environment" removed. An environment that
 * is not named that way keeps its whole name. */
static void the_model_title_is_derived_from_the_environment_name(void)
{
    oe_arena       *a   = arena_new();
    oe_env          env = env_of("Widget", NULL, NULL);
    oe_schema_fault fault;
    oe_err          e = OE_OK;
    oe_str          s = action_schema(a, &env, &e, &fault);

    T_EQ_INT(e, OE_OK);
    T_ENDS_WITH(s, "\"title\":\"WidgetAction\",\"type\":\"object\"}");
    oe_arena_free(a);
}

/* =============================================================================
 * 8. A tool's argument schema — the same field writer, a different envelope
 * ========================================================================== */

/* The one field table used on both sides of the claim. It is echo_env's, and
 * `message` has no default, so it is required — which is what corpus case 74's
 * captured `input_schema` says too. */
static const oe_field ECHO_ARGS[] = {
    { "message", OE_F_STR, NULL, "The message to echo back" },
    OE_FIELDS_END
};

static const oe_tool ECHO_TOOL = { "echo_message",
                                   "Echo back the provided message.",
                                   ECHO_ARGS, NULL, NULL };

/* Four keywords and no title, because the captured schema has four keywords and
 * no title: a tool's arguments are not a pydantic MODEL and nothing names a
 * class. No injected `metadata` either — that field belongs to `Action`, and a
 * tool's arguments are not one. */
static void a_tool_argument_schema_is_a_model_with_no_name(void)
{
    oe_arena       *a   = arena_new();
    oe_env          env = env_of("EchoEnvironment", NULL, NULL);
    oe_schema_fault fault;
    oe_err          e = OE_OK;
    oe_str          s = tool_args_schema(a, &env, &ECHO_TOOL, &e, &fault);

    T_EQ_INT(e, OE_OK);
    T_SLICE_IS(s, "{\"additionalProperties\":false,\"properties\":{" P_MESSAGE
                  "},\"required\":[\"message\"],\"type\":\"object\"}");

    /* And it says nothing about the environment it was found in: the writer
     * reads the tool and the fault takes the rest. Two different environments,
     * one tool, the same bytes — the state schema is tested the same way and
     * for the same reason. */
    env = env_of("CounterEnvironment", COUNTER_ACTION, COUNTER_OBSERVATION);
    T_SLICE_IS(tool_args_schema(a, &env, &ECHO_TOOL, &e, &fault),
               "{\"additionalProperties\":false,\"properties\":{" P_MESSAGE
               "},\"required\":[\"message\"],\"type\":\"object\"}");
    T_EQ_INT(e, OE_OK);
    oe_arena_free(a);
}

/* THE CLAIM OF PART 8, AS ONE CASE. The same `oe_field` row renders the same
 * bytes inside an action model and inside a tool's argument schema, and the
 * action model is still the captured document byte for byte. P_MESSAGE appears
 * in both expectations because it is one macro; if the field writer learned
 * which envelope it was in, exactly one of these two would fail. */
static void the_same_field_writer_serves_both_envelopes(void)
{
    oe_arena       *a   = arena_new();
    oe_env          env = env_of("EchoEnvironment", ECHO_ARGS, NULL);
    oe_schema_fault fault;
    oe_err          e = OE_OK;

    T_SLICE_IS(action_schema(a, &env, &e, &fault),
               "{\"additionalProperties\":false,\"properties\":{"
               P_METADATA_ACTION "," P_MESSAGE "},"
               "\"required\":[\"message\"],"
               "\"title\":\"EchoAction\",\"type\":\"object\"}");
    T_EQ_INT(e, OE_OK);

    T_SLICE_IS(tool_args_schema(a, &env, &ECHO_TOOL, &e, &fault),
               "{\"additionalProperties\":false,\"properties\":{" P_MESSAGE
               "},\"required\":[\"message\"],\"type\":\"object\"}");
    T_EQ_INT(e, OE_OK);

    /* The envelope is the only difference, and it is exactly three things: the
     * injected `metadata`, the derived `title`, and nothing else. */
    env = counter_env();
    T_SLICE_IS(action_schema(a, &env, &e, &fault), EXPECT_ACTION);
    T_SLICE_IS(observation_schema(a, &env, &e, &fault), EXPECT_OBSERVATION);
    T_EQ_INT(e, OE_OK);
    oe_arena_free(a);
}

/* `required` is derived from `json_default == NULL` here too, and the keyword
 * is omitted entirely when nothing is required — the same two facts the action
 * model has, because it is the same second pass over the same table. */
static void a_tool_derives_required_and_keeps_declaration_order(void)
{
    static const oe_field BUMP_ARGS[] = {
        { "amount", OE_F_INT, "1",  "How much" },
        { "note",   OE_F_STR, NULL, NULL       },
        OE_FIELDS_END
    };
    static const oe_field ALL_DEFAULTED[] = {
        { "amount", OE_F_INT, "1", NULL },
        OE_FIELDS_END
    };
    static const oe_tool BUMP    = { "bump", "Double the amount.", BUMP_ARGS,
                                     NULL, NULL };
    static const oe_tool OPTIONAL_ARGS = { "bump", "", ALL_DEFAULTED, NULL,
                                           NULL };
    oe_arena       *a   = arena_new();
    oe_env          env = env_of("BumpEnvironment", NULL, NULL);
    oe_schema_fault fault;
    oe_err          e = OE_OK;

    T_SLICE_IS(tool_args_schema(a, &env, &BUMP, &e, &fault),
               "{\"additionalProperties\":false,\"properties\":{"
               "\"amount\":{\"default\":1,\"description\":\"How much\","
               "\"title\":\"Amount\",\"type\":\"integer\"},"
               "\"note\":{\"title\":\"Note\",\"type\":\"string\"}},"
               "\"required\":[\"note\"],\"type\":\"object\"}");
    T_EQ_INT(e, OE_OK);

    T_SLICE_IS(tool_args_schema(a, &env, &OPTIONAL_ARGS, &e, &fault),
               "{\"additionalProperties\":false,\"properties\":{"
               "\"amount\":{\"default\":1,\"title\":\"Amount\","
               "\"type\":\"integer\"}},\"type\":\"object\"}");
    T_EQ_INT(e, OE_OK);
    oe_arena_free(a);
}

/* Three names the protocol owns inside an Action are ordinary ARGUMENTS inside
 * a tool call, because a tool's arguments are not an Action: nothing injects
 * `metadata` here, so nothing can collide with it. */
static void a_tool_argument_may_be_called_metadata(void)
{
    static const oe_field COLLIDING_ARGS[] = {
        { "metadata", OE_F_OBJ,  "{}",   NULL },
        { "done",     OE_F_BOOL, "true", NULL },
        OE_FIELDS_END
    };
    static const oe_tool COLLIDES = { "t", "", COLLIDING_ARGS, NULL, NULL };
    oe_arena            *a        = arena_new();
    oe_env               env      = env_of("EchoEnvironment", NULL, NULL);
    oe_schema_fault      fault;
    oe_err               e = OE_OK;

    T_SLICE_IS(tool_args_schema(a, &env, &COLLIDES, &e, &fault),
               "{\"additionalProperties\":false,\"properties\":{"
               "\"metadata\":{\"additionalProperties\":true,\"default\":{},"
               "\"title\":\"Metadata\",\"type\":\"object\"},"
               "\"done\":{\"default\":true,\"title\":\"Done\","
               "\"type\":\"boolean\"}},\"type\":\"object\"}");
    T_EQ_INT(e, OE_OK);
    oe_arena_free(a);
}

/* A tool that declares no argument table publishes `{}` — the schema that
 * constrains nothing — and not an empty model. Measured on the reference: a
 * duck-typed tool with no parameters came back as
 * `{"name":"cat","description":"","inputSchema":{}}`, because the branch we
 * emit writes `tool.parameters or {}` (http_server.py:952). An EMPTY table is a
 * different statement — a model with no fields — and it says so. */
static void a_tool_with_no_arguments_publishes_the_empty_schema(void)
{
    static const oe_field NO_ARGS[] = { OE_FIELDS_END };
    static const oe_tool  CAT       = { "cat", "", NULL, NULL, NULL };
    static const oe_tool  EMPTY     = { "cat", "", NO_ARGS, NULL, NULL };
    oe_arena             *a         = arena_new();
    oe_env                env       = env_of("EchoEnvironment", NULL, NULL);
    oe_schema_fault       fault;
    oe_err                e = OE_OK;

    T_SLICE_IS(tool_args_schema(a, &env, &CAT, &e, &fault), "{}");
    T_EQ_INT(e, OE_OK);

    T_SLICE_IS(tool_args_schema(a, &env, &EMPTY, &e, &fault),
               "{\"additionalProperties\":false,\"properties\":{},"
               "\"type\":\"object\"}");
    T_EQ_INT(e, OE_OK);
    oe_arena_free(a);
}

/* THE LITERAL HATCH, AGAINST THE CAPTURED BYTES. This is the case that makes
 * `args_schema_json` load-bearing rather than decorative: the property inside
 * corpus case 74's `input_schema` reads `{"type":…,"description":…}`, which is
 * not ASCII order and is not what any pydantic model produces, so no generator
 * in this file can emit it. An environment that replays that capture byte for
 * byte has to hand the schema over as text. */
static void the_literal_hatch_reproduces_the_captured_schema(void)
{
    static const oe_tool CAPTURED = {
        "echo_message", "Echo back the provided message.", ECHO_ARGS,
        "{\"additionalProperties\":false,"
        " \"properties\":{\"message\":{\"type\":\"string\","
        " \"description\":\"The message to echo back\"}},"
        " \"required\":[\"message\"],\"type\":\"object\"}",
        NULL
    };
    oe_arena       *a   = arena_new();
    oe_env          env = env_of("EchoEnvironment", NULL, NULL);
    oe_schema_fault fault;
    oe_err          e = OE_OK;

    /* The literal WINS over the table, which is what makes it an escape hatch
     * and not a hint: this tool declares both, and the generated schema is
     * nowhere in the answer. Insignificant whitespace does not survive the
     * round trip; member order and the int-vs-real distinction do. */
    T_SLICE_IS(tool_args_schema(a, &env, &CAPTURED, &e, &fault),
               EXPECT_CAPTURED_TOOL_SCHEMA);
    T_EQ_INT(e, OE_OK);
    T_EQ_INT(fault.kind, OE_SCHEMA_FAULT_NONE);
    oe_arena_free(a);
}

/* And a wrong one is a named boot failure that says WHICH TOOL, because an
 * environment with eight tools and one typo is otherwise a hunt. */
static void a_wrong_tool_schema_names_the_tool(void)
{
    static const oe_field BAD_ARGS[] = {
        { "amount", OE_F_INT, "1,", NULL }, /* not JSON */
        OE_FIELDS_END
    };
    static const oe_tool BAD_LITERAL = { "echo_message", "", NULL,
                                         "{\"type\":}", NULL };
    static const oe_tool NOT_AN_OBJECT = { "echo_message", "", NULL, "42",
                                           NULL };
    static const oe_tool BAD_DEFAULT = { "bump", "", BAD_ARGS, NULL, NULL };
    static const oe_tool NO_NAME     = { NULL, "", BAD_ARGS, NULL, NULL };
    oe_arena            *a           = arena_new();
    oe_env               env         = env_of("EchoEnvironment", NULL, NULL);
    oe_schema_fault      fault;
    oe_err               e = OE_OK;

    (void) tool_args_schema(a, &env, &BAD_LITERAL, &e, &fault);
    T_EQ_INT(e, OE_EJSON);
    T_EQ_INT(fault.kind, OE_SCHEMA_FAULT_BAD_LITERAL);
    T_EQ_STR(fault.env_name, "EchoEnvironment");
    T_EQ_STR(fault.tool_name, "echo_message");
    T_TRUE(fault.field_name == NULL); /* the fault is the tool's, not a field's */

    (void) tool_args_schema(a, &env, &NOT_AN_OBJECT, &e, &fault);
    T_EQ_INT(e, OE_EVALID);
    T_EQ_INT(fault.kind, OE_SCHEMA_FAULT_BAD_LITERAL);
    T_EQ_STR(fault.tool_name, "echo_message");

    /* A malformed default inside a tool's argument table names both, because
     * both are needed to find it. */
    (void) tool_args_schema(a, &env, &BAD_DEFAULT, &e, &fault);
    T_EQ_INT(e, OE_EJSON);
    T_EQ_INT(fault.kind, OE_SCHEMA_FAULT_BAD_DEFAULT);
    T_EQ_STR(fault.tool_name, "bump");
    T_EQ_STR(fault.field_name, "amount");

    /* A tool row with no name is a mistake in the table and not a terminator:
     * OE_TOOLS_END is what ends a tool table, and the host tests for it. */
    (void) tool_args_schema(a, &env, &NO_NAME, &e, &fault);
    T_EQ_INT(e, OE_EUSAGE);
    T_EQ_INT(fault.kind, OE_SCHEMA_FAULT_NO_NAME);

    (void) tool_args_schema(a, &env, NULL, &e, &fault);
    T_EQ_INT(e, OE_EUSAGE);
    oe_arena_free(a);
}

/* The generator writes into the writer it was GIVEN and never opens one of its
 * own, so a tool schema on `WS /mcp` — the one door in this program that
 * answers in OE_JSON_SPACED — comes out spaced with no code that knows it.
 * This case reaches for oe_jw_init where every other case in this file uses
 * encode.h's opener, because the style is the thing under test here rather
 * than a decision being inherited. */
static void a_tool_schema_is_written_in_the_callers_style(void)
{
    oe_arena       *a   = arena_new();
    oe_env          env = env_of("EchoEnvironment", NULL, NULL);
    oe_buf         *b   = oe_buf_new(a);
    oe_schema_fault fault;
    oe_jw           w;

    oe__schema_fault_init(&fault);
    oe_jw_init(&w, b, OE_JSON_SPACED);
    T_EQ_INT(oe__schema_write_tool_args(&w, &ECHO_TOOL, &env, a, &fault), OE_OK);
    T_EQ_INT(oe_jw_finish(&w), OE_OK);
    T_SLICE_IS(oe_buf_str(b),
               "{\"additionalProperties\": false, \"properties\": {"
               "\"message\": {\"description\": \"The message to echo back\", "
               "\"title\": \"Message\", \"type\": \"string\"}}, "
               "\"required\": [\"message\"], \"type\": \"object\"}");
    oe_arena_free(a);
}

int main(void)
{
    T_RUN(the_action_schema_is_the_captured_one);
    T_RUN(the_observation_schema_is_the_captured_one);
    T_RUN(the_state_schema_is_the_captured_one);
    T_RUN(the_state_schema_describes_no_environment_ever);
    T_RUN(the_whole_document_is_the_captured_one);
    T_RUN(the_document_never_changes);
    T_RUN(keywords_are_sorted_and_members_are_not);
    T_RUN(a_title_is_the_field_name_in_title_case);
    T_RUN(required_holds_the_fields_that_have_no_default);
    T_RUN(required_is_omitted_entirely_when_nothing_is_required);
    T_RUN(an_author_cannot_redeclare_a_protocol_field);
    T_RUN(a_malformed_default_names_the_environment_and_the_field);
    T_RUN(an_unrenderable_name_is_refused_whole);
    T_RUN(a_literal_schema_replaces_the_generated_model);
    T_RUN(an_environment_with_no_fields_still_has_the_protocols);
    T_RUN(the_model_title_is_derived_from_the_environment_name);
    T_RUN(a_tool_argument_schema_is_a_model_with_no_name);
    T_RUN(the_same_field_writer_serves_both_envelopes);
    T_RUN(a_tool_derives_required_and_keeps_declaration_order);
    T_RUN(a_tool_argument_may_be_called_metadata);
    T_RUN(a_tool_with_no_arguments_publishes_the_empty_schema);
    T_RUN(the_literal_hatch_reproduces_the_captured_schema);
    T_RUN(a_wrong_tool_schema_names_the_tool);
    T_RUN(a_tool_schema_is_written_in_the_callers_style);
    return T_SUMMARY("t_schema");
}
