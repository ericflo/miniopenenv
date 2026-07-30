/* ARCADE — built ON the OpenEnv protocol, not part of the teaching core.
 * envs/ is the other side of this boundary: corpus-coupled oracles that may
 * not change, because tests diff their bytes against recordings. Delete this
 * directory and no corpus case, oracle verdict or generated ledger in this
 * repository changes: the one oracle that names a file here skips without it.
 * These are ordinary downstream environments, written with the same public
 * API any stranger gets: <openenv/openenv.h>, oe_main, and nothing else. */

/* dyna.c — a shuffled list, a run of permutations, and one question about
 * where a symbol ended up. Not protocol; see docs/TOUR.md.
 *
 * THE ANSWER IS IN NO LINE OF THE INPUT. The arrangement asked about exists
 * only once every operation has been applied, in order: on A B C D E,
 * SWAP(0,1) then ROTATE_LEFT(1) leaves A C D E B, and the same two the
 * other way round leave C B D E A.
 *
 * THE INTERESTING PART IS dyna_generate, which writes the question and
 * answers it in one pass — each operation is appended to the text and applied
 * to the array on the same line, so the grader cannot drift from the prompt
 * it graded. No answer key ships anywhere, which is what lets reset mint
 * tasks no file has ever held, all day.
 *
 *     build/rel/bin/dyna --port 8821 &
 *     curl -sXPOST 127.0.0.1:8821/reset -d '{"seed":7,"difficulty":2}'
 */

#include <openenv/openenv.h>

#include <stdint.h>
#include <string.h>

#define DYNA_SIZE_MAX 20   /* elements at the largest preset: A..T */

/* The longest prompt this file can write, counted rather than guessed:
 * `STATE [` plus twenty elements joined `, ` plus `]` is 66, ` || OPS ` is 8,
 * fifty `ROTATE_RIGHT(19)` joined ` | ` is 947, ` || QUERY position 19 ->` is
 * 24 — 1045 bytes and a NUL. The buffer is 1088 and the pen below carries its
 * ceiling anyway, because a bound you can see beats one you have to prove. */
#define DYNA_TEXT_MAX 1088
#define DYNA_LIST_MAX 64   /* `[A, B, ..., T]` — 61 bytes with its NUL */

/* The three presets, exactly as task_dyna.py's generate_dataset spells them.
 * A level outside 1..3 reads as 1 because that spec's
 * `difficulty_configs.get(level, configs[1])` does: the warts of a
 * specification are part of it, and improving one quietly is how two
 * implementations stop agreeing.
 *
 * WHAT THE PUBLISHED SAMPLE DOES INSTEAD, since that difference is this
 * wing's whole point: the 50M-row file labels every row 1, 2 or 3 and then
 * draws its knobs from one default range for all of them, so `difficulty`
 * there is a column you can read. Here it is a control that moves.
 *
 * The operations are in the order the spec lists them, so a uniform draw
 * picks what this task has always meant by 0. The long name REVERSE_SEGMENT
 * lives only in the sample's metadata column; the prompt says REVERSE, and
 * each spelling survives where it lives. */
/* clang-format off */
static const struct { int size_lo, size_hi, ops_lo, ops_hi; } DYNA_PRESET[3] = {
    {  5,  7,  5, 10 },
    {  8, 12, 10, 20 },
    { 13, 20, 20, 50 }
};

enum { DYNA_SWAP = 0, DYNA_ROT_L, DYNA_ROT_R, DYNA_REVERSE };

static const char *const DYNA_OPEN[4] = {
    "SWAP(", "ROTATE_LEFT(", "ROTATE_RIGHT(", "REVERSE("
};
/* clang-format on */

/* splitmix64, the arcade's generator, one copy per file rather than a shared
 * header: six lines are cheaper to read than an include, and every seed
 * including zero is a good one. Bounded draws are `% n` with n at most 50
 * here, where the modulo bias is under one part in 2^52 — said once, for the
 * file. */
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

/* randint(lo, hi), inclusive at both ends, which is the draw the spec makes
 * everywhere it makes one. Every knob below comes through here. */
static int dyna_range(rng *r, int lo, int hi)
{
    return lo + (int) (rng_next(r) % (uint64_t) (hi - lo + 1));
}

/* One task and the answer it will be graded against. `size` stays zero until
 * a task exists, which is how a step before a reset is recognised. */
typedef struct {
    int  difficulty;
    int  size;                     /* elements in the state             */
    int  ops;                      /* operations applied                */
    int  steps;
    bool over;
    char text[DYNA_TEXT_MAX];      /* the prompt, ending `->`           */
    char final[DYNA_LIST_MAX];     /* the reveal: where everything went */
    char answer[4];                /* a letter, or an index in digits   */
} dyna;

/* A cursor that carries its own ceiling. Every byte it writes is chosen in
 * this file — letters we picked, digits we made, punctuation we typed — so
 * nothing off a socket reaches it. */
typedef struct {
    char *at;
    char *end;                     /* the last index a NUL may land on  */
} dyna_pen;

#define DYNA_PEN(buf) ((dyna_pen){ (buf), (buf) + sizeof (buf) - 1 })

static void dyna_put(dyna_pen *w, const char *s)
{
    while (*s != '\0' && w->at < w->end) {
        *w->at++ = *s++;
    }
    *w->at = '\0';
}

/* One letter, and 0..99 in digits — a position, a rotation, or an index into
 * twenty elements is the whole numeric range this file ever prints. */
static void dyna_putc(dyna_pen *w, char c)
{
    char one[2];

    one[0] = c;
    one[1] = '\0';
    dyna_put(w, one);
}

static void dyna_num(dyna_pen *w, int v)
{
    char d[3];
    int  n = 0;

    if (v >= 10) {
        d[n++] = (char) ('0' + v / 10);
    }
    d[n++] = (char) ('0' + v % 10);
    d[n]   = '\0';
    dyna_put(w, d);
}

/* `[A, B, C]`, the arrangement as the STATE section spells it. The reveal
 * reuses it deliberately: a reader holds the two lists side by side and the
 * only difference between them is the work. */
static void dyna_list(dyna_pen *w, const char *st, int n)
{
    int i;

    dyna_put(w, "[");
    for (i = 0; i < n; i++) {
        dyna_put(w, i > 0 ? ", " : "");
        dyna_putc(w, st[i]);
    }
    dyna_put(w, "]");
}

static void dyna_swap(char *st, int i, int j)
{
    char t = st[i];

    st[i] = st[j];
    st[j] = t;
}

/* REVERSE(i,j) is INCLUSIVE of both ends — the spec reverses state[i:j+1] —
 * so REVERSE(1,3) on A B C D E gives A D C B E. Off by one here is a whole
 * family of wrong answers that still look plausible. */
static void dyna_reverse(char *st, int i, int j)
{
    while (i < j) {
        dyna_swap(st, i++, j--);
    }
}

/* Rotate left by k, 0 < k < n. ROTATE_RIGHT(k) is this with n - k, which is
 * the entire implementation of the second rotation and the reason there is
 * one function here and not two. */
static void dyna_rotate_left(char *st, int n, int k)
{
    char tmp[DYNA_SIZE_MAX];

    memcpy(tmp, st, (size_t) n);
    memcpy(st, tmp + k, (size_t) (n - k));
    memcpy(st + n - k, tmp, (size_t) k);
}

/* Two DISTINCT positions, which is what the spec's random.sample(range(n), 2)
 * returns: draw the first anywhere, draw the second from the n-1 that remain,
 * and step it over the first. SWAP keeps the draw order — the published rows
 * are full of SWAP(9,1) — and REVERSE sorts the pair before printing it,
 * because the spec sorts it there: all 477 REVERSEs in the saved rows read
 * i < j. */
static void dyna_pair(rng *r, int n, int *a, int *b)
{
    *a = dyna_range(r, 0, n - 1);
    *b = dyna_range(r, 0, n - 2);
    if (*b >= *a) {
        (*b)++;
    }
}

/* THE GENERATOR AND THE GRADER, WHICH ARE ONE PASS. Every operation is
 * appended to the prompt and applied to `st` on the same iteration, so there
 * is no second implementation to disagree with the first: the reward this
 * server pays is one it derived from the text it handed over. That is the
 * verifiable-reward shape — prompt out, completion in, a scalar the server
 * can defend with no answer key anywhere on disk. */
static void dyna_generate(dyna *d, uint64_t seed, int level)
{
    char     st[DYNA_SIZE_MAX];
    dyna_pen w;
    rng      r;
    int      i;

    memset(d, 0, sizeof *d);
    r.s           = seed;
    d->difficulty = level;
    d->size       = dyna_range(&r, DYNA_PRESET[level - 1].size_lo,
                               DYNA_PRESET[level - 1].size_hi);
    d->ops        = dyna_range(&r, DYNA_PRESET[level - 1].ops_lo,
                               DYNA_PRESET[level - 1].ops_hi);

    /* The first `size` capitals, shuffled. The spec grows two-character names
     * past Z; twenty elements is the largest preset, so this alphabet stops
     * at T and that branch is one the presets never reach. */
    for (i = 0; i < d->size; i++) {
        st[i] = (char) ('A' + i);
    }
    for (i = d->size - 1; i > 0; i--) {
        dyna_swap(st, i, dyna_range(&r, 0, i));
    }

    w = DYNA_PEN(d->text);
    dyna_put(&w, "STATE ");
    dyna_list(&w, st, d->size);
    dyna_put(&w, " || OPS ");

    for (i = 0; i < d->ops; i++) {
        int op = (int) (rng_next(&r) % 4);
        int a;
        int b  = -1;                        /* the rotations take one argument */

        if (op == DYNA_ROT_L || op == DYNA_ROT_R) {
            a = dyna_range(&r, 1, d->size - 1);
        } else {
            dyna_pair(&r, d->size, &a, &b);
            if (op == DYNA_REVERSE && a > b) {
                int t = a;

                a = b;
                b = t;
            }
        }
        dyna_put(&w, i > 0 ? " | " : "");
        dyna_put(&w, DYNA_OPEN[op]);
        dyna_num(&w, a);
        if (b >= 0) {
            dyna_put(&w, ",");
            dyna_num(&w, b);
        }
        dyna_put(&w, ")");

        if (op == DYNA_SWAP) {
            dyna_swap(st, a, b);
        } else if (op == DYNA_REVERSE) {
            dyna_reverse(st, a, b);
        } else {
            dyna_rotate_left(st, d->size, op == DYNA_ROT_L ? a : d->size - a);
        }
    }

    /* One query on an even coin, two halves of the same question: a position
     * wants the element standing there, an element wants its 0-based index.
     * The sample's training rows carry three queries with the answers written
     * in, which is a pretraining format; an environment that shows the answer
     * is not a task, so this serves the spec's own evaluation form — one
     * query, text ending `->`, nothing after it. */
    dyna_put(&w, " || QUERY ");
    if (rng_next(&r) % 2 == 0) {
        int pos = dyna_range(&r, 0, d->size - 1);

        dyna_put(&w, "position ");
        dyna_num(&w, pos);
        d->answer[0] = st[pos];
        d->answer[1] = '\0';
    } else {
        char     name = (char) ('A' + dyna_range(&r, 0, d->size - 1));
        dyna_pen ans  = DYNA_PEN(d->answer);
        int      at   = 0;

        /* `st` is a permutation of exactly the letters this draw can produce,
         * so the search finds one and cannot walk off the end. */
        while (st[at] != name) {
            at++;
        }
        dyna_put(&w, "element ");
        dyna_putc(&w, name);
        dyna_num(&ans, at);
    }
    dyna_put(&w, " ->");

    w = DYNA_PEN(d->final);
    dyna_list(&w, st, d->size);
}

/* Whitespace by the list, not by <ctype.h>: is*() on a plain char is undefined
 * for bytes at or above 0x80, and every byte here came off a socket. */
static bool dyna_space(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r';
}

/* The wing's matching rule, walked rather than copied into a buffer: leading
 * and trailing whitespace stripped, internal runs collapsed to one space,
 * then byte-exact and case-sensitive. A sampled completion arrives with a
 * newline on it and that is not a wrong answer; `t` for `T` is. No partial
 * credit and no shaping — the target is the specification's, and a reward we
 * invented would be grading a different task. */
static bool dyna_answer_is(const char *raw, const char *want)
{
    size_t i = 0;
    size_t j = 0;

    while (dyna_space(raw[i])) {
        i++;
    }
    for (; raw[i] != '\0'; i++, j++) {
        if (dyna_space(raw[i])) {
            while (dyna_space(raw[i + 1])) {
                i++;
            }
            if (raw[i + 1] == '\0') {
                return want[j] == '\0';   /* a trailing run, and it is stripped */
            }
            if (want[j] != ' ') {
                return false;
            }
        } else if (want[j] != raw[i]) {
            return false;
        }
    }
    return want[j] == '\0';
}

/* The same six keys after a reset and after the answer, so no client branches
 * on which arrived. `answer` and `final_state` stay empty while the task is
 * live — wordle's rule — and the reveal is the whole permuted list, so a
 * transcript of a finished episode teaches the replay: a reader can re-derive
 * the reward from the operations with a pencil. */
static void dyna_observe(const dyna *d, oe_obs *out)
{
    oe_obj_set_str(out->fields, "input_text", d->text);
    oe_obj_set_int(out->fields, "difficulty", d->difficulty);
    oe_obj_set_int(out->fields, "state_size", d->size);
    oe_obj_set_int(out->fields, "num_ops", d->ops);
    oe_obj_set_str(out->fields, "answer", d->over ? d->answer : "");
    oe_obj_set_str(out->fields, "final_state", d->over ? d->final : "");
    out->done = d->over;
}

/* reset mints the task. Same seed and same difficulty, byte-identical
 * `input_text` — of THIS environment; nothing here replays another language's
 * Mersenne Twister, so seed N is not a row of the published file and is never
 * claimed to be. `difficulty` rides the same door `seed` does: POST /reset
 * validates only that the seed is not negative and forwards the rest
 * untouched, and what a parameter means is the environment's business. */
static oe_err dyna_reset(void *self, const oe_json *params, oe_obs *out)
{
    dyna *d     = (dyna *) self;
    int   level = (int) oe_obj_get_int(params, "difficulty", 1);

    if (level < 1 || level > 3) {
        level = 1;
    }
    dyna_generate(d, (uint64_t) oe_obj_get_int(params, "seed", 0), level);
    dyna_observe(d, out);
    /* reward stays null: a reset has nothing to pay for yet. */
    return OE_OK;
}

/* One step ends the episode: a prompt, a completion, a scalar. There is no
 * OE_EENV path here and that is a decision — the action is a string, and a
 * string cannot be out of range. There is no illegal answer, only a wrong
 * one, and a wrong one is worth exactly zero. */
static oe_err dyna_step(void *self, const oe_json *action, oe_obs *out)
{
    dyna *d = (dyna *) self;

    if (d->over) {
        /* GAP-02: `done` fences nothing at the protocol level, so a client may
         * keep stepping. It gets the terminal observation back unchanged with
         * a null reward — a flat line in a trainer, never a haunted one. */
        dyna_observe(d, out);
        return OE_OK;
    }
    if (d->size == 0) {
        /* GAP-01: stepping before resetting is legal, and the task answered is
         * the one seed 0 at difficulty 1 mints — the same task `reset {}`
         * would have handed over, which the caller has not read. That is what
         * stepping first means, and it beats scoring an empty answer against
         * an empty target and calling it a point. */
        dyna_generate(d, 0, 1);
    }
    d->steps++;
    d->over     = true;
    out->reward = OE_REWARD_INT(
        dyna_answer_is(oe_obj_get_str(action, "answer", ""), d->answer) ? 1 : 0);
    dyna_observe(d, out);
    return OE_OK;
}

/* episode_id is null because the seed names the task, and a name for the
 * sitting as well would be two ids for one thing. `num_ops` is the headline:
 * the one number that says how much work the prompt is asking for. */
static oe_err dyna_state(void *self, oe_json *out)
{
    dyna *d = (dyna *) self;

    oe_obj_set_null(out, "episode_id");
    oe_obj_set_int(out, "step_count", d->steps);
    oe_obj_set_int(out, "num_ops", d->ops);
    return OE_OK;
}

/* clang-format off */
static const oe_field DYNA_ACTION[] = {
    /* Defaultable, not required: an ABSENT answer is a wrong answer, not a
     * malformed request, so `{}` scores zero instead of earning a 422. A
     * WRONG-TYPED one is the other case and is not this environment's at all —
     * a string field takes no coercion, so the framework answers 422 and this
     * file never sees it. Two cases, said apart, in all four of the wing's
     * schemas: the review found three documents saying them as one. */
    { "answer", OE_F_STR, "\"\"",
      "The element standing at the queried position, or the 0-based index of "
      "the queried element in digits. Surrounding whitespace is ignored; the "
      "match is otherwise exact and case-sensitive. An absent field reads as "
      "the empty string and scores 0; a non-string is a VALIDATION_ERROR from "
      "the framework and never reaches this environment." },
    OE_FIELDS_END
};

static const oe_field DYNA_OBS[] = {
    { "input_text",  OE_F_STR, "\"\"",
      "The task: a STATE section, an OPS section, and one QUERY ending `->`." },
    { "difficulty",  OE_F_INT, "0", "The preset this task was drawn from, 1 to 3." },
    { "state_size",  OE_F_INT, "0", "Elements in the state." },
    { "num_ops",     OE_F_INT, "0", "Operations between the state and the query." },
    { "answer",      OE_F_STR, "\"\"",
      "The answer, once `done` is true. Empty while the task is live." },
    { "final_state", OE_F_STR, "\"\"",
      "Where every element ended up, bracketed as STATE is, once `done` is "
      "true. Empty while the task is live." },
    OE_FIELDS_END
};
/* clang-format on */

static const oe_env DYNA = {
    .name        = "DynaEnvironment",
    .description = "Track a list through a run of permutations and say where a symbol "
                   "ended up. `input_text` carries the shuffled STATE, the OPS — "
                   "SWAP(i,j), ROTATE_LEFT(k), ROTATE_RIGHT(k), REVERSE(i,j), the last "
                   "one inclusive of both ends — and one QUERY: `position N` wants the "
                   "element standing there, `element X` wants its 0-based index. The "
                   "answer appears in no line of the input; it is what the operations "
                   "leave behind, and this server applies them itself to grade you. One "
                   "step ends the episode: {\"answer\": \"...\"} pays 1 for an exact "
                   "match and 0 otherwise. reset {\"seed\": N, \"difficulty\": 1|2|3} "
                   "mints a fresh task — 1 is 5-7 elements and 5-10 operations, 2 is "
                   "8-12 and 10-20, 3 is 13-20 and 20-50; any other level reads as 1.",
    .task_env_name = "dyna",

    .action_fields      = DYNA_ACTION,
    .observation_fields = DYNA_OBS,

    .state_size = sizeof(dyna),
    .reset      = dyna_reset,
    .step       = dyna_step,
    .state      = dyna_state
};

int main(int argc, char **argv)
{
    return oe_main(argc, argv, &DYNA);
}
