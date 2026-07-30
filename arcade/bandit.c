/* ARCADE — built ON the OpenEnv protocol, not part of the teaching core.
 * envs/ is the other side of this boundary: corpus-coupled oracles that may
 * not change, because tests diff their bytes against recordings. Delete this
 * directory and no corpus case, oracle verdict or generated ledger in this
 * repository changes: the one oracle that names a file here skips without it.
 * These are ordinary downstream environments, written with the same public
 * API any stranger gets: <openenv/openenv.h>, oe_main, and nothing else. */

/* bandit.c — ten arms, one of them good. Not protocol; see docs/TOUR.md.
 *
 * THE SMALLEST COMPLETE LEARNING PROBLEM. There is no state worth observing
 * and nothing to integrate: the only way to find out what an arm pays is to
 * spend a pull on it, and an episode is a hundred pulls. Explore, exploit and
 * regret are all already in the room, with nothing else to blame them on.
 *
 * THE LADDER IS A CONSTANT — .05 .15 ... .95 — and the seed only shuffles it,
 * so no run can be luckier than another: the best arm pays .95 every time and
 * the only question is which index is hiding it. That is what makes a single
 * number an honest scoreboard, and arcade/train.c prints it — a learner's
 * estimate of its favourite arm, held up against .95.
 *
 * bandit_step is the environment; above it is the machine it pulls from.
 *
 *     build/rel/bin/bandit --port 8801 &
 */

#include <openenv/openenv.h>

#include <stdint.h>

/* Ten arms and a hundred pulls. Both numbers are in the description below as
 * well, because a client that has read GET /metadata and nothing else should
 * still know what it has sat down in front of. */
#define BANDIT_ARMS  10
#define BANDIT_PULLS 100

/* splitmix64. The same six lines as examples/oe_agent.c, copied rather than
 * shared, because no arcade file includes another. Every seed including zero
 * is a good one and every output bit is equally well mixed — which a shuffle
 * of ten elements cares about far more than it cares about speed. */
static uint64_t bandit_random(uint64_t *s)
{
    uint64_t z = (*s += 0x9E3779B97F4A7C15ULL);

    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

/* A draw in [0, 1). Fifty-three bits is exactly what a double's significand
 * holds, so every value in the interval is reachable and none is reachable
 * twice. Where this file wants a bounded integer instead — the shuffle below is
 * the only place — it writes `% n` and accepts the modulo bias, which for n up
 * to 4096 is under one part in 2^52: the precision of the double above, and
 * nothing a hundred-pull episode was ever going to reveal. */
static double bandit_unit(uint64_t *s)
{
    return (double) (bandit_random(s) >> 11) / 9007199254740992.0;
}

/* One session's machine, zeroed by the server before init/reset/step ever see
 * it. `winnings` is not in the observation: a player has to remember what it
 * has been paid, and the state door is where a debugger looks, not a trainer. */
typedef struct {
    uint64_t rng;                  /* this session's stream, reseeded by reset */
    double   payout[BANDIT_ARMS];  /* the ladder, shuffled                     */
    int64_t  pulls;
    int64_t  last_arm;
    double   last_payout;
    int64_t  winnings;             /* the state door's headline number         */
    bool     over;
} bandit;

/* Deal the ladder, then shuffle it: payout[i] starts at 0.05 + 0.10*i and
 * Fisher-Yates walks down from the top, swapping each slot with one at or
 * below it. What the seed buys is only the permutation — the SET of ten
 * probabilities is fixed forever, so two seeds differ in exactly one thing,
 * which is where the .95 arm is sitting. */
static void bandit_deal(bandit *b, uint64_t seed)
{
    size_t i;
    size_t j;
    double held;

    b->rng = seed;
    for (i = 0; i < BANDIT_ARMS; i++) {
        b->payout[i] = 0.05 + 0.10 * (double) i;
    }
    for (i = BANDIT_ARMS - 1; i > 0; i--) {
        j            = (size_t) (bandit_random(&b->rng) % (uint64_t) (i + 1));
        held         = b->payout[i];
        b->payout[i] = b->payout[j];
        b->payout[j] = held;
    }

    b->pulls       = 0;
    b->last_arm    = -1;
    b->last_payout = 0.0;
    b->winnings    = 0;
    b->over        = false;
}

/* The three observation fields, written from one place so that a terminal
 * observation and a live one cannot drift apart. */
static void bandit_observe(const bandit *b, oe_obs *out)
{
    oe_obj_set_int(out->fields, "pulls", b->pulls);
    oe_obj_set_int(out->fields, "last_arm", b->last_arm);
    oe_obj_set_real(out->fields, "last_payout", b->last_payout);
}

/* A session that steps before it resets is playing machine zero rather than a
 * machine whose ten payouts are a zeroed struct. The server hands `self` over
 * zeroed; this fills it with a game. */
static oe_err bandit_init(void *self)
{
    bandit_deal((bandit *) self, 0);
    return OE_OK;
}

static oe_err bandit_reset(void *self, const oe_json *params, oe_obs *out)
{
    bandit *b = (bandit *) self;

    /* Absent, null, wrong-typed and too large for an int64 all answer 0, so an
     * unseeded run is a run of machine zero rather than a run of whatever
     * arrived. POST /reset has already refused a negative seed on our behalf
     * (MUST 8.A.8); a reset over the WebSocket is not validated at all
     * (WART-08), so a -1 reaches here intact, and the conversion below is
     * well defined and names a machine of its own. */
    bandit_deal(b, (uint64_t) oe_obj_get_int(params, "seed", 0));
    bandit_observe(b, out);
    return OE_OK;
}

static oe_err bandit_step(void *self, const oe_json *action, oe_obs *out)
{
    bandit *b   = (bandit *) self;
    int64_t arm = oe_obj_get_int(action, "arm", -1);
    int64_t paid;

    /* THE FRAMEWORK CHECKS THE TYPE; THIS FUNCTION CHECKS THE MEANING. `arm`
     * is required and coerced on BOTH transports, so a bare {}, a null and a
     * 4.5 are all refused before this line runs, while `4.0`, `true` and `"3"`
     * arrive here as 4, 1 and 3 — pydantic coerces, and src/proto/validate.c
     * reproduces it. What no JSON Schema `type: integer` can say is 0..9, so
     * the range is ours, and a well-formed request for an arm that does not
     * exist is an EXECUTION_ERROR carrying the table's `last_error`.
     *
     * The action is judged before the episode is: a machine that is out of
     * pulls still owes a bad request an answer about the request. The -1
     * fallback is not reachable through either door, and the branch stays
     * anyway, because a bounds check that leans on a validator in some other
     * file is not a bounds check. */
    if (arm < 0 || arm >= BANDIT_ARMS) {
        return OE_EENV;
    }

    /* Over and staying over. The terminal observation comes back byte for
     * byte, with a null reward, so a trainer that forgot to reset draws a
     * flat line rather than a haunted one. */
    if (b->over) {
        bandit_observe(b, out);
        out->done = true;
        return OE_OK;
    }

    paid = (bandit_unit(&b->rng) < b->payout[arm]) ? 1 : 0;

    b->last_arm    = arm;
    b->last_payout = (double) paid;
    b->pulls      += 1;
    b->winnings   += paid;
    b->over        = (b->pulls >= BANDIT_PULLS);

    bandit_observe(b, out);
    /* An INT reward, which is the honest type for a coin that landed: the
     * WebSocket carries it as `1`, POST /step coerces it to `1.0`, and the
     * environment never learns which door asked. That is WART-03, visible
     * from a shell against a game rather than against a test fixture. */
    out->reward = OE_REWARD_INT(paid);
    out->done   = b->over;
    return OE_OK;
}

/* GET /state shows the first two of these and the WebSocket's `state` message
 * shows all three (WART-05), which is a divergence an arcade player can watch
 * without owning a corpus. `episode_id` is null because this environment does
 * not name its episodes; the seed already does. */
static oe_err bandit_state(void *self, oe_json *out)
{
    bandit *b = (bandit *) self;

    oe_obj_set_null(out, "episode_id");
    oe_obj_set_int(out, "step_count", b->pulls);
    oe_obj_set_int(out, "winnings", b->winnings);
    return OE_OK;
}

/* `arm` has no default, and that one fact is what publishes it as required.
 * The observation fields exist for GET /schema alone — the bytes a client
 * actually reads are written by bandit_observe. */
/* clang-format off */
static const oe_field BANDIT_ACTION[] = {
    { "arm", OE_F_INT, NULL, "Which arm to pull, 0 through 9." },
    OE_FIELDS_END
};

static const oe_field BANDIT_OBS[] = {
    { "pulls",       OE_F_INT,  "0",   "Pulls taken this episode, 0 through 100." },
    { "last_arm",    OE_F_INT,  "-1",  "The arm just pulled; -1 after a reset."   },
    { "last_payout", OE_F_REAL, "0.0", "What that pull paid, 0.0 or 1.0."         },
    OE_FIELDS_END
};
/* clang-format on */

/* `last_error` is borrowed by the framework and must outlive the callback that
 * failed, which a string literal does. It is a constant here rather than a
 * store into a writable global because there is exactly one bad action to
 * describe, and one message that describes it. */
static const oe_env BANDIT = {
    .name        = "BanditEnvironment",
    .description = "Ten arms. Payout probabilities are the ladder 0.05, 0.15, "
                   "0.25 ... 0.95, shuffled by the reset seed: a pull pays 1 "
                   "with its arm's probability and 0 otherwise, and an episode "
                   "is 100 pulls. The best arm is always worth 0.95; only its "
                   "index moves.",
    .task_env_name = "bandit",

    .action_fields      = BANDIT_ACTION,
    .observation_fields = BANDIT_OBS,

    .state_size = sizeof(bandit),
    .init       = bandit_init,
    .reset      = bandit_reset,
    .step       = bandit_step,
    .state      = bandit_state,
    .last_error = "arm must be an integer from 0 to 9"
};

int main(int argc, char **argv)
{
    return oe_main(argc, argv, &BANDIT);
}
