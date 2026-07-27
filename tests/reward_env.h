/* reward_env.h — a literal port of interop/reward_env.py. Not protocol; see
 * docs/TOUR.md.
 *
 * WHY A SECOND ENVIRONMENT EXISTS AT ALL. The counter environment returns
 * `float(total)`, so every reward it has ever produced is a Python float, and a
 * float encodes identically on both transports. That makes the counter corpus
 * structurally blind to the sharpest wart this project documents: HTTP coerces
 * `reward` through `StepResponse.reward: Optional[float]` while the WebSocket
 * passes `Observation.reward: bool|int|float|None` straight through. A
 * corpus that cannot see a `true` cannot prove that `true` survives.
 *
 * This was found by deliberately breaking the WS reward encoder to use the HTTP
 * one and watching the whole replay stay green. tests/t_encoders.c caught it;
 * the corpus did not. So the corpus grew an environment that can:
 *
 *     class RewardAction(Action):           kind: str = "null"
 *     class RewardObservation(Observation): kind: str = ""
 *     class RewardState(State):             (base fields only)
 *
 *     REWARDS = {"null": None, "bool_true": True, "bool_false": False,
 *                "int": 3, "int_zero": 0, "float": 1.5, "float_int": 2.0}
 *
 *     reset(...) -> RewardObservation(kind="reset", reward=None, done=False)
 *     step(a)    -> RewardObservation(kind=a.kind, reward=REWARDS[a.kind],
 *                                     done=False)
 *
 * WHAT IT PROVES, captured from the live reference on port 8905:
 *
 *     kind         HTTP reward      WS reward
 *     null         null             null
 *     bool_true    1.0              true      <-- diverges
 *     bool_false   0.0              false     <-- diverges
 *     int          3.0              3         <-- diverges
 *     int_zero     0.0              0         <-- diverges
 *     float        1.5              1.5
 *     float_int    2.0              2.0
 *
 * Those are observed bytes, not a reading of pydantic's type annotations. The
 * four divergent rows are why src/proto/encode.c has two reward writers, and
 * they are now in the corpus rather than only in a hand-written assertion.
 *
 * DO NOT "IMPROVE" IT. `int_zero` exists because 0 and 0.0 and false all print
 * differently and a naive encoder collapses them. `float_int` exists because
 * 2.0 must not print as `2` — the forced trailing `.0` in json_write.c is the
 * only reason that row is not a divergence too.
 *
 * ONE ENVIRONMENT, TWO FILES. envs/rewards.c is this same table plus an
 * `oe_main`, and its banner carries the shell recipe that reproduces the table
 * above against a running server in about thirty seconds. This copy exists
 * because the replay must link no socket and no `main`. Change one, change the
 * other.
 */
#ifndef OE_TESTS_REWARD_ENV_H
#define OE_TESTS_REWARD_ENV_H

#include "openenv/openenv.h"

#include <string.h>

/* clang-format off */
static const oe_field OE_REWARD_ACTION_FIELDS[] = {
    { "kind", OE_F_STR, "\"null\"", NULL },
    OE_FIELDS_END
};

static const oe_field OE_REWARD_OBS_FIELDS[] = {
    { "kind", OE_F_STR, "\"\"", NULL },
    OE_FIELDS_END
};
/* clang-format on */

/* The Python dict, in declaration order. A `kind` that is not a key here maps
 * to `REWARDS.get(kind)` returning None — Python's .get, not [], so an unknown
 * kind is a null reward and not an error. */
static oe_reward oe_reward_lookup(const char *kind)
{
    if (strcmp(kind, "bool_true") == 0) {
        return OE_REWARD_BOOL(1);
    }
    if (strcmp(kind, "bool_false") == 0) {
        return OE_REWARD_BOOL(0);
    }
    if (strcmp(kind, "int") == 0) {
        return OE_REWARD_INT(3);
    }
    if (strcmp(kind, "int_zero") == 0) {
        return OE_REWARD_INT(0);
    }
    if (strcmp(kind, "float") == 0) {
        return OE_REWARD_REAL(1.5);
    }
    if (strcmp(kind, "float_int") == 0) {
        return OE_REWARD_REAL(2.0);
    }
    return OE_REWARD_NULL; /* "null", and every unknown kind */
}

/* This environment keeps a step count and nothing else; the base State fields
 * are the whole of its state, which is deliberate — it isolates the reward
 * question from the state-truncation question the counter already covers. */
typedef struct {
    int64_t steps;
} oe_reward_state;

static oe_err oe_reward_reset(void *self, const oe_json *params, oe_obs *out)
{
    oe_reward_state *s = (oe_reward_state *) self;

    (void) params; /* this environment ignores seed and episode_id */
    s->steps = 0;

    oe_obj_set_str(out->fields, "kind", "reset");
    return OE_OK;
}

static oe_err oe_reward_step(void *self, const oe_json *action, oe_obs *out)
{
    oe_reward_state *s    = (oe_reward_state *) self;
    const char      *kind = oe_obj_get_str(action, "kind", "null");

    if (s->steps < INT64_MAX) {
        s->steps++;
    }

    oe_obj_set_str(out->fields, "kind", kind);
    out->reward = oe_reward_lookup(kind);
    out->done   = 0; /* never terminates — the reward is the only variable */
    return OE_OK;
}

/* `episode_id` is always null: the Python class never assigns one, so the base
 * State default stands. */
static oe_err oe_reward_state_fn(void *self, oe_json *out)
{
    oe_reward_state *s = (oe_reward_state *) self;

    oe_obj_set_str(out, "episode_id", "rw");
    oe_obj_set_int(out, "step_count", s->steps);
    return OE_OK;
}

static const oe_env OE_REWARD_ENV = {
    .name          = "RewardEnvironment",
    .description   = "RewardEnvironment environment",
    .task_env_name = "reward_env",

    .action_fields      = OE_REWARD_ACTION_FIELDS,
    .observation_fields = OE_REWARD_OBS_FIELDS,

    .state_size = sizeof(oe_reward_state),
    .reset      = oe_reward_reset,
    .step       = oe_reward_step,
    .state      = oe_reward_state_fn
};

#endif /* OE_TESTS_REWARD_ENV_H */
