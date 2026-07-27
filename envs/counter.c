/* counter.c — READ:5 — the counter environment, as a program. Not protocol; see
 * docs/TOUR.md.
 *
 * READ THIS AFTER envs/echo.c. Echo has no state worth the name; this one adds
 * the three things a real environment has — a total that survives a step, a
 * `done` condition, and a `state` callback with something in it — and it is
 * still a table and three callbacks.
 *
 * IT IS ALSO HALF OF THE TEST ORACLE, WHICH IS WHY IT MAY NOT BE IMPROVED. The
 * sixty-one counter exchanges in tests/fixtures/reference-corpus.json were
 * captured from a Python server running interop/probe_env.py, of which the code
 * below is a literal port. Change it and you have not changed an example, you
 * have changed what the corpus MEANS: tests/t_replay.c would then be diffing our
 * bytes against a recording of some other environment.
 *
 * So `done` is `total >= 3` and not `> 3`; `reward` is `float(total)`, a REAL,
 * which is why every captured reward reads `1.0` and never `1`; `last_note` is
 * "reset" after a reset and the action's note after a step; `episode_id` is
 * `episode_id or "ep-fixed"`, so the empty string takes the default too. Each of
 * those is a byte in the fixtures. tests/counter_env.h carries the same table
 * with no `main`, because the replay must link no socket and a program must not
 * include from tests/ — the two are a pair: change one, change the other.
 *
 *     ./build/rel/bin/counter --port 8901 &   # the port the capture ran on
 */

#include <openenv/openenv.h>

#include <stdint.h>
#include <string.h>

/* The longest `episode_id` this environment will remember. The protocol's own
 * bound is 255 CHARACTERS, checked by POST /reset's request model, so a
 * 256-byte buffer holds every id the validated transport can deliver. The
 * WebSocket's reset applies no validation at all (WART-08), so a longer one can
 * arrive there — and is answered by keeping the default rather than by storing a
 * truncated id, because half an identifier is worse than none. */
#define COUNTER_ID_MAX 256

/* `episode_id or "ep-fixed"` in Python takes this branch for None AND for the
 * empty string, because "" is falsy. Corpus case 48's `state` frame reads
 * "ep-fixed", which is how we know the default is not the id we sent. */
#define COUNTER_DEFAULT_ID "ep-fixed"

/* One session's state, zeroed by the server before `init`/`reset`/`step` ever
 * see it. `total` and `steps` therefore start at 0 without this file saying so,
 * and `episode_id` starts as the empty string, which is a different fact from
 * "reset with a default id" — see counter_state. */
typedef struct {
    int64_t total;
    int64_t steps;
    char    episode_id[COUNTER_ID_MAX]; /* NUL-terminated: it is handed to
                                         * oe_obj_set_str, which takes a C
                                         * string and copies it into the arena */
} counter;

/* The Python:  class CounterAction(Action):       amount: int = 1; note: str = ""
 *              class CounterObservation(...):     total: int = 0; last_note: str = ""
 * Both fields of the action carry a default, so neither is required, and
 * GET /schema publishes exactly that. */
/* clang-format off */
static const oe_field COUNTER_ACTION[] = {
    { "amount", OE_F_INT, "1",    NULL },
    { "note",   OE_F_STR, "\"\"", NULL },
    OE_FIELDS_END
};

static const oe_field COUNTER_OBS[] = {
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
static int64_t counter_add(int64_t total, int64_t amount)
{
    if (amount > 0 && total > INT64_MAX - amount) {
        return INT64_MAX;
    }
    if (amount < 0 && total < INT64_MIN - amount) {
        return INT64_MIN;
    }
    return total + amount;
}

static oe_err counter_reset(void *self, const oe_json *params, oe_obs *out)
{
    counter    *c  = (counter *) self;
    const char *id = oe_obj_get_str(params, "episode_id", "");
    size_t      n  = (id != NULL) ? strlen(id) : 0;

    c->total = 0;
    c->steps = 0;

    /* oe_obj_get_str answers "" for an absent key, for a null, for a value of
     * the wrong type, and for a string containing an interior NUL. All four are
     * falsy in Python too, so one branch covers the lot. */
    if (n > 0 && n < COUNTER_ID_MAX) {
        memcpy(c->episode_id, id, n + 1);
    } else {
        memcpy(c->episode_id, COUNTER_DEFAULT_ID, sizeof COUNTER_DEFAULT_ID);
    }

    oe_obj_set_int(out->fields, "total", 0);
    oe_obj_set_str(out->fields, "last_note", "reset");
    /* reward stays null, done stays false, metadata stays empty — the zeroed
     * envelope the server handed us already reads that way, which is why a reset
     * that has nothing to report types nothing at all. */
    return OE_OK;
}

static oe_err counter_step(void *self, const oe_json *action, oe_obs *out)
{
    counter *c = (counter *) self;

    c->total = counter_add(c->total, oe_obj_get_int(action, "amount", 1));
    c->steps = counter_add(c->steps, 1);

    oe_obj_set_int(out->fields, "total", c->total);
    oe_obj_set_str(out->fields, "last_note", oe_obj_get_str(action, "note", ""));
    oe_obj_set_int(out->metadata, "steps", c->steps);

    out->done   = (c->total >= 3);
    out->reward = OE_REWARD_REAL((double) c->total);
    return OE_OK;
}

/* The two base `State` fields belong to the protocol and the third belongs to
 * this environment, and the two transports disagree about how many of them a
 * client is shown: GET /state emits the first two and the WebSocket `state`
 * message emits all three (WART-05). Writing all three here and letting the
 * encoders differ is the point — an environment cannot see which transport
 * asked, and it is not supposed to be able to.
 *
 * `episode_id` is null until the first reset, because the Python attribute is
 * `Optional[str] = None` until `reset` assigns it. Corpus case 3 is a GET /state
 * against an environment that has never been reset, and it reads null. */
static oe_err counter_state(void *self, oe_json *out)
{
    counter *c = (counter *) self;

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
 * metadata implementation reports (WART-07); `task_env_name` is the manifest
 * name that was passed to create_app. The capture has both, and they disagree —
 * GET /metadata says "CounterEnvironment" while GET /list_environments says
 * ["counter_env"] on the very same server. */
static const oe_env COUNTER = {
    .name          = "CounterEnvironment",
    .description   = "CounterEnvironment environment",
    .task_env_name = "counter_env",

    .action_fields      = COUNTER_ACTION,
    .observation_fields = COUNTER_OBS,

    .state_size = sizeof(counter),
    .reset      = counter_reset,
    .step       = counter_step,
    .state      = counter_state
};

int main(int argc, char **argv)
{
    return oe_main(argc, argv, &COUNTER);
}
