/* ARCADE — built ON the OpenEnv protocol, not part of the teaching core.
 * envs/ is the other side of this boundary: corpus-coupled oracles that may
 * not change, because tests diff their bytes against recordings. Delete this
 * directory and no corpus case, oracle verdict or generated ledger in this
 * repository changes: the one oracle that names a file here skips without it.
 * These are ordinary downstream environments, written with the same public
 * API any stranger gets: <openenv/openenv.h>, oe_main, and nothing else. */

/* train.c — five learners, one socket. Not protocol; see docs/TOUR.md.
 *
 * It opens a WebSocket to an arcade server and plays until the numbers go up.
 * It links no environment and includes no environment's header: every feature
 * it uses was read out of an observation that arrived over the wire, which is
 * why one binary trains five games and would train a sixth written in Python.
 *
 * READ IT IN FOUR PIECES: a clock and an ASCII curve (1-2), the two calls every
 * learner makes and the Q-learning loop three of them share (3), the five
 * policies (4-8), and main (9) — argument parsing, one GET /metadata so the
 * trainer never grades the wrong game, and a table of five rows. Nothing here
 * is clever. The interesting part is that the learner and the game share
 * nothing but JSON.
 *
 *     build/rel/bin/train bandit http://127.0.0.1:8801
 */

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE 1
#endif

#include <openenv/openenv.h>

/* The one arcade header an arcade file may include. A dictionary is public
 * vocabulary — the player knows the words, the secret is the answer — so the
 * env and the trainer read the same list without either linking the other. */
#include "words.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>   /* isatty, and nothing else: see the tick, section 3 */

#define EXIT_OK    0
#define EXIT_FAIL  1   /* the socket, the server, the protocol           */
#define EXIT_USAGE 2   /* your flags, or the wrong game on the other end */

/* A server that never says `done` must not hang a training run. Nothing in
 * arcade/ comes near this; it is a guard, not a policy. */
#define EPISODE_STEP_CAP 20000

/* HOW LONG TO WAIT FOR A SERVER, IN TWO PARTS, and the split is the point.
 * Connection-refused on loopback is instant, so a server that is up answers
 * inside the first window and nothing is printed. A server that is NOT up is
 * the likeliest mistake anybody makes with this program — the flow starts by
 * backgrounding one — and the library's own default is thirty silent seconds,
 * which reads as a hang. So: probe briefly, say what is being waited for, then
 * give up soon enough that a reader is still watching. */
#define HEALTH_PROBE_MS 250
#define HEALTH_WAIT_MS  5000

/* Two characters in this file are not ASCII: the em dash and the middle dot
 * that separate fields in the header and the finale. They are the house
 * separators (site/BRIEF.md), this transcript is quoted verbatim on the site,
 * and the curve itself is plain hashes. */
#define DASH "\xe2\x80\x94"
#define DOT  "\xc2\xb7"

/* =============================================================================
 * 1. Randomness that is ours, a clock, and how a choice gets made
 *
 * splitmix64, the same six lines every arcade file carries, seeded from
 * --seed: two runs against one server take the same actions in the same order,
 * so a disagreement between them is a bug rather than a mood. Bounded draws
 * are by `% n`, and at n <= 4096 the bias is under one part in 2^52.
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

static double rng_unit(rng *r)
{
    /* 53 bits is what a double's significand holds: every value in [0,1) is
     * reachable and none of them twice. */
    return (double) (rng_next(r) >> 11) / 9007199254740992.0;
}

static long rng_below(rng *r, long n)
{
    if (n <= 1) {
        return 0;
    }
    return (long) (rng_next(r) % (uint64_t) n);
}

/* CLOCK_MONOTONIC and not the wall clock: an operator setting the system time
 * back an hour must not make this trainer look fast. */
static double now_s(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0.0;
    }
    return (double) ts.tv_sec + (double) ts.tv_nsec / 1000000000.0;
}

/* `arg_max` is deterministic and is used for REPORTING. `eps_greedy` breaks
 * ties uniformly and is used for PLAYING, because with a table of zeros every
 * action ties, and a first-index tie-break would make the opening move of
 * every episode the same one. */
static int arg_max(const double *v, int n)
{
    int best = 0;
    int i;

    for (i = 1; i < n; i++) {
        if (v[i] > v[best]) {
            best = i;
        }
    }
    return best;
}

static int eps_greedy(const double *v, int n, double eps, rng *r)
{
    double best;
    long   ties = 1;
    int    pick = 0;
    int    i;

    if (rng_unit(r) < eps) {
        return (int) rng_below(r, n);
    }
    best = v[0];
    for (i = 1; i < n; i++) {
        if (v[i] > best) {
            best = v[i];
            ties = 1;
            pick = i;
        } else if (v[i] == best) {
            ties += 1;
            if (rng_below(r, ties) == 0) {
                pick = i;
            }
        }
    }
    return pick;
}

/* Epsilon on a straight line from `from` at episode 0 to `to` at the last. */
static double eps_at(long ep, long episodes, double from, double to)
{
    if (episodes <= 1) {
        return to;
    }
    return from + (to - from) * ((double) ep / (double) (episodes - 1));
}

/* =============================================================================
 * 2. The curve
 *
 * Ten buckets across the run, the mean of what was scored in each, and a bar
 * scaled between the smallest and largest bucket average — the bars show the
 * SHAPE of a run and the numbers beside them show its size. A run that learned
 * nothing draws ten bars of noise, which is what it should look like.
 *
 * AND THE HEADER SAYS WHAT THE BARS SPAN, because a relative scale that does
 * not name itself is a scale that flatters. Wordle's openers move the return
 * from 3.06 to 3.16 and snake's from -0.76 to 8.05; both draw a bar that
 * starts empty and ends at forty hashes, and a reader skimming two of these
 * transcripts side by side would otherwise read one drama twice. Printing the
 * two ends beside the word `curve` costs one line of C and one line of output,
 * and it is the numbers — not the hashes — that carry the size.
 *
 * THE X AXIS IS NAMED BY THE GAME, because four of the five learn across
 * episodes and one does not. Bandit's player is a fresh player every episode,
 * so its learning happens INSIDE an episode and its curve is the mean payout
 * at each pull, averaged over every visit — the oldest plot in the subject.
 * Naming the axis costs two strings and stops the transcript from lying.
 * ========================================================================== */

#define BUCKETS 10
#define BAR_MAX 40

typedef struct {
    double      sum[BUCKETS];
    long        n[BUCKETS];
    long        span;      /* how many units the ten buckets divide  */
    const char *unit;      /* what one of them is: episodes, pulls   */
    const char *value;     /* what the number in each row averages   */
} curve;

static void curve_begin(curve *cv, long span, const char *unit, const char *value)
{
    memset(cv, 0, sizeof *cv);
    cv->span  = span;
    cv->unit  = unit;
    cv->value = value;
}

static void curve_add(curve *cv, long ep, double ret)
{
    /* Unit e (0-based) belongs to bucket e*10/E, which lands every unit in
     * exactly one bucket whether or not ten divides E. */
    long b = ep * BUCKETS / cv->span;

    if (b >= 0 && b < BUCKETS) {
        cv->sum[b] += ret;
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

/* How many columns the largest row label needs, never fewer than four. The
 * range column is twenty characters wide whatever the answer, so a run of ten
 * thousand games and a run of two hundred put their numbers under the same
 * heading — a transcript that shifts a column when you pass --episodes is a
 * transcript that cannot be diffed against the one on the site. */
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

static void curve_print(const curve *cv)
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

    /* `curve` alone when there is nothing to span: one bucket, or ten that came
     * out identical, in which case every bar is one hash and no scale applies. */
    if (hi > lo) {
        printf("%-18s%10s   curve  (bars span %.2f to %.2f)\n", cv->unit, cv->value, lo,
               hi);
    } else {
        printf("%-18s%10s   curve\n", cv->unit, cv->value);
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
        /* The smallest bucket's bar is empty, because the scale starts at it,
         * and that row then stops after the number rather than trailing three
         * spaces: this transcript is a committed file. */
        printf("%*ld-%*ld%*s%8.2f%s%s\n", w, b * cv->span / BUCKETS + 1, w,
               (b + 1) * cv->span / BUCKETS, 19 - 2 * w, "", avg,
               (hashes > 0) ? "   " : "", bar);
    }
}

/* =============================================================================
 * 3. The two calls, and the loop three games share
 *
 * THE MEMORY RULE IS THE SHAPE OF THIS SECTION. Everything the client hands
 * back dies at the next call on that handle, so a policy reads what it needs
 * out of an observation BEFORE it steps again, and a failure message is copied
 * into `fault` the moment it arrives rather than held as a pointer into a
 * buffer the next call will reuse.
 * ========================================================================== */

typedef struct {
    oe_client *c;
    long       steps;   /* successful step calls: what the finale counts */
    double     t0;    /* when the timed part of the run began          */
    bool       live;      /* stderr is a terminal, so a tick can be erased */
    double     next_tick; /* when the progress line may be redrawn again   */
    char       fault[256];
} session;

typedef struct {
    double reward;
    bool   done;
} outcome;

static void sess_clock_start(session *s)
{
    s->steps = 0;
    s->t0    = now_s();
}

/* --- the live tick ----------------------------------------------------------
 *
 * A RUN THAT PRINTS NOTHING FOR TWELVE SECONDS LOOKS BROKEN. g2048's recorded
 * run is a million round trips long, and a program whose whole pitch is
 * watching something learn cannot spend that time silent and then produce a
 * finished chart. So it says where it has got to while it gets there.
 *
 * STDERR, AND ONLY WHEN STDERR IS A TERMINAL. Both halves are deliberate:
 *
 *   stderr, because tools/arcade.sh captures stdout into
 *   arcade/recordings.txt, which site/arcade.html quotes line for line. A
 *   progress line on stdout would be in the committed recording, and a
 *   recording that depends on how fast the machine was is not reproducible.
 *
 *   only on a terminal, because `\r` erases on a terminal and accumulates in a
 *   file. `train ... > log 2>&1` is an ordinary thing to type, and the
 *   comparison in tools/arcade.sh does exactly that before diffing two runs.
 *
 * The number it shows is not a new claim: `curve_final` is the newest bucket
 * the curve has, so the tick names the same quantity the finished chart's own
 * value column names, live. Redrawn about eight times a second, and wiped
 * before anything is printed to stdout.
 *
 * TICK_WIDTH IS THE ERASE, so it has to cover the longest line this can print.
 * The widest is `--episodes 1000000` (parse_count's ceiling) with a six-figure
 * average: two spaces, `episode `, `1000000/1000000`, two ` DOT ` separators,
 * `1000000 steps/s`, `avg return `, the number and two trailing spaces — about
 * sixty-four columns. Seventy-two leaves margin and stays under every terminal
 * anybody has. */
#define TICK_EVERY_S 0.12
#define TICK_WIDTH   72

static void tick_open(session *s)
{
    s->live      = (isatty(2) == 1);
    s->next_tick = 0.0;
}

/* `value` NULL prints progress and speed only — which is what the phases that
 * happen before a curve exists have to show (g2048's random baseline). */
static void tick(session *s, const char *label, long done, long total, const char *value,
                 double v)
{
    double t = now_s();
    double secs;
    long   rate;

    if (!s->live || t < s->next_tick) {
        return;
    }
    s->next_tick = t + TICK_EVERY_S;
    secs         = t - s->t0;
    rate         = (secs > 0.0) ? (long) ((double) s->steps / secs + 0.5) : 0L;
    if (value != NULL) {
        fprintf(stderr, "\r  %s %ld/%ld " DOT " %ld steps/s " DOT " %s %.2f  ", label,
                done, total, rate, value, v);
    } else {
        fprintf(stderr, "\r  %s %ld/%ld " DOT " %ld steps/s  ", label, done, total, rate);
    }
    (void) fflush(stderr);
}

static void tick_clear(const session *s)
{
    if (!s->live) {
        return;
    }
    fprintf(stderr, "\r%*s\r", TICK_WIDTH, "");
    (void) fflush(stderr);
}

static void sess_fail(session *s, const char *why)
{
    if (s->fault[0] == '\0') {
        (void) snprintf(s->fault, sizeof s->fault, "%s",
                        (why != NULL && why[0] != '\0') ? why : "no message");
    }
}

/* AN ERROR FRAME IS NOT A FAILED CALL: the server answered, so the return is
 * OE_OK and the code arrives in the result. Both end the run here — a learner
 * that trains through an error frame is learning from a reward nobody sent. */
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

static double reward_of(oe_reward r)
{
    switch (r.tag) {
    case OE_R_NULL:
        return 0.0;
    case OE_R_BOOL:
        return r.as.b ? 1.0 : 0.0;
    case OE_R_INT:
        return (double) r.as.i;
    case OE_R_REAL:
        return r.as.d;
    }
    return 0.0;
}

/* One seed in, one observation out. Every arcade env reseeds all of its
 * randomness from this number, so an episode is replayable by naming it. */
static const oe_json *sess_reset(session *s, int64_t seed)
{
    oe_json  *params = oe_json_obj(oe_client_arena(s->c));
    oe_result r;

    memset(&r, 0, sizeof r);
    oe_obj_set_int(params, "seed", seed);
    if (!sess_ok(s, oe_client_reset(s->c, params, &r), &r)) {
        return NULL;
    }
    return r.observation;
}

static const oe_json *sess_send(session *s, oe_json *action, outcome *out)
{
    oe_result r;

    memset(&r, 0, sizeof r);
    if (!sess_ok(s, oe_client_step(s->c, action, &r), &r)) {
        return NULL;
    }
    s->steps += 1;
    out->reward = reward_of(r.reward);
    out->done   = r.done;
    return r.observation;
}

static const oe_json *sess_step_int(session *s, const char *key, int64_t v, outcome *out)
{
    oe_json *action = oe_json_obj(oe_client_arena(s->c));

    oe_obj_set_int(action, key, v);
    return sess_send(s, action, out);
}

static const oe_json *sess_step_str(session *s, const char *key, const char *v,
                                    outcome *out)
{
    oe_json *action = oe_json_obj(oe_client_arena(s->c));

    oe_obj_set_str(action, key, v);
    return sess_send(s, action, out);
}

/* --- one Q table -----------------------------------------------------------
 * Sized for the largest of the three, snake's 288 x 3. A game that needs less
 * uses less, and nothing here allocates, because in this repository only
 * src/wire/arena.c does. */
#define Q_STATES_MAX  288
#define Q_ACTIONS_MAX 4

typedef struct {
    double        v[Q_STATES_MAX * Q_ACTIONS_MAX];
    unsigned char seen[Q_STATES_MAX];   /* was this state ever updated */
    int           states;
    int           actions;
} qtable;

static int q_clamp(const qtable *q, int state)
{
    return (state < 0 || state >= q->states) ? 0 : state;
}

static double *q_row(qtable *q, int state)
{
    return q->v + (size_t) q_clamp(q, state) * (size_t) q->actions;
}

/* How much of the table the games actually reached. A coarse partition is a
 * claim that a few states are enough, and this is the count behind it. */
static int q_seen(const qtable *q)
{
    int n = 0;
    int i;

    for (i = 0; i < q->states; i++) {
        n += q->seen[i] ? 1 : 0;
    }
    return n;
}

/* Q(s,a) <- Q(s,a) + alpha * (r + gamma * max Q(s',.) - Q(s,a)), and on a
 * terminal step there is no s' to bootstrap from: the target is the reward. */
static void q_learn(qtable *q, int s0, int a, double reward, int s1, bool done,
                    double alpha, double gamma)
{
    double *row    = q_row(q, s0);
    double  target = reward;

    q->seen[q_clamp(q, s0)] = 1;
    if (!done) {
        const double *next = q_row(q, s1);

        target += gamma * next[arg_max(next, q->actions)];
    }
    row[a] += alpha * (target - row[a]);
}

/* --- the loop cartpole, snake and g2048 all run ----------------------------
 * THREE GAMES, ONE ALGORITHM, AND THE DIFFERENCE IS A PAIR OF EYES. Balancing
 * a pole, chasing food and merging tiles are the same twelve lines: turn the
 * observation into a state number, ask the table, step, learn. What each game
 * supplies is `eyes` — its own way of reading a JSON object as one integer —
 * and four constants. Everything a policy knows about its game is in that
 * function; everything it knows about learning is here. */

/* `ctx` is whatever a game must remember between observations (snake's
 * heading; the other two need nothing). `fresh` marks the observation that
 * came back from reset, and `last` is the action that produced this one, or
 * -1 when there was none — 2048 is the game that has to know. */
typedef int (*eyes_fn)(const oe_json *obs, void *ctx, bool fresh, int last);

typedef struct {
    const char *key;       /* the action field this game reads       */
    const char *watch_key; /* an int observation field to summarise  */
    int         states;
    int         actions;
    double      eps_from;
    double      eps_to;
    double      alpha;
    double      gamma;
    eyes_fn     eyes;
} qgame;

typedef struct {
    double best_return;    /* the best episode of the run               */
    double watch_max;      /* the largest `watch_key` value ever seen    */
    double watch_last_avg;   /* its mean over the final bucket's episodes  */
    double watch_sum;
    long   watch_games;
} qreport;

static bool play_q(session *s, const qgame *g, long episodes, int64_t seed, curve *cv,
                   void *ctx, qtable *q, qreport *rep)
{
    rng  r;
    long ep;

    r.s = (uint64_t) seed;
    memset(q, 0, sizeof *q);
    memset(rep, 0, sizeof *rep);
    q->states  = g->states;
    q->actions = g->actions;

    sess_clock_start(s);
    for (ep = 0; ep < episodes; ep++) {
        const oe_json *obs     = sess_reset(s, seed + ep);
        double         eps     = eps_at(ep, episodes, g->eps_from, g->eps_to);
        double         ret     = 0.0;
        double         watched = 0.0;
        int            state;
        long           step;

        if (obs == NULL) {
            return false;
        }
        state = g->eyes(obs, ctx, true, -1);
        for (step = 0; step < EPISODE_STEP_CAP; step++) {
            outcome o;
            int     a    = eps_greedy(q_row(q, state), q->actions, eps, &r);
            int     next = 0;

            obs = sess_step_int(s, g->key, a, &o);
            if (obs == NULL) {
                return false;
            }
            if (g->watch_key != NULL) {
                watched = (double) oe_obj_get_int(obs, g->watch_key, (int64_t) watched);
                if (watched > rep->watch_max) {
                    rep->watch_max = watched;
                }
            }
            if (!o.done) {
                next = g->eyes(obs, ctx, false, a);
            }
            q_learn(q, state, a, o.reward, next, o.done, g->alpha, g->gamma);
            state = next;
            ret += o.reward;
            if (o.done) {
                break;
            }
        }
        if (ret > rep->best_return) {
            rep->best_return = ret;
        }
        if (ep >= episodes - episodes / BUCKETS) {
            rep->watch_sum += watched;
            rep->watch_games += 1;
        }
        curve_add(cv, ep, ret);
        tick(s, "episode", ep + 1, episodes, cv->value, curve_final(cv));
    }
    if (rep->watch_games > 0) {
        rep->watch_last_avg = rep->watch_sum / (double) rep->watch_games;
    }
    return true;
}

/* The `run` line, which every policy prints before its first episode. */
static void print_run_q(long episodes, int64_t seed, const qgame *g)
{
    printf("run       %ld episodes " DOT " seed %ld " DOT " eps %.2f->%.2f " DOT
           " alpha %.2f " DOT " gamma %.2f",
           episodes, (long) seed, g->eps_from, g->eps_to, g->alpha, g->gamma);
}

/* =============================================================================
 * 4. bandit — the smallest complete loop there is
 *
 * Ten arms, one Bernoulli probability each, and the only way to learn a
 * probability is to sample it: Q is the running mean of what an arm paid.
 * Epsilon stays at 0.10 for the whole run, which is why the curve settles
 * BELOW the best arm's rate — one pull in ten goes to a random arm forever, on
 * purpose, because an agent that stops looking cannot notice it was wrong.
 *
 * A FRESH PLAYER ON A FRESH MACHINE EVERY EPISODE, AND THE CURVE IS PULL
 * NUMBER. Two hundred arcades, one visit each, and row `41- 50` is what the
 * forty-first through fiftieth pull paid on average across all of them. This
 * is the oldest plot in the subject and it took two wrong versions to arrive
 * at, both of which are worth knowing about:
 *
 *   - Plotting RETURN PER EPISODE was the first. With the estimates carried
 *     across visits the agent had converged inside episode one, so all ten
 *     buckets read 86-and-change: a flat line that meant "this finished before
 *     you started looking", printed as though it meant nothing happened.
 *   - Keeping ONE machine for all two hundred visits was the second, and it
 *     is the subtler trap. This env is deterministic in its seed — that is a
 *     feature, and every other game here depends on it — so the same seed
 *     replays the same coin flips in the same order. Two hundred players who
 *     mostly agree about which arm to pull therefore mostly see the SAME
 *     payout at pull 47, and the curve came out with a 0.86 bucket next to a
 *     0.60 one. Not noise: an average of two hundred copies of one coin.
 *
 * So the machine is `seed + episode` and the player is new. What the ten rows
 * measure is then the algorithm rather than one lucky ladder.
 * ========================================================================== */

#define BANDIT_ARMS  10
#define BANDIT_EPS   0.10
#define BANDIT_PULLS 100   /* the env ends the episode here; the x axis */

/* The ladder is .05 .15 ... .95 whatever the seed does — the seed permutes it
 * and the env's own description says so — so these two are facts about the
 * game and not results of the run. They frame the finale: a player who never
 * learned would sit at the first, and one that always knew would sit at the
 * second. */
#define BANDIT_LADDER_MEAN 0.50
#define BANDIT_LADDER_BEST 0.95

/* The ladder is .05, .15, ... .95, so a rate prints with no leading digit —
 * `.93`, the way the env's own description writes it. */
static void fmt_rate(char *buf, size_t cap, double v)
{
    if (v < 0.0 || v >= 1.0) {
        (void) snprintf(buf, cap, "%.2f", v);
        return;
    }
    (void) snprintf(buf, cap, ".%02d", (int) (v * 100.0 + 0.5));
}

static bool play_bandit(session *s, long episodes, int64_t seed, curve *cv, char *extra,
                        size_t extra_n)
{
    double q[BANDIT_ARMS];   /* one player's estimates, forgotten at reset */
    long   pulls[BANDIT_ARMS];
    rng    r;
    long   ep;
    double favourite = 0.0;   /* mean observed rate of the arm it pulled most */
    char   first[16];
    char   last[16];
    char   fav[16];
    char   mean[16];
    char   top[16];

    r.s = (uint64_t) seed;
    /* Re-labels the axis main set up: this game's rows are pulls, not
     * episodes, and the header has to say which. */
    curve_begin(cv, BANDIT_PULLS, "pulls", "avg payout");

    printf("run       %ld episodes " DOT " seed %ld " DOT " eps %.2f " DOT
           " sample-average " DOT " a new machine each visit\n",
           episodes, (long) seed, BANDIT_EPS);

    sess_clock_start(s);
    for (ep = 0; ep < episodes; ep++) {
        long step;
        int  fond = 0;
        int  i;

        if (sess_reset(s, seed + ep) == NULL) {
            return false;
        }
        memset(q, 0, sizeof q);
        memset(pulls, 0, sizeof pulls);
        for (step = 0; step < EPISODE_STEP_CAP; step++) {
            outcome o;
            int     arm = eps_greedy(q, BANDIT_ARMS, BANDIT_EPS, &r);

            if (sess_step_int(s, "arm", arm, &o) == NULL) {
                return false;
            }
            pulls[arm] += 1;
            q[arm] += (o.reward - q[arm]) / (double) pulls[arm];
            curve_add(cv, step, o.reward);
            if (o.done) {
                break;
            }
        }
        /* THE ARM IT PULLED MOST IS ITS ANSWER, and what that arm actually
         * paid this visit is how good the answer was. No claim that it found
         * the top rung — the trainer is never told the ladder and cannot
         * check — just the rate it walked away believing, averaged over two
         * hundred visits and printed next to the two rungs that bound it. */
        for (i = 1; i < BANDIT_ARMS; i++) {
            if (pulls[i] > pulls[fond]) {
                fond = i;
            }
        }
        favourite += (q[fond] - favourite) / (double) (ep + 1);
        tick(s, "episode", ep + 1, episodes, cv->value, curve_final(cv));
    }

    fmt_rate(first, sizeof first, bucket_avg(cv, 0));
    fmt_rate(last, sizeof last, bucket_avg(cv, BUCKETS - 1));
    fmt_rate(fav, sizeof fav, favourite);
    fmt_rate(mean, sizeof mean, BANDIT_LADDER_MEAN);
    fmt_rate(top, sizeof top, BANDIT_LADDER_BEST);
    (void) snprintf(extra, extra_n,
                    "first ten pulls %s " DOT " last ten %s " DOT
                    " favourite arm paid %s " DOT " ladder %s average, %s best",
                    first, last, fav, mean, top);
    return true;
}

/* =============================================================================
 * 5. cartpole — 162 boxes and no physics
 *
 * The learner never sees an equation. It gets four numbers, drops them into
 * one of 162 boxes — the Barto-Sutton-Anderson partition, coarse on purpose:
 * three slices of position, three of velocity, six of angle, three of angular
 * velocity — and asks its table which way to push. The pole falls because the
 * cart moves out from under it, and the only way a table this coarse can know
 * that is which box it lands in next.
 * ========================================================================== */

#define POLE_STATES  162
#define POLE_ACTIONS 2

static int slice(double v, const double *edges, int n)
{
    int i;

    for (i = 0; i < n; i++) {
        if (v < edges[i]) {
            return i;
        }
    }
    return n;
}

static int pole_eyes(const oe_json *obs, void *ctx, bool fresh, int last)
{
    static const double X_EDGE[2]  = { -0.8, 0.8 };
    static const double XD_EDGE[2] = { -0.5, 0.5 };
    /* Degrees in radians: -6, -1, 0, 1, 6. The middle three are narrow
     * because near-upright is where the decision actually gets made. */
    static const double TH_EDGE[5]  = { -0.1047, -0.01745, 0.0, 0.01745, 0.1047 };
    static const double THD_EDGE[2] = { -0.8727, 0.8727 };

    int x  = slice(oe_obj_get_real(obs, "x", 0.0), X_EDGE, 2);
    int xd = slice(oe_obj_get_real(obs, "x_dot", 0.0), XD_EDGE, 2);
    int th = slice(oe_obj_get_real(obs, "theta", 0.0), TH_EDGE, 5);
    int td = slice(oe_obj_get_real(obs, "theta_dot", 0.0), THD_EDGE, 2);

    (void) ctx;    /* the boxes are read fresh from every observation: */
    (void) fresh;   /* this game remembers nothing between them, and     */
    (void) last;    /* the pole does not care which way it was pushed    */
    return ((x * 3 + xd) * 6 + th) * 3 + td;
}

static bool play_cartpole(session *s, long episodes, int64_t seed, curve *cv, char *extra,
                          size_t extra_n)
{
    static const qgame POLE = { "push", NULL,  POLE_STATES, POLE_ACTIONS, 1.00,
                                0.05,   0.10,  0.99,        pole_eyes };
    qtable             q;
    qreport            rep;

    print_run_q(episodes, seed, &POLE);
    printf("\n");
    if (!play_q(s, &POLE, episodes, seed, cv, NULL, &q, &rep)) {
        return false;
    }
    (void) snprintf(extra, extra_n,
                    "best episode %.0f steps " DOT " %d of %d boxes visited",
                    rep.best_return, q_seen(&q), POLE_STATES);
    return true;
}

/* =============================================================================
 * 6. snake — three bits of danger and a direction to the food
 *
 * The state is what a snake could work out with its eyes shut: is the cell
 * ahead deadly, is the cell to one side, is the cell to the other side, which
 * way am I facing, roughly where is the food. 8 x 4 x 3 x 3 = 288.
 *
 * WHICH SIDE IS "LEFT" IS NOT A QUESTION THIS FILE HAS TO ANSWER, and that is
 * worth a moment. The heading comes from where the head moved last step, the
 * two side cells are the two perpendiculars, and if this file has them the
 * other way round from the env's `turn` values then the table simply learns
 * the other correspondence. A CONSISTENT labelling is all a Q table needs; a
 * correct one is a convenience for the person reading the code.
 * ========================================================================== */

#define SNAKE_STATES  288
#define SNAKE_ACTIONS 3
#define GRID_MAX      1024

/* One observation of the board, copied: the observation it came from dies at
 * the next call, and the heading needs the previous head to exist. */
typedef struct {
    char grid[GRID_MAX];
    int  w;
    int  h;
    int  hx;
    int  hy;
    int  dx;
    int  dy;
} snake_eye;

/* A cell outside the grid is deadly, and so is any part of the snake. Rows are
 * joined by one newline, so a w-wide row occupies w + 1 bytes. */
static bool deadly(const snake_eye *v, int x, int y)
{
    char cell;

    if (x < 0 || y < 0 || x >= v->w || y >= v->h) {
        return true;
    }
    cell = v->grid[(size_t) y * (size_t) (v->w + 1) + (size_t) x];
    return cell == 'o' || cell == 'O';
}

static int sign3(int64_t d)
{
    if (d < 0) {
        return 0;
    }
    return (d > 0) ? 2 : 1;
}

static int snake_eyes(const oe_json *obs, void *ctx, bool fresh, int last)
{
    snake_eye  *v  = (snake_eye *) ctx;
    const char *g  = oe_obj_get_str(obs, "grid", "");
    size_t      n  = (g != NULL) ? strlen(g) : 0;
    int         nx = (int) oe_obj_get_int(obs, "head_x", 0);
    int         ny = (int) oe_obj_get_int(obs, "head_y", 0);
    const char *nl;
    int         bits;

    (void) last;   /* the heading is where the head went, not what was asked */
    if (fresh) {
        memset(v, 0, sizeof *v);
        v->dx = 1;   /* every episode starts centered, heading right */
        v->hx = nx;
        v->hy = ny;
    } else if (nx != v->hx || ny != v->hy) {
        /* The heading is where the head went, not a number this file has to
         * interpret. A head that did not move keeps the old heading rather
         * than inventing one out of a zero. */
        v->dx = nx - v->hx;
        v->dy = ny - v->hy;
    }
    v->hx = nx;
    v->hy = ny;

    if (n > sizeof v->grid - 1) {
        n = sizeof v->grid - 1;
    }
    memcpy(v->grid, g, n);
    v->grid[n] = '\0';
    nl         = strchr(v->grid, '\n');
    v->w       = (nl != NULL) ? (int) (nl - v->grid) : (int) n;
    v->h       = (v->w > 0) ? (int) ((n + 1) / (size_t) (v->w + 1)) : 0;

    bits = (deadly(v, v->hx + v->dx, v->hy + v->dy) ? 1 : 0)
           + (deadly(v, v->hx - v->dy, v->hy + v->dx) ? 2 : 0)
           + (deadly(v, v->hx + v->dy, v->hy - v->dx) ? 4 : 0);
    return ((bits * 4 + (int) (oe_obj_get_int(obs, "dir", 0) & 3)) * 3
            + sign3(oe_obj_get_int(obs, "food_x", 0) - v->hx))
               * 3
           + sign3(oe_obj_get_int(obs, "food_y", 0) - v->hy);
}

static bool play_snake(session *s, long episodes, int64_t seed, curve *cv, char *extra,
                       size_t extra_n)
{
    static const qgame SNAKE = { "turn", "score", SNAKE_STATES, SNAKE_ACTIONS, 1.00,
                                 0.05,   0.20,    0.90,         snake_eyes };
    snake_eye          eye;
    qtable             q;
    qreport            rep;

    memset(&eye, 0, sizeof eye);
    print_run_q(episodes, seed, &SNAKE);
    printf("\n");
    if (!play_q(s, &SNAKE, episodes, seed, cv, &eye, &q, &rep)) {
        return false;
    }
    (void) snprintf(extra, extra_n,
                    "last bucket avg score %.2f " DOT " best score %.0f " DOT
                    " %d of %d states visited",
                    rep.watch_last_avg, rep.watch_max, q_seen(&q), SNAKE_STATES);
    return true;
}

/* =============================================================================
 * 7. g2048 — a coarse look at a board it cannot really see
 *
 * THE FIRST VERSION OF THIS STATE LOST TO RANDOM, and the reason is worth more
 * than the fix. It was (log2 of the biggest tile, how empty the board is,
 * is the biggest tile in a corner): 96 states, all three of them facts about
 * the POSITION and none of them a fact that distinguishes one direction from
 * another. A table indexed like that can only learn a fixed favourite push,
 * and a fixed favourite push in 2048 jams the board — the run came out under
 * the random baseline it printed beside itself, honestly and embarrassingly.
 *
 * So the state now carries the one thing the last move told it: WHICH WAY IT
 * PUSHED AND WHETHER ANYTHING MOVED. That single bit turns a table of fixed
 * preferences into a table of plans — push this way while it works, and when
 * it stops working push that way instead — which is the whole of what a good
 * human 2048 opening is. Five last-directions (four, plus "the game just
 * started"), moved or not, which corner holds the biggest tile (four, plus
 * "no corner"), and which quarter of the board is empty: 200 states.
 *
 * THE RUN MEASURES RANDOM FIRST. Two hundred games of uniform pushing, before
 * the clock starts and outside the step count, and the finale prints that
 * average beside the learned one. Whether 200 coarse states are enough to beat
 * pushing at random is then a number in the transcript rather than a promise
 * in a comment.
 * ========================================================================== */

#define G2048_ACTIONS  4
#define G2048_LASTS    5   /* the four pushes, and "no push yet"     */
#define G2048_CORNERS  5   /* the four corners, and "in neither"     */
#define G2048_ROOMS    4   /* quarters of the board that are empty   */
#define G2048_STATES   (G2048_LASTS * 2 * G2048_CORNERS * G2048_ROOMS)
#define G2048_BASELINE 200

static int g2048_eyes(const oe_json *obs, void *ctx, bool fresh, int last)
{
    static const size_t CORNER_AT[4] = { 0, 3, 12, 15 };
    const oe_json      *board        = oe_obj_get(obs, "board");
    int64_t             max          = oe_obj_get_int(obs, "max_tile", 0);
    int                 empty        = 0;
    int                 moved        = oe_obj_get_bool(obs, "moved", false) ? 1 : 0;
    int                 corner       = 0;
    int                 room;
    size_t              i;

    (void) ctx;
    for (i = 0; i < 16; i++) {
        if (oe_as_int(oe_at(board, i), 0) == 0) {
            empty += 1;
        }
    }
    /* An all-empty board is not a position this game can reach — reset spawns
     * two tiles — but sixteen empties would index a fifth quarter. */
    room = (empty * G2048_ROOMS) / 16;
    if (room >= G2048_ROOMS) {
        room = G2048_ROOMS - 1;
    }
    /* Corner 0 means the biggest tile is loose in the middle somewhere, which
     * is the position every 2048 guide tells you not to be in. */
    for (i = 0; i < 4; i++) {
        if (oe_as_int(oe_at(board, CORNER_AT[i]), 0) == max) {
            corner = (int) i + 1;
        }
    }
    /* `fresh` and a negative `last` say the same thing here and both are
     * honoured, because relying on one of two facts that must agree is how
     * they stop agreeing. */
    if (fresh || last < 0 || last >= G2048_ACTIONS) {
        last  = G2048_ACTIONS;   /* the fifth value: nothing was pushed yet */
        moved = 0;
    }
    return ((last * 2 + moved) * G2048_CORNERS + corner) * G2048_ROOMS + room;
}

static bool play_g2048(session *s, long episodes, int64_t seed, curve *cv, char *extra,
                       size_t extra_n)
{
    static const qgame G2048 = { "dir", "max_tile", G2048_STATES, G2048_ACTIONS, 0.20,
                                 0.02,  0.02,       0.95,         g2048_eyes };
    qtable             q;
    qreport            rep;
    rng                r;
    double             random_score = 0.0;
    double             random_best  = 0.0;
    long               ep;

    r.s = (uint64_t) seed;
    print_run_q(episodes, seed, &G2048);
    printf(" " DOT " %d random games first\n", G2048_BASELINE);

    /* THE BASELINE KEEPS ITS OWN BEST TILE, and the reason is a bug that got
     * published. This loop used to accumulate the score and nothing else, so
     * the finale printed the baseline's average beside `rep.watch_max` — which
     * play_q zeroes and then fills from the TRAINED episodes. Two numbers under
     * one label, one of them belonging to the other run, and the giveaway was
     * that `--episodes 60` moved the tile figure while the score stood still.
     * Random peaks at 256 here and the learner reaches 512; the honest pair is
     * also the better result, which is usually how this goes. */
    for (ep = 0; ep < G2048_BASELINE; ep++) {
        long step;

        if (sess_reset(s, seed + ep) == NULL) {
            return false;
        }
        for (step = 0; step < EPISODE_STEP_CAP; step++) {
            const oe_json *obs;
            outcome        o;
            double         tile;

            obs = sess_step_int(s, "dir", rng_below(&r, G2048_ACTIONS), &o);
            if (obs == NULL) {
                return false;
            }
            tile = (double) oe_obj_get_int(obs, "max_tile", 0);
            if (tile > random_best) {
                random_best = tile;
            }
            random_score += o.reward;
            if (o.done) {
                break;
            }
        }
        tick(s, "random baseline", ep + 1, G2048_BASELINE, NULL, 0.0);
    }
    random_score /= (double) G2048_BASELINE;

    if (!play_q(s, &G2048, episodes, seed, cv, NULL, &q, &rep)) {
        return false;
    }
    (void) snprintf(extra, extra_n,
                    "random baseline %d games " DOT " avg score %.0f " DOT
                    " best tile %.0f " DOT " learned best tile %.0f",
                    G2048_BASELINE, random_score, random_best, rep.watch_max);
    return true;
}

/* =============================================================================
 * 8. wordle — the deduction is written, the opening is learned
 *
 * BE CLEAR ABOUT THE SPLIT, because it is the honest part of this game. The
 * in-game play is a program: keep every word still consistent with every
 * pattern seen, then guess one of them. That is bookkeeping, not learning.
 *
 * What LEARNS is the opener. Forty candidate first words — the ones whose
 * distinct letters are the most common in the list — and epsilon-greedy over
 * their episode returns. Nobody tells it that a word of five different common
 * letters is a better question than one with two; it finds out by playing
 * three thousand games and averaging what came back.
 * ========================================================================== */

#define WORDLE_OPENERS   40
#define WORDLE_MAX_WORDS 4096
#define WORDLE_EPS_FROM  1.00
#define WORDLE_EPS_TO    0.05
#define WORD_LEN         5

/* The real two-pass rule: greens first, then yellows against what is LEFT of
 * the answer's letters. One pass would call the second 'l' of "hello" yellow
 * against an answer holding a single 'l', and the game does not. */
static void feedback_of(const char *guess, const char *answer, char *out)
{
    int left[26];
    int i;

    memset(left, 0, sizeof left);
    for (i = 0; i < WORD_LEN; i++) {
        int c = answer[i] - 'a';

        out[i] = 'X';
        if (guess[i] == answer[i]) {
            out[i] = 'G';
        } else if (c >= 0 && c < 26) {
            left[c] += 1;
        }
    }
    for (i = 0; i < WORD_LEN; i++) {
        int c = guess[i] - 'a';

        if (out[i] != 'G' && c >= 0 && c < 26 && left[c] > 0) {
            out[i] = 'Y';
            left[c] -= 1;
        }
    }
    out[WORD_LEN] = '\0';
}

/* The distinct letters of a word, as indices into a 26-slot table. */
static int distinct(const char *w, int *out)
{
    int seen[26];
    int n = 0;
    int k;

    memset(seen, 0, sizeof seen);
    for (k = 0; k < WORD_LEN && w[k] != '\0'; k++) {
        int c = w[k] - 'a';

        if (c >= 0 && c < 26 && !seen[c]) {
            seen[c] = 1;
            out[n]  = c;
            n += 1;
        }
    }
    return n;
}

/* A word's score is the sum, over its distinct letters, of how many words in
 * the list contain that letter, so "irate" scores high and "fuzzy" does not.
 *
 * THE FORTY ARE SPREAD ACROSS THE WHOLE RANKING, NOT TAKEN OFF THE TOP OF IT,
 * and that correction is the reason this game has a curve at all. The first
 * version handed the learner the forty best words in the list. They are all
 * excellent openers; they all solve in about the same number of guesses; the
 * ten buckets came out 1.97, 2.01, 2.01, 1.99 ... and the honest reading of
 * that transcript is not "the learner failed" but "there was nothing to
 * learn". Rank every word and take every (n/40)th, and the pool runs from the
 * best question in the dictionary down to the worst — at which point which one
 * you ask is worth about a guess and a half, and finding that out is learning.
 *
 * `rank` is a total order: ties break by position, so rank r names exactly one
 * word and the forty come back distinct. It is quadratic in a list of fifteen
 * hundred words and runs once, before the first game — about two million
 * comparisons, which is less than one WebSocket round trip. */
static void pick_openers(long n, int *out)
{
    long freq[26];
    long score[WORDLE_MAX_WORDS];
    long i;
    long j;

    memset(freq, 0, sizeof freq);
    for (i = 0; i < n; i++) {
        int ltr[WORD_LEN];
        int k = distinct(ARCADE_WORDS[i], ltr);

        while (k > 0) {
            k -= 1;
            freq[ltr[k]] += 1;
        }
    }
    for (i = 0; i < n; i++) {
        int ltr[WORD_LEN];
        int k = distinct(ARCADE_WORDS[i], ltr);

        score[i] = 0;
        while (k > 0) {
            k -= 1;
            score[i] += freq[ltr[k]];
        }
    }
    for (i = 0; i < n; i++) {
        long rank = 0;

        for (j = 0; j < n; j++) {
            if (score[j] > score[i] || (score[j] == score[i] && j < i)) {
                rank += 1;
            }
        }
        for (j = 0; j < WORDLE_OPENERS; j++) {
            if (rank == j * (n - 1) / (WORDLE_OPENERS - 1)) {
                out[j] = (int) i;
            }
        }
    }
}

/* Every word that would have produced the same pattern is still possible;
 * every other word is now impossible. Nothing else is deduction. */
static long words_filter(unsigned char *alive, long n, const char *guess,
                         const char *pattern)
{
    long alive_n = 0;
    long i;

    for (i = 0; i < n; i++) {
        char would[WORD_LEN + 1];

        if (!alive[i]) {
            continue;
        }
        feedback_of(guess, ARCADE_WORDS[i], would);
        if (memcmp(would, pattern, WORD_LEN) != 0) {
            alive[i] = 0;
        } else {
            alive_n += 1;
        }
    }
    return alive_n;
}

static long words_nth_alive(const unsigned char *alive, long n, long pick)
{
    long i;

    for (i = 0; i < n; i++) {
        if (alive[i] && pick-- == 0) {
            return i;
        }
    }
    return 0;
}

static bool play_wordle(session *s, long episodes, int64_t seed, curve *cv, char *extra,
                        size_t extra_n)
{
    long          n = ARCADE_WORDS_N;   /* derived by sizeof in words.h, never typed */
    int           openers[WORDLE_OPENERS];
    double        q[WORDLE_OPENERS];
    long          used[WORDLE_OPENERS];
    double        tries[WORDLE_OPENERS];   /* mean guesses each opener needed */
    long          wins[WORDLE_OPENERS];    /* the games that got that far     */
    unsigned char alive[WORDLE_MAX_WORDS];
    rng           r;
    long          ep;
    long          solved       = 0;
    double        solved_tries = 0.0;
    int           liked        = 0;
    int           loathed      = 0;
    int           k;

    if (n < WORDLE_OPENERS || n > WORDLE_MAX_WORDS) {
        sess_fail(s, "words.h holds fewer or more words than this trainer expects");
        return false;
    }
    r.s = (uint64_t) seed;
    memset(q, 0, sizeof q);
    memset(used, 0, sizeof used);
    memset(tries, 0, sizeof tries);
    memset(wins, 0, sizeof wins);
    pick_openers(n, openers);

    printf("run       %ld games " DOT " seed %ld " DOT " eps %.2f->%.2f " DOT
           " %d openers " DOT " %ld-word list\n",
           episodes, (long) seed, WORDLE_EPS_FROM, WORDLE_EPS_TO, WORDLE_OPENERS, n);

    sess_clock_start(s);
    for (ep = 0; ep < episodes; ep++) {
        double eps  = eps_at(ep, episodes, WORDLE_EPS_FROM, WORDLE_EPS_TO);
        double ret  = 0.0;
        int    arm  = eps_greedy(q, WORDLE_OPENERS, eps, &r);
        long   word = openers[arm];
        long   episode_tries  = 0;
        bool   episode_solved = false;
        long   i;
        long   step;

        if (sess_reset(s, seed + ep) == NULL) {
            return false;
        }
        for (i = 0; i < n; i++) {
            alive[i] = 1;
        }
        for (step = 0; step < EPISODE_STEP_CAP; step++) {
            const oe_json *obs;
            outcome        o;
            char           guess[WORD_LEN + 1];
            char           pattern[WORD_LEN + 1];
            long           alive_n = 0;

            (void) snprintf(guess, sizeof guess, "%s", ARCADE_WORDS[word]);
            obs = sess_step_str(s, "guess", guess, &o);
            if (obs == NULL) {
                return false;
            }
            ret += o.reward;
            episode_tries = (long) oe_obj_get_int(obs, "guesses", episode_tries);
            (void) snprintf(pattern, sizeof pattern, "%s",
                            oe_obj_get_str(obs, "feedback", ""));
            if (oe_obj_get_bool(obs, "solved", false)) {
                solved += 1;
                episode_solved = true;
                solved_tries += (double) oe_obj_get_int(obs, "guesses", 0);
            }
            if (o.done) {
                break;
            }
            if (oe_obj_get_bool(obs, "valid", false) && strlen(pattern) == WORD_LEN) {
                alive_n = words_filter(alive, n, guess, pattern);
            }
            /* No candidate left means either that the answer is not in our
             * copy of the list or that the guess was refused. Guessing
             * anything is still better than standing still. */
            word = (alive_n > 0) ? words_nth_alive(alive, n, rng_below(&r, alive_n))
                                 : rng_below(&r, n);
        }
        used[arm] += 1;
        q[arm] += (ret - q[arm]) / (double) used[arm];
        if (episode_solved) {
            wins[arm] += 1;
            tries[arm] += ((double) episode_tries - tries[arm]) / (double) wins[arm];
        }
        curve_add(cv, ep, ret);
        tick(s, "game", ep + 1, episodes, cv->value, curve_final(cv));
    }

    /* THE FINALE NAMES BOTH ENDS OF THE POOL, because "it learned to prefer
     * this word" only means something beside the word it learned to avoid.
     * Both figures are this run's own: how many guesses each opener actually
     * took, averaged over the games that started with it. */
    for (k = 0; k < WORDLE_OPENERS; k++) {
        /* An opener nobody played is not the worst one, it is an unmeasured
         * one, and its zeroed row would win the comparison outright. Short
         * runs (--episodes 20) are where that happens. */
        if (used[k] == 0) {
            continue;
        }
        if (used[liked] == 0 || q[k] > q[liked]) {
            liked = k;
        }
        if (used[loathed] == 0 || q[k] < q[loathed]) {
            loathed = k;
        }
    }
    (void) snprintf(extra, extra_n,
                    "solved %.1f%% in %.2f guesses " DOT " favourite opener \"%s\" "
                    "solves in %.2f " DOT " worst of the %d \"%s\" %.2f",
                    100.0 * (double) solved / (double) episodes,
                    (solved > 0) ? solved_tries / (double) solved : 0.0,
                    ARCADE_WORDS[openers[liked]], tries[liked], WORDLE_OPENERS,
                    ARCADE_WORDS[openers[loathed]], tries[loathed]);
    return true;
}

/* =============================================================================
 * 9. main — five rows, one clock, one refusal
 * ========================================================================== */

typedef bool (*policy_fn)(session *s, long episodes, int64_t seed, curve *cv, char *extra,
                          size_t extra_n);

typedef struct {
    const char *task;     /* argv[1], and the name of the game's binary   */
    const char *env_name; /* what GET /metadata must say, or this exits 2 */
    const char *how;      /* the algorithm, in six words                  */
    const char *learns;
    const char *does_not;
    long        episodes;   /* the recorded default; --episodes overrides   */
    policy_fn   play;
} game;

/* clang-format off */
static const game GAMES[] = {
    { "bandit",   "BanditEnvironment",
      "epsilon-greedy, sample-average estimates, 10 arms",
      "which of ten arms pays, from what came back when it pulled them",
      "see the ladder, carry an estimate to a new seed, or stop exploring",
      200, play_bandit },

    { "cartpole", "CartPoleEnvironment",
      "tabular Q-learning, 162 boxes x 2 actions",
      "when to push left and when to push right, from four numbers",
      "know the physics, look ahead, or tell two states in one box apart",
      2000, play_cartpole },

    { "snake",    "SnakeEnvironment",
      "tabular Q-learning, 288 states x 3 actions",
      "which turn to take from local danger and food direction",
      "see the whole board, plan ahead, or manage its tail",
      5000, play_snake },

    { "g2048",    "Game2048Environment",
      "tabular Q-learning, 200 coarse states x 4 actions",
      "when to keep pushing one way and when the board wants another",
      "see the tiles it is moving, count merges, or reach 2048",
      6000, play_g2048 },

    { "wordle",   "WordleEnvironment",
      "programmed deduction, epsilon-greedy over 40 openers",
      "only the opening word, scored by what the whole game returned",
      "learn the deduction: filtering the list by feedback is written here",
      10000, play_wordle }
};
/* clang-format on */

#define GAME_COUNT ((int) (sizeof GAMES / sizeof GAMES[0]))

static void usage(FILE *out)
{
    int i;

    fprintf(out, "train - one client, five learners, all of it over a real WebSocket.\n\n"
                 "usage: train <game> [URL] [--episodes N] [--seed N]\n\n"
                 "  URL           http://host:port of that game's server.\n"
                 "                Default http://127.0.0.1:8000. No TLS here.\n"
                 "  --episodes N  10..1000000. Default is the recorded run.\n"
                 "  --seed N      the trainer's generator, and the seed it resets\n"
                 "                the env with. Default 7.\n\ngames:\n");
    for (i = 0; i < GAME_COUNT; i++) {
        fprintf(out, "  %-9s %s (%ld episodes)\n", GAMES[i].task, GAMES[i].how,
                GAMES[i].episodes);
    }
    fprintf(out, "\nIt links no environment. Start the server first and point this at\n"
                 "it; a server that says it is a different game exits %d.\n",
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

/* Small non-negative decimals. `atoi` cannot tell 0 from a parse failure and
 * is banned repository-wide for exactly that. */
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
    const char    *url      = "http://127.0.0.1:8000";
    const game    *g        = NULL;
    oe_client     *c        = NULL;
    const oe_json *meta     = NULL;
    int64_t        episodes = 0;
    int64_t        seed     = 7;
    char           extra[256];
    session        s;
    curve          cv;
    double         secs;
    int            i;
    oe_err         e;

    memset(&s, 0, sizeof s);
    extra[0] = '\0';

    if (argc < 2) {
        usage(stderr);
        return EXIT_USAGE;
    }
    for (i = 0; i < GAME_COUNT; i++) {
        if (strcmp(argv[1], GAMES[i].task) == 0) {
            g = &GAMES[i];
        }
    }
    if (g == NULL) {
        if (strcmp(argv[1], "--help") != 0) {
            fprintf(stderr, "train: no game called %s\n", argv[1]);
        }
        usage(strcmp(argv[1], "--help") == 0 ? stdout : stderr);
        return (strcmp(argv[1], "--help") == 0) ? EXIT_OK : EXIT_USAGE;
    }
    episodes = g->episodes;

    for (i = 2; i < argc; i++) {
        const char *a = argv[i];

        if (strcmp(a, "--episodes") == 0) {
            if (!parse_count(value_of(argc, argv, &i), BUCKETS, 1000000, &episodes)) {
                fprintf(stderr, "train: --episodes needs %d..1000000\n", BUCKETS);
                return EXIT_USAGE;
            }
        } else if (strcmp(a, "--seed") == 0) {
            if (!parse_count(value_of(argc, argv, &i), 0, INT64_MAX / 2, &seed)) {
                fprintf(stderr, "train: --seed needs a non-negative number\n");
                return EXIT_USAGE;
            }
        } else if (strcmp(a, "--help") == 0) {
            usage(stdout);
            return EXIT_OK;
        } else if (a[0] == '-') {
            fprintf(stderr, "train: unknown flag %s\n", a);
            return EXIT_USAGE;
        } else {
            url = a;
        }
    }

    /* Refused by name, before a socket is opened: "no TLS" is a limit of this
     * library and not a fact about the peer, and reporting it as "the server
     * never came up" sends you to debug the wrong machine. */
    switch (oe_client_url_verdict(url)) {
    case OE_URL_NO_TLS:
        fprintf(stderr, "train: no TLS here. Put a local reverse proxy in front of\n"
                        "       the server and point this at it.\n");
        return EXIT_USAGE;
    case OE_URL_MALFORMED:
        fprintf(stderr, "train: cannot read that URL\n");
        return EXIT_USAGE;
    case OE_URL_OK:
        break;
    }

    /* SAY WHAT IS BEING WAITED FOR, AND ONLY WHEN THERE IS A WAIT. A server
     * that is already listening answers the first probe in about a millisecond
     * and nothing is printed; a server that is not running refuses instantly,
     * so the probe expires and the notice goes up while there is still somebody
     * reading. Thirty silent seconds — the library's default, which this used to
     * take — is indistinguishable from a hung program. */
    e = oe_client_wait_healthy(url, HEALTH_PROBE_MS);
    if (e != OE_OK) {
        fprintf(stderr, "train: waiting for %s " DASH " start %s first if it is not "
                        "running\n",
                url, g->task);
        e = oe_client_wait_healthy(url, HEALTH_WAIT_MS);
    }
    if (e != OE_OK) {
        fprintf(stderr, "train: %s never became healthy (%s). Start %s first.\n", url,
                oe_err_name(e), g->task);
        return EXIT_FAIL;
    }
    e = oe_client_open(url, NULL, &c);
    if (e != OE_OK) {
        fprintf(stderr, "train: cannot open %s (%s)\n", url, oe_err_name(e));
        return EXIT_FAIL;
    }
    s.c = c;

    /* ASK WHAT IT IS BEFORE GRADING IT. A trainer pointed at the wrong port
     * produces a flat curve and a bug report about the algorithm. */
    e = oe_client_get(c, "/metadata", &meta);
    if (e != OE_OK) {
        fprintf(stderr, "train: GET /metadata failed (%s)\n", oe_err_name(e));
        oe_client_close(c);
        return EXIT_FAIL;
    }
    if (strcmp(oe_obj_get_str(meta, "name", ""), g->env_name) != 0) {
        fprintf(stderr, "train: %s says it is %s; this trains %s.\n", url,
                oe_obj_get_str(meta, "name", "(unnamed)"), g->env_name);
        oe_client_close(c);
        return EXIT_USAGE;
    }

    printf("train %s " DASH " %s\n", g->task, g->how);
    printf("%-10s%s\n", "learns", g->learns);
    printf("%-10s%s\n", "does not", g->does_not);
    printf("%-10s%s " DASH " %s\n", "server", url, g->env_name);

    curve_begin(&cv, (long) episodes, "episodes", "avg return");
    tick_open(&s);
    sess_clock_start(&s);
    if (!g->play(&s, (long) episodes, seed, &cv, extra, sizeof extra)) {
        /* The message was copied out of the frame the moment it arrived, so it
         * is still ours to print now that the result it came in is gone. */
        tick_clear(&s);
        fprintf(stderr, "\ntrain: the run stopped after %ld steps: %s\n", s.steps,
                s.fault);
        oe_client_close(c);
        return EXIT_FAIL;
    }
    secs = now_s() - s.t0;

    /* Nothing goes to stdout while a half-drawn tick is on the line. */
    tick_clear(&s);
    printf("\n");
    curve_print(&cv);
    printf("\n%ld episodes " DOT " %ld steps " DOT " %.1f s " DOT " %ld steps/s " DOT
           " final avg %.2f\n",
           (long) episodes, s.steps, secs,
           (secs > 0.0) ? (long) ((double) s.steps / secs + 0.5) : 0L, curve_final(&cv));
    if (extra[0] != '\0') {
        printf("%s\n", extra);
    }

    oe_client_close(c);
    return EXIT_OK;
}
