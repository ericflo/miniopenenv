/* echo.c — READ:4 — the smallest complete OpenEnv environment. A whole program.
 *
 * READ THIS ONE FIRST — it is step 4 of docs/TOUR.md and the whole answer to
 * "what must an environment author write". Every line of it is here: two field
 * tables, one state struct, three callbacks, one table, one main.
 *
 * WHAT IS NOT HERE, AND WHY THAT IS THE POINT.
 *   No allocator, of any kind, and no ownership question at all — the server
 *   allocates and zeroes `state_size` bytes per session and hands them back as
 *   `self`, so N concurrent sessions cost an author no thought. Nothing below
 *   needs releasing, because nothing below was taken.
 *   No error branch. `oe_obj_set_*` cannot fail from your side: an exhausted
 *   budget is latched by the library and becomes one error frame, once, at the
 *   encode boundary.
 *   No null check. Every getter takes a fallback and tolerates a NULL value.
 *   No socket, no HTTP, no JSON, no framing, no schema code, no validator.
 *
 * `tools/check.sh` rule 10 greps this file for FOUR spellings — the arena type,
 * the two C allocator functions, and the error-name helper — so all three
 * paragraphs above are a build failure rather than a sentence in a README: the
 * first three spellings guard "no allocator, nothing to release" and the fourth
 * guards "no error branch". This comment names none of the four, because the
 * grep is over the whole file and a sentence that quoted them would fail the
 * rule it is describing. Read `tools/check.sh` rule 10 for the list, then add
 * one of them here and watch `make check` refuse the build.
 *
 * WHAT IT DOES. `step` echoes the action's `message` back as the observation's
 * `echoed`, and `state` reports how many steps this session has taken. That is
 * the whole environment; the protocol around it lives somewhere else, and
 * `make lines` prints how much of it there is.
 *
 * NEXT. `envs/counter.c` adds state, a reward and a `done` condition — it is
 * the literal port of the Python environment the captured corpus was recorded
 * against. `envs/rewards.c` is the one after that: the same reward value
 * arriving as two different JSON types on the two transports, which is the
 * divergence the whole encoder table exists for. */

#include <openenv/openenv.h>

/* The action and observation shapes. C has no reflection, so this table is the
 * whole substitute for pydantic — and its only consumers are GET /schema,
 * GET /openapi.json and the validator. Nothing here encodes anything.
 *
 * `message` has no default, and THAT is what makes it required: the protocol's
 * `required` array is derived from this one fact, so the table cannot
 * contradict itself. */
/* clang-format off */
static const oe_field ECHO_ACTION[] = {
    { "message", OE_F_STR, NULL, "The message to echo back" },
    OE_FIELDS_END
};

static const oe_field ECHO_OBS[] = {
    { "echoed", OE_F_STR, "\"\"", NULL },
    OE_FIELDS_END
};
/* clang-format on */

/* One session's state. The server zeroes it, so `n` starts at 0 without this
 * file saying so. */
typedef struct {
    int64_t n;
} echo;

static oe_err echo_reset(void *self, const oe_json *params, oe_obs *out)
{
    /* WART-08: a reset over the WebSocket carries no validation at all, so
     * `params` is whatever the peer sent. This environment reads none of it. */
    (void) params;
    ((echo *) self)->n = 0;
    oe_obj_set_str(out->fields, "echoed", "");
    return OE_OK;
}

static oe_err echo_step(void *self, const oe_json *action, oe_obs *out)
{
    ((echo *) self)->n++;
    oe_obj_set_str(out->fields, "echoed", oe_obj_get_str(action, "message", ""));
    /* `reward` stays null and `done` stays false: the envelope arrived zeroed
     * and an environment that has nothing to say about them says nothing. */
    return OE_OK;
}

/* `episode_id` and `step_count` are the base State's fields — the protocol's,
 * not this environment's. GET /state shows exactly these two and the WebSocket
 * `state` message shows everything written here, which is the same divergence
 * WART-05 names in the server. */
static oe_err echo_state(void *self, oe_json *out)
{
    oe_obj_set_null(out, "episode_id");
    oe_obj_set_int(out, "step_count", ((echo *) self)->n);
    return OE_OK;
}

/* `name` is what GET /metadata reports, and the reference reports the Python
 * CLASS name there rather than the manifest name (WART-07). */
static const oe_env ECHO = {
    .name        = "EchoEnvironment",
    .description = "EchoEnvironment environment",

    .action_fields      = ECHO_ACTION,
    .observation_fields = ECHO_OBS,

    .state_size = sizeof(echo),
    .reset      = echo_reset,
    .step       = echo_step,
    .state      = echo_state
};

int main(int argc, char **argv)
{
    return oe_main(argc, argv, &ECHO);
}
