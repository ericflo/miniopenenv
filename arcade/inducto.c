/* ARCADE — built ON the OpenEnv protocol, not part of the teaching core.
 * envs/ is the other side of this boundary: corpus-coupled oracles that may
 * not change, because tests diff their bytes against recordings. Delete this
 * directory and no corpus case, oracle verdict or generated ledger in this
 * repository changes: the one oracle that names a file here skips without it.
 * These are ordinary downstream environments, written with the same public
 * API any stranger gets: <openenv/openenv.h>, oe_main, and nothing else. */

/* inducto.c — the rule is the secret; the examples are the whole evidence.
 * The environment version of ericflo/inducto-50M: a hidden transformation, a
 * few worked examples, one query. Not protocol; see docs/TOUR.md.
 *
 * HOW TO READ IT. INDUCTO_RULES is the rulebook — the generator's own 26 named
 * instances of twelve operations, in three complexity pools, spelled the way
 * the dataset's metadata spells them. inducto_op_apply is every operation in
 * one switch; inducto_apply runs a pair in order, which is what _THEN_ means in
 * a composite's name. inducto_mint draws a task AND computes the answer it will
 * grade against, in the same call: reset is the generator, which is the whole
 * difference between a file and a faucet.
 *
 * The env induces nothing. It knows the rule it drew and applies it to the
 * query; the agent does the induction, and the name stays hidden until `done`.
 *
 *     build/rel/bin/inducto --port 8822 &
 */

#include <openenv/openenv.h>

#include <stdint.h>
#include <string.h>

/* The generator's constants, all of them task_inducto.py's: vocab_size 10 is
 * A..J, a sequence is 4 to 12 long, six shots is the most any preset asks for,
 * and only DUPLICATE_EACH and MIRROR make an output longer than its input. */
#define IN_VOCAB     10
#define IN_LEN_MIN   4
#define IN_LEN_MAX   12
#define IN_OUT_MAX   (2 * IN_LEN_MAX)
#define IN_SHOTS_MAX 6
#define IN_ANS_MAX   (2 * IN_OUT_MAX) /* 24 letters, 23 spaces, and the NUL */

/* The longest text this file can build, derived rather than guessed: an example
 * costs "Ex1: " (5) + a bracketed input (25) + " -> " (4) + a bracketed doubled
 * output (49), " | " (3) joins six of them to "Query: " (7) + 25 + " ->" (3).
 * 551 characters, and the buffer is that plus the NUL. */
#define IN_EX_MAX    (5 + (2 * IN_LEN_MAX + 1) + 4 + (2 * IN_OUT_MAX + 1))
#define IN_QUERY_MAX (7 + (2 * IN_LEN_MAX + 1) + 3)
#define IN_TEXT_MAX  (IN_SHOTS_MAX * (IN_EX_MAX + 3) + IN_QUERY_MAX + 1)

/* Twelve operations. The 26 rules are these with their arguments filled in,
 * which is how the generator builds its pool: one class per operation,
 * instantiated more than once wherever an argument varies. */
enum {
    OP_NONE = 0, OP_REVERSE, OP_ROT, OP_DROP, OP_DUP, OP_EVERY, OP_INTERLEAVE,
    OP_SWAP_PAIRS, OP_DEDUP, OP_SORT, OP_MIRROR, OP_CAESAR, OP_CHUNKS
};

typedef struct {
    int op;
    int a;
    int b;
} inducto_op;

/* A rule is one operation, or two applied in order. The second half is what
 * makes a composite, and the name says the order out loud: DROP_FIRST_1 runs
 * first, then REVERSE. Getting that backwards is the one mistake this family of
 * rules can hide from its own examples, so it is written into the type. */
typedef struct {
    const char *name;
    int         complexity;
    inducto_op  f;
    inducto_op  g;
} inducto_rule;

/* clang-format off */
static const inducto_rule INDUCTO_RULES[] = {
    /* complexity 1 — ten instances                                            */
    { "REVERSE",                     1, { OP_REVERSE,    0, 0 }, { OP_NONE,    0, 0 } },
    { "ROTATE_LEFT_1",               1, { OP_ROT,        1, 0 }, { OP_NONE,    0, 0 } },
    { "ROTATE_LEFT_2",               1, { OP_ROT,        2, 0 }, { OP_NONE,    0, 0 } },
    { "ROTATE_RIGHT_1",              1, { OP_ROT,       -1, 0 }, { OP_NONE,    0, 0 } },
    { "ROTATE_RIGHT_2",              1, { OP_ROT,       -2, 0 }, { OP_NONE,    0, 0 } },
    { "DROP_FIRST_1",                1, { OP_DROP,       1, 0 }, { OP_NONE,    0, 0 } },
    { "DROP_FIRST_2",                1, { OP_DROP,       2, 0 }, { OP_NONE,    0, 0 } },
    { "DROP_LAST_1",                 1, { OP_DROP,       0, 1 }, { OP_NONE,    0, 0 } },
    { "DROP_LAST_2",                 1, { OP_DROP,       0, 2 }, { OP_NONE,    0, 0 } },
    { "DUPLICATE_EACH",              1, { OP_DUP,        0, 0 }, { OP_NONE,    0, 0 } },
    /* complexity 2 — ten more                                                 */
    { "EVERY_2_FROM_0",              2, { OP_EVERY,      2, 0 }, { OP_NONE,    0, 0 } },
    { "EVERY_2_FROM_1",              2, { OP_EVERY,      2, 1 }, { OP_NONE,    0, 0 } },
    { "EVERY_3_FROM_0",              2, { OP_EVERY,      3, 0 }, { OP_NONE,    0, 0 } },
    { "INTERLEAVE_HALVES",           2, { OP_INTERLEAVE, 0, 0 }, { OP_NONE,    0, 0 } },
    { "SWAP_PAIRS",                  2, { OP_SWAP_PAIRS, 0, 0 }, { OP_NONE,    0, 0 } },
    { "REMOVE_CONSECUTIVE_DUPS",     2, { OP_DEDUP,      0, 0 }, { OP_NONE,    0, 0 } },
    { "SORT",                        2, { OP_SORT,       0, 0 }, { OP_NONE,    0, 0 } },
    { "MIRROR",                      2, { OP_MIRROR,     0, 0 }, { OP_NONE,    0, 0 } },
    { "CAESAR_SHIFT_1",              2, { OP_CAESAR,     1, 0 }, { OP_NONE,    0, 0 } },
    { "CAESAR_SHIFT_2",              2, { OP_CAESAR,     2, 0 }, { OP_NONE,    0, 0 } },
    /* complexity 3 — two chunk reversals and the four composites              */
    { "REVERSE_CHUNKS_2",            3, { OP_CHUNKS,     2, 0 }, { OP_NONE,    0, 0 } },
    { "REVERSE_CHUNKS_3",            3, { OP_CHUNKS,     3, 0 }, { OP_NONE,    0, 0 } },
    { "REVERSE_THEN_ROTATE_LEFT_1",  3, { OP_REVERSE,    0, 0 }, { OP_ROT,     1, 0 } },
    { "SWAP_PAIRS_THEN_REVERSE",     3, { OP_SWAP_PAIRS, 0, 0 }, { OP_REVERSE, 0, 0 } },
    { "DROP_FIRST_1_THEN_REVERSE",   3, { OP_DROP,       1, 0 }, { OP_REVERSE, 0, 0 } },
    { "CAESAR_SHIFT_1_THEN_REVERSE", 3, { OP_CAESAR,     1, 0 }, { OP_REVERSE, 0, 0 } }
};

/* The three pools are contiguous runs of that table, in the generator's own
 * order, so a pool is a first index and a count. Row 0 is unused: complexity is
 * 1-based and so is this. Beside it, generate_dataset's three levels quoted —
 * shots low, shots high, first complexity, how many complexities. Level 2 spans
 * {1,2} and level 3 spans {2,3}, which is what the last column is for.
 *
 * AND THE DRAW IS NOT UNIFORM OVER RULES AT LEVEL 3, which is the .py's own
 * shape and is kept: inducto_mint picks the COMPLEXITY first, half and half,
 * and only then a rule inside a pool of ten or a pool of six, so a complexity-3
 * rule arrives with probability 1/12 and a complexity-2 rule with 1/20. Levels
 * 1 and 2 are uniform over their rules (one pool of ten; two of ten mixed
 * evenly) and level 3 is not, five to three. It matters outside this file: a
 * client that has to bet among rules consistent with the shots is betting
 * against THIS distribution, so uniform is not its ceiling — the review found
 * four documents claiming it was, and arcade/synthlab.c now measures the
 * draw-weighted one instead of asserting either. */
static const int IN_POOL[4][2]   = { { 0, 0 }, { 0, 10 }, { 10, 10 }, { 20, 6 } };
static const int IN_PRESET[3][4] = { { 4, 6, 1, 1 }, { 2, 4, 1, 2 }, { 1, 3, 2, 2 } };

static const oe_field INDUCTO_ACTION[] = {
    { "answer", OE_F_STR, "\"\"",
      "The transformed query sequence, space-separated: `A I E D E G`. An absent field "
      "reads as the empty string and scores zero; a non-string is a VALIDATION_ERROR "
      "from the framework and never reaches this environment. Every string is a legal "
      "answer — this environment has no error path of its own, only a wrong answer." },
    OE_FIELDS_END
};

static const oe_field INDUCTO_OBS[] = {
    { "input_text",      OE_F_STR, "\"\"",
      "The few-shot prompt: `Ex1: [B A] -> [A B] | Ex2: [C A D] -> [D A C] | "
      "Query: [B C] ->`. Apply the rule the examples share." },
    { "difficulty",      OE_F_INT, "1",    "The preset this task was drawn from, 1-3." },
    { "num_examples",    OE_F_INT, "0",    "How many worked examples the prompt shows." },
    { "answer",          OE_F_STR, "\"\"",
      "The correct transformation of the query, once `done` is true." },
    { "rule",            OE_F_STR, "\"\"",
      "The hidden rule's name, once `done` is true — `DROP_FIRST_1_THEN_REVERSE` and "
      "kin, spelled as the dataset's own metadata spells it." },
    { "rule_complexity", OE_F_INT, "0",    "The rule's complexity, 1 to 3, once done." },
    OE_FIELDS_END
};
/* clang-format on */

/* splitmix64, the arcade's generator, one copy per file rather than a shared
 * header: six lines are cheaper to read than an include, and every seed
 * including zero is a good one. Bounded draws are `% n` with n never above 26
 * here, where the modulo bias is under one part in 2^52 — said once, for the
 * file, as CHARTER §1 asks. */
typedef struct {
    uint64_t s;
} rng;

static uint64_t rng_next(rng *r)
{
    uint64_t z = (r->s += 0x9E3779B97F4A7C15ULL);

    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

/* One session, zeroed by the server before any callback sees it. `minted` tells
 * a task that has never been reset from one that has: a `step` before a `reset`
 * is legal (GAP-01), and rather than grade against an empty target — which an
 * empty answer would MATCH, a free point — it mints seed 0, difficulty 1. */
typedef struct {
    char text[IN_TEXT_MAX];
    char want[IN_ANS_MAX];
    int  rule; /* index into INDUCTO_RULES */
    int  difficulty;
    int  shots;
    int  steps;
    bool over;
    bool minted;
} inducto;

/* Every operation, one switch, `out` sized IN_OUT_MAX by every caller. The
 * Python each case answers is in the comment beside it, because the whole point
 * of this file is that the two agree — and where they could silently differ is
 * the short-input corner, which is why those are spelled out. Two pairs of the
 * generator's classes are one case here: a right rotation is a left one by
 * n - k, and dropping from either end is one slice with two offsets. */
static int inducto_op_apply(const inducto_op *op, const char *in, int n, char *out)
{
    int m = 0;
    int i;

    switch (op->op) {
    case OP_REVERSE: /* seq[::-1] */
        for (i = n - 1; i >= 0; i--) {
            out[m++] = in[i];
        }
        break;
    case OP_ROT: { /* seq[k:] + seq[:k]; a negative k is RotateRight's */
        int k = n > 0 ? ((op->a % n) + n) % n : 0;

        for (i = 0; i < n; i++) {
            out[m++] = in[(i + k) % n];
        }
        break;
    }
    case OP_DROP: /* seq[a:] or seq[:-b] — no modulo, so a short one empties */
        for (i = op->a; i < n - op->b; i++) {
            out[m++] = in[i];
        }
        break;
    case OP_DUP: /* ABC -> AABBCC */
        for (i = 0; i < n && m + 2 <= IN_OUT_MAX; i++) {
            out[m++] = in[i];
            out[m++] = in[i];
        }
        break;
    case OP_EVERY: /* seq[offset::step] */
        for (i = op->b; i < n; i += op->a) {
            out[m++] = in[i];
        }
        break;
    case OP_INTERLEAVE: { /* halves zipped, and an odd tail belongs to the second */
        int mid = n / 2;

        for (i = 0; i < n - mid; i++) {
            if (i < mid) {
                out[m++] = in[i];
            }
            out[m++] = in[mid + i];
        }
        break;
    }
    case OP_SWAP_PAIRS: /* ABCD -> BADC, and an odd last element stays put */
        for (i = 0; i + 1 < n; i += 2) {
            out[m++] = in[i + 1];
            out[m++] = in[i];
        }
        if (n % 2 == 1) {
            out[m++] = in[n - 1];
        }
        break;
    case OP_DEDUP: /* AABBC -> ABC, consecutive only */
        for (i = 0; i < n; i++) {
            if (m == 0 || in[i] != out[m - 1]) {
                out[m++] = in[i];
            }
        }
        break;
    case OP_SORT: /* sorted(seq) — insertion, because n <= 24 and A..J is a total order */
        for (i = 0; i < n; i++) {
            char c = in[i];
            int  j = m;

            while (j > 0 && out[j - 1] > c) {
                out[j] = out[j - 1];
                j--;
            }
            out[j] = c;
            m++;
        }
        break;
    case OP_MIRROR: /* ABC -> ABCCBA */
        for (i = 0; i < n && m < IN_OUT_MAX; i++) {
            out[m++] = in[i];
        }
        for (i = n - 1; i >= 0 && m < IN_OUT_MAX; i--) {
            out[m++] = in[i];
        }
        break;
    case OP_CAESAR: /* the letter's index in the vocabulary, shifted, wrapped at ten */
        for (i = 0; i < n; i++) {
            out[m++] = (char) ('A' + (in[i] - 'A' + op->a) % IN_VOCAB);
        }
        break;
    case OP_CHUNKS: { /* reverse within each run of k, the short tail included */
        for (i = 0; i < n; i += op->a) {
            int end = i + op->a < n ? i + op->a : n;
            int j;

            for (j = end - 1; j >= i; j--) {
                out[m++] = in[j];
            }
        }
        break;
    }
    default: /* OP_NONE, the identity: inducto_apply short-circuits it, so this
              * arm answers a typo in the table above by changing nothing. */
        memcpy(out, in, (size_t) n);
        m = n;
        break;
    }
    return m;
}

/* rule2.apply(rule1.apply(seq)) — first half first. No composite in the
 * inventory has a doubling half, so the intermediate fits IN_OUT_MAX. */
static int inducto_apply(const inducto_rule *r, const char *in, int n, char *out)
{
    char mid[IN_OUT_MAX];
    int  m = inducto_op_apply(&r->f, in, n, mid);

    if (r->g.op == OP_NONE) {
        memcpy(out, mid, (size_t) m);
        return m;
    }
    return inducto_op_apply(&r->g, mid, m, out);
}

/* A length in [4, 12], then that many letters of A..J — the two draws in the
 * generator's own order, so a task has the shape the dataset's rows have. */
static int inducto_seq(rng *r, char *out)
{
    int n = IN_LEN_MIN + (int) (rng_next(r) % (uint64_t) (IN_LEN_MAX - IN_LEN_MIN + 1));
    int i;

    for (i = 0; i < n; i++) {
        out[i] = (char) ('A' + rng_next(r) % IN_VOCAB);
    }
    return n;
}

/* Text goes into one buffer at an offset the caller carries. The arithmetic at
 * the top proves IN_TEXT_MAX holds the largest task there is, so these two do
 * not check, exactly as wordle's history append does not check. */
static size_t inducto_put(char *buf, size_t n, const char *s)
{
    size_t i = 0;

    while (s[i] != '\0') {
        buf[n + i] = s[i];
        i++;
    }
    return n + i;
}

/* `[A B C]` — the bracketed, space-joined form both sides of an example use. */
static size_t inducto_put_seq(char *buf, size_t n, const char *seq, int len)
{
    int i;

    buf[n++] = '[';
    for (i = 0; i < len; i++) {
        if (i > 0) {
            buf[n++] = ' ';
        }
        buf[n++] = seq[i];
    }
    buf[n++] = ']';
    return n;
}

/* THE WHOLE ENVIRONMENT IS THIS FUNCTION. It draws the shot count, the
 * complexity and the rule from the preset, works the rule on `shots` fresh
 * sequences, works it once more on the query, and keeps that last output as the
 * answer it will grade against. The text is the .py's own EVALUATION form: the
 * dataset's train rows carry `-> [answer]` inline because that is a pretraining
 * format, and an environment that shows the answer is not a task, so the text
 * stops at `->` and the answer rides in the session instead. */
static void inducto_mint(inducto *in, uint64_t seed, int difficulty)
{
    const int *p = IN_PRESET[difficulty - 1];
    char       seq[IN_LEN_MAX];
    char       got[IN_OUT_MAX];
    size_t     n = 0;
    rng        r;
    int        cx, len, out, i;

    r.s            = seed;
    in->difficulty = difficulty;
    in->minted     = true;

    in->shots = p[0] + (int) (rng_next(&r) % (uint64_t) (p[1] - p[0] + 1));
    cx        = p[2] + (int) (rng_next(&r) % (uint64_t) p[3]);
    in->rule  = IN_POOL[cx][0] + (int) (rng_next(&r) % (uint64_t) IN_POOL[cx][1]);

    for (i = 0; i < in->shots; i++) {
        len = inducto_seq(&r, seq);
        out = inducto_apply(&INDUCTO_RULES[in->rule], seq, len, got);

        n           = inducto_put(in->text, n, "Ex");
        in->text[n] = (char) ('0' + i + 1); /* IN_SHOTS_MAX is 6, so one digit */
        n           = inducto_put(in->text, n + 1, ": ");
        n           = inducto_put_seq(in->text, n, seq, len);
        n           = inducto_put(in->text, n, " -> ");
        n           = inducto_put_seq(in->text, n, got, out);
        n           = inducto_put(in->text, n, " | ");
    }
    len = inducto_seq(&r, seq);
    out = inducto_apply(&INDUCTO_RULES[in->rule], seq, len, got);

    n = inducto_put(in->text, n, "Query: ");
    n = inducto_put_seq(in->text, n, seq, len);
    n = inducto_put(in->text, n, " ->");
    in->text[n] = '\0';

    for (i = 0; i < out; i++) {
        if (i > 0) {
            in->want[2 * i - 1] = ' ';
        }
        in->want[2 * i] = got[i];
    }
    in->want[out > 0 ? 2 * out - 1 : 0] = '\0';
}

/* ASCII whitespace, spelled out because <ctype.h> is banned for exactly the
 * reason this function exists: every byte here came off a socket. */
static bool inducto_space(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r';
}

/* The match rule, and it is the charter's rather than this file's invention:
 * strip the ends, collapse internal runs to one space, then byte-exact and
 * case-sensitive. No partial credit and no shaping — the target belongs to
 * synthlm, so the reward is not ours to soften. A sampled completion arrives
 * with a newline on it often enough that stripping is mercy rather than
 * tolerance; `a b` and `A B` are still two different answers. */
static bool inducto_match(const char *raw, const char *want)
{
    size_t i = 0;
    size_t j = 0;

    while (inducto_space(raw[i])) {
        i++;
    }
    while (raw[i] != '\0') {
        char c = raw[i];

        if (inducto_space(c)) {
            while (inducto_space(raw[i])) {
                i++;
            }
            if (raw[i] == '\0') {
                break; /* it was the trailing run, and that is not an answer */
            }
            c = ' ';
        } else {
            i++;
        }
        if (want[j] == '\0' || want[j] != c) {
            return false;
        }
        j++;
    }
    return want[j] == '\0';
}

/* Every observation this environment emits, in one place: the same six keys
 * after a reset and after the answer. Three of them are the secret and stay
 * empty while the task is live — the rule NAME above all, because a client that
 * could read it would not be inducing anything. */
static void inducto_observe(const inducto *in, oe_obs *out)
{
    const inducto_rule *r = &INDUCTO_RULES[in->rule];

    oe_obj_set_str(out->fields, "input_text", in->text);
    oe_obj_set_int(out->fields, "difficulty", in->difficulty);
    oe_obj_set_int(out->fields, "num_examples", in->shots);
    oe_obj_set_str(out->fields, "answer", in->over ? in->want : "");
    oe_obj_set_str(out->fields, "rule", in->over ? r->name : "");
    oe_obj_set_int(out->fields, "rule_complexity", in->over ? r->complexity : 0);
    out->done = in->over;
}

/* RESET IS THE GENERATOR, which is this whole wing's commission. `difficulty`
 * rides the same door `seed` does and is read the same way: absent, wrong-typed,
 * 0, 4 and -9 all mean 1, because task_inducto.py's
 * `difficulty_configs.get(level, configs[1])` does. The spec is copied, warts
 * kept — an env that improved on it would be a different distribution. */
static oe_err inducto_reset(void *self, const oe_json *params, oe_obs *out)
{
    inducto *in = (inducto *) self;
    int64_t  d  = oe_obj_get_int(params, "difficulty", 1);

    memset(in, 0, sizeof *in);
    inducto_mint(in, (uint64_t) oe_obj_get_int(params, "seed", 0),
                 (d >= 1 && d <= 3) ? (int) d : 1);

    inducto_observe(in, out);
    /* reward stays null: a reset has nothing to grade yet. */
    return OE_OK;
}

/* One answer, one reward, done. There is no EXECUTION_ERROR path in this wing
 * and that is a decision, not an omission: the action is a string, so no value
 * of it is out of range — a wrong answer is a wrong answer, and it pays zero. */
static oe_err inducto_step(void *self, const oe_json *action, oe_obs *out)
{
    inducto *in = (inducto *) self;

    if (in->over) {
        /* GAP-02: `done` fences nothing at the protocol level, so a client may
         * keep stepping. It gets the terminal observation back unchanged with a
         * null reward — and a one-step episode makes every step after the first
         * a demonstration of that rule rather than a promise of it. */
        inducto_observe(in, out);
        return OE_OK;
    }
    if (!in->minted) {
        inducto_mint(in, 0, 1); /* GAP-01: answering a question nobody showed you */
    }
    in->steps++;
    in->over    = true;
    out->reward = OE_REWARD_INT(
        inducto_match(oe_obj_get_str(action, "answer", ""), in->want) ? 1 : 0);

    inducto_observe(in, out);
    return OE_OK;
}

/* episode_id is null because this environment takes no id: the seed and the
 * difficulty name the task, and a name for the sitting as well would be two ids
 * for one thing. `num_examples` is the headline number — how much evidence the
 * agent was handed is the one figure that says how hard this task was. */
static oe_err inducto_state(void *self, oe_json *out)
{
    inducto *in = (inducto *) self;

    oe_obj_set_null(out, "episode_id");
    oe_obj_set_int(out, "step_count", in->steps);
    oe_obj_set_int(out, "num_examples", in->shots);
    return OE_OK;
}

static const oe_env INDUCTO = {
    .name        = "InductoEnvironment",
    .description =
        "In-context rule induction, the environment version of ericflo/inducto-50M. "
        "A hidden transformation is drawn from a fixed inventory of 26 rules in three "
        "complexity pools — REVERSE, ROTATE_LEFT_2, EVERY_3_FROM_0, CAESAR_SHIFT_1, "
        "REVERSE_CHUNKS_3, DROP_FIRST_1_THEN_REVERSE and kin — and applied to a few "
        "sequences of 4 to 12 letters from A..J, shown as `Ex1: [B A] -> [A B]` and "
        "joined by ` | `. The prompt ends `Query: [B C] ->`; answer with the query "
        "transformed the same way, space-separated. reset {\"seed\": N, \"difficulty\": "
        "1|2|3} mints a fresh task: 1 is 4-6 examples of a complexity-1 rule, 2 is 2-4 "
        "of complexity 1-2, 3 is 1-3 of complexity 2-3, and anything else is 1. The "
        "shots are not guaranteed to pin the rule down — that gap is the task. The "
        "environment computes the answer when it draws the task and pays 1 for an exact "
        "match once whitespace is normalised, 0 otherwise; the episode is one step, and "
        "`rule` names the secret once it is over.",
    .task_env_name = "inducto",

    .action_fields      = INDUCTO_ACTION,
    .observation_fields = INDUCTO_OBS,

    .state_size = sizeof(inducto),
    .reset      = inducto_reset,
    .step       = inducto_step,
    .state      = inducto_state
};

int main(int argc, char **argv)
{
    return oe_main(argc, argv, &INDUCTO);
}
