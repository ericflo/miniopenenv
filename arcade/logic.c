/* ARCADE — built ON the OpenEnv protocol, not part of the teaching core.
 * envs/ is the other side of this boundary: corpus-coupled oracles that may
 * not change, because tests diff their bytes against recordings. Delete this
 * directory and no corpus case, oracle verdict or generated ledger in this
 * repository changes: the one oracle that names a file here skips without it.
 * These are ordinary downstream environments, written with the same public
 * API any stranger gets: <openenv/openenv.h>, oe_main, and nothing else. */

/* logic.c — one boolean circuit per episode: input bits, gates, a query, and an
 * answer that is a single bit. The environment version of the owner's own
 * logic-50M dataset, an original C implementation of synthlm's task_logic.py
 * spec. Not protocol; see docs/TOUR.md.
 *
 * HOW TO READ IT. `logic_build` is the file: draw the preset's knobs, then lay
 * gates down layer by layer with every operand drawn from what is ALREADY NAMED
 * — no forward reference is constructible, so node numbering is the DAG's own
 * topological order, and the loop that writes the text also evaluates it, AT
 * RESET: the environment computes the answer it will grade against.
 *
 *     build/rel/bin/logic --port 8823 &
 *     oe_probe http://127.0.0.1:8823 --episode --action '{"answer":"1"}' --past-done
 */

#include <openenv/openenv.h>

#include <stdint.h>
#include <string.h>

/* The largest preset, which sizes every array here. Nothing below is
 * bounds-checked and this buffer is the argument that nothing needs to be:
 * 6 + 6*5 + 10 + 41*17 + 40*3 + 16 is 879 bytes, the widest text there is. */
#define LOGIC_INPUTS_MAX 6
#define LOGIC_DEPTH_MAX  8
#define LOGIC_WIDTH_MAX  5
#define LOGIC_GATES_MAX  (LOGIC_DEPTH_MAX * LOGIC_WIDTH_MAX + 1)
#define LOGIC_NODES_MAX  (LOGIC_INPUTS_MAX + LOGIC_GATES_MAX)
#define LOGIC_TEXT_MAX   896
#define LOGIC_BINARY     5 /* AND OR XOR NAND NOR: the .py's BINARY_GATES */

/* task_logic.py's own order: 0..4 are the gates a final one may be redrawn from.
 * LOGIC_TT is the six truth tables in six nibbles — bit (a<<1 | b) is the output,
 * and NOT's (0x3) ignores b, so no evaluation here branches on arity. */
enum { LOGIC_AND, LOGIC_OR, LOGIC_XOR, LOGIC_NAND, LOGIC_NOR, LOGIC_NOT };

/* clang-format off */
static const char *const   LOGIC_NAMES[6] = { "AND","OR","XOR","NAND","NOR","NOT" };
static const unsigned char LOGIC_TT[6]    = { 0x8, 0xE, 0x6, 0x7, 0x1, 0x3 };

/* generate_dataset's difficulty_configs, quoted: inputs, depth, width, and the
 * XOR probability in percent — .10, .30 and .50 are exact in hundredths. */
typedef struct { int in_lo, in_hi, d_lo, d_hi, w_lo, w_hi, xor_pct; } logic_preset;

static const logic_preset LOGIC_PRESETS[3] = { { 3, 4, 2, 3, 2, 3, 10 },
                                               { 4, 5, 3, 5, 2, 4, 30 },
                                               { 5, 6, 5, 8, 3, 5, 50 } };
/* clang-format on */

/* The text IS the circuit: nothing else survives the build. */
typedef struct {
    char text[LOGIC_TEXT_MAX]; /* input_text, the .py's evaluation form */
    char truth[2];             /* "0" or "1", computed at reset         */
    int  difficulty, num_inputs, depth, width, num_gates, xor_count;
    int  steps;
    bool done;
} logic;

/* splitmix64, the same six lines as examples/oe_agent.c: no arcade file
 * includes another. Draws are `% n`, n <= 100, bias under one part in 2^57. */
static uint64_t logic_random(uint64_t *s)
{
    uint64_t z = (*s += 0x9E3779B97F4A7C15ULL);

    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

static int logic_below(uint64_t *s, int n)
{
    return (int) (logic_random(s) % (uint64_t) n);
}

static int logic_between(uint64_t *s, int lo, int hi) /* randint, inclusive */
{
    return lo + logic_below(s, hi - lo + 1);
}

/* THE XOR DENSITY KNOB: a draw under the preset is XOR, a miss steps over it. */
static int logic_pick(uint64_t *s, int xor_pct)
{
    int t = logic_below(s, LOGIC_BINARY); /* drawn whether or not it is used */
    return logic_below(s, 100) < xor_pct ? LOGIC_XOR : (t < LOGIC_XOR ? t : t + 1);
}

/* Node numbering IS the topological order: 0..ni-1 inputs, ni + j is gate gj,
 * later than every smaller number. Returns the length; g40 is the widest. */
static size_t logic_name(char *out, int node, int ni)
{
    int    i = node < ni ? node : node - ni;
    size_t n = 0;
    out[n++] = node < ni ? 'x' : 'g';
    if (i >= 10) {
        out[n++] = (char) ('0' + i / 10);
    }
    out[n++] = (char) ('0' + i % 10);
    return n;
}

static size_t logic_put(char *out, size_t n, const char *s)
{
    size_t k = strlen(s);
    memcpy(out + n, s, k);
    return n + k;
}

/* The .py's _format_gate: `g3=NOT(x1)`, `g3=XOR(x1,g0)`, no space anywhere. */
static size_t logic_emit(logic *l, unsigned char *val, size_t n, int t, int a, int b)
{
    int id = l->num_inputs + l->num_gates;

    if (l->num_gates > 0) {
        n = logic_put(l->text, n, " | ");
    }
    n            += logic_name(l->text + n, id, l->num_inputs);
    l->text[n++]  = '=';
    n             = logic_put(l->text, n, LOGIC_NAMES[t]);
    l->text[n++]  = '(';
    n            += logic_name(l->text + n, a, l->num_inputs);
    if (t != LOGIC_NOT) {
        l->text[n++]  = ',';
        n            += logic_name(l->text + n, b, l->num_inputs);
    }
    l->text[n++]  = ')';
    val[id]       = (unsigned char) ((LOGIC_TT[t] >> ((val[a] << 1) | val[b])) & 1);
    l->xor_count += (t == LOGIC_XOR) ? 1 : 0;
    l->num_gates++;
    return n;
}

/* One task, minted whole — knobs, bits, circuit, text and answer, in one pass.
 * `avail` grows only BETWEEN layers (the .py extends available_nodes after one
 * closes), and a distinct pair is `random.sample(nodes, 2)`, stepped over. */
static void logic_build(logic *l, uint64_t seed, int difficulty)
{
    const logic_preset *p;
    unsigned char       val[LOGIC_NODES_MAX];
    size_t              n;
    int                 avail, layer, i, k, id, t, a, b, m, base;

    memset(l, 0, sizeof *l);
    /* task_logic.py's `difficulty_configs.get(level, configs[1])`: 0, 4 and -9
     * are all levels the table does not hold. Warts kept, never improved. */
    if (difficulty < 1 || difficulty > 3) {
        difficulty = 1;
    }
    l->difficulty = difficulty;
    p             = &LOGIC_PRESETS[difficulty - 1];
    l->num_inputs = logic_between(&seed, p->in_lo, p->in_hi);
    l->depth      = logic_between(&seed, p->d_lo, p->d_hi);
    l->width      = logic_between(&seed, p->w_lo, p->w_hi);

    n = logic_put(l->text, 0, "INPUTS");
    for (i = 0; i < l->num_inputs; i++) {
        val[i]        = (unsigned char) logic_below(&seed, 2);
        l->text[n++]  = ' ';
        n            += logic_name(l->text + n, i, l->num_inputs);
        l->text[n++]  = '=';
        l->text[n++]  = (char) ('0' + val[i]);
    }
    n = logic_put(l->text, n, " || GATES ");

    for (layer = 0; layer < l->depth; layer++) {
        avail = l->num_inputs + l->num_gates;
        k     = logic_between(&seed, 1, l->width);
        for (i = 0; i < k; i++) {
            t = logic_pick(&seed, p->xor_pct);
            a = logic_below(&seed, avail);
            /* THE SPECIFICATION'S DEGENERATE ARM, WRITTEN OUT rather than left
             * to the invariant (the review's finding, and the asymmetry that
             * earned it: the final gate's `m >= 2` fallback IS written out
             * below). task_logic.py's binary case is `if len(available_nodes)
             * >= 2: random.sample(...) else: [available_nodes[0],
             * available_nodes[0]]` — one node wired to both operands. Dropping
             * the else would make `avail == 1` a `% 0` inside logic_below, so
             * the branch the .py degrades on would be a SIGFPE here. It is
             * unreachable at every preset in the table above, because the
             * smallest `in_lo` is 3 and layer zero already sees that many
             * names — but a preset edit is one line, and this is two. */
            b = a;
            if (t != LOGIC_NOT && avail >= 2) {
                b  = logic_below(&seed, avail - 1);
                b += (b >= a) ? 1 : 0;
            }
            n = logic_emit(l, val, n, t, a, b);
        }
    }

    /* The final gate's two rules: its operands come from the last `width` gates
     * — the WIDTH KNOB, not the layer's size — and a NOT drawn here is redrawn
     * over the five binary gates, which lifts its XOR rate above the preset's. */
    m    = l->width < l->num_gates ? l->width : l->num_gates;
    base = l->num_inputs + l->num_gates - m;
    id   = l->num_inputs + l->num_gates;
    a = b = base;
    t = LOGIC_NOT;
    if (m >= 2) {
        a  = base + logic_below(&seed, m);
        b  = base + logic_below(&seed, m - 1);
        b += (b >= a) ? 1 : 0;
        t  = logic_pick(&seed, p->xor_pct);
        t  = (t == LOGIC_NOT) ? logic_below(&seed, LOGIC_BINARY) : t;
    }
    n = logic_emit(l, val, n, t, a, b);

    /* The query is always that last gate, and the text stops at the arrow: the
     * .py's evaluation form. An env that shows the answer is not a task. */
    n           = logic_put(l->text, n, " || QUERY ");
    n          += logic_name(l->text + n, id, l->num_inputs);
    n           = logic_put(l->text, n, " ->");
    l->text[n]  = '\0';
    l->truth[0] = (char) ('0' + val[id]);
    l->truth[1] = '\0';
}

/* Wave 3's shared answer rule, the wing's only tolerance: strip leading and
 * trailing ASCII whitespace, collapse an internal run to one space, then
 * byte-exact. A completion may arrive with a newline, not a different answer. */
#define LOGIC_WS(c) ((c) != '\0' && strchr(" \t\n\v\f\r", (c)) != NULL)

static bool logic_match(const char *ans, const char *truth)
{
    size_t i = 0, j = 0;

    while (LOGIC_WS(ans[i])) {
        i++;
    }
    while (ans[i] != '\0') {
        if (!LOGIC_WS(ans[i])) {
            /* truth[j] may be the NUL here, and a longer answer is a wrong one. */
            if (ans[i++] != truth[j++]) {
                return false;
            }
            continue;
        }
        while (LOGIC_WS(ans[i])) {
            i++;
        }
        /* A trailing run is stripped, so it never has to match anything. */
        if (ans[i] != '\0' && truth[j++] != ' ') {
            return false;
        }
    }
    return truth[j] == '\0';
}

static void logic_observe(const logic *l, oe_obs *out)
{
    oe_obj_set_str(out->fields, "input_text", l->text);
    oe_obj_set_int(out->fields, "difficulty", l->difficulty);
    oe_obj_set_int(out->fields, "num_inputs", l->num_inputs);
    oe_obj_set_int(out->fields, "depth", l->depth);
    oe_obj_set_int(out->fields, "width", l->width);
    oe_obj_set_int(out->fields, "num_gates", l->num_gates);
    oe_obj_set_int(out->fields, "xor_count", l->xor_count);
    /* Wordle's `answer` rule: empty until the bit can no longer be guessed. */
    oe_obj_set_str(out->fields, "answer", l->done ? l->truth : "");
    out->done = l->done;
}

/* A step before any reset gets seed 0 at difficulty 1: a task like any other. */
static oe_err logic_init(void *self)
{
    logic_build((logic *) self, 0, 1);
    return OE_OK;
}

static oe_err logic_reset(void *self, const oe_json *params, oe_obs *out)
{
    logic *l = (logic *) self;

    /* Two integers in, one task out. `difficulty` rides the door `seed` does:
     * POST /reset validates only `seed >= 0` (MUST 8.A.8) and forwards the rest
     * untouched, WS validates nothing (WART-08), and a param's MEANING is ours. */
    logic_build(l, (uint64_t) oe_obj_get_int(params, "seed", 0),
                (int) oe_obj_get_int(params, "difficulty", 1));
    logic_observe(l, out);
    return OE_OK;
}

static oe_err logic_step(void *self, const oe_json *action, oe_obs *out)
{
    logic *l = (logic *) self;

    /* Over and staying over (GAP-02: `done` fences nothing on the wire). In a
     * one-step episode the frozen frame is the shape, not an edge case. */
    if (l->done) {
        logic_observe(l, out);
        return OE_OK;
    }

    /* No illegal answer here, only a wrong one, so nothing returns OE_EENV. The
     * reward is INT because a verdict is not a measurement: 1 exact, 0 not. */
    l->steps++;
    l->done = true;
    logic_observe(l, out);
    out->reward = OE_REWARD_INT(logic_match(oe_obj_get_str(action, "answer", ""), l->truth));
    return OE_OK;
}

/* `episode_id` null: seed and difficulty name the task. `num_gates` is the
 * headline — how much arithmetic the answer cost. */
static oe_err logic_state(void *self, oe_json *out)
{
    logic *l = (logic *) self;

    oe_obj_set_null(out, "episode_id");
    oe_obj_set_int(out, "step_count", l->steps);
    oe_obj_set_int(out, "num_gates", l->num_gates);
    return OE_OK;
}

/* clang-format off */
static const oe_field LOGIC_ACTION[] = {
    { "answer", OE_F_STR, "\"\"",
      "The queried gate's bit, \"0\" or \"1\". Any other string scores 0, and so does "
      "an absent field, which reads as the empty string. A non-string is a "
      "VALIDATION_ERROR from the framework and never reaches this environment." },
    OE_FIELDS_END
};

static const oe_field LOGIC_OBS[] = {
    { "input_text", OE_F_STR, "\"\"", "The whole task: INPUTS, GATES, QUERY."  },
    { "difficulty", OE_F_INT, "1",    "The preset in force: 1, 2 or 3."       },
    { "num_inputs", OE_F_INT, "0",    "Input variables x0..xN-1, 3 to 6."     },
    { "depth",      OE_F_INT, "0",    "Layers of gates, before the final one." },
    { "width",      OE_F_INT, "0",    "The most gates a layer may hold."      },
    { "num_gates",  OE_F_INT, "0",    "Gates in the circuit, final included." },
    { "xor_count",  OE_F_INT, "0",    "How many of them are XOR."             },
    { "answer",     OE_F_STR, "\"\"", "The correct bit, once `done`."         },
    OE_FIELDS_END
};
/* clang-format on */

static const oe_env LOGIC = {
    .name        = "LogicEnvironment",
    .description =
        "Boolean circuit evaluation, one circuit per episode. Input bits x0..xN-1 are "
        "assigned, then layers of AND, OR, XOR, NAND, NOR and NOT gates whose operands "
        "are drawn from everything already named, and one final gate over two of the "
        "last few. `input_text` carries the circuit and ends `|| QUERY gN ->`; the "
        "answer is that gate's bit as a string. The environment evaluates the circuit "
        "at reset, so the reward is 1 for an exact match and 0 otherwise, on the one "
        "step the episode has. reset {\"seed\": N, \"difficulty\": 1|2|3} mints it: 1 "
        "is 3-4 inputs, depth 2-3, width 2-3 and one gate in ten an XOR; 2 is 4-5, "
        "3-5, 2-4 and three in ten; 3 is 5-6, 5-8, 3-5 and one in two; a difficulty "
        "the table does not hold reads as 1. Same seed and difficulty, same circuit — "
        "the logic-50M dataset's task family as the distribution, not the file.",
    .task_env_name = "logic",

    .action_fields      = LOGIC_ACTION,
    .observation_fields = LOGIC_OBS,

    .state_size = sizeof(logic),
    .init       = logic_init,
    .reset      = logic_reset,
    .step       = logic_step,
    .state      = logic_state
};

int main(int argc, char **argv)
{
    return oe_main(argc, argv, &LOGIC);
}
