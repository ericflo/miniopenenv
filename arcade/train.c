/* ARCADE — built ON the OpenEnv protocol, not part of the teaching core.
 * envs/ is the other side of this boundary: corpus-coupled oracles that may
 * not change, because tests diff their bytes against recordings. Delete this
 * directory and no corpus case, oracle verdict or generated ledger in this
 * repository changes: the one oracle that names a file here skips without it.
 * These are ordinary downstream environments, written with the same public
 * API any stranger gets: <openenv/openenv.h>, oe_main, and nothing else. */

/* train.c — ten learners, one socket. Not protocol; see docs/TOUR.md.
 *
 * It opens a WebSocket to an arcade server and plays until the numbers move.
 * It links no environment and includes no environment's header: every feature
 * it uses was read out of an observation that arrived over the wire, which is
 * why one binary trains ten games and would train an eleventh in Python.
 *
 * READ IT IN PIECES, NOT END TO END: a clock and an ASCII curve (1-2), the two
 * calls every learner makes and the Q-learning loop five of them share (3), the
 * ten policies (4-13), and main (14) — argument parsing, one GET /metadata so
 * the trainer never grades the wrong game, and a table of ten rows. Nothing
 * here is clever. The interesting part is that ten algorithms sit in one
 * buffer and share nothing with their games but JSON.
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

/* THE SAME CHOICE, OVER A SET SOMEBODY ELSE DECIDED (wave 2, for connect4).
 * `ok` is the mask, and the whole point of this function is where that array
 * comes from: the observation, in a field the env invented, never a rule of
 * the game worked out client-side. Section 12 has the argument. Everything
 * else is eps_greedy — uniform over the ALLOWED actions when it explores,
 * uniform among the tied leaders when it does not. */
static int eps_greedy_masked(const double *v, int n, double eps, rng *r, const bool *ok)
{
    double best  = 0.0;
    long   legal = 0;
    long   ties  = 0;
    int    pick  = -1;
    int    i;

    for (i = 0; i < n; i++) {
        legal += ok[i] ? 1 : 0;
    }
    if (legal == 0) {
        return 0;   /* a board with no legal column is a board that said done */
    }
    if (rng_unit(r) < eps) {
        long k = rng_below(r, legal);

        for (i = 0; i < n; i++) {
            if (ok[i] && k-- == 0) {
                return i;
            }
        }
        return 0;
    }
    for (i = 0; i < n; i++) {
        if (!ok[i]) {
            continue;
        }
        if (pick < 0 || v[i] > best) {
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
    return (pick < 0) ? 0 : pick;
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
 * two ends beside the word `curve` costs one line of C and one of output, and
 * it is the numbers — not the hashes — that carry the size.
 *
 * THE X AXIS IS NAMED BY THE GAME, because seven of the ten learn across
 * episodes and three do not. Bandit's player is new every episode, so its
 * learning happens INSIDE one and its curve is the mean payout at each pull
 * over every visit — the oldest plot in the subject; blackjack and kuhn deal
 * hands rather than run episodes, and kuhn's number is not a return at all.
 * Naming the axis costs two strings and stops the transcript from lying.
 *
 * AND ONE CURVE WINS DOWNWARD (wave 2). Kuhn's number is exploitability — what
 * a perfect answer would take off its average strategy — so its run gets
 * BETTER as the number gets SMALLER, while a tall bar means "the best bucket
 * of this run" on the nine plates beside it. So a game may declare that its
 * value falls: the bars then fill toward the run's own smallest bucket, the
 * header writes its span top-first and says `down to`, and forty hashes keeps
 * the one meaning it has everywhere else. A branch, not a second format — the
 * nine rising plates print exactly the bytes they printed before it existed.
 * ========================================================================== */

#define BUCKETS 10
#define BAR_MAX 40

typedef struct {
    double      sum[BUCKETS];
    long        n[BUCKETS];
    long        span;      /* how many units the ten buckets divide  */
    const char *unit;      /* what one of them is: episodes, pulls   */
    const char *value;     /* what the number in each row averages   */
    bool        falls;     /* smaller is better: bars fill toward it */
} curve;

static void curve_begin(curve *cv, long span, const char *unit, const char *value)
{
    memset(cv, 0, sizeof *cv);
    cv->span  = span;
    cv->unit  = unit;
    cv->value = value;
}

/* Said out loud by the one game it is true of, never inferred: a rising curve
 * that dips at the end is not a falling one. */
static void curve_wins_downward(curve *cv)
{
    cv->falls = true;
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
     * out identical, in which case every bar is one hash and no scale applies.
     * A falling curve names its ends the way it travels — `0.31 down to 0.02`
     * — so the words that reverse the reading arrive before the bars do. */
    if (hi > lo) {
        printf("%-18s%10s   curve  (bars span %.2f %s %.2f)\n", cv->unit, cv->value,
               cv->falls ? hi : lo, cv->falls ? "down to" : "to", cv->falls ? lo : hi);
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
            hashes = (int) ((double) BAR_MAX * (cv->falls ? hi - avg : avg - lo)
                                / (hi - lo)
                            + 0.5);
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
 * 3. The two calls, and the loop six games share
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
 * SIZED BY THE LARGEST MEMBER OF THE FAMILY, AND EACH CONSTANT SAYS WHICH ONE.
 * 288 states is snake's danger bits crossed with a heading and a food
 * direction; 4 actions is 2048's four pushes and maze's four steps. WAVE 2
 * MOVED NEITHER: connect4 has seven columns and was expected to widen this,
 * but its table holds one value per POSITION and not a row per column
 * (section 12), so the widest row is still four and the stride is
 * `q->actions`. Nothing here allocates: only src/wire/arena.c does. */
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

/* --- what a bucket of episodes came to -------------------------------------
 * Won, drew, lost: what blackjack and connect4 both print over their last
 * bucket, and neither's word for the middle one is the other's — a push is a
 * draw with better manners. Both pay +1, 0 or -1 exactly, so no epsilon. */
typedef struct {
    long win;
    long draw;
    long loss;
} tally;

static void tally_add(tally *t, double ret)
{
    if (ret > 0.0) {
        t->win += 1;
    } else if (ret < 0.0) {
        t->loss += 1;
    } else {
        t->draw += 1;
    }
}

static double tally_pct(long part, const tally *t)
{
    long all = t->win + t->draw + t->loss;

    return (all > 0) ? 100.0 * (double) part / (double) all : 0.0;
}

/* --- the loop five of the ten run ------------------------------------------
 * FIVE GAMES, ONE ALGORITHM, AND THE DIFFERENCE IS A PAIR OF EYES. Balancing a
 * pole, chasing food, merging tiles, walking a maze and chasing a ball are the
 * same twelve lines: turn the observation into a state number, ask the table,
 * step, learn. What each game supplies is `eyes` — its own way of reading a
 * JSON object as one integer — and four constants. Everything a policy knows
 * about its game is in that function; everything it knows about learning is
 * here. */

/* `ctx` is whatever a game must remember between observations (snake's
 * heading, maze's picture of the walls; cart-pole and pong need nothing).
 * `fresh` marks the observation that came back from reset, and `last` is the
 * action that produced it, or -1 when there was none — 2048 has to know. */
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
    /* ONE WORLD, REPLAYED: maze resets with the same seed every episode,
     * because a table indexed by (x, y) is a map of one maze. Every other game
     * advances it and meets a fresh start state, board or serve. */
    bool one_world;
} qgame;

typedef struct {
    double best_return;    /* the best episode of the run               */
    double watch_max;      /* the largest `watch_key` value ever seen    */
    double watch_last_avg;   /* its mean over the final bucket's episodes  */
    double watch_sum;
    long   watch_games;
    /* HOW LONG AN EPISODE LASTED is a fact about every game here and the whole
     * claim of one: maze's story is a walk that gets shorter, in steps and not
     * in the return those steps summed to. */
    long   min_steps;
    double steps_first;
    double steps_last;
} qreport;

static bool play_q(session *s, const qgame *g, long episodes, int64_t seed, curve *cv,
                   void *ctx, qtable *q, qreport *rep)
{
    long first_n = 0;
    rng  r;
    long ep;

    r.s = (uint64_t) seed;
    memset(q, 0, sizeof *q);
    memset(rep, 0, sizeof *rep);
    q->states  = g->states;
    q->actions = g->actions;

    sess_clock_start(s);
    for (ep = 0; ep < episodes; ep++) {
        const oe_json *obs     = sess_reset(s, g->one_world ? seed : seed + ep);
        double         eps     = eps_at(ep, episodes, g->eps_from, g->eps_to);
        double         ret     = 0.0;
        double         watched = 0.0;
        long           len     = 0;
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
            len += 1;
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
        if (rep->min_steps == 0 || len < rep->min_steps) {
            rep->min_steps = len;
        }
        if (ep < episodes / BUCKETS) {
            rep->steps_first += (double) len;
            first_n += 1;
        }
        if (ep >= episodes - episodes / BUCKETS) {
            rep->watch_sum += watched;
            rep->watch_games += 1;
            rep->steps_last += (double) len;
        }
        curve_add(cv, ep, ret);
        tick(s, "episode", ep + 1, episodes, cv->value, curve_final(cv));
    }
    if (first_n > 0) {
        rep->steps_first /= (double) first_n;
    }
    if (rep->watch_games > 0) {
        rep->watch_last_avg = rep->watch_sum / (double) rep->watch_games;
        rep->steps_last /= (double) rep->watch_games;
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
    static const qgame POLE = { "push", NULL, POLE_STATES, POLE_ACTIONS, 1.00,
                                0.05,   0.10, 0.99,        pole_eyes,    false };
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
                                 0.05,   0.20,    0.90,         snake_eyes,    false };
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
                                 0.02,  0.02,       0.95,         g2048_eyes,    false };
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
 * 9. blackjack — the textbook's method, on the textbook's game
 *
 * Sutton & Barto's Example 5.1, and the method is theirs too: every-visit
 * Monte Carlo control. No alpha and no gamma, because a hand pays once at the
 * end and the return IS that payment. Q(s, a) is the plain average of what
 * every hand containing that pair went on to win — the oldest answer there is
 * to "what is this worth", and it models no dealer, deck or probability.
 *
 * THE TABLE IS THE BOOK'S: player twelve through twenty-one, the dealer's
 * up-card, and whether an ace is doing eleven's work. 200 states, two actions.
 *
 * AND BELOW TWELVE IT HITS BY RULE, WHICH IS A PROGRAMMED CHOICE AND SAYS SO.
 * No single card busts eleven, so standing under twelve is never right and the
 * book leaves those hands out of the table rather than pay to learn them. A
 * decision written here and not one the curve found, and the couplet in
 * section 14 says which: a programmed choice dressed as a learned one is the
 * dishonesty these transcripts exist to refuse.
 *
 * THE CURVE CLIMBS AND THEN STOPS BELOW ZERO. Against a dealer who stands on
 * every seventeen, a player with no doubling, no splitting and no insurance
 * loses money by playing WELL: the prize is losing less, and a transcript that
 * reached zero would be a bug in this file.
 * ========================================================================== */

#define BJ_LOW      12   /* under this it hits by rule; the table starts here */
#define BJ_SUMS     10   /* twelve through twenty-one                         */
#define BJ_UPS      10   /* the dealer's up-card, the ace counted one         */
#define BJ_STATES   (BJ_SUMS * BJ_UPS * 2)
#define BJ_ACTIONS  2
#define BJ_EPS_FROM 1.00
#define BJ_EPS_TO   0.05

/* The longest trail of decisions a hand can hold. Every card adds at least one
 * to the hard total, so a player who never stands busts long before this. */
#define BJ_TRAIL 24

/* The book's state, read out of the observation and out of nothing else. -1
 * means "not a decision this table holds", which is every hand under twelve. */
static int bj_look(const oe_json *obs)
{
    int sum = (int) oe_obj_get_int(obs, "player_sum", 0);
    int up  = (int) oe_obj_get_int(obs, "dealer_up", 1);
    int ace = oe_obj_get_bool(obs, "usable_ace", false) ? 1 : 0;

    if (sum < BJ_LOW || sum >= BJ_LOW + BJ_SUMS || up < 1 || up > BJ_UPS) {
        return -1;
    }
    return ((sum - BJ_LOW) * BJ_UPS + (up - 1)) * 2 + ace;
}

static bool play_blackjack(session *s, long episodes, int64_t seed, curve *cv,
                           char *extra, size_t extra_n)
{
    qtable q;   /* the shared table, for its values only: this has no alpha */
    long   visits[BJ_STATES * BJ_ACTIONS];
    tally  last;
    rng    r;
    long   hand;

    r.s = (uint64_t) seed;
    memset(&q, 0, sizeof q);
    memset(visits, 0, sizeof visits);
    memset(&last, 0, sizeof last);
    q.states  = BJ_STATES;
    q.actions = BJ_ACTIONS;
    /* A blackjack player deals hands. It does not run episodes, and the header
     * of its own chart is not the place to pretend otherwise. */
    curve_begin(cv, episodes, "hands", "avg return");

    printf("run       %ld hands " DOT " seed %ld " DOT " eps %.2f->%.2f " DOT
           " sample-average returns " DOT " no alpha, no gamma\n",
           episodes, (long) seed, BJ_EPS_FROM, BJ_EPS_TO);

    sess_clock_start(s);
    for (hand = 0; hand < episodes; hand++) {
        const oe_json *obs = sess_reset(s, seed + hand);
        double         eps = eps_at(hand, episodes, BJ_EPS_FROM, BJ_EPS_TO);
        double         ret = 0.0;
        int            trail_s[BJ_TRAIL];
        int            trail_a[BJ_TRAIL];
        int            took = 0;
        long           step;
        int            i;

        if (obs == NULL) {
            return false;
        }
        for (step = 0; step < EPISODE_STEP_CAP; step++) {
            outcome o;
            int     st = bj_look(obs);
            int     a  = 1;   /* the rule, under twelve: take the card */

            if (st >= 0) {
                a = eps_greedy(q_row(&q, st), BJ_ACTIONS, eps, &r);
                if (took < BJ_TRAIL) {
                    trail_s[took] = st;
                    trail_a[took] = a;
                    took += 1;
                }
            }
            obs = sess_step_int(s, "hit", a, &o);
            if (obs == NULL) {
                return false;
            }
            ret += o.reward;
            if (o.done) {
                break;
            }
        }
        /* THE WHOLE OF THE LEARNING, AND IT IS FOUR LINES. The hand paid `ret`;
         * every decision it took is credited with that one number; each pair's
         * estimate is the running mean of the hands it appeared in. A hit that
         * survived paid nothing on its own, which is why the credit comes from
         * the end of the hand and never from the step. */
        for (i = 0; i < took; i++) {
            double *row = q_row(&q, trail_s[i]);
            long   *n   = &visits[trail_s[i] * BJ_ACTIONS + trail_a[i]];

            *n += 1;
            row[trail_a[i]] += (ret - row[trail_a[i]]) / (double) *n;
        }
        if (hand >= episodes - episodes / BUCKETS) {
            tally_add(&last, ret);
        }
        curve_add(cv, hand, ret);
        tick(s, "hand", hand + 1, episodes, cv->value, curve_final(cv));
    }

    (void) snprintf(extra, extra_n,
                    "won %.1f%% " DOT " pushed %.1f%% " DOT " lost %.1f%% over the "
                    "last bucket " DOT " the dealer stands on every 17",
                    tally_pct(last.win, &last), tally_pct(last.draw, &last),
                    tally_pct(last.loss, &last));
    return true;
}

/* =============================================================================
 * 10. maze — one world, grown from the seed, learned by bumping into it
 *
 * THE SEED DOES NOT ADVANCE, AND THAT IS THE PLATE. Every other game here
 * meets a new ladder, start state or board every episode; this one resets with
 * the SAME number two thousand times, because a table indexed by (x, y) is a
 * map of one maze and what this transcript shows is a map being drawn. Pass a
 * different --seed and the walls move and the learner is lost again, which is
 * the honest reading of "procedurally generated".
 *
 * THE REWARD SAYS ALMOST NOTHING. A step costs a hundredth whether it moved
 * the walker or walked it into a wall, and only the goal pays, so the early
 * buckets sit flat against the 250-step cap with nothing to learn from yet.
 * What breaks the deadlock is that a table of zeros is OPTIMISTIC — a move
 * never tried beats one that has cost a hundredth — so the greedy half of the
 * policy sweeps the maze itself and the epsilon only hurries it along.
 *
 * THE FINALE PRINTS THE MAZE'S OWN ANSWER beside the walk, from a
 * breadth-first search over the picture the walker was already shown.
 * REPORTING and not policy — the learner never sees it, the same licence
 * bandit's ladder line has.
 * ========================================================================== */

#define MAZE_SIDE    15                        /* the env's grid, and this      */
#define MAZE_STATES  (MAZE_SIDE * MAZE_SIDE)   /* table's stride: 225 of 288    */
#define MAZE_ACTIONS 4

/* Copied: the observation it arrived in dies at the next call, and the BFS
 * that frames the finale runs after the last one. */
typedef struct {
    char grid[GRID_MAX];
    int  w;
    int  h;
    int  gx;
    int  gy;
} maze_eye;

static int maze_eyes(const oe_json *obs, void *ctx, bool fresh, int last)
{
    maze_eye   *v = (maze_eye *) ctx;
    const char *g = oe_obj_get_str(obs, "grid", "");
    size_t      n = (g != NULL) ? strlen(g) : 0;
    const char *nl;

    (void) fresh;   /* both facts this needs are in the observation in front */
    (void) last;    /* of it: where the walker is, and where the walls are   */
    if (n > sizeof v->grid - 1) {
        n = sizeof v->grid - 1;
    }
    memcpy(v->grid, g, n);
    v->grid[n] = '\0';
    nl         = strchr(v->grid, '\n');
    v->w       = (nl != NULL) ? (int) (nl - v->grid) : (int) n;
    v->h       = (v->w > 0) ? (int) ((n + 1) / (size_t) (v->w + 1)) : 0;
    v->gx      = (int) oe_obj_get_int(obs, "goal_x", 0);
    v->gy      = (int) oe_obj_get_int(obs, "goal_y", 0);
    /* The position and nothing else. A learner with this state knows where it
     * is standing and has no idea what a wall is until it walks into one. */
    return (int) oe_obj_get_int(obs, "y", 0) * MAZE_SIDE
           + (int) oe_obj_get_int(obs, "x", 0);
}

/* The maze's own answer: fewest steps from the corner the walker starts in to
 * the corner marked G, breadth-first over the characters the env drew. '#' is
 * the only wall ('A' and 'G' stand on floor) and -1 would mean no way through,
 * which this env's carver proves cannot happen. */
static long maze_shortest(const maze_eye *v)
{
    static const int DX[MAZE_ACTIONS] = { 0, 1, 0, -1 };
    static const int DY[MAZE_ACTIONS] = { -1, 0, 1, 0 };
    unsigned char    seen[GRID_MAX];
    short            queue[GRID_MAX];
    short            dist[GRID_MAX];
    long             head  = 0;
    long             tail  = 0;
    int              cells = v->w * v->h;
    int              i;

    if (v->w < 3 || v->h < 3 || cells > GRID_MAX) {
        return -1;
    }
    for (i = 0; i < cells; i++) {
        seen[i] = 0;
        dist[i] = 0;
    }
    seen[v->w + 1] = 1;   /* (1, 1), where 'A' stands after every reset */
    queue[tail++]  = (short) (v->w + 1);
    while (head < tail) {
        int here = queue[head++];
        int x    = here % v->w;
        int y    = here / v->w;
        int d;

        if (x == v->gx && y == v->gy) {
            return dist[here];
        }
        for (d = 0; d < MAZE_ACTIONS; d++) {
            int nx = x + DX[d];
            int ny = y + DY[d];
            int at = ny * v->w + nx;

            if (nx < 0 || ny < 0 || nx >= v->w || ny >= v->h || seen[at] != 0) {
                continue;
            }
            if (v->grid[ny * (v->w + 1) + nx] == '#') {
                continue;
            }
            seen[at]      = 1;
            dist[at]      = (short) (dist[here] + 1);
            queue[tail++] = (short) at;
        }
    }
    return -1;
}

static bool play_maze(session *s, long episodes, int64_t seed, curve *cv, char *extra,
                      size_t extra_n)
{
    static const qgame MAZE = { "move", NULL, MAZE_STATES, MAZE_ACTIONS, 1.00,
                                0.05,   0.20, 0.95,        maze_eyes,    true };
    maze_eye           eye;
    qtable             q;
    qreport            rep;

    memset(&eye, 0, sizeof eye);
    print_run_q(episodes, seed, &MAZE);
    printf(" " DOT " one maze, replayed every episode\n");
    if (!play_q(s, &MAZE, episodes, seed, cv, &eye, &q, &rep)) {
        return false;
    }
    /* An episode here ends at the goal or at the 250-step cap and nowhere
     * else, so a best walk under the cap is a walk that arrived. */
    (void) snprintf(extra, extra_n,
                    "shortest path %ld steps " DOT " best walk %ld " DOT
                    " first bucket averaged %.0f steps to done, last %.0f",
                    maze_shortest(&eye), rep.min_steps, rep.steps_first,
                    rep.steps_last);
    return true;
}

/* =============================================================================
 * 11. pong — the metric is the game
 *
 * A return pays +1 and the miss that ends the episode pays -1, so an episode's
 * return IS its rally less the point it lost: `avg return` going up and the
 * rally getting longer are one number, and nothing had to be invented to plot.
 *
 * 126 BOXES, AND THE FIRST FACT CARRIES THEM. Where the ball is relative to
 * the paddle, in seven slices whose middle edges straddle the paddle's own
 * half-height; then how far away in three, which way it travels in two, and
 * climbing, level or falling in three. The learner never sees the court — it
 * sees a gap and a direction: enough to be in the right place, not enough to
 * decide where to put the ball once it is there.
 * ========================================================================== */

#define PONG_ROWS    7   /* slices of (ball_y - paddle_y)         */
#define PONG_LANES   3   /* slices of ball_x                      */
#define PONG_WAYS    2   /* coming at the paddle, or going away   */
#define PONG_CLIMBS  3   /* falling, level, rising                */
#define PONG_STATES  (PONG_ROWS * PONG_LANES * PONG_WAYS * PONG_CLIMBS)
#define PONG_ACTIONS 3

static int pong_eyes(const oe_json *obs, void *ctx, bool fresh, int last)
{
    /* The middle four edges straddle the paddle's half-height of 0.08: slice
     * three is dead centre, two and four are still on the paddle, one and five
     * are the misses a single move would have saved, and the ends are
     * trouble. y grows DOWNWARDS, so a positive gap wants action 2. */
    static const double GAP_EDGE[6]  = { -0.16, -0.08, -0.025, 0.025, 0.08, 0.16 };
    static const double LANE_EDGE[2] = { 0.34, 0.67 };

    double gap = oe_obj_get_real(obs, "ball_y", 0.0)
                 - oe_obj_get_real(obs, "paddle_y", 0.0);
    double vy    = oe_obj_get_real(obs, "ball_vy", 0.0);
    int    row   = slice(gap, GAP_EDGE, 6);
    int    lane  = slice(oe_obj_get_real(obs, "ball_x", 0.0), LANE_EDGE, 2);
    int    way   = (oe_obj_get_real(obs, "ball_vx", 0.0) < 0.0) ? 0 : 1;
    int    climb = (vy < 0.0) ? 0 : ((vy > 0.0) ? 2 : 1);

    (void) ctx;     /* five doubles and a count arrive every step, so this  */
    (void) fresh;   /* game remembers nothing and reconstructs nothing      */
    (void) last;
    return ((row * PONG_LANES + lane) * PONG_WAYS + way) * PONG_CLIMBS + climb;
}

static bool play_pong(session *s, long episodes, int64_t seed, curve *cv, char *extra,
                      size_t extra_n)
{
    static const qgame PONG = { "paddle", "rally", PONG_STATES, PONG_ACTIONS, 1.00,
                                0.05,     0.20,    0.95,        pong_eyes,    false };
    qtable             q;
    qreport            rep;

    print_run_q(episodes, seed, &PONG);
    printf("\n");
    if (!play_q(s, &PONG, episodes, seed, cv, NULL, &q, &rep)) {
        return false;
    }
    (void) snprintf(extra, extra_n,
                    "longest rally %.0f returns " DOT " first bucket averaged %.1f, "
                    "last %.1f " DOT " %d of %d boxes visited",
                    rep.watch_max, bucket_avg(cv, 0), bucket_avg(cv, BUCKETS - 1),
                    q_seen(&q), PONG_STATES);
    return true;
}

/* =============================================================================
 * 12. connect4 — the opponent lives in the env, and legal_actions is a field
 *
 * THE LESSON THIS POLICY CARRIES IS IN c4_legal: the columns it may drop into
 * arrived IN THE OBSERVATION, in a field the env invented called
 * `legal_actions`. The protocol has never heard of it — no action-mask
 * message, no mask flag on a step, nothing in the wire spec that knows those
 * integers mean "legal". Working legality out from the rules instead would
 * still play legal moves and would have stopped demonstrating the one thing
 * this plate is for. Drop the mask and it does not quietly get worse: the
 * first drop into a full column earns an EXECUTION_ERROR frame and stops.
 *
 * THE VALUE IS OF THE POSITION AFTER THE DROP, AND THE FIRST VERSION LOST 91%
 * OF ITS GAMES BECAUSE IT WAS NOT. That one was Q(state, column) over five
 * facts about the board as it stood — could I complete four, must I block one,
 * my longest line, its longest line, is the centre open — which is the defect
 * section 7 records for 2048, in a game where it is easier to see. Not one of
 * the five is about a COLUMN, and "there is a four to be taken" cannot tell a
 * table WHICH column takes it, so the most it can hold is a favourite column
 * per kind of position: it won 8.6% of its last five hundred games and drew a
 * flat line with noise on it.
 *
 * So the table is indexed by the position MY DROP WOULD LEAVE: same five
 * facts, still 72, read off the board with my disc already in it, so every
 * column gets its own answer and "take the four" and "fill the square it
 * needed" become things this shape of table can say. Sutton & Barto's
 * afterstate value, 6.8, and why this game does not ride play_q.
 * ========================================================================== */

#define C4_COLS     7
#define C4_ROWS     6
#define C4_CELLS    (C4_COLS * C4_ROWS)
#define C4_LINES    3   /* the longest run of one colour, clamped to 1..3 */
#define C4_STATES   (2 * 2 * C4_LINES * C4_LINES * 2)
#define C4_ME       1
#define C4_IT       2
#define C4_ALPHA    0.15
#define C4_GAMMA    0.95
#define C4_EPS_FROM 1.00
#define C4_EPS_TO   0.05

/* Where a disc dropped into `col` comes to rest, or -1 for a column with no
 * room left in it. */
static int c4_land(const unsigned char *cells, int col)
{
    int row;

    for (row = C4_ROWS - 1; row >= 0; row--) {
        if (cells[row * C4_COLS + col] == 0) {
            return row;
        }
    }
    return -1;
}

/* The longest run of `who` through (row, col), counting both ways along each
 * of the four axes. One walk answers two questions: over a cell already filled
 * it measures a line, and over a disc put there on trial it says whether the
 * drop would complete four. */
static int c4_run(const unsigned char *cells, int row, int col, int who)
{
    static const int DR[4] = { 0, 1, 1, 1 };
    static const int DC[4] = { 1, 0, 1, -1 };
    int              best  = 0;
    int              d;

    for (d = 0; d < 4; d++) {
        int run = 1;
        int s;

        for (s = -1; s <= 1; s += 2) {
            int r = row + s * DR[d];
            int c = col + s * DC[d];

            while (r >= 0 && r < C4_ROWS && c >= 0 && c < C4_COLS
                   && cells[r * C4_COLS + c] == (unsigned char) who) {
                run += 1;
                r += s * DR[d];
                c += s * DC[d];
            }
        }
        if (run > best) {
            best = run;
        }
    }
    return best;
}

/* Would a disc of `who` dropped into `col` make four? Two writes to a
 * forty-two byte board, and the second one takes it straight back out. */
static bool c4_wins(unsigned char *cells, int col, int who)
{
    int  row = c4_land(cells, col);
    bool four;

    if (row < 0) {
        return false;
    }
    cells[row * C4_COLS + col] = (unsigned char) who;
    four                       = c4_run(cells, row, col, who) >= 4;
    cells[row * C4_COLS + col] = 0;
    return four;
}

/* One when a side has no discs down, so an empty board reads 1 and not 0: the
 * state wants a number in 1..3, and a fourth would have ended the game. */
static int c4_longest(const unsigned char *cells, int who)
{
    int best = 1;
    int i;

    for (i = 0; i < C4_CELLS; i++) {
        if (cells[i] == (unsigned char) who) {
            int run = c4_run(cells, i / C4_COLS, i % C4_COLS, who);

            if (run > best) {
                best = run;
            }
        }
    }
    return (best > C4_LINES) ? C4_LINES : best;
}

/* The lowest column in which the env would complete ITS four right now, or -1.
 * Its opponent tries its own win first and takes the lowest qualifying column,
 * so this is not a guess: it is the move about to be made unless that square
 * is taken. Reporting only — the finale counts threats with it, and the value
 * table is never shown it. */
static int c4_threat(unsigned char *cells)
{
    int col;

    for (col = 0; col < C4_COLS; col++) {
        if (c4_wins(cells, col, C4_IT)) {
            return col;
        }
    }
    return -1;
}

/* Six rows of seven joined by newlines, top row first, so cell i of row r is
 * at r * 8 + i: the only thing this file knows about how the env draws. */
static void c4_read(const oe_json *obs, unsigned char *cells)
{
    const char *b = oe_obj_get_str(obs, "board", "");
    size_t      n = (b != NULL) ? strlen(b) : 0;
    int         i;

    for (i = 0; i < C4_CELLS; i++) {
        size_t at = (size_t) (i / C4_COLS) * (size_t) (C4_COLS + 1)
                    + (size_t) (i % C4_COLS);
        char   c  = (at < n) ? b[at] : '.';

        cells[i] = (unsigned char) ((c == 'X') ? C4_ME : ((c == 'O') ? C4_IT : 0));
    }
}

/* THE MASK, AND THE WHOLE BOUNDARY IN ONE FUNCTION. Nothing below is special
 * and that is the point: `legal_actions` is fetched with oe_obj_get, walked
 * with oe_at and read with oe_as_int, the three calls 2048 uses for its
 * tiles. The protocol carried an array; what it MEANT was the env's to say. */
static void c4_legal(const oe_json *obs, bool *ok)
{
    const oe_json *legal = oe_obj_get(obs, "legal_actions");
    size_t         n     = oe_len(legal);
    size_t         i;

    for (i = 0; i < (size_t) C4_COLS; i++) {
        ok[i] = false;
    }
    for (i = 0; i < n; i++) {
        int64_t col = oe_as_int(oe_at(legal, i), -1);

        if (col >= 0 && col < C4_COLS) {
            ok[col] = true;
        }
    }
}

/* The five facts, read off the board AS IT WOULD BE with my disc in `col`.
 * The disc goes in, the position is measured, the disc comes back out. */
static int c4_after(unsigned char *cells, int col)
{
    int row = c4_land(cells, col);
    int mine4;
    int theirs4 = 0;
    int state;
    int c;

    if (row < 0) {
        return 0;
    }
    cells[row * C4_COLS + col] = C4_ME;
    mine4                      = (c4_run(cells, row, col, C4_ME) >= 4) ? 1 : 0;
    for (c = 0; c < C4_COLS && theirs4 == 0; c++) {
        theirs4 = c4_wins(cells, c, C4_IT) ? 1 : 0;
    }
    state = (((mine4 * 2 + theirs4) * C4_LINES + c4_longest(cells, C4_ME) - 1) * C4_LINES
             + c4_longest(cells, C4_IT) - 1)
                * 2
            + ((c4_land(cells, C4_COLS / 2) >= 0) ? 1 : 0);
    cells[row * C4_COLS + col] = 0;
    return state;
}

/* Score every legal column by the position it would leave, then choose among
 * those scores the way every other game here chooses among actions.
 * `state_out` is the afterstate picked: the row the update below belongs to. */
static int c4_choose(qtable *v, unsigned char *cells, const bool *ok, double eps, rng *r,
                     int *state_out)
{
    double score[C4_COLS];
    int    at[C4_COLS];
    int    col;
    int    pick;

    for (col = 0; col < C4_COLS; col++) {
        at[col]    = ok[col] ? c4_after(cells, col) : 0;
        score[col] = q_row(v, at[col])[0];
    }
    pick       = eps_greedy_masked(score, C4_COLS, eps, r, ok);
    *state_out = at[pick];
    return pick;
}

/* What the best column on offer here is worth: the bootstrap. */
static double c4_best(qtable *v, unsigned char *cells, const bool *ok)
{
    double best = 0.0;
    bool   any  = false;
    int    col;

    for (col = 0; col < C4_COLS; col++) {
        double s;

        if (!ok[col]) {
            continue;
        }
        s = q_row(v, c4_after(cells, col))[0];
        if (!any || s > best) {
            best = s;
            any  = true;
        }
    }
    return best;
}

static bool play_connect4(session *s, long episodes, int64_t seed, curve *cv,
                          char *extra, size_t extra_n)
{
    unsigned char cells[C4_CELLS];
    bool          ok[C4_COLS];
    qtable        v;
    tally         last;
    rng           r;
    long          threats = 0;
    long          blocked = 0;
    long          game;

    r.s = (uint64_t) seed;
    memset(&v, 0, sizeof v);
    memset(&last, 0, sizeof last);
    v.states  = C4_STATES;
    v.actions = 1;   /* one value per position; the column is not an index here */

    printf("run       %ld games " DOT " seed %ld " DOT " eps %.2f->%.2f " DOT
           " alpha %.2f " DOT " gamma %.2f " DOT " masked by legal_actions\n",
           episodes, (long) seed, C4_EPS_FROM, C4_EPS_TO, C4_ALPHA, C4_GAMMA);

    sess_clock_start(s);
    for (game = 0; game < episodes; game++) {
        const oe_json *obs   = sess_reset(s, seed + game);
        double         eps   = eps_at(game, episodes, C4_EPS_FROM, C4_EPS_TO);
        double         ret   = 0.0;
        bool           final = (game >= episodes - episodes / BUCKETS);
        long           step;

        if (obs == NULL) {
            return false;
        }
        for (step = 0; step < EPISODE_STEP_CAP; step++) {
            outcome o;
            double *cell;
            double  target;
            int     state = 0;
            int     block;
            int     col;

            c4_read(obs, cells);
            c4_legal(obs, ok);
            block = c4_threat(cells);
            col   = c4_choose(&v, cells, ok, eps, &r, &state);
            /* Measured, never vibed: a threat is a step where the env could
             * have completed four next, and blocking is playing that column.
             * Counted over the final bucket, the win rate's own window. */
            if (final && block >= 0) {
                threats += 1;
                blocked += (col == block) ? 1 : 0;
            }

            obs = sess_step_int(s, "col", col, &o);
            if (obs == NULL) {
                return false;
            }
            /* ONE STEP IS A WHOLE TURN — the env answers inside it — so the
             * reward and the next position already carry the reply. */
            target = o.reward;
            if (!o.done) {
                c4_read(obs, cells);
                c4_legal(obs, ok);
                target += C4_GAMMA * c4_best(&v, cells, ok);
            }
            cell = q_row(&v, state);
            *cell += C4_ALPHA * (target - *cell);
            ret += o.reward;
            if (o.done) {
                break;
            }
        }
        if (final) {
            tally_add(&last, ret);
        }
        curve_add(cv, game, ret);
        tick(s, "game", game + 1, episodes, cv->value, curve_final(cv));
    }

    (void) snprintf(extra, extra_n,
                    "won %.1f%% " DOT " lost %.1f%% " DOT " drew %.1f%% over the last "
                    "bucket " DOT " blocked %.1f%% of the threats it was shown",
                    tally_pct(last.win, &last), tally_pct(last.loss, &last),
                    tally_pct(last.draw, &last),
                    (threats > 0) ? 100.0 * (double) blocked / (double) threats : 0.0);
    return true;
}

/* =============================================================================
 * 13. kuhn — regret matching, and the curve that wins downward
 *
 * NOT Q-LEARNING, AND NOT FOR VARIETY. In poker there is no best action to
 * find: against a seat that always folds you should always bet, against one
 * that always calls you should not, so what is learned is a MIXTURE and the
 * target moves while you learn it. Regret matching plays each action in
 * proportion to how much you now wish you had played it, and what converges is
 * not what it plays but the AVERAGE of all of it — kept separately below, and
 * the only strategy ever measured.
 *
 * TWELVE INFORMATION SETS: each seat, each of three cards, and one bit for
 * whether there is a bet in front of it, which is the whole of what a Kuhn
 * player may know. Neither seat's choice ever conditions on the other's card —
 * the env would not tell it and this file does not ask — and that is what
 * makes the average comparable to an equilibrium at all.
 *
 * ONE SAMPLED HAND, BOTH SEATS UPDATED, weighted by how unlikely the line was
 * to be walked: outcome-sampling Monte Carlo counterfactual regret
 * minimisation, with a 0.10 exploration floor so no line is unreachable and
 * every importance weight stays finite.
 *
 * EXPLOITABILITY IS THE CURVE AND IT FALLS. After every hand this file
 * computes, over the game's public rules and none of the env's private state,
 * the best reply to its own average strategy for each seat and adds the two:
 * what a perfect opponent would take, in chips a hand, never negative and zero
 * exactly at an equilibrium. Kuhn's RULES are public vocabulary the way
 * wordle's dictionary is — knowing them is not knowing the cards.
 * ========================================================================== */

#define KUHN_CARDS 3
#define KUHN_ACTS  2                      /* 0 pass, 1 bet one chip           */
#define KUHN_SETS  (2 * KUHN_CARDS * 2)   /* seat x card x facing-a-bet       */
#define KUHN_NODES 3                      /* pbp and pbb are the longest hands */
#define KUHN_FLOOR 0.10

/* One decision, remembered until the hand pays and can be learned from. */
typedef struct {
    int    set;
    int    seat;
    int    act;
    double mix[KUHN_ACTS];    /* the regret-matching strategy here      */
    double roll[KUHN_ACTS];   /* the floored one it actually sampled from */
} kuhn_node;

/* THE ONE BIT OF HISTORY A KUHN PLAYER NEEDS: is there a bet in front of me?
 * Seat 0 opens on "" and answers a raise on "pb"; seat 1 answers a check on
 * "p" and a bet on "b". In all four the last character says it, which is why
 * twelve sets is the whole game and not a simplification of it. */
static int kuhn_set(int seat, int card, const char *history)
{
    size_t n      = (history != NULL) ? strlen(history) : 0;
    int    facing = (n > 0 && history[n - 1] == 'b') ? 1 : 0;
    int    c      = (card < 1) ? 1 : ((card > KUHN_CARDS) ? KUHN_CARDS : card);

    return ((seat & 1) * KUHN_CARDS + (c - 1)) * 2 + facing;
}

/* Probabilities proportional to the positive part of two numbers, uniform when
 * there is none. Fed cumulative regret it is the strategy to play next; fed
 * the accumulated strategy it is the average to be judged on — one function,
 * because it is the same normalisation both times. */
static void kuhn_mix(const double *w, double *out)
{
    double a = (w[0] > 0.0) ? w[0] : 0.0;
    double b = (w[1] > 0.0) ? w[1] : 0.0;

    if (a + b <= 0.0) {
        out[0] = 0.5;
        out[1] = 0.5;
        return;
    }
    out[0] = a / (a + b);
    out[1] = b / (a + b);
}

/* THE DISTANCE LEFT: how much a perfect reply would take off this average
 * strategy, one seat at a time, added together. Kuhn's tree is nine histories
 * over six deals, so a best reply is pencil and paper and not a search.
 *
 * Every number below is COUNTERFACTUAL — it already carries the chance that
 * the deal and the OTHER seat would have brought the hand here — so a set's
 * best action is the larger of its two and a seat's best reply is the sum of
 * those maxima. Seat 1 speaks once a hand, so its six sets are independent;
 * seat 0 may speak twice, so what it does facing a raise is settled first and
 * folded into the opening.
 *
 * At an equilibrium the two replies are worth -1/18 and +1/18 and the sum is
 * zero, which is what makes the sum the quantity worth plotting. */
static double kuhn_gap(const double *sums)
{
    double mix[KUHN_SETS * KUHN_ACTS];
    double deal  = 1.0 / 6.0;
    double total = 0.0;
    int    set;
    int    mine;
    int    theirs;

    for (set = 0; set < KUHN_SETS; set++) {
        kuhn_mix(sums + set * KUHN_ACTS, mix + set * KUHN_ACTS);
    }

    /* SEAT 1: six sets, each of them on its own path through the tree. */
    for (mine = 1; mine <= KUHN_CARDS; mine++) {
        double check[KUHN_ACTS] = { 0.0, 0.0 };   /* it was checked to      */
        double faced[KUHN_ACTS] = { 0.0, 0.0 };   /* it was bet into        */

        for (theirs = 1; theirs <= KUHN_CARDS; theirs++) {
            const double *open  = mix + kuhn_set(0, theirs, "") * KUHN_ACTS;
            const double *raise = mix + kuhn_set(0, theirs, "pb") * KUHN_ACTS;
            double        win   = (mine > theirs) ? 1.0 : -1.0;

            if (theirs == mine) {
                continue;
            }
            check[0] += deal * open[0] * win;
            check[1] += deal * open[0] * (raise[0] + raise[1] * 2.0 * win);
            faced[0] += deal * open[1] * -1.0;
            faced[1] += deal * open[1] * 2.0 * win;
        }
        total += (check[0] > check[1]) ? check[0] : check[1];
        total += (faced[0] > faced[1]) ? faced[0] : faced[1];
    }

    /* SEAT 0: the opening depends on the answer to a raise, so that goes
     * first and its value is added to the branch that leads there. */
    for (mine = 1; mine <= KUHN_CARDS; mine++) {
        double open[KUHN_ACTS]   = { 0.0, 0.0 };
        double raised[KUHN_ACTS] = { 0.0, 0.0 };

        for (theirs = 1; theirs <= KUHN_CARDS; theirs++) {
            const double *checked = mix + kuhn_set(1, theirs, "p") * KUHN_ACTS;
            const double *called  = mix + kuhn_set(1, theirs, "b") * KUHN_ACTS;
            double        win     = (mine > theirs) ? 1.0 : -1.0;

            if (theirs == mine) {
                continue;
            }
            raised[0] += deal * checked[1] * -1.0;
            raised[1] += deal * checked[1] * 2.0 * win;
            open[0] += deal * checked[0] * win;
            open[1] += deal * (called[0] + called[1] * 2.0 * win);
        }
        open[0] += (raised[0] > raised[1]) ? raised[0] : raised[1];
        total += (open[0] > open[1]) ? open[0] : open[1];
    }
    return total;
}

/* THE UPDATE, WHICH IS THE ALGORITHM. One hand was sampled and both seats
 * learn from it. Each decision in it needs two quantities:
 *
 *   W  what the hand paid the seat that made this decision, carrying the OTHER
 *      seat's probabilities and divided by how likely the sampling policy was
 *      to walk this line at all — the division that makes one sampled hand an
 *      unbiased estimate of a subtree, and why the floor may never be zero.
 *   T  the seat's OWN probabilities from just after this decision to the end,
 *      turning "the hand paid this" into "this decision was worth that much".
 *
 * The action taken gains the regret it did not have to feel, W*T*(1 - p); the
 * one not taken loses W*T*p. Positive cumulative regret is a wish, and next
 * hand's strategy is proportional to the wishes.
 *
 * SEPARATELY, AND THIS IS THE PART THAT CONVERGES, `sums` accumulates each
 * set's strategy weighted by how likely the seat's own play was to reach it.
 * The current strategy wanders forever and is under no obligation to settle;
 * the average is the object an equilibrium can be measured against. */
static void kuhn_learn(double *regret, double *sums, const kuhn_node *node, int m,
                       double pot)
{
    double q = 1.0;
    int    k;
    int    j;

    for (k = 0; k < m; k++) {
        q *= node[k].roll[node[k].act];
    }
    if (q <= 0.0) {
        return;   /* the floor rules this out; a division does not care */
    }
    for (k = 0; k < m; k++) {
        int    seat   = node[k].seat;
        int    act    = node[k].act;
        double theirs = 1.0;   /* the other seat, over the whole hand    */
        double tail   = 1.0;   /* this seat, after this decision         */
        double mine   = 1.0;   /* this seat, before it                   */
        double before = 1.0;   /* what was sampled before it, either seat */
        double w;

        for (j = 0; j < m; j++) {
            if (node[j].seat != seat) {
                theirs *= node[j].mix[node[j].act];
            } else if (j > k) {
                tail *= node[j].mix[node[j].act];
            }
            if (j < k) {
                before *= node[j].roll[node[j].act];
                if (node[j].seat == seat) {
                    mine *= node[j].mix[node[j].act];
                }
            }
        }
        /* The env pays SEAT 0's chips and the game is zero-sum, so seat 1's
         * number is that one negated — flipped here rather than asked for. */
        w = ((seat == 0) ? pot : -pot) * theirs / q;
        regret[node[k].set * KUHN_ACTS + act] += w * tail * (1.0 - node[k].mix[act]);
        regret[node[k].set * KUHN_ACTS + (1 - act)] -= w * tail * node[k].mix[act];
        sums[node[k].set * KUHN_ACTS] += mine / before * node[k].mix[0];
        sums[node[k].set * KUHN_ACTS + 1] += mine / before * node[k].mix[1];
    }
}

static bool play_kuhn(session *s, long episodes, int64_t seed, curve *cv, char *extra,
                      size_t extra_n)
{
    double    regret[KUHN_SETS * KUHN_ACTS];
    double    sums[KUHN_SETS * KUHN_ACTS];
    double    mix[KUHN_SETS * KUHN_ACTS];
    kuhn_node node[KUHN_NODES];
    rng       r;
    double    chips = 0.0;
    long      hand;
    int       i;

    r.s = (uint64_t) seed;
    memset(regret, 0, sizeof regret);
    memset(sums, 0, sizeof sums);
    memset(node, 0, sizeof node);
    /* Hands, not episodes; exploitability, not a return; and smaller is
     * better, which the bars and the header both have to know. */
    curve_begin(cv, episodes, "hands", "exploitability");
    curve_wins_downward(cv);

    printf("run       %ld hands " DOT " seed %ld " DOT " regret matching " DOT
           " %.2f exploration floor " DOT " %d information sets\n",
           episodes, (long) seed, KUHN_FLOOR, KUHN_SETS);

    sess_clock_start(s);
    for (hand = 0; hand < episodes; hand++) {
        const oe_json *obs = sess_reset(s, seed + hand);
        double         pot = 0.0;   /* seat 0's chips, on the terminal step */
        int            m   = 0;
        int            step;

        if (obs == NULL) {
            return false;
        }
        /* Three decisions is the longest hand there is, and `node` is that
         * long: a fourth would be a different game. */
        for (step = 0; step < KUHN_NODES; step++) {
            outcome o;
            int     seat = (int) oe_obj_get_int(obs, "to_act", 0);
            int     set  = kuhn_set(seat, (int) oe_obj_get_int(obs, "card", 1),
                                    oe_obj_get_str(obs, "history", ""));
            int     act;

            kuhn_mix(regret + set * KUHN_ACTS, node[m].mix);
            /* The sampling policy: the strategy, floored so that every line
             * keeps a probability and every importance weight stays finite. */
            node[m].roll[0] = KUHN_FLOOR / 2.0 + (1.0 - KUHN_FLOOR) * node[m].mix[0];
            node[m].roll[1] = 1.0 - node[m].roll[0];
            act             = (rng_unit(&r) < node[m].roll[0]) ? 0 : 1;
            node[m].set     = set;
            node[m].seat    = seat;
            node[m].act     = act;
            m += 1;

            obs = sess_step_int(s, "bet", act, &o);
            if (obs == NULL) {
                return false;
            }
            pot += o.reward;
            if (o.done) {
                break;
            }
        }
        kuhn_learn(regret, sums, node, m, pot);
        chips += pot;
        curve_add(cv, hand, kuhn_gap(sums));
        tick(s, "hand", hand + 1, episodes, cv->value, curve_final(cv));
    }

    for (i = 0; i < KUHN_SETS; i++) {
        kuhn_mix(sums + i * KUHN_ACTS, mix + i * KUHN_ACTS);
    }
    /* Three numbers off the average strategy, each beside a fact about the
     * GAME and not about this run: the equilibria are a one-parameter family
     * bluffing a jack somewhere in [0, 1/3] and betting a king at three times
     * that, and calling with a queen one time in three. The frame is the
     * game's, the measurement is this run's, and the distance between them is
     * the first field and the whole claim. */
    (void) snprintf(extra, extra_n,
                    "exploitability %.3f chips a hand " DOT " seat 0 averaged %.3f "
                    "(the equilibrium pays -1/18) " DOT " bluffs a jack %.0f%% " DOT
                    " bets a king %.0f%% " DOT " calls a bet with the queen %.0f%% "
                    "(one in three at equilibrium)",
                    curve_final(cv), chips / (double) episodes,
                    100.0 * mix[kuhn_set(0, 1, "") * KUHN_ACTS + 1],
                    100.0 * mix[kuhn_set(0, 3, "") * KUHN_ACTS + 1],
                    100.0 * mix[kuhn_set(1, 2, "b") * KUHN_ACTS + 1]);
    return true;
}

/* =============================================================================
 * 14. main — ten rows, one clock, one refusal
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
      10000, play_wordle },

    { "blackjack", "BlackjackEnvironment",
      "every-visit Monte Carlo control, 200 states x 2 actions",
      "when to hit and when to stand, from what whole hands paid",
      "hit under twelve by choice (that is a rule here), count cards, or win",
      40000, play_blackjack },

    { "maze",     "MazeEnvironment",
      "tabular Q-learning over position, 225 states x 4 actions",
      "the way through THIS maze, by bumping into every wall of it",
      "carry any of it to another seed: a table of squares is one map",
      2000, play_maze },

    { "pong",     "PongEnvironment",
      "tabular Q-learning, 126 boxes x 3 actions",
      "to be where the ball will arrive, from the gap it can see now",
      "aim its returns, read the english it puts on, or see the court",
      2500, play_pong },

    { "connect4", "Connect4Environment",
      "afterstate values, 72 positions after the drop, masked",
      "which column leaves the better position: taking a four, and stopping one",
      "see a fork coming, plan two moves ahead, or see most of the board",
      5000, play_connect4 },

    { "kuhn",     "KuhnPokerEnvironment",
      "outcome-sampling regret matching, 12 information sets",
      "a mixed strategy for both seats, from what one sampled hand paid",
      "reach Nash, see the other seat's card, or ever stop exploring",
      60000, play_kuhn }
};
/* clang-format on */

#define GAME_COUNT ((int) (sizeof GAMES / sizeof GAMES[0]))

static void usage(FILE *out)
{
    int i;

    fprintf(out, "train - one client, ten learners, all of it over a real WebSocket.\n\n"
                 "usage: train <game> [URL] [--episodes N] [--seed N]\n\n"
                 "  URL           http://host:port of that game's server.\n"
                 "                Default http://127.0.0.1:8000. No TLS here.\n"
                 "  --episodes N  10..1000000. Default is the recorded run.\n"
                 "  --seed N      the trainer's generator, and the seed it resets\n"
                 "                the env with. Default 7.\n\ngames:\n");
    for (i = 0; i < GAME_COUNT; i++) {
        fprintf(out, "  %-10s %s (%ld episodes)\n", GAMES[i].task, GAMES[i].how,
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
    /* 256 stopped being enough at ten games: kuhn's line frames three
     * measurements against three facts about the game and runs near a hundred
     * and ninety bytes, and a truncated one would be quoted as a whole one. */
    char           extra[320];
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
    /* The finale takes the curve's word when the two spans agree: section 3. */
    printf("\n%ld %s " DOT " %ld steps " DOT " %.1f s " DOT " %ld steps/s " DOT
           " final avg %.2f\n", (long) episodes,
           (cv.span == (long) episodes) ? cv.unit : "episodes", s.steps, secs,
           (secs > 0.0) ? (long) ((double) s.steps / secs + 0.5) : 0L, curve_final(&cv));
    if (extra[0] != '\0') {
        printf("%s\n", extra);
    }

    oe_client_close(c);
    return EXIT_OK;
}
