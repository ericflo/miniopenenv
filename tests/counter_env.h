/* counter_env.h — a literal port of interop/probe_env.py. Not protocol; see
 * docs/TOUR.md.
 *
 * WHAT THIS IS. The environment the reference corpus was captured against, in
 * C. Seventy-nine of the hundred and eighteen exchanges in
 * tests/fixtures/reference-corpus.json — every one captured on ports 8901 and
 * 8903, the same class behind two route tables — were produced by a Python
 * server running exactly the class below, so this file is not "an example
 * environment" — it is half of the oracle, and a change here is a change to
 * what the corpus means.
 *
 *     class CounterAction(Action):        amount: int = 1;  note: str = ""
 *     class CounterObservation(Observation):  total: int = 0;  last_note: str = ""
 *     class CounterState(State):          total: int = 0
 *
 *     reset(seed=None, episode_id=None, **kw):
 *         total = 0; steps = 0; self._episode_id = episode_id or "ep-fixed"
 *         -> CounterObservation(total=0, last_note="reset", done=False, reward=None)
 *     step(action):
 *         total += action.amount; steps += 1
 *         -> CounterObservation(total=total, last_note=action.note,
 *                               done=total >= 3, reward=float(total),
 *                               metadata={"steps": steps})
 *
 * DO NOT "IMPROVE" IT. `done` is `total >= 3` and not `> 3`; `reward` is
 * `float(total)` and not `total`, which is why the corpus has `1.0` and not `1`
 * on both transports; `last_note` is `"reset"` after a reset and the action's
 * note after a step. Each of those is a byte in the fixtures.
 *
 * ONE ENVIRONMENT, TWO FILES. envs/counter.c is this same table plus an
 * `oe_main`, and it is the copy a reader is sent to (docs/TOUR.md step 5) and
 * the one that owns a socket. This one exists because a file in envs/ is a
 * PROGRAM, and the corpus replay must link no socket, no port and no `main` at
 * all. They are a pair: change one, change the other, or the program and the
 * oracle stop describing the same environment.
 */
#ifndef OE_TESTS_COUNTER_ENV_H
#define OE_TESTS_COUNTER_ENV_H

#include "openenv/openenv.h"

#include <stdint.h>
#include <string.h>

/* The longest `episode_id` this environment will remember. The protocol's own
 * bound is 255 CHARACTERS, checked by POST /reset's request model, so a
 * 256-byte buffer holds every id the validated transport can deliver. The
 * WebSocket's reset applies no validation at all (WART-08), so a longer one can
 * arrive there — and is answered by keeping the default rather than by storing
 * a truncated id, because half an identifier is worse than none. */
#define OE_COUNTER_ID_MAX 256

/* The default episode id, and the reason it is a constant: `episode_id or
 * "ep-fixed"` in Python takes this branch for None AND for the empty string,
 * because "" is falsy. Corpus case 48's `state` frame reads "ep-fixed". */
#define OE_COUNTER_DEFAULT_ID "ep-fixed"

typedef struct {
    int64_t total;
    int64_t steps;
    /* NUL-terminated, because it is handed to oe_obj_set_str. Empty means "not
     * reset yet", which is a different fact from "reset with a default id" only
     * in that the first reports `episode_id: null` — corpus case 3, a
     * GET /state against an environment that has never been reset. */
    char episode_id[OE_COUNTER_ID_MAX];
} oe_counter;

/* clang-format off */
static const oe_field OE_COUNTER_ACTION_FIELDS[] = {
    { "amount", OE_F_INT, "1",    NULL },
    { "note",   OE_F_STR, "\"\"", NULL },
    OE_FIELDS_END
};

static const oe_field OE_COUNTER_OBS_FIELDS[] = {
    { "total",     OE_F_INT, "0",    NULL },
    { "last_note", OE_F_STR, "\"\"", NULL },
    OE_FIELDS_END
};
/* clang-format on */

/* Python integers do not overflow and C's do — and signed overflow is undefined
 * behaviour, not a wrap. `{"amount": 9223372036854775807}` twice is a legal
 * OpenEnv message, so the addition is saturated rather than trusted. The
 * observable difference from the reference appears only for totals no captured
 * exchange contains, and undefined behaviour in a program a stranger is invited
 * to copy is not a trade worth making. */
static int64_t oe_counter_add(int64_t total, int64_t amount)
{
    if (amount > 0 && total > INT64_MAX - amount) {
        return INT64_MAX;
    }
    if (amount < 0 && total < INT64_MIN - amount) {
        return INT64_MIN;
    }
    return total + amount;
}

static oe_err oe_counter_reset(void *self, const oe_json *params, oe_obs *out)
{
    oe_counter *c  = (oe_counter *) self;
    const char *id = oe_obj_get_str(params, "episode_id", "");
    size_t      n  = (id != NULL) ? strlen(id) : 0;

    c->total = 0;
    c->steps = 0;

    /* `episode_id or "ep-fixed"`. oe_obj_get_str answers "" for an absent key,
     * for a null, for a value of the wrong type, and for a string containing an
     * interior NUL — and all five of those are falsy in Python too, so one test
     * covers the lot. */
    if (n > 0 && n < OE_COUNTER_ID_MAX) {
        memcpy(c->episode_id, id, n + 1);
    } else {
        memcpy(c->episode_id, OE_COUNTER_DEFAULT_ID,
               sizeof OE_COUNTER_DEFAULT_ID);
    }

    oe_obj_set_int(out->fields, "total", 0);
    oe_obj_set_str(out->fields, "last_note", "reset");
    /* reward stays null, done stays false, metadata stays empty — the zeroed
     * envelope the server handed us already reads that way, which is why a
     * reset that returns "nothing interesting" types nothing at all. */
    return OE_OK;
}

static oe_err oe_counter_step(void *self, const oe_json *action, oe_obs *out)
{
    oe_counter *c = (oe_counter *) self;

    c->total = oe_counter_add(c->total, oe_obj_get_int(action, "amount", 1));
    c->steps = oe_counter_add(c->steps, 1);

    oe_obj_set_int(out->fields, "total", c->total);
    oe_obj_set_str(out->fields, "last_note", oe_obj_get_str(action, "note", ""));
    oe_obj_set_int(out->metadata, "steps", c->steps);

    out->done   = (c->total >= 3);
    out->reward = OE_REWARD_REAL((double) c->total);
    return OE_OK;
}

/* The two base `State` fields belong to the protocol and the third belongs to
 * this environment, and the two transports disagree about how many of them a
 * client is shown: GET /state emits the first two and the WebSocket emits all
 * three. Writing all three here and letting the encoders differ is the point —
 * an environment cannot see which transport asked. */
static oe_err oe_counter_state(void *self, oe_json *out)
{
    oe_counter *c = (oe_counter *) self;

    if (c->episode_id[0] != '\0') {
        oe_obj_set_str(out, "episode_id", c->episode_id);
    } else {
        oe_obj_set_null(out, "episode_id");
    }
    oe_obj_set_int(out, "step_count", c->steps);
    oe_obj_set_int(out, "total", c->total);
    return OE_OK;
}

/* `name` is the Python CLASS name, because that is what the reference's default
 * metadata implementation reports; `task_env_name` is the manifest name passed
 * to create_app. The capture had both, and they disagree. */
static const oe_env OE_COUNTER_ENV = {
    .name          = "CounterEnvironment",
    .description   = "CounterEnvironment environment",
    .task_env_name = "counter_env",

    .action_fields      = OE_COUNTER_ACTION_FIELDS,
    .observation_fields = OE_COUNTER_OBS_FIELDS,

    .state_size = sizeof(oe_counter),
    .reset      = oe_counter_reset,
    .step       = oe_counter_step,
    .state      = oe_counter_state
};

#endif /* OE_TESTS_COUNTER_ENV_H */
