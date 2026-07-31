/* ARCADE — built ON the OpenEnv protocol, not part of the teaching core.
 * envs/ is the other side of this boundary: corpus-coupled oracles that may
 * not change, because tests diff their bytes against recordings. Delete this
 * directory and no corpus case, oracle verdict or generated ledger in this
 * repository changes: the one oracle that names a file here skips without it.
 * These are ordinary downstream environments, written with the same public
 * API any stranger gets: <openenv/openenv.h>, oe_main, and nothing else. */

/* dyna.c — a shuffled list, a run of permutations, and three questions about
 * where its symbols ended up. Not protocol; see docs/TOUR.md.
 *
 * THE ANSWER IS IN NO LINE OF THE INPUT. The arrangement asked about exists
 * only once every operation has been applied, in order: on A B C D E,
 * SWAP(0,1) then ROTATE_LEFT(1) leaves A C D E B, and the same two the
 * other way round leave C B D E A.
 *
 * THREE QUESTIONS OF ONE ARRANGEMENT, ONE STEP EACH — the wing's one
 * multi-step environment, and the feature the first port threw away. The
 * published rows ask three queries of that final state and print all three
 * answers inline; the spec's evaluation form keeps one and drops the rest.
 * This env keeps all three and shows none: three steps, each prompt a whole
 * row of that grammar with only the QUERY tail moved, each graded on its own
 * step, a task paying 0 to 3.
 *
 * THE INTERESTING PART IS dyna_generate, which writes the questions and
 * answers them in one pass — each operation appended and applied on the same
 * line, all three queries read off that one array — so the grader cannot
 * drift from the prompt it graded, and no answer key ships anywhere.
 *
 *     build/rel/bin/dyna --port 8821 &
 *     curl -sXPOST 127.0.0.1:8821/reset -d '{"seed":7,"difficulty":2}'
 *
 * The three steps need the WebSocket — WART-01: the HTTP endpoints build and
 * destroy an env per call, so `POST /step` there answers query one. */

#include <openenv/openenv.h>

#include <stdint.h>
#include <string.h>

#define DYNA_SIZE_MAX 20   /* elements at the largest preset: A..T */
#define DYNA_QUERIES  3    /* questions per task, as the training rows ask */

/* The longest prompt this file can write, counted rather than guessed:
 * `STATE [` plus twenty elements joined `, ` plus `]` is 66, ` || OPS ` is 8,
 * SIXTY `ROTATE_RIGHT(19)` joined ` | ` is 1137, ` || QUERY position 19 ->` is
 * 24 — 1235 bytes and a NUL. The buffer is 1280 and the pen below carries its
 * ceiling anyway, because a bound you can see beats one you have to prove. The
 * sixty is the raised op ceiling below, and this constant moved with it. */
#define DYNA_TEXT_MAX 1280
#define DYNA_TAIL_MAX 32   /* ` || QUERY position 19 ->` — that 24, and a NUL */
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
 * picks what this task has always meant by 0. The name REVERSE_SEGMENT lives
 * only in the sample's metadata; the prompt says REVERSE, and each spelling
 * survives where it lives.
 *
 * THE OP COUNTS ARE THIS ENV'S SECOND DELIBERATE DEPARTURE, and it is a repair
 * the -50M rows need as much as ours did. The mix is untouched — dropping a
 * rotation would move the grammar's frequency profile for nothing — but the
 * COUNTS are raised, because a short run of permutations does not mix. Sum the
 * ROTATE_LEFTs, subtract the ROTATE_RIGHTs, ignore SWAP and REVERSE entirely,
 * rotate the printed STATE by the net and read the query off it: that is O(1)
 * arithmetic on numbers already in the prompt, no list tracking at all, and
 * against the spec's own 5-10 / 10-20 / 20-50 it scored 28.4 / 15.9 / 8.0%
 * where chance is 17.0 / 10.2 / 6.2 — and 16.0% against 12.1% on the published
 * rows, so the corpus is exploitable here too. It is a dose curve, measured:
 * our own difficulty 1 paid that reader +12.6 points at 5-9 operations and
 * +4.8 at 10-14; difficulty 3 paid +7.3 at 20-24 and nothing at all past 30.
 * So the floors rise until BOTH rotation readers are inside four points at
 * every difficulty — 20-30 on 5-7 elements, 25-40 on 8-12, 40-60 on 13-20 —
 * and `num_ops` says out loud how much work the prompt is asking for. The
 * sibling reader that ignores only REVERSE is what sets difficulty 1's floor:
 * it pays +4.9 at 15-19 operations and +2.4 from twenty up, so twenty is where
 * the floor sits and the dose curve is why, not a taste. The plate and the
 * README carry the departure in a sentence, the way filtro's retired hop
 * column is carried. */
/* clang-format off */
static const struct { int size_lo, size_hi, ops_lo, ops_hi; } DYNA_PRESET[3] = {
    {  5,  7, 20, 30 },
    {  8, 12, 25, 40 },
    { 13, 20, 40, 60 }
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

/* One task, its three answers, and the cursor saying which question is on the
 * table. `size` stays zero until a task exists — a step before a reset. */
typedef struct {
    int  difficulty;
    int  size;                     /* elements in the state             */
    int  ops;                      /* operations applied                */
    int  asked;                    /* queries graded, 0..DYNA_QUERIES   */
    int  body;                     /* bytes of STATE and OPS, never moved */
    bool over;
    char text[DYNA_TEXT_MAX];      /* the prompt, ending `->`           */
    char tail[DYNA_QUERIES][DYNA_TAIL_MAX];
    char final[DYNA_LIST_MAX];     /* the reveal: where everything went */
    char answer[DYNA_QUERIES][4];  /* a letter, or an index in digits   */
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

/* THE THREE QUESTIONS ARE THREE DIFFERENT QUESTIONS, AND THE EXCLUSION IS OVER
 * POSITIONS AND NOT OVER QUERY KINDS — the review's finding, and the comment
 * that used to stand here asserted what the code did not enforce. `used` was a
 * bitmask PER KIND, so `QUERY position 3` and `QUERY element C` could both be
 * drawn with C standing at index 3, and then each question is the other one read
 * backwards: answer either and the second is free. Measured at 26.3 / 15.1 /
 * 9.4% of episodes — one in four at difficulty 1, where the state is smallest.
 * One bitmask over the FINAL arrangement's indices fixes it, and the element
 * form is drawn the same way: take a free index and name the letter STANDING
 * there rather than drawing a letter and searching for it. The two draws are the
 * same draw under a permutation, so nothing about the distribution of arguments
 * moved — what moved is that a position and an element can no longer collide.
 *
 * The walk stops on the a-th still free: dyna_pair's sample-without-replacement,
 * bounded, where a retry loop would have put an unbounded thing in a server. The
 * spec draws queries independently, so 25 of the 100 saved rows ask one twice
 * and a reader repeating its last answer takes those free: 7.5% of consecutive
 * pairs there share an answer, every one that repeat (0 of 200 shared one
 * otherwise). Distinct indices hold distinct letters and a letter is never a
 * digit, so no two answers CAN be equal here — that reader is worth nothing,
 * BELOW chance rather than at it.
 *
 * AND THE TRADE IS NAMED RATHER THAN POCKETED, because filtro.c retires the
 * published hop floor one file away with the argument that a heuristic pinned at
 * zero is as much of a tell as one pinned at one. It is: copy-previous-answer
 * buys 0.0% here, and its inverse — guess uniformly having crossed the previous
 * answers off — pays +0.9 points at difficulty 1, +0.4 at 2 and +0.1 at 3,
 * measured, printed by the battery as `uniform-minus-previous` and graded there
 * like any other row. The trade was taken on purpose: three questions that
 * overlap are not three questions, and 0.9 points on the smallest state is the
 * cheaper of the two prices. */
static int dyna_arg(rng *r, int n, unsigned *used, int *nused)
{
    int a = dyna_range(r, 0, n - 1 - (*nused)++);   /* the a-th one still free */
    int i = 0;

    while (((*used >> i) & 1u) != 0 || a-- > 0) {
        i++;
    }
    *used |= 1u << i;
    return i;
}

/* The one place a prompt changes between steps: the STATE and OPS bytes stay
 * where dyna_generate wrote them and the tail is stamped over the last one,
 * so "only the query moved" is a property of the buffer, not a promise. */
static void dyna_show(dyna *d, int i)
{
    dyna_pen w = { d->text + d->body, d->text + sizeof d->text - 1 };

    dyna_put(&w, d->tail[i]);
}

/* THE GENERATOR AND THE GRADER, WHICH ARE ONE PASS. Every operation is
 * appended to the prompt and applied to `st` on the same iteration, so there
 * is no second implementation to disagree with the first: the reward this
 * server pays is one it derived from the text it handed over, and all three
 * answers come off the same array the same way. That is the verifiable-reward
 * shape — prompt out, completion in, a scalar the server can defend with no
 * answer key anywhere on disk. */
static void dyna_generate(dyna *d, uint64_t seed, int level)
{
    char     st[DYNA_SIZE_MAX];
    unsigned used  = 0;            /* indices of the final state already asked about */
    int      nused = 0;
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
    d->body = (int) (w.at - d->text);

    /* Three queries, a kind on an even coin each — two halves of one
     * question: a position wants the element standing there, an element wants
     * its 0-based index. The coin stays a coin per query, as the spec's
     * random.choice is; only the argument remembers what was asked. Tails are
     * written now and stamped one at a time, because the sample's rows print
     * their answers inline and an env that shows the answer is not a task. */
    for (i = 0; i < DYNA_QUERIES; i++) {
        int      kind = (int) (rng_next(&r) % 2);
        dyna_pen t    = DYNA_PEN(d->tail[i]);
        dyna_pen ans  = DYNA_PEN(d->answer[i]);
        int      a    = dyna_arg(&r, d->size, &used, &nused);

        dyna_put(&t, " || QUERY ");
        if (kind == 0) {
            dyna_put(&t, "position ");
            dyna_num(&t, a);
            dyna_putc(&ans, st[a]);
        } else {
            /* The letter STANDING at that index — the same draw seen through
             * the permutation, which is what keeps the two forms exclusive. */
            dyna_put(&t, "element ");
            dyna_putc(&t, st[a]);
            dyna_num(&ans, a);
        }
        dyna_put(&t, " ->");
    }
    dyna_show(d, 0);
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
 * invented would grade a different task. The episode's 0-to-3 is another
 * thing: a step is still 1 or 0. */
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

/* The same seven keys after a reset and after every answer, so no client
 * branches on which arrived. `answer` and `final_state` stay empty until the
 * THIRD answer is in — wordle's rule, held to the end because all three
 * questions interrogate one arrangement and a reveal after step one answers
 * steps two and three. The reveal is the whole permuted list, so a finished
 * transcript teaches the replay with a pencil, every query of it. */
static void dyna_observe(const dyna *d, oe_obs *out)
{
    oe_obj_set_str(out->fields, "input_text", d->text);
    oe_obj_set_int(out->fields, "difficulty", d->difficulty);
    oe_obj_set_int(out->fields, "state_size", d->size);
    oe_obj_set_int(out->fields, "num_ops", d->ops);
    oe_obj_set_int(out->fields, "query_index", d->over ? DYNA_QUERIES : d->asked + 1);
    oe_obj_set_str(out->fields, "answer", d->over ? d->answer[DYNA_QUERIES - 1] : "");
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

/* Three steps end the episode, one per question: a prompt, a completion, a
 * scalar, then the next question against the same arrangement. There is no
 * OE_EENV path and that is a decision — the action is a string and a string
 * cannot be out of range: no illegal answer, only a wrong one, worth zero. */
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
    out->reward = OE_REWARD_INT(dyna_answer_is(oe_obj_get_str(action, "answer", ""),
                                               d->answer[d->asked]) ? 1 : 0);
    d->over = (++d->asked == DYNA_QUERIES);   /* the third answer is the last */
    if (!d->over) {
        dyna_show(d, d->asked);           /* same STATE, same OPS, next question */
    }
    dyna_observe(d, out);
    return OE_OK;
}

/* episode_id is null because the seed names the task, and a name for the
 * sitting as well would be two ids for one thing. `num_ops` is the headline:
 * how much work the prompt is asking for. Step count and query cursor are one
 * number here — a step grades a question — so there is one field, not two. */
static oe_err dyna_state(void *self, oe_json *out)
{
    dyna *d = (dyna *) self;

    oe_obj_set_null(out, "episode_id");
    oe_obj_set_int(out, "step_count", d->asked);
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
      "The answer to the query in the observation you were handed: the element "
      "standing at the queried position, or the 0-based index of the queried "
      "element in digits. Surrounding whitespace is ignored, the match is "
      "otherwise exact and case-sensitive. An absent field reads as the empty "
      "string and scores 0; a non-string is a framework VALIDATION_ERROR." },
    OE_FIELDS_END
};

static const oe_field DYNA_OBS[] = {
    { "input_text",  OE_F_STR, "\"\"",
      "The task: a STATE section, an OPS section, and one QUERY ending `->`. "
      "STATE and OPS hold the same bytes on all three steps; the QUERY moves." },
    { "difficulty",  OE_F_INT, "0", "The preset this task was drawn from, 1 to 3." },
    { "state_size",  OE_F_INT, "0", "Elements in the state." },
    { "num_ops",     OE_F_INT, "0", "Operations between the state and the query." },
    { "query_index", OE_F_INT, "0", "Which question `input_text` asks, 1 to 3." },
    { "answer",      OE_F_STR, "\"\"",
      "The third query's answer, once `done` is true; empty until then, because "
      "an early reveal answers a question still to come. The other two "
      "re-derive from `final_state`." },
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
                   "leave behind, and this server applies them itself to grade you. A "
                   "task asks THREE questions of that one arrangement, no two alike, one "
                   "per step: {\"answer\": \"...\"} pays 1 for an exact match and 0 "
                   "otherwise, the next question arrives in the same observation with "
                   "STATE and OPS unchanged, and the third ends the episode — an episode "
                   "pays 0 to 3, and `query_index` says which question you hold. Three "
                   "steps need the WebSocket (WART-01). reset {\"seed\": N, "
                   "\"difficulty\": 1|2|3} mints one — 1 is 5-7 elements and 20-30 "
                   "operations, 2 is 8-12 and 25-40, 3 is 13-20 and 40-60; any other "
                   "level reads as 1. The operation counts are raised above the "
                   "specification's own 5-10/10-20/20-50 on purpose: a short run does "
                   "not mix, and a reader that sums the rotations and ignores SWAP and "
                   "REVERSE beats chance by eleven points at the shorter counts.",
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
