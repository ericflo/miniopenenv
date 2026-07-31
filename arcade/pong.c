/* ARCADE — built ON the OpenEnv protocol, not part of the teaching core.
 * envs/ is the other side of this boundary: corpus-coupled oracles that may
 * not change, because tests diff their bytes against recordings. Delete this
 * directory and no corpus case, oracle verdict or generated ledger in this
 * repository changes: the one oracle that names a file here skips without it.
 * These are ordinary downstream environments, written with the same public
 * API any stranger gets: <openenv/openenv.h>, oe_main, and nothing else. */

/* pong.c — the oldest arcade game there is, with one of the two paddles taken
 * away. The court is the unit square, the paddle is a segment on the left
 * wall, and the ball is four doubles. Not protocol; see docs/TOUR.md.
 *
 * THE METRIC IS THE GAME. A return pays +1.0 and the miss that ends the
 * episode pays -1.0, so an episode's return is exactly "rallies, minus the one
 * you lost" — the learning curve and the rally length are the same number, and
 * nothing had to be invented to plot it.
 *
 * WHERE THE BALL MEETS THE PADDLE CHANGES WHERE IT GOES. pong_step adds
 * english proportional to the offset from the paddle's centre, so the edges
 * cut and the middle plays it straight. Tracking the ball is enough to keep a
 * rally alive, which is the part a small learner can reach; placing the ball
 * on purpose is the further game this court leaves open.
 *
 *     build/rel/bin/pong --port 8808 &
 *     build/rel/bin/train pong http://127.0.0.1:8808
 */

#include <openenv/openenv.h>

#include <stdint.h>

/* The court is [0, 1] x [0, 1] with y = 0 at the TOP, which is snake's
 * convention and every screen's. Speeds are per step; at |vx| = 0.04 the ball
 * crosses the court in twenty-five of them, so return to return is fifty steps
 * and the 2000-step cap allows forty of them — a rally that long has stopped
 * being news. |vx| NEVER CHANGES: every bounce here is a reflection, so the
 * only thing a rally can do to the ball is steer it. */
/* clang-format off */
#define PONG_HALF      0.08   /* paddle half-height, so it covers 0.16 of the wall */
#define PONG_MOVE      0.05   /* how far the paddle travels in one step            */
#define PONG_SPEED     0.04   /* |vx|, for the whole episode                       */
#define PONG_VY_MAX    0.06   /* |vy| ceiling: the steepest a rally can get        */
#define PONG_ENGLISH   0.04   /* vy added at the paddle's very edge                */
#define PONG_SERVE_X   0.5    /* the ball is put in play mid-court                 */
#define PONG_SERVE_LO  0.2    /* the seed draws ball_y in [LO, HI]                 */
#define PONG_SERVE_HI  0.8
#define PONG_SERVE_VY  0.03   /* and vy in [-this, +this]                          */
#define PONG_STEPS_MAX 2000

/* The longest `input_text` this file can write, counted rather than guessed.
 * The opening line is 127 bytes. The situation line is at most 160: 121 of
 * prose, five values in `d.ddd` — two coordinates, the paddle centre and the
 * two constants, none of which is ever negative — two rates in `-d.ddd`, and
 * two digits of rally, which cannot pass forty because the ball crosses the
 * court in twenty-five steps and the cap is 2000. The reply line is 43 and the
 * longer of the two endings is 56, so the terminal form is the long one:
 * 127 + 1 + 160 + 1 + 56 = 345. The buffer is 384 and a NUL, and the pen below
 * carries its ceiling anyway. */
#define PONG_TEXT_MAX  384

static const oe_field PONG_ACTION[] = {
    { "paddle", OE_F_INT, "1", "0 up, 1 stay, 2 down. Defaults to staying put." },
    OE_FIELDS_END
};

static const oe_field PONG_OBS[] = {
    { "input_text", OE_F_STR, "\"\"",
                                    "The whole decision as text: the situation, the "
                                    "legal moves, and how to answer. It carries "
                                    "nothing this observation does not also carry "
                                    "as a field."                                  },
    { "ball_x",   OE_F_REAL, "0.0", "0.0 at the paddle's wall, 1.0 at the far one" },
    { "ball_y",   OE_F_REAL, "0.0", "0.0 at the top of the court, 1.0 at the bottom" },
    { "ball_vx",  OE_F_REAL, "0.0", "negative while the ball is coming at you; "
                                    "0.04 either way, always"                       },
    { "ball_vy",  OE_F_REAL, "0.0", "positive downwards, never past 0.06"           },
    { "paddle_y", OE_F_REAL, "0.0", "the paddle's centre, clamped to [0.08, 0.92]"  },
    { "rally",    OE_F_INT,  "0",   "returns so far this episode"                   },
    OE_FIELDS_END
};
/* clang-format on */

/* One session's court. Nothing is hidden: the observation hands over all five
 * numbers and the count, which is every bit of state a rally has. */
typedef struct {
    uint64_t rng;
    double   ball_x;
    double   ball_y;
    double   ball_vx;
    double   ball_vy;
    double   paddle_y; /* the centre of the paddle, not its top edge */
    int64_t  rally;
    int64_t  steps;
    bool     missed;   /* the ball got past, rather than the cap running out */
    bool     over;
} pong;

/* splitmix64. Six lines, no library, no state anywhere but the caller's, and
 * every seed including zero is a good one. This file draws no bounded
 * integers, so the `% n` bias the rest of the arcade lives with never arises. */
static uint64_t pong_rand(uint64_t *s)
{
    uint64_t z = (*s += 0x9E3779B97F4A7C15ULL);

    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

/* Uniform in [0, 1). Fifty-three bits is exactly what a double's significand
 * holds, so every value is reachable and none is reachable twice. */
static double pong_unit(uint64_t *s)
{
    return (double) (pong_rand(s) >> 11) / 9007199254740992.0;
}

static double pong_clamp(double v, double lo, double hi)
{
    return (v < lo) ? lo : (v > hi) ? hi : v;
}

/* THE SERVE, AND THE ONE PLACE THE SEED IS SPENT. Two draws, in this order,
 * written as separate statements because C99 leaves the evaluation order of an
 * initialiser's expressions unspecified and both calls advance one generator —
 * as a brace-enclosed list this would replay per compiler, not per seed.
 *
 * The ball starts mid-court heading at the paddle, which is thirteen steps of
 * warning; the paddle starts in the middle, so no serve is unreturnable and
 * the curve grades the policy rather than the draw. */
static void pong_serve(pong *p, uint64_t seed)
{
    p->rng = seed;

    p->ball_y  = PONG_SERVE_LO + (PONG_SERVE_HI - PONG_SERVE_LO) * pong_unit(&p->rng);
    p->ball_vy = (2.0 * pong_unit(&p->rng) - 1.0) * PONG_SERVE_VY;

    p->ball_x   = PONG_SERVE_X;
    p->ball_vx  = -PONG_SPEED;
    p->paddle_y = 0.5;
    p->rally    = 0;
    p->steps    = 0;
    p->missed   = false;
    p->over     = false;
}

/* A cursor that carries its own ceiling, copied from arcade/dyna.c rather than
 * shared: `words.h` is the one file an arcade file may include, and a bounded
 * pen is twenty lines. Every byte it writes is chosen in this file — prose we
 * typed and digits we made — so nothing off a socket reaches it. */
typedef struct {
    char *at;
    char *end; /* the last index a NUL may land on */
} pong_pen;

static void pong_put(pong_pen *w, const char *s)
{
    while (*s != '\0' && w->at < w->end) {
        *w->at++ = *s++;
    }
    *w->at = '\0';
}

/* 0..9999. The only number this file prints in digits is the rally, which
 * cannot pass forty; four digits is the printer's ceiling, not the game's. */
static void pong_num(pong_pen *w, int v)
{
    char d[5];
    int  n = 0;
    int  p = 1000;

    while (p > 1 && v < p) {
        p /= 10;
    }
    for (; p > 0; p /= 10) {
        d[n++] = (char) ('0' + v / p % 10);
    }
    d[n] = '\0';
    pong_put(w, d);
}

/* Three decimals, fixed point, because a wire that carries the doubles anyway
 * needs only a readable rounding here. Every value reaching this is already
 * inside [-1, 1] — positions are court coordinates, |vx| is 0.04 forever and
 * |vy| is held to 0.06 — so one digit before the point is enough, and the
 * clamp is kept regardless, because a range resting on a proof two functions
 * away is not a range check and one digit is all `d[0]` has room for. THE SIGN
 * IS TAKEN FROM THE SCALED NUMBER, so a vertical speed that rounds to nothing
 * prints `0.000` and never `-0.000`. */
static void pong_real(pong_pen *w, double v)
{
    char   d[6];
    double c = pong_clamp(v, -1.0, 1.0);
    int    n = (int) (c * 1000.0 + (c < 0.0 ? -0.5 : 0.5));

    if (n < 0) {
        pong_put(w, "-");
        n = -n;
    }
    d[0] = (char) ('0' + n / 1000);
    d[1] = '.';
    d[2] = (char) ('0' + n / 100 % 10);
    d[3] = (char) ('0' + n / 10 % 10);
    d[4] = (char) ('0' + n % 10);
    d[5] = '\0';
    pong_put(w, d);
}

/* The whole decision as text, for a client that reads English and not a schema.
 * The three constants a policy needs are printed from PONG_HALF, PONG_MOVE and
 * PONG_STEPS_MAX rather than typed, so a court that changes shape cannot leave
 * a sentence behind describing the old one. */
static void pong_text(const pong *p, char *out, size_t cap)
{
    pong_pen w = { out, out + cap - 1 };

    pong_put(&w, "Half a game of Pong: one paddle on the left wall of a square "
                 "court, y = 0 at the top. Return the ball; a miss ends the "
                 "episode.\nBall at x ");
    pong_real(&w, p->ball_x);
    pong_put(&w, ", y ");
    pong_real(&w, p->ball_y);
    pong_put(&w, ", moving ");
    pong_real(&w, p->ball_vx);
    pong_put(&w, " across and ");
    pong_real(&w, p->ball_vy);
    pong_put(&w, " down. Your paddle centre ");
    pong_real(&w, p->paddle_y);
    pong_put(&w, ", half-height ");
    pong_real(&w, PONG_HALF);
    pong_put(&w, ", travel ");
    pong_real(&w, PONG_MOVE);
    pong_put(&w, " a step. Rally ");
    pong_num(&w, (int) p->rally);
    pong_put(&w, ". Three decimals here.\n");
    if (!p->over) {
        pong_put(&w, "Reply with one digit: 0 up, 1 stay, 2 down.");
        return;
    }
    /* Done, so the last line states the outcome instead of asking for a move
     * that no longer exists. `missed` tells the two ends apart, because the
     * alternative — reading the ball back off the plane — would rest on an
     * equality between doubles. */
    if (p->missed) {
        pong_put(&w, "The ball is past you. The rally ended at ");
    } else {
        pong_put(&w, "The step cap is spent. The episode ends with ");
    }
    pong_num(&w, (int) p->rally);
    pong_put(&w, " returns.");
}

static void pong_observe(const pong *p, oe_obs *out)
{
    char text[PONG_TEXT_MAX];

    pong_text(p, text, sizeof text);
    oe_obj_set_str(out->fields, "input_text", text);
    oe_obj_set_real(out->fields, "ball_x", p->ball_x);
    oe_obj_set_real(out->fields, "ball_y", p->ball_y);
    oe_obj_set_real(out->fields, "ball_vx", p->ball_vx);
    oe_obj_set_real(out->fields, "ball_vy", p->ball_vy);
    oe_obj_set_real(out->fields, "paddle_y", p->paddle_y);
    oe_obj_set_int(out->fields, "rally", p->rally);
}

/* A step that arrives before any reset gets the seed-0 serve, so even that
 * path replays. */
static oe_err pong_init(void *self)
{
    pong_serve((pong *) self, 0);
    return OE_OK;
}

static oe_err pong_reset(void *self, const oe_json *params, oe_obs *out)
{
    pong *p = (pong *) self;

    pong_serve(p, (uint64_t) oe_obj_get_int(params, "seed", 0));
    pong_observe(p, out);
    return OE_OK;
}

/* ONE STEP, IN THE ORDER IT HAPPENS: the paddle moves, the ball moves, the
 * walls reflect it, and only then is the paddle's plane judged. Moving first
 * is the fair order — a learner is never punished for a ball it could still
 * have reached — and the plane is judged last so a bounce off the top counts
 * before the return does. */
static oe_err pong_step(void *self, const oe_json *action, oe_obs *out)
{
    pong   *p    = (pong *) self;
    int64_t move = oe_obj_get_int(action, "paddle", 1);

    if (move < 0 || move > 2) {
        return OE_EENV; /* EXECUTION_ERROR, with the sentence in PONG below */
    }
    if (p->over) {
        /* The terminal court, unchanged, with a null reward. A trainer that
         * forgets to reset draws a flat line rather than a haunted one. */
        pong_observe(p, out);
        out->done = true;
        return OE_OK;
    }

    p->steps++;
    out->reward = OE_REWARD_REAL(0.0);

    /* The paddle's CENTRE is clamped to [0.08, 0.92], so the paddle is always
     * wholly inside the court and the two extremes cover the top and bottom
     * edges exactly. Every ball is therefore returnable by some policy, which
     * is what lets the curve be read as a fact about the learner. */
    if (move == 0) {
        p->paddle_y -= PONG_MOVE;
    } else if (move == 2) {
        p->paddle_y += PONG_MOVE;
    }
    p->paddle_y = pong_clamp(p->paddle_y, PONG_HALF, 1.0 - PONG_HALF);

    p->ball_x += p->ball_vx;
    p->ball_y += p->ball_vy;

    /* Three walls, and each one reflects the OVERSHOOT rather than just
     * flipping a sign: a ball that arrived 0.01 past the ceiling would
     * otherwise spend a step outside the court, and the observation would have
     * had to say so. |vy| <= 0.06 < 1, so one reflection is always enough. */
    if (p->ball_y < 0.0) {
        p->ball_y  = -p->ball_y;
        p->ball_vy = -p->ball_vy;
    } else if (p->ball_y > 1.0) {
        p->ball_y  = 2.0 - p->ball_y;
        p->ball_vy = -p->ball_vy;
    }
    if (p->ball_x > 1.0) {
        p->ball_x  = 2.0 - p->ball_x;
        p->ball_vx = -p->ball_vx;
    }

    /* THE PADDLE'S PLANE IS x = 0, and crossing it is the only thing in this
     * game that ever ends an episode. Within the half-height the ball comes
     * back with english — 0.04 at the very edge, nothing dead centre, signed by
     * which side of the centre it struck, so hitting high sends it higher.
     * Outside, it is a miss, and the ball is left ON the plane rather than a
     * step past it: every observation this env publishes is inside the court. */
    if (p->ball_x < 0.0) {
        double offset = p->ball_y - p->paddle_y;
        double reach  = (offset < 0.0) ? -offset : offset;

        if (reach <= PONG_HALF) {
            p->ball_x  = -p->ball_x;
            p->ball_vx = PONG_SPEED;
            p->ball_vy = pong_clamp(p->ball_vy + PONG_ENGLISH * (offset / PONG_HALF),
                                    -PONG_VY_MAX, PONG_VY_MAX);
            p->rally++;
            out->reward = OE_REWARD_REAL(1.0);
        } else {
            p->ball_x   = 0.0;
            p->missed   = true;
            p->over     = true;
            out->reward = OE_REWARD_REAL(-1.0);
        }
    }
    /* The cap ends the episode without a miss and without a penalty, so a
     * capped run's return is its rally count exactly. */
    if (p->steps >= PONG_STEPS_MAX) {
        p->over = true;
    }

    pong_observe(p, out);
    out->done = p->over;
    return OE_OK;
}

/* `rally` is the headline because it is the score, the curve and the whole
 * claim: step_count says how long the point has lasted, rally says how much of
 * that was earned. */
static oe_err pong_state(void *self, oe_json *out)
{
    pong *p = (pong *) self;

    oe_obj_set_null(out, "episode_id");
    oe_obj_set_int(out, "step_count", p->steps);
    oe_obj_set_int(out, "rally", p->rally);
    return OE_OK;
}

/* `last_error` is a constant because the table is const and this environment
 * has exactly one thing to refuse. */
static const oe_env PONG = {
    .name = "PongEnvironment",
    .description
    = "Half a game of Pong: one paddle on the left wall of a unit-square court, "
      "y = 0 at the top. The action `paddle` is 0 up, 1 stay, 2 down, and defaults "
      "to 1; the paddle's half-height is 0.08, it travels 0.05 a step, and its "
      "centre is clamped to [0.08, 0.92] so it never hangs outside the court. The "
      "ball's horizontal speed is 0.04 forever — the top, bottom and right walls "
      "reflect it, and so does the paddle, adding english of up to 0.04 to the "
      "vertical speed in proportion to how far from the paddle's centre the ball "
      "struck, positive below the centre and negative above, with |vy| held to "
      "0.06. Where the ball meets the paddle therefore decides where it goes next. "
      "A return scores +1.0 on the step it happens, a miss scores -1.0 and ends the "
      "episode, and every other step scores 0.0, so an episode's return is its "
      "rallies less the one it lost. The episode also ends after 2000 steps, which "
      "caps a rally at forty returns. `reset` takes {\"seed\": N} and spends it on "
      "the serve: ball_y in [0.2, 0.8] and vy in [-0.03, 0.03], from mid-court and "
      "heading at the paddle. Same seed and same actions, same rally.",
    .task_env_name = "pong",

    .action_fields      = PONG_ACTION,
    .observation_fields = PONG_OBS,

    .state_size = sizeof(pong),
    .init       = pong_init,
    .reset      = pong_reset,
    .step       = pong_step,
    .state      = pong_state,

    .last_error = "paddle must be 0 (up), 1 (stay) or 2 (down)"
};

int main(int argc, char **argv)
{
    return oe_main(argc, argv, &PONG);
}
