/* ARCADE — built ON the OpenEnv protocol, not part of the teaching core.
 * envs/ is the other side of this boundary: corpus-coupled oracles that may
 * not change, because tests diff their bytes against recordings. Delete this
 * directory and no corpus case, oracle verdict or generated ledger in this
 * repository changes: the one oracle that names a file here skips without it.
 * These are ordinary downstream environments, written with the same public
 * API any stranger gets: <openenv/openenv.h>, oe_main, and nothing else. */

/* cartpole.c — classic control. Not protocol; see docs/TOUR.md.
 *
 * WHY IT IS HARD, IN ONE SENTENCE: the pole is above the cart and the cart
 * can only push sideways, so the only way to bring a leaning pole back
 * upright is to drive the cart underneath it — and the only way to get the
 * cart there is to let the pole lean further first. A controller that always
 * pushes toward the lean loses. So does one that never does.
 *
 * THE EQUATIONS ARE NOT OURS. They are the cart-pole of Barto, Sutton and
 * Anderson (1983): the same constants and the same Euler integrator every
 * implementation since has used, so a policy that balances here means the
 * same thing as one that balances against the Python. cartpole_advance is
 * the whole of the physics, and every constant it reads is sourced above it.
 *
 *     build/rel/bin/cartpole --port 8802 &   # sin and cos: link with -lm
 */

#include <openenv/openenv.h>

#include <math.h>
#include <stdint.h>

/* THE CONSTANTS ARE QUOTED, NOT CHOSEN. Barto, Sutton and Anderson,
 * "Neuronlike adaptive elements that can solve difficult learning control
 * problems", IEEE Transactions on Systems, Man, and Cybernetics SMC-13 (1983),
 * and the same six numbers Gym's CartPole-v1 carries today. A cart-pole with
 * different masses is a different problem, and the whole value of this file is
 * that it is not a different problem.
 *
 * CARTPOLE_POLE_LEN is HALF the pole — the paper's `l`, the distance from the
 * pivot to the centre of mass. It is the usual place a reimplementation goes
 * wrong, because the pole itself is one metre long. */
/* clang-format off */
#define CARTPOLE_GRAVITY   9.8   /* m/s^2                                       */
#define CARTPOLE_CART_MASS 1.0   /* kg                                          */
#define CARTPOLE_POLE_MASS 0.1   /* kg                                          */
#define CARTPOLE_POLE_LEN  0.5   /* m, HALF-length: the pole is 1 m end to end  */
#define CARTPOLE_FORCE     10.0  /* N, pushed left or right, never zero         */
#define CARTPOLE_TAU       0.02  /* s of simulated time per step                */

/* Where an episode ends, and where one begins. The track is 4.8 m wide; the
 * pole is allowed twelve degrees off vertical either way. Twelve degrees is
 * 0.20944 rad and the threshold below is 0.2095 — 0.00006 rad wider, which is
 * six hundredths of a millimetre of travel at the tip of a one-metre pole. */
#define CARTPOLE_X_MAX     2.4     /* m from centre, either way                 */
#define CARTPOLE_THETA_MAX 0.2095  /* rad from vertical, either way             */
#define CARTPOLE_STEPS_MAX 500     /* steps, so ten seconds of simulated time   */
#define CARTPOLE_START_MAX 0.05    /* every start value is drawn from +/- this  */
/* clang-format on */

/* splitmix64. The same six lines as examples/oe_agent.c, copied rather than
 * shared, because no arcade file includes another. Every seed including zero
 * is a good one, which matters for a generator asked for exactly four numbers
 * and then never asked again. */
static uint64_t cartpole_random(uint64_t *s)
{
    uint64_t z = (*s += 0x9E3779B97F4A7C15ULL);

    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

/* One start value, uniform in [-0.05, 0.05]. Fifty-three bits is exactly what
 * a double's significand holds, so every value in [0, 1) is reachable and none
 * is reachable twice. This file takes no bounded integers at all, so the `% n`
 * bias the rest of the arcade lives with never arises here. */
static double cartpole_start(uint64_t *s)
{
    double unit = (double) (cartpole_random(s) >> 11) / 9007199254740992.0;

    return (2.0 * unit - 1.0) * CARTPOLE_START_MAX;
}

/* One session's cart, zeroed by the server before init/reset/step ever see it.
 * Four doubles and a counter: this is the whole of the world, and the
 * observation below hands all four of them over. Nothing is hidden. */
typedef struct {
    uint64_t rng;
    double   x;          /* m from the centre of the track, positive right   */
    double   x_dot;      /* m/s                                              */
    double   theta;      /* rad from vertical, positive leaning right        */
    double   theta_dot;  /* rad/s                                            */
    int64_t  steps;
    bool     over;
} cartpole;

/* ONE EULER STEP OF THE 1983 CART-POLE.
 *
 *     theta_acc = (g sin t - cos t * temp) / (l (4/3 - m_p cos^2 t / M))
 *     x_acc     = temp - m_p l theta_acc cos t / M
 *     temp      = (F + m_p l theta_dot^2 sin t) / M,    M = m_c + m_p
 *
 * The 4/3 is the pole's moment of inertia showing through: a uniform rod
 * pivoting about its end has I = m L^2 / 3, and writing that in terms of the
 * half-length l = L/2 is where the four thirds comes from. Delete it and the
 * pole becomes a point mass on a weightless stick, which falls faster.
 *
 * THE ORDER OF THE FOUR UPDATES IS PART OF THE SPECIFICATION, not a detail:
 * position is advanced with the velocity it had at the TOP of the step, and
 * only then is the velocity advanced. That is plain forward Euler, it is what
 * the reference does, and doing the two in the other order is a different
 * (slightly more stable) integrator that would give a different trajectory
 * from the same seed. */
static void cartpole_advance(cartpole *c, double force)
{
    double total   = CARTPOLE_CART_MASS + CARTPOLE_POLE_MASS;
    double pole_ml = CARTPOLE_POLE_MASS * CARTPOLE_POLE_LEN;
    double cos_t   = cos(c->theta);
    double sin_t   = sin(c->theta);
    double temp    = (force + pole_ml * c->theta_dot * c->theta_dot * sin_t) / total;
    double theta_acc;
    double x_acc;

    theta_acc = (CARTPOLE_GRAVITY * sin_t - cos_t * temp)
                / (CARTPOLE_POLE_LEN
                   * (4.0 / 3.0 - CARTPOLE_POLE_MASS * cos_t * cos_t / total));
    x_acc = temp - pole_ml * theta_acc * cos_t / total;

    c->x         += CARTPOLE_TAU * c->x_dot;
    c->x_dot     += CARTPOLE_TAU * x_acc;
    c->theta     += CARTPOLE_TAU * c->theta_dot;
    c->theta_dot += CARTPOLE_TAU * theta_acc;
}

/* Four independent draws, near-upright and near-still. A start state that
 * already had the pole falling would grade the seed instead of the learner.
 *
 * FOUR STATEMENTS AND NOT ONE INITIALISER, deliberately: C99 leaves the order
 * in which an initialiser's expressions are evaluated unspecified, and these
 * four calls advance the same generator. Written as one brace-enclosed list
 * this function would be reproducible per compiler rather than per seed. */
static void cartpole_place(cartpole *c, uint64_t seed)
{
    c->rng = seed;

    c->x         = cartpole_start(&c->rng);
    c->x_dot     = cartpole_start(&c->rng);
    c->theta     = cartpole_start(&c->rng);
    c->theta_dot = cartpole_start(&c->rng);

    c->steps = 0;
    c->over  = false;
}

/* Written from one place so that a terminal observation and a live one cannot
 * drift apart. All four numbers are REAL, including the ones that happen to
 * land on an integer: src/wire/json_write.c forces the trailing `.0`, so a
 * cart at rest reads `0.0` and a Python client's float() has nothing to do. */
static void cartpole_observe(const cartpole *c, oe_obs *out)
{
    oe_obj_set_real(out->fields, "x", c->x);
    oe_obj_set_real(out->fields, "x_dot", c->x_dot);
    oe_obj_set_real(out->fields, "theta", c->theta);
    oe_obj_set_real(out->fields, "theta_dot", c->theta_dot);
}

/* A session that steps before it resets is driving cart zero, not a cart whose
 * four numbers are a zeroed struct — which would be the one start state the
 * distribution above can never draw, balanced exactly upright. */
static oe_err cartpole_init(void *self)
{
    cartpole_place((cartpole *) self, 0);
    return OE_OK;
}

static oe_err cartpole_reset(void *self, const oe_json *params, oe_obs *out)
{
    cartpole *c = (cartpole *) self;

    /* Absent, null, wrong-typed and too large for an int64 all answer 0. POST
     * /reset has already refused a negative seed on our behalf (MUST 8.A.8); a
     * reset over the WebSocket is not validated at all (WART-08), so a -1
     * reaches here intact and names a start state of its own. */
    cartpole_place(c, (uint64_t) oe_obj_get_int(params, "seed", 0));
    cartpole_observe(c, out);
    return OE_OK;
}

static oe_err cartpole_step(void *self, const oe_json *action, oe_obs *out)
{
    cartpole *c    = (cartpole *) self;
    int64_t   push = oe_obj_get_int(action, "push", -1);

    /* THE FRAMEWORK CHECKS THE TYPE; THIS FUNCTION CHECKS THE MEANING. `push`
     * is required and coerced on both transports, so a bare {} never reaches
     * this line — and `true` and `false` do reach it, as 1 and 0, which is a
     * legal way to play. What a schema cannot say is "0 or 1", so 2 and -1 are
     * ours to refuse, as an EXECUTION_ERROR carrying the table's `last_error`.
     * The action is judged before the episode is: a pole that has already
     * fallen still owes a bad request an answer about the request.
     *
     * There is no third action and no way to coast. The cart is pushed at full
     * force every single step, which is most of what makes this hard. */
    if (push != 0 && push != 1) {
        return OE_EENV;
    }

    /* Over and staying over. The terminal observation comes back unchanged
     * with a null reward, so a trainer that forgot to reset draws a flat line
     * rather than a haunted one. */
    if (c->over) {
        cartpole_observe(c, out);
        out->done = true;
        return OE_OK;
    }

    cartpole_advance(c, (push == 1) ? CARTPOLE_FORCE : -CARTPOLE_FORCE);
    c->steps += 1;
    c->over   = (c->x < -CARTPOLE_X_MAX || c->x > CARTPOLE_X_MAX
                 || c->theta < -CARTPOLE_THETA_MAX || c->theta > CARTPOLE_THETA_MAX
                 || c->steps >= CARTPOLE_STEPS_MAX);

    cartpole_observe(c, out);
    /* One point for being alive, paid on every step INCLUDING the one that ends
     * the episode. So an episode's return IS the number of steps it lasted: a
     * curve of average return is a curve of steps upright, with no arithmetic
     * in between, and at 50 Hz each of those steps is 20 ms of simulated sky. */
    out->reward = OE_REWARD_REAL(1.0);
    out->done   = c->over;
    return OE_OK;
}

/* GET /state shows the first two and the WebSocket's `state` message shows all
 * three (WART-05). `theta` is the headline: step_count says how long the pole
 * has been up, and theta says how close it is to coming down. `episode_id` is
 * null because this environment does not name its episodes; the seed does. */
static oe_err cartpole_state(void *self, oe_json *out)
{
    cartpole *c = (cartpole *) self;

    oe_obj_set_null(out, "episode_id");
    oe_obj_set_int(out, "step_count", c->steps);
    oe_obj_set_real(out, "theta", c->theta);
    return OE_OK;
}

/* `push` has no default, and that one fact is what publishes it as required.
 * The observation table exists for GET /schema alone — the bytes a client
 * reads are written by cartpole_observe. */
/* clang-format off */
static const oe_field CARTPOLE_ACTION[] = {
    { "push", OE_F_INT, NULL, "0 pushes the cart left, 1 pushes it right. "
                              "There is no way to coast." },
    OE_FIELDS_END
};

static const oe_field CARTPOLE_OBS[] = {
    { "x",         OE_F_REAL, "0.0", "Cart position in metres from the centre; "
                                     "the episode ends beyond 2.4 either way."   },
    { "x_dot",     OE_F_REAL, "0.0", "Cart velocity in metres per second."       },
    { "theta",     OE_F_REAL, "0.0", "Pole angle from vertical in radians; the "
                                     "episode ends beyond 0.2095 either way."    },
    { "theta_dot", OE_F_REAL, "0.0", "Pole angular velocity in radians per "
                                     "second."                                   },
    OE_FIELDS_END
};
/* clang-format on */

/* `last_error` is borrowed by the framework and must outlive the callback that
 * failed, which a string literal does. It is a constant rather than a store
 * into a writable global because there is exactly one bad action to describe. */
static const oe_env CARTPOLE = {
    .name        = "CartPoleEnvironment",
    .description = "The Barto-Sutton-Anderson cart-pole, Euler-integrated at "
                   "50 Hz. Push the cart left or right; score 1.0 for every "
                   "step the pole is still up. The episode ends when the cart "
                   "leaves 2.4 m, the pole passes 0.2095 rad, or 500 steps "
                   "have been taken. The reset seed draws all four start "
                   "values uniformly from [-0.05, 0.05].",
    .task_env_name = "cartpole",

    .action_fields      = CARTPOLE_ACTION,
    .observation_fields = CARTPOLE_OBS,

    .state_size = sizeof(cartpole),
    .init       = cartpole_init,
    .reset      = cartpole_reset,
    .step       = cartpole_step,
    .state      = cartpole_state,
    .last_error = "push must be 0 (left) or 1 (right)"
};

int main(int argc, char **argv)
{
    return oe_main(argc, argv, &CARTPOLE);
}
