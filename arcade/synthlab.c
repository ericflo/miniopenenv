/* ARCADE — built ON the OpenEnv protocol, not part of the teaching core.
 * envs/ is the other side of this boundary: corpus-coupled oracles that may
 * not change, because tests diff their bytes against recordings. Delete this
 * directory and no corpus case, oracle verdict or generated ledger in this
 * repository changes: the one oracle that names a file here skips without it.
 * These are ordinary downstream environments, written with the same public
 * API any stranger gets: <openenv/openenv.h>, oe_main, and nothing else. */

/* synthlab.c — four task servers, parsed and answered. Not protocol; see
 * docs/TOUR.md.
 *
 * THREE OF THESE FOUR LEARN NOTHING AND SAY SO ON THEIR FIRST LINE. The
 * family's algorithm is parse, compute, verify: the environment minted a task
 * and computed its own answer, this client derives the same answer from the
 * text alone, and the reward channel is what agrees or does not. Only inducto
 * learns, and only the bet among rules its filter proved consistent.
 *
 * READ IT IN PIECES: randomness and a clock (1), the two calls (2), the
 * thousand-reset demo every subcommand prints first (3), the sweep and the
 * curve (4), the three programmed solvers (5-7), inducto's rulebook, filter
 * and prior (8), and main (9). CHARTER §3c splits arcade/ by ALGORITHM
 * FAMILY: this file shares nothing with train.c but the idiom.
 *
 *     build/rel/bin/synthlab dyna http://127.0.0.1:8821
 */

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE 1
#endif

#include <openenv/openenv.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define EXIT_OK    0
#define EXIT_FAIL  1 /* the socket, the server, the protocol             */
#define EXIT_USAGE 2 /* your flags, or the wrong task on the other end   */

/* Two characters in this file are not ASCII: the em dash and the middle dot
 * that separate fields in the header, the demo and the finale. They are the
 * house separators (site/BRIEF.md); every table and every curve is plain. */
#define DASH "\xe2\x80\x94"
#define DOT  "\xc2\xb7"

/* The widest prompt any of the four can write is dyna's, 1235 bytes of state,
 * SIXTY operations and a query — arcade/dyna.c counts it out, and its op floors
 * rose with §2d's second amendment, which is why this number did — and the
 * widest answer is inducto's twenty-four letters with twenty-three spaces
 * between them. Both buffers are ours and every byte in them arrived over a
 * socket, so both are filled by a copy that carries its own ceiling. */
#define TEXT_MAX 1344
#define ANS_MAX  64

/* How long to wait for a server, in two parts, for the reason train.c gives:
 * a server that is up answers the first probe and nothing is printed, and a
 * server that is not up is the likeliest mistake anybody makes here. */
#define HEALTH_PROBE_MS 250
#define HEALTH_WAIT_MS  5000

/* =============================================================================
 * 1. Randomness that is ours, a clock, and a hash that judges the demo
 *
 * splitmix64, the same six lines every arcade file carries, seeded from
 * --seed. It draws for one thing only: the chance arm's guesses. The solvers
 * never touch it — a program that computes an answer has nothing to sample.
 * Bounded draws are `% n`, and at n <= 4096 the bias is under one part in 2^52.
 * ========================================================================== */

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

static long rng_below(rng *r, long n)
{
    if (n <= 1) {
        return 0;
    }
    return (long) (rng_next(r) % (uint64_t) n);
}

static double rng_unit(rng *r)
{
    return (double) (rng_next(r) >> 11) / 9007199254740992.0;
}

/* CLOCK_MONOTONIC and not the wall clock: an operator setting the system time
 * back an hour must not make this client look fast. The environments never
 * read a clock at all (CHARTER §1); only this side of the socket times. */
static double now_s(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0.0;
    }
    return (double) ts.tv_sec + (double) ts.tv_nsec / 1000000000.0;
}

/* FNV-1a, 64-bit, and it is NAMED IN THE OUTPUT because it is the judge. The
 * demo's claim is "a thousand seeds, a thousand distinct tasks", and what was
 * actually compared is a thousand hashes — so the line says which hash. A
 * claim that hides its instrument is a claim nobody can re-run. */
static uint64_t fnv1a(const char *s)
{
    uint64_t h = 0xCBF29CE484222325ULL;
    size_t   i;

    for (i = 0; s[i] != '\0'; i++) {
        h ^= (uint64_t) (unsigned char) s[i];
        h *= 0x100000001B3ULL;
    }
    return h;
}

/* Epsilon on a straight line from `from` at task 0 to `to` at the last one. */
static double eps_at(long t, long tasks, double from, double to)
{
    if (tasks <= 1) {
        return to;
    }
    return from + (to - from) * ((double) t / (double) (tasks - 1));
}

/* =============================================================================
 * 2. The two calls, and the one field every task in this wing answers with
 *
 * THE MEMORY RULE IS THE SHAPE OF THIS SECTION (CONVENTIONS §2): everything
 * the client hands back dies at the next call on that handle. Every solver
 * here reads `input_text` and then steps, so the text is copied into a buffer
 * of ours the moment it arrives and the parsers work on the copy.
 * ========================================================================== */

typedef struct {
    oe_client *c;
    long       steps;  /* successful step calls: what the finale counts   */
    long       resets; /* round trips the finale does NOT count, but time */
    double     t0;
    char       fault[256];
} session;

typedef struct {
    double reward;
    bool   done;
} outcome;

static void sess_fail(session *s, const char *why)
{
    if (s->fault[0] == '\0') {
        (void) snprintf(s->fault, sizeof s->fault, "%s",
                        (why != NULL && why[0] != '\0') ? why : "no message");
    }
}

/* An error frame is not a failed call: the server answered, so the return is
 * OE_OK and the code arrives in the result. Both end the run here. */
static bool sess_ok(session *s, oe_err e, const oe_result *r)
{
    if (e != OE_OK) {
        const char *msg = oe_client_error(s->c);

        sess_fail(s, (msg != NULL && msg[0] != '\0') ? msg : oe_err_name(e));
        return false;
    }
    if (r != NULL && r->error != OE_WSERR_NONE) {
        sess_fail(s, r->message);
        return false;
    }
    return true;
}

/* RESET IS THE GENERATOR, which is this wing's whole commission, and it takes
 * two integers: the seed, and the difficulty that rides the same door. POST
 * /reset validates only `seed >= 0` (MUST 8.A.8) and forwards the rest
 * untouched; the WebSocket validates nothing (WART-08); what `difficulty`
 * MEANS is the environment's business, and all four read it the same way. */
static const oe_json *sess_reset(session *s, int64_t seed, int level)
{
    oe_json  *params = oe_json_obj(oe_client_arena(s->c));
    oe_result r;

    memset(&r, 0, sizeof r);
    oe_obj_set_int(params, "seed", seed);
    oe_obj_set_int(params, "difficulty", level);
    if (!sess_ok(s, oe_client_reset(s->c, params, &r), &r)) {
        return NULL;
    }
    s->resets += 1;
    return r.observation;
}

/* One string in, one scalar back, and the episode is over. Every environment
 * in the wing takes the same action field, which is why one client speaks to
 * all four with no per-family wire code at all. */
static const oe_json *sess_answer(session *s, const char *answer, outcome *out)
{
    oe_json  *action = oe_json_obj(oe_client_arena(s->c));
    oe_result r;

    memset(&r, 0, sizeof r);
    oe_obj_set_str(action, "answer", answer);
    if (!sess_ok(s, oe_client_step(s->c, action, &r), &r)) {
        return NULL;
    }
    s->steps += 1;
    out->reward = (r.reward.tag == OE_R_INT) ? (double) r.reward.as.i : 0.0;
    out->done   = r.done;
    return r.observation;
}

/* The copy the memory rule requires, with the ceiling in the signature. */
static void take_text(char *dst, size_t cap, const oe_json *obs)
{
    const char *t = oe_obj_get_str(obs, "input_text", "");
    size_t      i = 0;

    while (t[i] != '\0' && i + 1 < cap) {
        dst[i] = t[i];
        i++;
    }
    dst[i] = '\0';
}

/* --- the parser's two primitives -------------------------------------------
 * Every grammar in this wing is punctuation and small decimals, so this is the
 * whole toolkit: match a literal and step over it, or read a number. `sscanf`
 * is banned repository-wide for the reason the second one exists — it cannot
 * tell 0 from a failure to parse, and a parse failure here is a found bug. */
static bool eat(const char **p, const char *lit)
{
    size_t k = strlen(lit);

    if (strncmp(*p, lit, k) != 0) {
        return false;
    }
    *p += k;
    return true;
}

static bool eat_int(const char **p, int *out)
{
    const char *s = *p;
    int         v = 0;

    if (*s < '0' || *s > '9') {
        return false;
    }
    while (*s >= '0' && *s <= '9') {
        v = v * 10 + (*s - '0');
        s++;
    }
    *p  = s;
    *out = v;
    return true;
}

/* =============================================================================
 * 3. The demo every subcommand prints first
 *
 * THIS IS THE COMMISSION, WITH A MEASUREMENT ON IT. The owner's sentence was
 * "I don't like the idea that it's a dataset instead of an environment where
 * we could generate infinite data", and the answer to it is not an adjective:
 * it is a thousand resets at consecutive seeds, a thousand hashes, and a count
 * of how many of them collided. Then the same seed twice, AFTER those thousand
 * — so the byte-identical line also says the server carries nothing across
 * episodes — and the rate the faucet ran at.
 *
 * Difficulty 2 because it is the middle one, and because the sweep two
 * sections down exercises both its neighbours anyway.
 * ========================================================================== */

#define DEMO_SEEDS 1000

/* Insertion sort, because a thousand 64-bit hashes is a quarter of a million
 * moves and this run has milliseconds to spare. Sorted, one walk finds every
 * collision there is. */
static void sort_u64(uint64_t *v, int n)
{
    int i;
    int j;

    for (i = 1; i < n; i++) {
        uint64_t held = v[i];

        for (j = i - 1; j >= 0 && v[j] > held; j--) {
            v[j + 1] = v[j];
        }
        v[j + 1] = held;
    }
}

static bool run_demo(session *s, int64_t base)
{
    static uint64_t seen[DEMO_SEEDS]; /* 8 KB, and not on anybody's stack */
    char            first[TEXT_MAX];
    char            again[TEXT_MAX];
    const oe_json  *obs;
    double          t0;
    double          secs;
    long            repeats = 0;
    int             i;

    t0 = now_s();
    for (i = 0; i < DEMO_SEEDS; i++) {
        obs = sess_reset(s, base + i, 2);
        if (obs == NULL) {
            return false;
        }
        seen[i] = fnv1a(oe_obj_get_str(obs, "input_text", ""));
        if (i == 0) {
            take_text(first, sizeof first, obs);
        }
    }
    secs = now_s() - t0;

    obs = sess_reset(s, base, 2);
    if (obs == NULL) {
        return false;
    }
    take_text(again, sizeof again, obs);

    sort_u64(seen, DEMO_SEEDS);
    for (i = 1; i < DEMO_SEEDS; i++) {
        repeats += (seen[i] == seen[i - 1]) ? 1 : 0;
    }

    printf("demo      %d seeds -> %ld distinct tasks " DOT " %ld repeats " DOT
           " distinct by 64-bit FNV-1a over input_text\n",
           DEMO_SEEDS, (long) DEMO_SEEDS - repeats, repeats);
    printf("          seed %ld twice -> %s\n", (long) base,
           (strcmp(first, again) == 0) ? "byte-identical" : "TWO DIFFERENT TASKS");
    printf("          %ld tasks/s over the WebSocket\n",
           (secs > 0.0) ? (long) ((double) DEMO_SEEDS / secs + 0.5) : 0L);
    return true;
}

/* =============================================================================
 * 4. The two artifacts: a sweep for the three that compute, a curve for the
 *    one that learns
 *
 * A CURVE IS WHAT A LEARNER LEAVES BEHIND, so three of these four do not draw
 * one. Their solvers are right on the first task and right on the last, and
 * ten buckets of a flat line dressed as a chart would be the exact dishonesty
 * CHARTER §3 refuses. What they have instead is synthlm's own methodology
 * pointed at the reward channel: the same solver against the same chance arm
 * at each of the three presets, which is a difficulty sweep and is printed as
 * one. Only inducto has something to plot, and section 8 says what.
 * ========================================================================== */

#define BUCKETS 10
#define BAR_MAX 40

typedef struct {
    double sum[BUCKETS];
    long   n[BUCKETS];
    long   span;
} curve;

static void curve_begin(curve *cv, long span)
{
    memset(cv, 0, sizeof *cv);
    cv->span = span;
}

static void curve_add(curve *cv, long t, double v)
{
    long b = t * BUCKETS / cv->span;

    if (b >= 0 && b < BUCKETS) {
        cv->sum[b] += v;
        cv->n[b] += 1;
    }
}

static double bucket_avg(const curve *cv, int b)
{
    return (cv->n[b] > 0) ? cv->sum[b] / (double) cv->n[b] : 0.0;
}

static double curve_final(const curve *cv)
{
    int b;

    for (b = BUCKETS - 1; b >= 0; b--) {
        if (cv->n[b] > 0) {
            return bucket_avg(cv, b);
        }
    }
    return 0.0;
}

static int label_width(long span)
{
    int  w = 1;
    long m = span;

    while (m >= 10) {
        m /= 10;
        w += 1;
    }
    return (w < 4) ? 4 : w;
}

/* train.c's printer, duplicated rather than shared, and with two things to say
 * about the columns. `exact match` is eleven characters where the field is
 * ten, so it shifts the word `curve` one place right on its own header line
 * and nothing else — kuhn's `exploitability` already does that, four places
 * further. And the unit is passed in rather than fixed, because §3's rule is
 * that THE X AXIS IS NAMED BY THE GAME: bandit counts pulls, blackjack counts
 * hands, and the one learner here counts `ties` for the reason section 8
 * gives. The value is a PERCENTAGE of the bucket, which is the unit the
 * finale reports too, so the two can be read against each other. */
static void curve_print(const curve *cv, const char *unit)
{
    double lo   = 0.0;
    double hi   = 0.0;
    bool   seen = false;
    char   bar[BAR_MAX + 1];
    int    w    = label_width(cv->span);
    int    b;
    int    i;

    for (b = 0; b < BUCKETS; b++) {
        double avg = bucket_avg(cv, b);

        if (cv->n[b] == 0) {
            continue;
        }
        if (!seen || avg < lo) {
            lo = avg;
        }
        if (!seen || avg > hi) {
            hi = avg;
        }
        seen = true;
    }
    if (hi > lo) {
        printf("%-18s%10s   curve  (bars span %.2f to %.2f)\n", unit, "exact match", lo,
               hi);
    } else {
        printf("%-18s%10s   curve\n", unit, "exact match");
    }
    for (b = 0; b < BUCKETS; b++) {
        double avg    = bucket_avg(cv, b);
        int    hashes = 1;

        if (cv->n[b] == 0) {
            continue;
        }
        if (hi > lo) {
            hashes = (int) ((double) BAR_MAX * (avg - lo) / (hi - lo) + 0.5);
        }
        if (hashes > BAR_MAX) {
            hashes = BAR_MAX;
        }
        for (i = 0; i < hashes; i++) {
            bar[i] = '#';
        }
        bar[hashes] = '\0';
        printf("%*ld-%*ld%*s%8.2f%s%s\n", w, b * cv->span / BUCKETS + 1, w,
               (b + 1) * cv->span / BUCKETS, 19 - 2 * w, "", avg,
               (hashes > 0) ? "   " : "", bar);
    }
}

/* `500/500`, and the column it lands in is fixed width whatever the count. */
static void fmt_pair(char *buf, size_t cap, long hit, long of)
{
    (void) snprintf(buf, cap, "%ld/%ld", hit, of);
}

static void finale(const session *s, long tasks, const char *tail)
{
    double secs = now_s() - s->t0;

    printf("\n%ld tasks " DOT " %ld steps " DOT " %.1f s " DOT " %ld steps/s%s\n", tasks,
           s->steps, secs,
           (secs > 0.0) ? (long) ((double) s->steps / secs + 0.5) : 0L, tail);
}

/* --- what a family is ------------------------------------------------------
 * Two functions and three strings. `solve` derives the answer from the text;
 * `guess` answers with something of the right SHAPE and no work behind it,
 * because a reward channel is only shown to discriminate when something
 * plausible fails it. Both take the generator; only `guess` uses it. */
typedef struct family family;

typedef bool (*answer_fn)(const char *text, char *out, size_t cap, rng *r);
typedef bool (*run_fn)(session *s, const family *f, long tasks, int64_t base);

struct family {
    const char *task;
    const char *env_name;
    const char *how;
    const char *learns;
    const char *does_not;
    long        tasks;    /* the recorded default; --tasks overrides */
    const char *knobs[3]; /* CHARTER §2c's preset ranges, quoted     */
    /* WHAT ONE ROW OF THE COLUMN IS. Three families grade one answer per
     * episode and dyna grades three (CHARTER §2d: three queries of one
     * arrangement, a step each), so the count under `exact match` is answers
     * and not episodes, and this word is what the finale calls them. Printing
     * "task" over a column of queries would be the kind of quiet inflation
     * §3 exists to refuse. */
    const char *graded;
    answer_fn   solve;
    answer_fn   guess;
    run_fn      run;
};

/* THE SWEEP, AND ITS BAR IS PRE-REGISTERED. Both arms answer the SAME task —
 * the seed is drawn once and the environment is reset twice with it, because a
 * graded answer needs a live episode — so the chance column is not a different
 * experiment, it is the same experiment with the computation removed. The
 * solver column may only ever read N/N: the environment and this client
 * implement one specification, so any daylight between them is a defect to
 * fix, never a result to publish, and the finale says which of the two
 * sentences it is printing.
 *
 * THE EPISODE IS A LOOP AND NOT A STEP, which is wave 3b's one structural
 * change here. dyna asks three questions of one arrangement, one per step, and
 * re-prints the whole row with only the QUERY tail moved; the other three end
 * after one answer. So this walks until `done` and re-reads `input_text` every
 * time, which costs the three single-step families exactly one comparison and
 * gives dyna's column its three thousand extra graded answers. `done` is the
 * only terminator: a client that counted to three would be encoding one
 * environment's shape into all four. The ceiling below is not that count under
 * another name — it is a refusal to hang. This binary is pointed at whatever
 * answers on a port, and a server that never says `done` would otherwise spin
 * a loop forever; SWEEP_STEPS_MAX ends the run with a sentence instead, well
 * above the three any environment in this wing asks for. */
#define SWEEP_STEPS_MAX 16
static bool run_sweep(session *s, const family *f, long tasks, int64_t base)
{
    rng  r;
    long per     = tasks / 3;
    long hit_all = 0;
    long got_all = 0;
    long ask_all = 0;
    int  level;

    r.s = (uint64_t) base;
    printf("run       %ld solver episodes " DOT " %ld chance episodes " DOT " seed %ld " DOT
           " %ld per preset\n\n",
           per * 3, per * 3, (long) base, per);
    if (!run_demo(s, base)) {
        return false;
    }
    /* THE THROUGHPUT COLUMN COUNTS ANSWERS AND SAYS SO. Both arms ask the same
     * questions of the same tasks, so it is twice one arm's count over the
     * clock — which for the three single-answer families is the episode rate it
     * always was, and for dyna is three times its episode rate, because three
     * questions really were asked and answered in that second. */
    printf("\npreset  %-44s%13s%9s%10s\n", "knobs", "exact match", "chance", "answers/s");

    for (level = 1; level <= 3; level++) {
        /* Forty-eight is two of everything a `long` can print with a slash
         * between them: the compiler cannot see that --tasks caps this at six
         * digits, and a truncation warning here is the same warning that
         * catches a real one somewhere else. */
        char   solved[48];
        char   guessed[48];
        double t0  = now_s();
        double secs;
        long   hit = 0;
        long   got = 0;
        long   ask = 0;
        long   i;

        for (i = 0; i < per; i++) {
            char           text[TEXT_MAX];
            char           ans[ANS_MAX];
            const oe_json *obs;
            outcome        out;
            int            arm;
            int            steps;

            for (arm = 0, steps = 0; arm < 2; arm++, steps = 0) {
                obs = sess_reset(s, base + i, level);
                if (obs == NULL) {
                    return false;
                }
                do {
                    take_text(text, sizeof text, obs);
                    if (!(arm == 0 ? f->solve : f->guess)(text, ans, sizeof ans, &r)) {
                        sess_fail(s, "the task did not parse as this family's grammar");
                        return false;
                    }
                    obs = sess_answer(s, ans, &out);
                    if (obs == NULL) {
                        return false;
                    }
                    ask += (arm == 0) ? 1 : 0;
                    if (out.reward > 0.5) {
                        hit += (arm == 0) ? 1 : 0;
                        got += (arm == 0) ? 0 : 1;
                    }
                    if (++steps >= SWEEP_STEPS_MAX && !out.done) {
                        sess_fail(s, "the episode never said done, and this "
                                     "client will not step forever");
                        return false;
                    }
                } while (!out.done);
            }
        }
        secs = now_s() - t0;
        hit_all += hit;
        got_all += got;
        ask_all += ask;
        fmt_pair(solved, sizeof solved, hit, ask);
        fmt_pair(guessed, sizeof guessed, got, ask);
        printf("%6d  %-44s%13s%9s%10ld\n", level, f->knobs[level - 1], solved, guessed,
               (secs > 0.0) ? (long) (2.0 * (double) ask / secs + 0.5) : 0L);
    }

    finale(s, per * 6, "");
    if (hit_all == ask_all) {
        printf("answered %ld/%ld " DOT " chance %ld/%ld " DOT
               " two implementations agreed on every %s\n",
               hit_all, ask_all, got_all, ask_all, f->graded);
    } else {
        /* The sentence this run is not allowed to print, and why it isn't. */
        printf("answered %ld/%ld " DOT " chance %ld/%ld " DOT
               " the two implementations disagreed %ld times " DASH
               " that is a defect, not a result\n",
               hit_all, ask_all, got_all, ask_all, ask_all - hit_all);
    }
    return true;
}

/* =============================================================================
 * 5. dyna — parse the operations, apply them, read the answer off the result
 *
 * The environment applies its operations as it writes them, so the arrangement
 * the query asks about exists nowhere in the text (arcade/dyna.c). This does
 * the same work from the other side of the socket, which is what makes 1500/1500
 * a statement about two implementations rather than one.
 *
 * AND ONE EPISODE ASKS THREE QUESTIONS OF ONE ARRANGEMENT (CHARTER §2d), a step
 * each, the STATE and OPS bytes unchanged and only the QUERY tail moved. This
 * parser needs to know nothing about that: `run_sweep` walks until `done` and
 * hands over whatever `input_text` came back, so the replay below reads one row
 * of the grammar three times and the arrangement is rebuilt each time. Rebuilt
 * and not cached on purpose — a cache would make the second answer depend on
 * this client's memory of the first, and the claim being made is that the TEXT
 * determines the answer.
 * ========================================================================== */

#define DYNA_MAX 20 /* elements at the largest preset: A..T */

typedef struct {
    char st[DYNA_MAX];
    int  n;
    bool by_position; /* `position N` wants a letter, `element X` an index */
    int  pos;
    char name;
} dyna_task;

static void dyna_rotate_left(char *st, int n, int k)
{
    char tmp[DYNA_MAX];

    memcpy(tmp, st, (size_t) n);
    memcpy(st, tmp + k, (size_t) (n - k));
    memcpy(st + n - k, tmp, (size_t) k);
}

static void dyna_swap(char *st, int i, int j)
{
    char held = st[i];

    st[i] = st[j];
    st[j] = held;
}

/* `i,j)` — the argument list SWAP and REVERSE share, both positions checked
 * against the state's length before either is used as an index. */
static bool dyna_pair(const char **p, const dyna_task *d, int *a, int *b)
{
    return eat_int(p, a) && eat(p, ",") && eat_int(p, b) && eat(p, ")") && *a < d->n
           && *b < d->n;
}

/* One operation, read and APPLIED on the same pass — the environment's own
 * shape, and for the environment's own reason: a parser that built a list of
 * operations to replay later would be two chances to get the order wrong. */
static bool dyna_op(const char **p, dyna_task *d)
{
    bool left;
    int  a = 0;
    int  b = 0;
    int  i;
    int  j;

    if (eat(p, "SWAP(")) {
        if (!dyna_pair(p, d, &a, &b)) {
            return false;
        }
        dyna_swap(d->st, a, b);
        return true;
    }
    /* The two rotations are one implementation: ROTATE_RIGHT(k) is a left
     * rotation by n - k, which is also how the environment writes it. `left`
     * remembers which spelling arrived, so nothing has to look backwards at a
     * literal it has already stepped over. */
    left = eat(p, "ROTATE_LEFT(");
    if (left || eat(p, "ROTATE_RIGHT(")) {
        if (!eat_int(p, &a) || !eat(p, ")")) {
            return false;
        }
        if (a <= 0 || a >= d->n) {
            return false;
        }
        dyna_rotate_left(d->st, d->n, left ? a : d->n - a);
        return true;
    }
    if (eat(p, "REVERSE(")) {
        if (!dyna_pair(p, d, &a, &b)) {
            return false;
        }
        /* Inclusive of both ends, which is where an off-by-one would hide: it
         * would still answer, and the answer would still look like a letter. */
        for (i = a, j = b; i < j; i++, j--) {
            dyna_swap(d->st, i, j);
        }
        return true;
    }
    return false;
}

static bool dyna_read(const char *text, dyna_task *d)
{
    const char *p = text;

    memset(d, 0, sizeof *d);
    if (!eat(&p, "STATE [")) {
        return false;
    }
    for (;;) {
        if (*p < 'A' || *p > 'Z' || d->n >= DYNA_MAX) {
            return false;
        }
        d->st[d->n++] = *p++;
        if (eat(&p, ", ")) {
            continue;
        }
        if (eat(&p, "]")) {
            break;
        }
        return false;
    }
    if (!eat(&p, " || OPS ")) {
        return false;
    }
    /* ` | ` joins the operations and ` || ` ends them, and the two cannot be
     * confused: the third byte is a space in one and a pipe in the other. */
    for (;;) {
        if (!dyna_op(&p, d)) {
            return false;
        }
        if (!eat(&p, " | ")) {
            break;
        }
    }
    if (!eat(&p, " || QUERY ")) {
        return false;
    }
    if (eat(&p, "position ")) {
        d->by_position = true;
        if (!eat_int(&p, &d->pos) || d->pos >= d->n) {
            return false;
        }
    } else if (eat(&p, "element ")) {
        if (*p < 'A' || *p > 'Z') {
            return false;
        }
        d->name = *p++;
    } else {
        return false;
    }
    return eat(&p, " ->") && *p == '\0';
}

static bool dyna_solve(const char *text, char *out, size_t cap, rng *r)
{
    dyna_task d;
    int       i;

    (void) r;
    (void) cap;
    if (!dyna_read(text, &d)) {
        return false;
    }
    if (d.by_position) {
        out[0] = d.st[d.pos];
        out[1] = '\0';
        return true;
    }
    for (i = 0; i < d.n; i++) {
        if (d.st[i] == d.name) {
            (void) snprintf(out, cap, "%d", i);
            return true;
        }
    }
    return false;
}

/* The chance arm reads the STATE and the QUERY and SKIPS THE OPERATIONS, which
 * is the honest shape of a guess: the state is a permutation of the first n
 * capitals, so a uniform letter out of that alphabet is a uniform element of
 * the arrangement it never computed. One in n either way. */
static bool dyna_guess(const char *text, char *out, size_t cap, rng *r)
{
    const char *p = text;
    const char *q;
    int         n = 0;

    if (!eat(&p, "STATE [")) {
        return false;
    }
    while (*p >= 'A' && *p <= 'Z') {
        n++;
        p++;
        if (!eat(&p, ", ")) {
            break;
        }
    }
    q = strstr(text, " || QUERY ");
    if (n == 0 || q == NULL) {
        return false;
    }
    q += strlen(" || QUERY ");
    if (strncmp(q, "position ", 9) == 0) {
        out[0] = (char) ('A' + rng_below(r, n));
        out[1] = '\0';
        return true;
    }
    (void) snprintf(out, cap, "%ld", rng_below(r, n));
    return true;
}

/* =============================================================================
 * 6. logic — evaluate the circuit, gate by gate, in the order it was written
 *
 * NODE NUMBERING IS THE TOPOLOGICAL ORDER. Every operand of a gate was already
 * named when that gate was written (arcade/logic.c builds it that way), so one
 * left-to-right pass evaluates the whole DAG and no scheduling is needed. That
 * is also why a reader with a pencil can re-derive the reward from a recorded
 * transcript, which is this plate's lesson.
 * ========================================================================== */

#define LOGIC_INPUTS 6
#define LOGIC_GATES  41
#define LOGIC_NODES  (LOGIC_INPUTS + LOGIC_GATES)

/* One place, one bit, and no table: written out so the file can be read
 * against the truth tables in anybody's textbook. NOT ignores `b`. */
static int logic_gate(const char *name, int a, int b)
{
    if (strcmp(name, "AND") == 0) {
        return a & b;
    }
    if (strcmp(name, "OR") == 0) {
        return a | b;
    }
    if (strcmp(name, "XOR") == 0) {
        return a ^ b;
    }
    if (strcmp(name, "NAND") == 0) {
        return 1 - (a & b);
    }
    if (strcmp(name, "NOR") == 0) {
        return 1 - (a | b);
    }
    if (strcmp(name, "NOT") == 0) {
        return 1 - a;
    }
    return -1;
}

/* `x3` or `g12` — the operand form, and the only place this file turns a name
 * back into an index. Inputs occupy 0..ni-1 and gate j is ni + j. */
static bool logic_node(const char **p, int ni, int gates, int *out)
{
    int  id = 0;
    bool gate;

    if (**p == 'x') {
        gate = false;
    } else if (**p == 'g') {
        gate = true;
    } else {
        return false;
    }
    *p += 1;
    if (!eat_int(p, &id)) {
        return false;
    }
    if (gate) {
        if (id >= gates) {
            return false;
        }
        *out = ni + id;
        return true;
    }
    if (id >= ni) {
        return false;
    }
    *out = id;
    return true;
}

static bool logic_solve(const char *text, char *out, size_t cap, rng *r)
{
    unsigned char val[LOGIC_NODES];
    char          name[8];
    const char   *p     = text;
    int           ni    = 0;
    int           gates = 0;
    int           want  = -1;
    int           id;
    int           a;
    int           b;
    int           bit;
    size_t        k;

    (void) r;
    (void) cap;
    memset(val, 0, sizeof val);
    if (!eat(&p, "INPUTS")) {
        return false;
    }
    while (eat(&p, " x")) {
        if (!eat_int(&p, &id) || id != ni || ni >= LOGIC_INPUTS || !eat(&p, "=")) {
            return false;
        }
        if (*p != '0' && *p != '1') {
            return false;
        }
        val[ni++] = (unsigned char) (*p++ - '0');
    }
    if (!eat(&p, " || GATES ")) {
        return false;
    }
    for (;;) {
        if (!eat(&p, "g") || !eat_int(&p, &id) || id != gates || gates >= LOGIC_GATES) {
            return false;
        }
        if (!eat(&p, "=")) {
            return false;
        }
        for (k = 0; k + 1 < sizeof name && *p >= 'A' && *p <= 'Z'; k++) {
            name[k] = *p++;
        }
        name[k] = '\0';
        if (!eat(&p, "(") || !logic_node(&p, ni, gates, &a)) {
            return false;
        }
        b = a;
        if (eat(&p, ",") && !logic_node(&p, ni, gates, &b)) {
            return false;
        }
        if (!eat(&p, ")")) {
            return false;
        }
        bit = logic_gate(name, val[a], val[b]);
        if (bit < 0) {
            return false;
        }
        val[ni + gates] = (unsigned char) bit;
        gates++;
        if (!eat(&p, " | ")) {
            break;
        }
    }
    if (!eat(&p, " || QUERY ") || !logic_node(&p, ni, gates, &want)) {
        return false;
    }
    if (!eat(&p, " ->") || *p != '\0') {
        return false;
    }
    out[0] = (char) ('0' + val[want]);
    out[1] = '\0';
    return true;
}

/* A coin, and it does not even open the text: the answer is one bit whatever
 * the circuit says, so a guess here has nothing to read. */
static bool logic_guess(const char *text, char *out, size_t cap, rng *r)
{
    (void) text;
    (void) cap;
    out[0] = (char) ('0' + rng_below(r, 2));
    out[1] = '\0';
    return true;
}

/* =============================================================================
 * 7. filtro — walk stream A, and never read stream B
 *
 * HALF THE TEXT IS ADVERSARIAL AND SUPPRESSING IT COSTS THIS FILE ONE
 * COMPARISON: `B:` edges are stepped over by the parser and never enter the
 * map. That is the honest note the plate has to carry — this family is hard
 * for an attention mechanism that must learn to ignore a stream, and trivial
 * for a parser that never looks at it, which is why the artifact here is a
 * sweep and no curve pretends otherwise.
 * ========================================================================== */

#define FILTRO_NODES 15
#define FILTRO_NAME  12

typedef struct {
    char name[FILTRO_NODES][FILTRO_NAME];
    int  next[FILTRO_NODES];
    int  n;
} filtro_map;

/* A name is lowercase letters; `find` adds it the first time it is seen, so
 * the map is built in the order the edges arrive and needs no vocabulary. */
static int filtro_find(filtro_map *m, const char **p)
{
    char   word[FILTRO_NAME];
    size_t k = 0;
    int    i;

    while (**p >= 'a' && **p <= 'z' && k + 1 < sizeof word) {
        word[k++] = *(*p)++;
    }
    word[k] = '\0';
    if (k == 0) {
        return -1;
    }
    for (i = 0; i < m->n; i++) {
        if (strcmp(m->name[i], word) == 0) {
            return i;
        }
    }
    if (m->n >= FILTRO_NODES) {
        return -1;
    }
    memcpy(m->name[m->n], word, k + 1);
    m->next[m->n] = -1;
    return m->n++;
}

static bool filtro_read(const char *text, filtro_map *m, int *start, int *hops)
{
    const char *p = text;
    int         from;
    int         to;

    memset(m, 0, sizeof *m);
    if (!eat(&p, "EDGES ")) {
        return false;
    }
    for (;;) {
        bool mine = eat(&p, "A:");

        if (!mine && !eat(&p, "B:")) {
            return false;
        }
        if (mine) {
            from = filtro_find(m, &p);
            if (from < 0 || !eat(&p, "->")) {
                return false;
            }
            to = filtro_find(m, &p);
            if (to < 0) {
                return false;
            }
            m->next[from] = to;
        } else {
            /* Stream B, stepped over whole: the one comparison this costs. */
            while (*p != '\0' && *p != ' ') {
                p++;
            }
        }
        if (!eat(&p, " | ")) {
            break;
        }
    }
    if (!eat(&p, " || QUERY A:")) {
        return false;
    }
    *start = filtro_find(m, &p);
    if (*start < 0 || !eat(&p, " hops=") || !eat_int(&p, hops)) {
        return false;
    }
    return eat(&p, " ->") && *p == '\0';
}

static bool filtro_solve(const char *text, char *out, size_t cap, rng *r)
{
    filtro_map m;
    int        at;
    int        hops;
    int        i;

    (void) r;
    if (!filtro_read(text, &m, &at, &hops)) {
        return false;
    }
    /* The hops are WALKED and not counted modulo n. Every node has exactly one
     * successor, so the closed form would agree — and would be a different
     * program from the one whose agreement is the claim. */
    for (i = 0; i < hops; i++) {
        if (m.next[at] < 0) {
            return false;
        }
        at = m.next[at];
    }
    (void) snprintf(out, cap, "%s", m.name[at]);
    return true;
}

/* A uniform node of stream A: the guess reads the vocabulary in play — it has
 * to say something spellable — and walks nothing. One in num_nodes. */
static bool filtro_guess(const char *text, char *out, size_t cap, rng *r)
{
    filtro_map m;
    int        at;
    int        hops;

    if (!filtro_read(text, &m, &at, &hops)) {
        return false;
    }
    (void) snprintf(out, cap, "%s", m.name[rng_below(r, m.n)]);
    return true;
}

/* =============================================================================
 * 8. inducto — the one honest learner in the wing, and the split is wordle's
 *
 * TWO HALVES, AND ONLY ONE OF THEM LEARNS. The filter is programmed and exact:
 * apply all fifty-two rules to every example input, keep the ones whose
 * outputs match every shot. That is deduction, it is written here, and it is
 * not learning. What IS learned is the BET AMONG THE SURVIVORS — the shots do
 * not always pin the rule down, and when two consistent rules disagree about
 * the query the client has to choose one. It chooses by a sample-average value
 * per rule instance, epsilon-greedy, from reward alone.
 *
 * THE CEILING IS BAYES' AND THE CLAIM MAY NOT EXCEED IT — AND UNIFORM IS NOT
 * IT (the review's correction, and what this comment used to say was false at
 * the only preset the run uses). It said the generator draws uniformly, so
 * uniform among survivors is already optimal. Read task_inducto.py:519 and
 * :432 instead: difficulty 3 picks a COMPLEXITY from {2,3} half and half and
 * only then a rule uniformly INSIDE that pool — and the pools are twenty rules
 * and twelve, the published ten and six each doubled by §2d. So a complexity-3
 * rule arrives with probability 1/24 and a complexity-2 rule with 1/40, five to
 * three still, and the Bayes tie-break is the DRAW-WEIGHTED argmax over the
 * survivors' answers, never the uniform one. (Difficulties 1 and 2 really are
 * uniform — one pool of twenty, and two of twenty mixed evenly — which is how a
 * false sentence survived: it was true everywhere except where it was used.)
 *
 * SO THE CEILING IS MEASURED HERE INSTEAD OF ASSERTED, on the run's own ties,
 * by in_oracles below: what a uniform draw pays, what a plurality of survivors
 * pays, and what the draw-weighted argmax pays. The last is the ceiling and
 * the finale prints all three, so the page can say where the curve sits
 * against it rather than declaring it arrived. Two things are learnable, not
 * one: the POOL — at difficulty 3 the twenty complexity-1 rules are never drawn,
 * they fit a one-shot example list often enough to survive the filter, and
 * they lose, which is why the finale prices them — and the RATIO, that a
 * complexity-3 survivor is the likelier bet. The prior discovers both from
 * reward alone; the oracles below never touch it, and read the revealed answer
 * only to SCORE, which is maze's BFS licence: reporting, never policy.
 * ========================================================================== */

#define IN_VOCAB 10
#define IN_SEQ   12
#define IN_OUT   24 /* 2 x IN_SEQ: no rule doubles twice, so this is exact */
#define IN_SHOTS 6
#define IN_RULES 52

/* The twelve operations behind the fifty-two rules. A rule is one of these or
 * two in order, which is what _THEN_ means in the generator's own names. The
 * twenty-six rows §2d added are new PAIRS of these twelve, not new operations:
 * the inventory grew, the machine did not. */
enum {
    R_NONE = 0,
    R_REVERSE,
    R_ROT,
    R_DROP,
    R_DUP,
    R_EVERY,
    R_ZIP,
    R_SWAP2,
    R_DEDUP,
    R_SORT,
    R_MIRROR,
    R_CAESAR,
    R_CHUNK
};

typedef struct {
    int op;
    int a;
    int b;
} in_op;

typedef struct {
    int   cx;
    in_op f;
    in_op g;
} in_rule;

/* THE RULEBOOK, WRITTEN FROM THE SPECIFICATION AND NOT FROM THE SERVER. The
 * environment holds the same fifty-two and never says which one it drew until
 * the episode is over; this table is the client's own, in the generator's
 * order, and the name beside each row is the name the environment will reveal.
 * Two implementations of one inventory is the whole reason the filter means
 * anything: a rulebook copied off the wire would be a lookup.
 *
 * TWENTY-SIX OF THESE ARE THE DATASET'S AND TWENTY-SIX ARE THIS REPOSITORY'S
 * (CHARTER §2d). The published ten, ten and six come first inside each pool, in
 * task_inducto.py's own order; the rows under them are arcade/inducto.c's
 * additions, which exist so that every output LENGTH in every pool has more
 * than one producer and a shot list cannot identify a rule by counting. The
 * client does not care which is which — it filters all fifty-two and bets among
 * the survivors — but the split is written down because a document that passed
 * the additions off as the dataset's would be lying about provenance. */
/* clang-format off */
static const in_rule RULEBOOK[IN_RULES] = {
    /* complexity 1 — the twenty difficulty 3 never draws, and the run prices them */
    { 1, { R_REVERSE, 0, 0 }, { R_NONE,    0, 0 } }, /* REVERSE                     */
    { 1, { R_ROT,     1, 0 }, { R_NONE,    0, 0 } }, /* ROTATE_LEFT_1               */
    { 1, { R_ROT,     2, 0 }, { R_NONE,    0, 0 } }, /* ROTATE_LEFT_2               */
    { 1, { R_ROT,    -1, 0 }, { R_NONE,    0, 0 } }, /* ROTATE_RIGHT_1              */
    { 1, { R_ROT,    -2, 0 }, { R_NONE,    0, 0 } }, /* ROTATE_RIGHT_2              */
    { 1, { R_DROP,    1, 0 }, { R_NONE,    0, 0 } }, /* DROP_FIRST_1                */
    { 1, { R_DROP,    2, 0 }, { R_NONE,    0, 0 } }, /* DROP_FIRST_2                */
    { 1, { R_DROP,    0, 1 }, { R_NONE,    0, 0 } }, /* DROP_LAST_1                 */
    { 1, { R_DROP,    0, 2 }, { R_NONE,    0, 0 } }, /* DROP_LAST_2                 */
    { 1, { R_DUP,     0, 0 }, { R_NONE,    0, 0 } }, /* DUPLICATE_EACH              */
    { 1, { R_ROT,     3, 0 }, { R_NONE,    0, 0 } }, /* ROTATE_LEFT_3               */
    { 1, { R_ROT,    -3, 0 }, { R_NONE,    0, 0 } }, /* ROTATE_RIGHT_3              */
    { 1, { R_DROP,    1, 0 }, { R_ROT,     1, 0 } }, /* DROP_FIRST_1_THEN_ROTATE_LEFT_1  */
    { 1, { R_DROP,    0, 1 }, { R_ROT,     1, 0 } }, /* DROP_LAST_1_THEN_ROTATE_LEFT_1   */
    { 1, { R_DROP,    1, 0 }, { R_DROP,    0, 1 } }, /* DROP_FIRST_1_THEN_DROP_LAST_1    */
    { 1, { R_DROP,    2, 0 }, { R_ROT,     1, 0 } }, /* DROP_FIRST_2_THEN_ROTATE_LEFT_1  */
    { 1, { R_DROP,    0, 2 }, { R_ROT,     1, 0 } }, /* DROP_LAST_2_THEN_ROTATE_LEFT_1   */
    { 1, { R_DUP,     0, 0 }, { R_REVERSE, 0, 0 } }, /* DUPLICATE_EACH_THEN_REVERSE      */
    { 1, { R_DUP,     0, 0 }, { R_ROT,     1, 0 } }, /* DUPLICATE_EACH_THEN_ROTATE_LEFT_1 */
    { 1, { R_DUP,     0, 0 }, { R_ROT,    -1, 0 } }, /* DUPLICATE_EACH_THEN_ROTATE_RIGHT_1 */
    /* complexity 2                                                                 */
    { 2, { R_EVERY,   2, 0 }, { R_NONE,    0, 0 } }, /* EVERY_2_FROM_0              */
    { 2, { R_EVERY,   2, 1 }, { R_NONE,    0, 0 } }, /* EVERY_2_FROM_1              */
    { 2, { R_EVERY,   3, 0 }, { R_NONE,    0, 0 } }, /* EVERY_3_FROM_0              */
    { 2, { R_ZIP,     0, 0 }, { R_NONE,    0, 0 } }, /* INTERLEAVE_HALVES           */
    { 2, { R_SWAP2,   0, 0 }, { R_NONE,    0, 0 } }, /* SWAP_PAIRS                  */
    { 2, { R_DEDUP,   0, 0 }, { R_NONE,    0, 0 } }, /* REMOVE_CONSECUTIVE_DUPS     */
    { 2, { R_SORT,    0, 0 }, { R_NONE,    0, 0 } }, /* SORT                        */
    { 2, { R_MIRROR,  0, 0 }, { R_NONE,    0, 0 } }, /* MIRROR                      */
    { 2, { R_CAESAR,  1, 0 }, { R_NONE,    0, 0 } }, /* CAESAR_SHIFT_1              */
    { 2, { R_CAESAR,  2, 0 }, { R_NONE,    0, 0 } }, /* CAESAR_SHIFT_2              */
    { 2, { R_SORT,    0, 0 }, { R_REVERSE, 0, 0 } }, /* SORT_THEN_REVERSE           */
    { 2, { R_ZIP,     0, 0 }, { R_REVERSE, 0, 0 } }, /* INTERLEAVE_HALVES_THEN_REVERSE   */
    { 2, { R_EVERY,   2, 0 }, { R_REVERSE, 0, 0 } }, /* EVERY_2_FROM_0_THEN_REVERSE      */
    { 2, { R_EVERY,   2, 0 }, { R_CAESAR,  1, 0 } }, /* EVERY_2_FROM_0_THEN_CAESAR_SHIFT_1 */
    { 2, { R_EVERY,   2, 1 }, { R_REVERSE, 0, 0 } }, /* EVERY_2_FROM_1_THEN_REVERSE      */
    { 2, { R_EVERY,   2, 1 }, { R_CAESAR,  1, 0 } }, /* EVERY_2_FROM_1_THEN_CAESAR_SHIFT_1 */
    { 2, { R_EVERY,   3, 0 }, { R_REVERSE, 0, 0 } }, /* EVERY_3_FROM_0_THEN_REVERSE      */
    { 2, { R_EVERY,   3, 0 }, { R_CAESAR,  1, 0 } }, /* EVERY_3_FROM_0_THEN_CAESAR_SHIFT_1 */
    { 2, { R_DEDUP,   0, 0 }, { R_REVERSE, 0, 0 } }, /* REMOVE_CONSECUTIVE_DUPS_THEN_REVERSE */
    { 2, { R_REVERSE, 0, 0 }, { R_MIRROR,  0, 0 } }, /* REVERSE_THEN_MIRROR         */
    /* complexity 3 — the published six, then six more                              */
    { 3, { R_CHUNK,   2, 0 }, { R_NONE,    0, 0 } }, /* REVERSE_CHUNKS_2            */
    { 3, { R_CHUNK,   3, 0 }, { R_NONE,    0, 0 } }, /* REVERSE_CHUNKS_3            */
    { 3, { R_REVERSE, 0, 0 }, { R_ROT,     1, 0 } }, /* REVERSE_THEN_ROTATE_LEFT_1  */
    { 3, { R_SWAP2,   0, 0 }, { R_REVERSE, 0, 0 } }, /* SWAP_PAIRS_THEN_REVERSE     */
    { 3, { R_DROP,    1, 0 }, { R_REVERSE, 0, 0 } }, /* DROP_FIRST_1_THEN_REVERSE   */
    { 3, { R_CAESAR,  1, 0 }, { R_REVERSE, 0, 0 } }, /* CAESAR_SHIFT_1_THEN_REVERSE */
    { 3, { R_CHUNK,   4, 0 }, { R_NONE,    0, 0 } }, /* REVERSE_CHUNKS_4            */
    { 3, { R_CHUNK,   3, 0 }, { R_CAESAR,  1, 0 } }, /* REVERSE_CHUNKS_3_THEN_CAESAR_SHIFT_1 */
    { 3, { R_SWAP2,   0, 0 }, { R_CAESAR,  1, 0 } }, /* SWAP_PAIRS_THEN_CAESAR_SHIFT_1   */
    { 3, { R_SORT,    0, 0 }, { R_ROT,     1, 0 } }, /* SORT_THEN_ROTATE_LEFT_1     */
    { 3, { R_DROP,    0, 1 }, { R_REVERSE, 0, 0 } }, /* DROP_LAST_1_THEN_REVERSE    */
    { 3, { R_DROP,    1, 0 }, { R_SWAP2,   0, 0 } }  /* DROP_FIRST_1_THEN_SWAP_PAIRS */
};
/* clang-format on */

typedef struct {
    char in[IN_SHOTS][IN_SEQ];
    int  in_n[IN_SHOTS];
    char out[IN_SHOTS][IN_OUT];
    int  out_n[IN_SHOTS];
    int  shots;
    char query[IN_SEQ];
    int  query_n;
} in_task;

/* Every operation, one switch, `out` sized IN_OUT by every caller. The short
 * cases are where two implementations of this family drift: a rotation whose
 * argument exceeds the length, a drop that empties a sequence, an odd tail
 * under SWAP_PAIRS. Each is written the way the specification's slice is. */
static int in_op_apply(const in_op *op, const char *seq, int n, char *out)
{
    int m = 0;
    int i;

    switch (op->op) {
    case R_REVERSE:
        for (i = n - 1; i >= 0; i--) {
            out[m++] = seq[i];
        }
        break;
    case R_ROT: {
        int k = (n > 0) ? ((op->a % n) + n) % n : 0;

        for (i = 0; i < n; i++) {
            out[m++] = seq[(i + k) % n];
        }
        break;
    }
    case R_DROP:
        for (i = op->a; i < n - op->b; i++) {
            out[m++] = seq[i];
        }
        break;
    case R_DUP:
        for (i = 0; i < n && m + 2 <= IN_OUT; i++) {
            out[m++] = seq[i];
            out[m++] = seq[i];
        }
        break;
    case R_EVERY:
        for (i = op->b; i < n; i += op->a) {
            out[m++] = seq[i];
        }
        break;
    case R_ZIP: {
        int mid = n / 2;

        for (i = 0; i < n - mid; i++) {
            if (i < mid) {
                out[m++] = seq[i];
            }
            out[m++] = seq[mid + i];
        }
        break;
    }
    case R_SWAP2:
        for (i = 0; i + 1 < n; i += 2) {
            out[m++] = seq[i + 1];
            out[m++] = seq[i];
        }
        if (n % 2 == 1) {
            out[m++] = seq[n - 1];
        }
        break;
    case R_DEDUP:
        for (i = 0; i < n; i++) {
            if (m == 0 || seq[i] != out[m - 1]) {
                out[m++] = seq[i];
            }
        }
        break;
    case R_SORT:
        for (i = 0; i < n; i++) {
            char c = seq[i];
            int  j = m;

            while (j > 0 && out[j - 1] > c) {
                out[j] = out[j - 1];
                j--;
            }
            out[j] = c;
            m++;
        }
        break;
    case R_MIRROR:
        for (i = 0; i < n && m < IN_OUT; i++) {
            out[m++] = seq[i];
        }
        for (i = n - 1; i >= 0 && m < IN_OUT; i--) {
            out[m++] = seq[i];
        }
        break;
    case R_CAESAR:
        for (i = 0; i < n; i++) {
            out[m++] = (char) ('A' + (seq[i] - 'A' + op->a) % IN_VOCAB);
        }
        break;
    case R_CHUNK:
        for (i = 0; i < n; i += op->a) {
            int end = (i + op->a < n) ? i + op->a : n;
            int j;

            for (j = end - 1; j >= i; j--) {
                out[m++] = seq[j];
            }
        }
        break;
    default:
        memcpy(out, seq, (size_t) n);
        m = n;
        break;
    }
    return m;
}

/* Second half applied to the first half's output: getting that order backwards
 * is the one mistake this inventory can hide from its own examples. */
static int in_apply(const in_rule *r, const char *seq, int n, char *out)
{
    char mid[IN_OUT];
    int  m = in_op_apply(&r->f, seq, n, mid);

    if (r->g.op == R_NONE) {
        memcpy(out, mid, (size_t) m);
        return m;
    }
    return in_op_apply(&r->g, mid, m, out);
}

/* `[A B C]` — bracketed and space-joined, both sides of every example. */
static bool in_seq(const char **p, char *out, int cap, int *n)
{
    int m = 0;

    if (!eat(p, "[")) {
        return false;
    }
    while (**p >= 'A' && **p <= 'J') {
        if (m >= cap) {
            return false;
        }
        out[m++] = *(*p)++;
        if (**p == ' ') {
            *p += 1;
        }
    }
    *n = m;
    return eat(p, "]");
}

static bool in_read(const char *text, in_task *k)
{
    const char *p = text;

    memset(k, 0, sizeof *k);
    while (p[0] == 'E' && p[1] == 'x' && p[2] >= '1' && p[2] <= '9') {
        if (k->shots >= IN_SHOTS) {
            return false;
        }
        p += 3;
        if (!eat(&p, ": ") || !in_seq(&p, k->in[k->shots], IN_SEQ, &k->in_n[k->shots])) {
            return false;
        }
        if (!eat(&p, " -> ")) {
            return false;
        }
        if (!in_seq(&p, k->out[k->shots], IN_OUT, &k->out_n[k->shots])) {
            return false;
        }
        k->shots += 1;
        if (!eat(&p, " | ")) {
            return false;
        }
    }
    if (!eat(&p, "Query: ") || !in_seq(&p, k->query, IN_SEQ, &k->query_n)) {
        return false;
    }
    return eat(&p, " ->") && *p == '\0';
}

/* THE PROGRAMMED HALF. Exact, not heuristic: a rule survives only if it
 * reproduces every shown output byte for byte. The true rule always survives,
 * so the list is never empty and the bet below always has something to bet on. */
static int in_filter(const in_task *k, int *keep)
{
    char got[IN_OUT];
    int  n = 0;
    int  i;
    int  e;

    for (i = 0; i < IN_RULES; i++) {
        bool fits = true;

        for (e = 0; e < k->shots && fits; e++) {
            int m = in_apply(&RULEBOOK[i], k->in[e], k->in_n[e], got);

            fits = (m == k->out_n[e]) && memcmp(got, k->out[e], (size_t) m) == 0;
        }
        if (fits) {
            keep[n++] = i;
        }
    }
    return n;
}

/* Do the survivors agree about the QUERY? When they do, the task was pinned
 * down by its shots and any consistent rule scores; when they do not, the
 * client is choosing between answers and the prior is what it chooses with.
 * This is counted, not assumed — the finale reports the share. */
static bool in_ambiguous(const in_task *k, const int *keep, int n)
{
    char first[IN_OUT];
    char other[IN_OUT];
    int  a = in_apply(&RULEBOOK[keep[0]], k->query, k->query_n, first);
    int  i;

    for (i = 1; i < n; i++) {
        int b = in_apply(&RULEBOOK[keep[i]], k->query, k->query_n, other);

        if (b != a || memcmp(first, other, (size_t) a) != 0) {
            return true;
        }
    }
    return false;
}

/* THE LEARNED HALF, AND IT IS TWELVE LINES. Epsilon-greedy over sample-average
 * values, restricted to the survivors: explore uniformly among them, otherwise
 * take the best-priced with ties broken uniformly — because a table of zeros
 * ties everywhere, and a first-index tie-break would make the opening bet of
 * every task the same rule. */
static int in_bet(const int *keep, int n, const double *value, double eps, rng *r)
{
    double best = 0.0;
    long   ties = 0;
    int    pick = keep[0];
    int    i;

    if (rng_unit(r) < eps) {
        return keep[rng_below(r, n)];
    }
    for (i = 0; i < n; i++) {
        double v = value[keep[i]];

        if (i == 0 || v > best) {
            best = v;
            ties = 1;
            pick = keep[i];
        } else if (v == best) {
            ties += 1;
            if (rng_below(r, ties) == 0) {
                pick = keep[i];
            }
        }
    }
    return pick;
}

static void in_write(const in_rule *rule, const in_task *k, char *out, size_t cap)
{
    char   got[IN_OUT];
    int    m = in_apply(rule, k->query, k->query_n, got);
    size_t n = 0;
    int    i;

    for (i = 0; i < m && n + 2 < cap; i++) {
        if (i > 0) {
            out[n++] = ' ';
        }
        out[n++] = got[i];
    }
    out[n] = '\0';
}

/* THE THREE ORACLES, AND WHY THEY ARE EXPECTATIONS AND NOT DRAWS. Each tie is
 * scored three ways against the answer the environment revealed: a uniform
 * draw among survivors (the policy epsilon 1.00 runs, so the first bucket is
 * its sample), a plurality of survivors, and the argmax of the generator's own
 * draw mass — complexity 3 weighs 5, complexity 2 weighs 3, complexity 1
 * weighs 0 because difficulty 3 never draws it. Those three integers are
 * 120 x 1/24, 120 x 1/40 and zero: the whole non-uniformity, in whole numbers,
 * so no float ever decides an argmax. §2d doubled both pools in proportion —
 * twelve and twenty where the .py has six and ten — so the ratio these weights
 * encode is the published one still, five to three, and this table did not
 * have to move when the book did. Where the argmax itself ties, the credit
 * is the fraction of the tied answers that were right — the exact expectation
 * of breaking it by coin, which keeps this measurement out of the run's random
 * stream entirely, so the curve is the same curve it was before it was made. */
static const int IN_MASS3[4] = { 0, 0, 3, 5 };

typedef struct {
    long   ties;
    double uniform;
    double plurality;
    double weighted;
} in_oracles;

static void in_oracle_add(const in_task *k, const int *keep, int n, const char *truth,
                          in_oracles *o)
{
    char ans[IN_RULES][ANS_MAX];
    int  best_m = -1, best_c = -1;
    int  m_all = 0, m_hit = 0, c_all = 0, c_hit = 0;
    int  drawn = 0;
    int  i, j;

    for (i = 0; i < n; i++) {
        in_write(&RULEBOOK[keep[i]], k, ans[i], sizeof ans[i]);
    }
    for (i = 0; i < n; i++) {
        bool head = true;
        bool right;
        int  gm = 0;
        int  gc = 0;

        for (j = 0; j < i; j++) {
            head = head && strcmp(ans[i], ans[j]) != 0;
        }
        if (!head) {
            continue;
        }
        for (j = i; j < n; j++) {
            if (strcmp(ans[i], ans[j]) == 0) {
                gm += IN_MASS3[RULEBOOK[keep[j]].cx];
                gc += 1;
            }
        }
        right = strcmp(ans[i], truth) == 0;
        drawn += right ? gc : 0;
        if (gm > best_m) {
            best_m = gm;
            m_all = m_hit = 0;
        }
        if (gm == best_m) {
            m_all += 1;
            m_hit += right ? 1 : 0;
        }
        if (gc > best_c) {
            best_c = gc;
            c_all = c_hit = 0;
        }
        if (gc == best_c) {
            c_all += 1;
            c_hit += right ? 1 : 0;
        }
    }
    o->ties += 1;
    o->uniform += (double) drawn / (double) n;
    o->plurality += (double) c_hit / (double) c_all;
    o->weighted += (double) m_hit / (double) m_all;
}

/* THE CURVE COUNTS TIES, AND THE MEASUREMENT IS WHY. This was written here as
 * a deviation from CHARTER §3c and the review put it where a pre-registration
 * belongs: §3c now specifies the run below, ties and 60,000 tasks and all, and
 * records what it used to specify. The charter first
 * pre-registered ten buckets of 600 tasks with the exact-match rate on all of
 * them, and the first run of it disproved its own claim: at difficulty 3 the
 * programmed filter leaves exactly ONE consistent rule on 90% of tasks and a
 * set that agrees about the query on 97% (measured over 6,000 fresh tasks
 * after §2d doubled the book; it was 85 and 98 over the published twenty-six),
 * so the overall rate sat near 99% in every bucket — a flat line, correctly,
 * because almost nothing there was ever a choice. Plotting that as a learning curve
 * would be the exact dishonesty §3 refuses, so the curve plots the decisions
 * that ARE decisions: the tasks where consistent rules disagreed about the
 * query, which is where the bet is the only thing that answers. Ten buckets of
 * those. It is also the charter's own sentence taken literally — "rises from
 * its uniform-tie-break first bucket" is a statement about tie-breaks, and on
 * the overall column the first bucket is not a tie-break at all.
 *
 * 60,000 TASKS AND NOT 6,000, for the same reason: ties are 3.0% of tasks
 * (1.9% before §2d — the twins the book grew are tie-generators by design, and
 * the rate was re-measured rather than assumed), so the old count yields about
 * 180 of them, eighteen to a bucket, which is noise wearing a chart. Sixty
 * thousand yields about 1,890 — 189 a bucket, and a bucket that size still
 * swings ten points, which the plate's caption says out loud rather than
 * leaving to the eye — and costs 120,000 round trips and a second and a half,
 * well under the twelve seconds §4 caps a plate at.
 *
 * Difficulty 3 throughout, which the charter chose and the measurement
 * confirms: shots 1-3, and eleven of every twelve ties come from the one-shot
 * draws (91.7% over 6,000 tasks; a two-shot prompt ties on 0.6% of draws and a
 * three-shot one on 0.1%).
 * THE FIRST BUCKET IS THE CONTROL: epsilon starts at 1.00, so those ties are
 * broken uniformly and no second run has to be invented to compare against. */
#define TIE_MAX 32768

static bool run_inducto(session *s, const family *f, long tasks, int64_t base)
{
    /* One byte per tie, static because 32 KB is not a stack. --tasks caps at a
     * million and ties run under 2% of tasks, so the array holds every tie a
     * legal run can produce with two thirds to spare; the curve plots what it
     * holds and the finale counts them all, so an overflow would shrink the
     * chart rather than misreport it. */
    static unsigned char tie[TIE_MAX];
    double     value[IN_RULES];
    long       count[IN_RULES];
    in_oracles oracle;
    curve      cv;
    rng        r;
    char       tail[64];
    long       ties     = 0;
    long       plotted  = 0;
    long       answered = 0;
    long       cx1_bets = 0;
    double     cx1_paid = 0.0;
    long       t;
    int        i;

    (void) f;
    memset(value, 0, sizeof value);
    memset(count, 0, sizeof count);
    memset(&oracle, 0, sizeof oracle);
    r.s = (uint64_t) base;

    printf("run       %ld tasks " DOT " seed %ld " DOT " difficulty 3 " DOT
           " eps 1.00->0.05 " DOT " %d sample averages\n\n",
           tasks, (long) base, IN_RULES);
    if (!run_demo(s, base)) {
        return false;
    }
    printf("\n");

    for (t = 0; t < tasks; t++) {
        char           text[TEXT_MAX];
        char           ans[ANS_MAX];
        const oe_json *obs;
        in_task        k;
        outcome        out;
        int            keep[IN_RULES];
        int            n;
        int            bet;
        bool           tied;

        obs = sess_reset(s, base + t, 3);
        if (obs == NULL) {
            return false;
        }
        take_text(text, sizeof text, obs);
        if (!in_read(text, &k)) {
            sess_fail(s, "the task did not parse as inducto's grammar");
            return false;
        }
        n = in_filter(&k, keep);
        if (n == 0) {
            /* The true rule is always in the inventory and always consistent,
             * so an empty list means this client's rulebook has drifted from
             * the server's — a defect, and it stops the run rather than
             * quietly answering nothing for the rest of it. */
            sess_fail(s, "no rule in the client's 52 fits the examples shown");
            return false;
        }
        tied = in_ambiguous(&k, keep, n);
        bet  = in_bet(keep, n, value, eps_at(t, tasks, 1.00, 0.05), &r);
        in_write(&RULEBOOK[bet], &k, ans, sizeof ans);
        obs = sess_answer(s, ans, &out);
        if (obs == NULL) {
            return false;
        }
        /* The sample average is updated on EVERY task, tie or not, because a
         * rule that was right on an unambiguous one is evidence about that
         * rule. Only the CHOICE is plotted, and only where there was one. */
        count[bet] += 1;
        value[bet] += (out.reward - value[bet]) / (double) count[bet];
        answered += (out.reward > 0.5) ? 1 : 0;
        if (RULEBOOK[bet].cx == 1) {
            cx1_bets += 1;
            cx1_paid += out.reward;
        }
        if (tied) {
            ties += 1;
            /* The reveal, read for scoring only: `answer` is "" until done and
             * this step is the done one. The memory rule (§2) is why it is used
             * here and not stored — the next reset frees it. */
            in_oracle_add(&k, keep, n, oe_obj_get_str(obs, "answer", ""), &oracle);
            if (plotted < TIE_MAX) {
                tie[plotted++] = (out.reward > 0.5) ? 1 : 0;
            }
        }
    }

    if (plotted < BUCKETS) {
        sess_fail(s, "too few ties to draw ten buckets: raise --tasks");
        return false;
    }
    curve_begin(&cv, plotted);
    for (i = 0; i < (int) plotted; i++) {
        curve_add(&cv, i, tie[i] ? 100.0 : 0.0);
    }
    curve_print(&cv, "ties");

    (void) snprintf(tail, sizeof tail, " " DOT " answered %ld/%ld", answered, tasks);
    finale(s, tasks, tail);
    /* THE PRICE IS POOLED AND CARRIES ITS SAMPLE SIZE. Averaging the ten
     * complexity-1 values would average untouched zeros with measured ones and
     * report a price for rules nothing ever bet on; this is what those bets
     * actually paid, over how many of them there were. */
    printf("%ld ties " DOT " %.1f%% of tasks (consistent rules disagreed on the "
           "query) " DOT " first bucket %.1f%% " DOT " last %.1f%% " DOT
           " complexity-1 rules priced at %.2f over %ld bets\n",
           ties, 100.0 * (double) ties / (double) tasks, bucket_avg(&cv, 0),
           curve_final(&cv), (cx1_bets > 0) ? cx1_paid / (double) cx1_bets : 0.0,
           cx1_bets);
    /* THE CEILING, ON THE SAME TIES, so the page compares the run against a
     * measurement instead of against a sentence. Uniform is the epsilon-1.00
     * control the first bucket samples; draw-weighted is Bayes and is the only
     * one of the three that may be called a ceiling. */
    printf("tie oracles " DOT " uniform draw %.1f%% " DOT " plurality %.1f%% " DOT
           " draw-weighted %.1f%%, the Bayes ceiling (difficulty 3 mixes a "
           "12-rule and a 20-rule pool half and half, so a complexity-3 survivor "
           "is 5/3 the bet a complexity-2 one is)\n",
           100.0 * oracle.uniform / (double) oracle.ties,
           100.0 * oracle.plurality / (double) oracle.ties,
           100.0 * oracle.weighted / (double) oracle.ties);
    return true;
}

/* =============================================================================
 * 9. main — four rows, one clock, one refusal
 * ========================================================================== */

/* clang-format off */
static const family FAMILIES[] = {
    { "dyna", "DynaEnvironment",
      "programmed replay, a seeded chance arm, presets 1-3 swept, three queries a task",
      "nothing " DASH " the replay is programmed: parse the text, apply the ops, answer",
      "dress computation as learning; the chance arm beside it is what guessing pays",
      1500,
      { "state 5-7, ops 20-30", "state 8-12, ops 25-40", "state 13-20, ops 40-60" },
      "query",
      dyna_solve, dyna_guess, run_sweep },

    { "inducto", "InductoEnvironment",
      "programmed consistency filter, sample-average prior over 52 rules",
      "which consistent rule to bet on when the shots leave a tie, from reward alone",
      "see the rule name before done, or meet a rule outside the generator's 52",
      60000,
      { "1 shot", "2 shots", "3 shots" },   /* unused: inducto sweeps nothing */
      "task",
      NULL, NULL, run_inducto },

    { "logic", "LogicEnvironment",
      "programmed evaluation, a coin arm, cone depth and XOR density swept",
      "nothing " DASH " the evaluation is programmed, gate by gate in definition order",
      "dress computation as learning; the coin beside it is what chance pays",
      1500,
      { "inputs 3-4, cone 4-6, depth 2-3, xor .10",
        "inputs 4-5, cone 7-10, depth 3-5, xor .30",
        "inputs 5-6, cone 12-16, depth 5-8, xor .50" },
      "task",
      logic_solve, logic_guess, run_sweep },

    { "filtro", "FiltroEnvironment",
      "programmed walk of the queried stream, a uniform-node arm, hops 1..n-1 swept",
      "nothing " DASH " the walk is programmed and reads only A: edges",
      "dress computation as learning; suppressing B: costs a parser nothing, and says so",
      1500,
      { "nodes 5-8, hops 1..n-1, alternating",
        "nodes 8-12, hops 1..n-1, alternating/random",
        "nodes 10-15, hops 1..n-1, random/blocked" },
      "task",
      filtro_solve, filtro_guess, run_sweep }
};
/* clang-format on */

#define FAMILY_COUNT ((int) (sizeof FAMILIES / sizeof FAMILIES[0]))

static void usage(FILE *out)
{
    int i;

    fprintf(out,
            "synthlab - four task servers, parsed and answered over a real WebSocket.\n\n"
            "usage: synthlab <task> [URL] [--tasks N] [--seed N]\n\n"
            "  URL        http://host:port of that task's server.\n"
            "             Default http://127.0.0.1:8000. No TLS here.\n"
            "  --tasks N  30..1000000. Default is the recorded run. The three\n"
            "             swept families divide it over the presets.\n"
            "  --seed N   the chance arm's generator, and the first seed the\n"
            "             environment is reset with. Default 7.\n\ntasks:\n");
    for (i = 0; i < FAMILY_COUNT; i++) {
        fprintf(out, "  %-9s %s (%ld tasks)\n", FAMILIES[i].task, FAMILIES[i].how,
                FAMILIES[i].tasks);
    }
    fprintf(out, "\nIt links no environment. Start the server first and point this at\n"
                 "it; a server that says it is something else exits %d.\n",
            EXIT_USAGE);
}

static const char *value_of(int argc, char **argv, int *i)
{
    if (*i + 1 >= argc) {
        return NULL;
    }
    *i += 1;
    return argv[*i];
}

/* `atoi` cannot tell 0 from a parse failure and is banned repository-wide. */
static bool parse_count(const char *text, int64_t lo, int64_t hi, int64_t *out)
{
    int64_t v = 0;
    size_t  i;

    if (text == NULL || text[0] == '\0') {
        return false;
    }
    for (i = 0; text[i] != '\0'; i++) {
        if (text[i] < '0' || text[i] > '9' || v > (INT64_MAX - 9) / 10) {
            return false;
        }
        v = v * 10 + (text[i] - '0');
    }
    if (v < lo || v > hi) {
        return false;
    }
    *out = v;
    return true;
}

int main(int argc, char **argv)
{
    const char    *url   = "http://127.0.0.1:8000";
    const family  *f     = NULL;
    oe_client     *c     = NULL;
    const oe_json *meta  = NULL;
    int64_t        tasks = 0;
    int64_t        seed  = 7;
    session        s;
    int            i;
    oe_err         e;

    memset(&s, 0, sizeof s);
    if (argc < 2) {
        usage(stderr);
        return EXIT_USAGE;
    }
    for (i = 0; i < FAMILY_COUNT; i++) {
        if (strcmp(argv[1], FAMILIES[i].task) == 0) {
            f = &FAMILIES[i];
        }
    }
    if (f == NULL) {
        if (strcmp(argv[1], "--help") != 0) {
            fprintf(stderr, "synthlab: no task called %s\n", argv[1]);
        }
        usage(strcmp(argv[1], "--help") == 0 ? stdout : stderr);
        return (strcmp(argv[1], "--help") == 0) ? EXIT_OK : EXIT_USAGE;
    }
    tasks = f->tasks;

    for (i = 2; i < argc; i++) {
        const char *a = argv[i];

        if (strcmp(a, "--tasks") == 0) {
            if (!parse_count(value_of(argc, argv, &i), 30, 1000000, &tasks)) {
                fprintf(stderr, "synthlab: --tasks needs 30..1000000\n");
                return EXIT_USAGE;
            }
        } else if (strcmp(a, "--seed") == 0) {
            if (!parse_count(value_of(argc, argv, &i), 0, INT64_MAX / 2, &seed)) {
                fprintf(stderr, "synthlab: --seed needs a non-negative number\n");
                return EXIT_USAGE;
            }
        } else if (strcmp(a, "--help") == 0) {
            usage(stdout);
            return EXIT_OK;
        } else if (a[0] == '-') {
            fprintf(stderr, "synthlab: unknown flag %s\n", a);
            return EXIT_USAGE;
        } else {
            url = a;
        }
    }
    /* A swept run answers tasks/3 per preset, and the count it PRINTS is that
     * number times three: `--tasks 100` runs 99 of them and says 99. */
    if (f->run == run_sweep) {
        tasks = (tasks / 3) * 3;
    }

    switch (oe_client_url_verdict(url)) {
    case OE_URL_NO_TLS:
        fprintf(stderr, "synthlab: no TLS here. Put a local reverse proxy in front of\n"
                        "          the server and point this at it.\n");
        return EXIT_USAGE;
    case OE_URL_MALFORMED:
        fprintf(stderr, "synthlab: cannot read that URL\n");
        return EXIT_USAGE;
    case OE_URL_OK:
        break;
    }

    e = oe_client_wait_healthy(url, HEALTH_PROBE_MS);
    if (e != OE_OK) {
        fprintf(stderr,
                "synthlab: waiting for %s " DASH " start %s first if it is not running\n",
                url, f->task);
        e = oe_client_wait_healthy(url, HEALTH_WAIT_MS);
    }
    if (e != OE_OK) {
        fprintf(stderr, "synthlab: %s never became healthy (%s). Start %s first.\n", url,
                oe_err_name(e), f->task);
        return EXIT_FAIL;
    }
    e = oe_client_open(url, NULL, &c);
    if (e != OE_OK) {
        fprintf(stderr, "synthlab: cannot open %s (%s)\n", url, oe_err_name(e));
        return EXIT_FAIL;
    }
    s.c = c;

    /* ASK WHAT IT IS BEFORE GRADING IT. A client pointed at the wrong port
     * would fail to parse the first task and report it as a grammar defect. */
    e = oe_client_get(c, "/metadata", &meta);
    if (e != OE_OK) {
        fprintf(stderr, "synthlab: GET /metadata failed (%s)\n", oe_err_name(e));
        oe_client_close(c);
        return EXIT_FAIL;
    }
    if (strcmp(oe_obj_get_str(meta, "name", ""), f->env_name) != 0) {
        fprintf(stderr, "synthlab: %s says it is %s; this answers %s.\n", url,
                oe_obj_get_str(meta, "name", "(unnamed)"), f->env_name);
        oe_client_close(c);
        return EXIT_USAGE;
    }

    printf("synthlab %s " DASH " %s\n", f->task, f->how);
    printf("%-10s%s\n", "learns", f->learns);
    printf("%-10s%s\n", "does not", f->does_not);
    printf("%-10s%s " DASH " %s\n", "server", url, f->env_name);

    /* The clock runs over the whole conversation, the demo's thousand resets
     * included; the steps/s it reports counts STEP calls only, which is §3's
     * rule and the reason a one-step episode's rate reads low against a game's. */
    s.t0 = now_s();
    if (!f->run(&s, f, (long) tasks, seed)) {
        fprintf(stderr, "\nsynthlab: the run stopped after %ld steps: %s\n", s.steps,
                s.fault);
        oe_client_close(c);
        return EXIT_FAIL;
    }

    oe_client_close(c);
    return EXIT_OK;
}
