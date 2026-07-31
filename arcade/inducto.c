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
 * HOW TO READ IT. INDUCTO_RULES is the rulebook — fifty-two named instances of
 * twelve operations, in three complexity pools, spelled the way the dataset's
 * metadata spells them. inducto_op_apply is every operation in one switch;
 * inducto_apply runs a pair in order, which is what _THEN_ means in a
 * composite's name. inducto_mint draws a task AND computes the answer it will
 * grade against, in the same call: reset is the generator, which is the whole
 * difference between a file and a faucet.
 *
 * The env induces nothing. It knows the rule it drew and applies it to the
 * query; the agent does the induction, and the name stays hidden until `done`.
 *
 * FIFTY-TWO AND NOT TWENTY-SIX, WHICH IS THIS FILE'S ONE DELIBERATE DEPARTURE
 * FROM THE -50M SET, and it is a repair rather than a taste. Measure the
 * published generator's own pools by the cheapest feature a reader has — the
 * LENGTH of each example's output — and four rules fall out of the context for
 * free. EVERY_2_FROM_0 is the only rule in its pool that answers n letters with
 * ceil(n/2); EVERY_2_FROM_1 the only one with floor(n/2); EVERY_3_FROM_0 the
 * only one with ceil(n/3); REMOVE_CONSECUTIVE_DUPS the only one that shrinks by
 * a data-dependent amount. DUPLICATE_EACH is alone at 2n in the complexity-1
 * pool, and at difficulty 3 MIRROR and DROP_FIRST_1_THEN_REVERSE are alone too.
 * A solver that never reads a single letter of a single example — that counts
 * the brackets and nothing else — therefore NAMES the hidden rule outright on
 * 10%, 13% and 27% of tasks at the three difficulties (measured over the wire,
 * 500 tasks each, against the shipped 26), and scores 0.399 / 0.348 / 0.388
 * where a rule-guesser scores 0.103 / 0.052 / 0.074. That is not a hard task
 * with a shortcut in it; for a quarter of difficulty 3 it is not a task at all,
 * because the skill the family exists to test — induce a mapping from worked
 * examples — is never exercised by the winning strategy.
 *
 * THE FIX IS A CLOSURE PROPERTY, and it is stated once here and enforced by the
 * table below: every output-length signature present in a pool is present at
 * least twice, and at least twice again in every pair of pools a difficulty
 * draws from. A rule and its length twin agree about how long every answer is
 * and disagree about what is in it, so the length reader can narrow but can
 * never name. What is left is not "the letters" and this file will not claim it
 * is: a reader that keeps each output's LENGTH and the letter at each END still
 * names the rule on 85.0 / 83.4 / 79.9% of tasks, and one that keeps every letter
 * but throws the ORDER away names it on 5.6 / 13.1 / 10.2% — a closed inventory of
 * fifty-two is only 5.7 bits, and no closure can make three numbers per example
 * uninformative. What the closure removes is the free lunch: the cheapest feature
 * there is stops naming anything by itself. Both residues are battery rows, printed
 * beside the real columns rather than argued away. The twins are not
 * inventions: a rule wearing REVERSE, ROTATE_LEFT_1 or CAESAR_SHIFT_1 over the
 * top is the same rule in different clothes, exactly the composition the
 * generator's own CompositeRule already performs, and every one of the
 * twenty-six additions is either one of task_inducto.py's own classes with a
 * different argument (ROTATE_LEFT_3, REVERSE_CHUNKS_4) or CompositeRule of two
 * of them (SORT_THEN_REVERSE, DROP_LAST_1_THEN_REVERSE). Nothing here invents a
 * transformation, which is what keeps the independent oracle honest:
 * tools/synthlab_parity.py can still build every rule in this file out of
 * reference/synthlm itself, imported rather than reimplemented.
 *
 * WHAT IT BOUGHT, and the same battery says so: rules named by length alone
 * fall from 10%/13%/27% to 0.0% at all three difficulties, and the length
 * reader's score from 0.399/0.348/0.388 to 0.218/0.187/0.190. It does not fall
 * to chance and this file will not pretend it does. How long an answer is IS a
 * fact about the rule, and no generator can un-tell it; what a closed pool
 * removes is the free lunch, and what is left is a coin flip inside a class the
 * reader cannot split — the residue is 1/(class size), which is the definition
 * of guessing, not of reading.
 *
 *     build/rel/bin/inducto --port 8822 &
 */

#include <openenv/openenv.h>

#include <stdint.h>
#include <string.h>

/* The generator's constants, all of them task_inducto.py's: vocab_size 10 is
 * A..J, a sequence is 4 to 12 long, six shots is the most any preset asks for,
 * and the only rules that make an output longer than its input are the six
 * around DUPLICATE_EACH and MIRROR, which double it and never more. */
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

/* Twelve operations, and still twelve: the rulebook doubled without a
 * thirteenth, because every rule added below is one of these with a different
 * argument or two of them in order. */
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

/* THE POOLS ARE 20, 20 AND 12, and the proportions are not free: the published
 * ones are 10, 10 and 6, so doubling the first two and the last keeps every
 * distribution sentence this wing has already published literally true —
 * difficulty 1 uniform over its pool, difficulty 2 uniform over two pools of
 * equal size, difficulty 3 five to three in favour of a complexity-3 rule
 * (1/24 against 1/40, where it used to be 1/12 against 1/20). A client that
 * bets among survivors is betting against the same prior it was. */
#define IN_POOL_1 20
#define IN_POOL_2 20
#define IN_POOL_3 12
#define IN_RULES  (IN_POOL_1 + IN_POOL_2 + IN_POOL_3)

/* THE RULEBOOK. Column three is the length signature the closure is stated in;
 * it is a comment because it is derivable, and it is written down because it is
 * the property the table exists to hold. Reading down a pool, no signature
 * appears once. `n` is length-preserving, `2n` doubling, `~n` the
 * data-dependent shrink only REMOVE_CONSECUTIVE_DUPS and its twin have.
 *
 * ONE INHERITED COLLISION IS KEPT AND NAMED: REVERSE_CHUNKS_2 reverses inside
 * every pair, which is precisely what SWAP_PAIRS does, so the two published
 * rules are one function under two names and every task drawn as either is
 * consistent with both. It costs nothing — they agree about the query as well,
 * so the answer is never in doubt, only the label — and removing either would
 * be dropping a name the dataset ships. Measured at 1.000 agreement over 540
 * sequences, which is how it was found rather than assumed. */
/* clang-format off */
/* The op cells, so a row is a line and a rule reads as the pair it is. They are
 * spelling for one table, not vocabulary for the file, and are undefined again
 * under it. */
#define IN_NONE       { OP_NONE,       0,   0 }
#define IN_REV        { OP_REVERSE,    0,   0 }
#define IN_ROT(k)     { OP_ROT,        (k), 0 }
#define IN_DROPF(k)   { OP_DROP,       (k), 0 }
#define IN_DROPL(k)   { OP_DROP,       0,   (k) }
#define IN_EVERY(n,o) { OP_EVERY,      (n), (o) }
#define IN_ZIP        { OP_INTERLEAVE, 0,   0 }
#define IN_SWAP       { OP_SWAP_PAIRS, 0,   0 }
#define IN_DUP        { OP_DUP,        0,   0 }
#define IN_DEDUP      { OP_DEDUP,      0,   0 }
#define IN_SORT       { OP_SORT,       0,   0 }
#define IN_MIRROR     { OP_MIRROR,     0,   0 }
#define IN_CAESAR(k)  { OP_CAESAR,     (k), 0 }
#define IN_CHUNKS(k)  { OP_CHUNKS,     (k), 0 }

static const inducto_rule INDUCTO_RULES[] = {
    /* complexity 1 — twenty; signatures n (7), n-1 (4), n-2 (5), 2n (4)       */
    { "REVERSE",                              1, IN_REV,        IN_NONE     },
    { "ROTATE_LEFT_1",                        1, IN_ROT(1),     IN_NONE     },
    { "ROTATE_LEFT_2",                        1, IN_ROT(2),     IN_NONE     },
    { "ROTATE_RIGHT_1",                       1, IN_ROT(-1),    IN_NONE     },
    { "ROTATE_RIGHT_2",                       1, IN_ROT(-2),    IN_NONE     },
    { "DROP_FIRST_1",                         1, IN_DROPF(1),   IN_NONE     },
    { "DROP_FIRST_2",                         1, IN_DROPF(2),   IN_NONE     },
    { "DROP_LAST_1",                          1, IN_DROPL(1),   IN_NONE     },
    { "DROP_LAST_2",                          1, IN_DROPL(2),   IN_NONE     },
    { "DUPLICATE_EACH",                       1, IN_DUP,        IN_NONE     },
    { "ROTATE_LEFT_3",                        1, IN_ROT(3),     IN_NONE     },
    { "ROTATE_RIGHT_3",                       1, IN_ROT(-3),    IN_NONE     },
    { "DROP_FIRST_1_THEN_ROTATE_LEFT_1",      1, IN_DROPF(1),   IN_ROT(1)   },
    { "DROP_LAST_1_THEN_ROTATE_LEFT_1",       1, IN_DROPL(1),   IN_ROT(1)   },
    { "DROP_FIRST_1_THEN_DROP_LAST_1",        1, IN_DROPF(1),   IN_DROPL(1) },
    { "DROP_FIRST_2_THEN_ROTATE_LEFT_1",      1, IN_DROPF(2),   IN_ROT(1)   },
    { "DROP_LAST_2_THEN_ROTATE_LEFT_1",       1, IN_DROPL(2),   IN_ROT(1)   },
    { "DUPLICATE_EACH_THEN_REVERSE",          1, IN_DUP,        IN_REV      },
    { "DUPLICATE_EACH_THEN_ROTATE_LEFT_1",    1, IN_DUP,        IN_ROT(1)   },
    { "DUPLICATE_EACH_THEN_ROTATE_RIGHT_1",   1, IN_DUP,        IN_ROT(-1)  },
    /* complexity 2 — twenty; n (7), ceil n/2 (3), floor n/2 (3), ceil n/3 (3),
     * ~n (2), 2n (2). Two is the floor and these two sit on it: measured over
     * the spans, class sizes are 7/5/4/4 at difficulty 1, 14/6/5/4/3/3/3/2 at
     * difficulty 2 and 16/3/3/3/3/2/2 at difficulty 3, the twos being
     * REMOVE_CONSECUTIVE_DUPS' pair and, at difficulty 3 where the
     * complexity-1 doublers are out of reach, MIRROR's                        */
    { "EVERY_2_FROM_0",                       2, IN_EVERY(2,0), IN_NONE     },
    { "EVERY_2_FROM_1",                       2, IN_EVERY(2,1), IN_NONE     },
    { "EVERY_3_FROM_0",                       2, IN_EVERY(3,0), IN_NONE     },
    { "INTERLEAVE_HALVES",                    2, IN_ZIP,        IN_NONE     },
    { "SWAP_PAIRS",                           2, IN_SWAP,       IN_NONE     },
    { "REMOVE_CONSECUTIVE_DUPS",              2, IN_DEDUP,      IN_NONE     },
    { "SORT",                                 2, IN_SORT,       IN_NONE     },
    { "MIRROR",                               2, IN_MIRROR,     IN_NONE     },
    { "CAESAR_SHIFT_1",                       2, IN_CAESAR(1),  IN_NONE     },
    { "CAESAR_SHIFT_2",                       2, IN_CAESAR(2),  IN_NONE     },
    { "SORT_THEN_REVERSE",                    2, IN_SORT,       IN_REV      },
    { "INTERLEAVE_HALVES_THEN_REVERSE",       2, IN_ZIP,        IN_REV      },
    { "EVERY_2_FROM_0_THEN_REVERSE",          2, IN_EVERY(2,0), IN_REV      },
    { "EVERY_2_FROM_0_THEN_CAESAR_SHIFT_1",   2, IN_EVERY(2,0), IN_CAESAR(1)},
    { "EVERY_2_FROM_1_THEN_REVERSE",          2, IN_EVERY(2,1), IN_REV      },
    { "EVERY_2_FROM_1_THEN_CAESAR_SHIFT_1",   2, IN_EVERY(2,1), IN_CAESAR(1)},
    { "EVERY_3_FROM_0_THEN_REVERSE",          2, IN_EVERY(3,0), IN_REV      },
    { "EVERY_3_FROM_0_THEN_CAESAR_SHIFT_1",   2, IN_EVERY(3,0), IN_CAESAR(1)},
    { "REMOVE_CONSECUTIVE_DUPS_THEN_REVERSE", 2, IN_DEDUP,      IN_REV      },
    { "REVERSE_THEN_MIRROR",                  2, IN_REV,        IN_MIRROR   },
    /* complexity 3 — twelve; n (9), n-1 (3)                                   */
    { "REVERSE_CHUNKS_2",                     3, IN_CHUNKS(2),  IN_NONE     },
    { "REVERSE_CHUNKS_3",                     3, IN_CHUNKS(3),  IN_NONE     },
    { "REVERSE_THEN_ROTATE_LEFT_1",           3, IN_REV,        IN_ROT(1)   },
    { "SWAP_PAIRS_THEN_REVERSE",              3, IN_SWAP,       IN_REV      },
    { "DROP_FIRST_1_THEN_REVERSE",            3, IN_DROPF(1),   IN_REV      },
    { "CAESAR_SHIFT_1_THEN_REVERSE",          3, IN_CAESAR(1),  IN_REV      },
    { "REVERSE_CHUNKS_4",                     3, IN_CHUNKS(4),  IN_NONE     },
    { "REVERSE_CHUNKS_3_THEN_CAESAR_SHIFT_1", 3, IN_CHUNKS(3),  IN_CAESAR(1)},
    { "SWAP_PAIRS_THEN_CAESAR_SHIFT_1",       3, IN_SWAP,       IN_CAESAR(1)},
    { "SORT_THEN_ROTATE_LEFT_1",              3, IN_SORT,       IN_ROT(1)   },
    { "DROP_LAST_1_THEN_REVERSE",             3, IN_DROPL(1),   IN_REV      },
    { "DROP_FIRST_1_THEN_SWAP_PAIRS",         3, IN_DROPF(1),   IN_SWAP     }
};

#undef IN_NONE
#undef IN_REV
#undef IN_ROT
#undef IN_DROPF
#undef IN_DROPL
#undef IN_EVERY
#undef IN_ZIP
#undef IN_SWAP
#undef IN_DUP
#undef IN_DEDUP
#undef IN_SORT
#undef IN_MIRROR
#undef IN_CAESAR
#undef IN_CHUNKS
/* clang-format on */

/* The pools are offsets into that table, so a row in the wrong pool is a rule
 * drawn at the wrong difficulty and nothing louder. This is the one place the
 * two halves of that arrangement can be checked against each other, and C99 has
 * no _Static_assert, so the negative-size array is the check. */
typedef char inducto_rulebook_is_the_size_the_pools_claim
    [(sizeof INDUCTO_RULES / sizeof INDUCTO_RULES[0] == IN_RULES) ? 1 : -1];

/* The three pools are contiguous runs of that table, in the generator's own
 * order, so a pool is a first index and a count. Row 0 is unused: complexity is
 * 1-based and so is this. Beside it, generate_dataset's three levels quoted —
 * shots low, shots high, first complexity, how many complexities. Level 2 spans
 * {1,2} and level 3 spans {2,3}, which is what the last column is for.
 *
 * AND THE DRAW IS NOT UNIFORM OVER RULES AT LEVEL 3, which is the .py's own
 * shape and is kept: inducto_mint picks the COMPLEXITY first, half and half,
 * and only then a rule inside a pool of twenty or a pool of twelve, so a
 * complexity-3 rule arrives with probability 1/24 and a complexity-2 rule with
 * 1/40. Levels 1 and 2 are uniform over their rules (one pool of twenty; two of
 * twenty mixed evenly) and level 3 is not, five to three — the same five to
 * three the published 10/10/6 gives, which is why the pools were doubled in
 * proportion rather than filled to a round number. It matters outside this
 * file: a client that has to bet among rules consistent with the shots is
 * betting against THIS distribution, so uniform is not its ceiling, and
 * arcade/synthlab.c measures the draw-weighted one instead of asserting it. */
static const int IN_POOL[4][2]   = { { 0, 0 },
                                     { 0, IN_POOL_1 },
                                     { IN_POOL_1, IN_POOL_2 },
                                     { IN_POOL_1 + IN_POOL_2, IN_POOL_3 } };
static const int IN_PRESET[3][4] = { { 4, 6, 1, 1 }, { 2, 4, 1, 2 }, { 1, 3, 2, 2 } };

/* clang-format off */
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
 * including zero is a good one. Bounded draws are `% n` with n never above 52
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

/* rule2.apply(rule1.apply(seq)) — first half first. FOUR COMPOSITES NOW HAVE A
 * DOUBLING HALF (the three DUPLICATE_EACH_THEN_ rows and REVERSE_THEN_MIRROR),
 * which the comment here used to say none did, so the bound is worth stating
 * rather than assuming: a doubler is only ever ONE of the two halves, and
 * 2 * IN_LEN_MAX is IN_OUT_MAX exactly, so the intermediate is at worst full and
 * never over. Nothing in the table doubles twice, and OP_DUP and OP_MIRROR stop
 * at IN_OUT_MAX in any case. */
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
 * generator's own order, so a task has the shape the dataset's rows have, and
 * every example draws its own length independently. That spread is what feeds
 * the length reader, and it is deliberately NOT narrowed: a published row's
 * examples are 82.1% distinct lengths on average and one of these is 88.8%,
 * higher only because a preset shows 1-6 shots where the published rows show
 * 2-8 and a short list repeats itself less often. Flattening the lengths would
 * blunt the exploit by hiding evidence from the agent as well, which is the
 * wrong repair; closing the length classes is the right one, and it is above. */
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
 * stops at `->` and the answer rides in the session instead.
 *
 * THE DRAW IS NOT REJECTED AND NOT RESAMPLED, which is a decision the length
 * repair made tempting and the trainer forbids. It would be easy to redraw
 * until the shots pin the rule down to exactly one and call the result fair;
 * the shots would then always be sufficient, and the family's own sentence —
 * they are not guaranteed to pin it down, that gap IS the task — would be a
 * lie, and arcade/synthlab.c, which learns to BET among the survivors and plots
 * only the tasks where survivors disagree, would have nothing left to plot.
 * Ties are the point. The closure above widens them a little and honestly: at
 * difficulty 3 they run 3.1% of tasks against 1.9% before — 60,000 tasks through
 * arcade/synthlab.c and 2,000 through the battery, which agree to the decimal —
 * because a rule now has twins that agree on short evidence.
 *
 * AND THE SHOT FLOOR STAYS THE .py's OWN 1-3, which CHARTER §2d first
 * pre-registered a raise of and amendment 4 declined, in writing, on this
 * measurement: 33.6% of difficulty-3 tasks show one shot, 8.05% of those leave
 * the survivors disagreeing against 0.89% at two shots and 0.30% at three — so
 * eleven of every twelve ties in the wing's one learning curve are the one-shot
 * draws. Raising the floor would round the shot range toward the corpus's 2-8
 * and delete the only decision arcade/synthlab.c ever makes. The residue is
 * printed instead: the battery's AMBIGUOUS row, bounded at 5%, with the 1-shot
 * share beside it, and the README carries the same sentence. */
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
 * `difficulty_configs.get(level, configs[1])` does. The spec is copied warts
 * and all except where §2d says otherwise, and where it says otherwise the
 * departure is the rulebook above and nothing else: same grammar, same shot
 * presets, same complexity ladder, same reward. */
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
        "A hidden transformation is drawn from a fixed inventory of 52 rules in three "
        "complexity pools — REVERSE, ROTATE_LEFT_2, EVERY_3_FROM_0, CAESAR_SHIFT_1, "
        "REVERSE_CHUNKS_3, DROP_FIRST_1_THEN_REVERSE and kin — and applied to a few "
        "sequences of 4 to 12 letters from A..J, shown as `Ex1: [B A] -> [A B]` and "
        "joined by ` | `. The prompt ends `Query: [B C] ->`; answer with the query "
        "transformed the same way, space-separated. reset {\"seed\": N, \"difficulty\": "
        "1|2|3} mints a fresh task: 1 is 4-6 examples of a complexity-1 rule, 2 is 2-4 "
        "of complexity 1-2, 3 is 1-3 of complexity 2-3, and anything else is 1. The "
        "inventory is the published 26 plus 26 length twins, so no rule can be named "
        "from the LENGTHS of the example outputs alone — the letters are the evidence, "
        "though length plus one letter at each end still names most of them "
        "— while the shots are still not guaranteed to pin the rule down, and that gap "
        "is the task. The environment computes the answer when it draws the task and "
        "pays 1 for an exact match once whitespace is normalised, 0 otherwise; the "
        "episode is one step, and `rule` names the secret once it is over.",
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
