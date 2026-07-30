/* task_env.h — the C twin of interop/task_env.py, MINUS the task provider.
 * Not protocol; see docs/TOUR.md.
 *
 * WHY THIS ENVIRONMENT EXISTS, AND WHY IT IS DELIBERATELY INCOMPLETE. Its Python
 * twin declares a TaskProvider (interfaces.py:80-112) — the five optional methods
 * list_splits / list_tasks / num_tasks / get_task / get_task_range — so its five
 * task routes carry real dataset rows and its out-of-range index is a 400. This
 * project DECLINES to implement task providers: NEXT item 24, a named re-open
 * condition — no upstream client consumes these routes (grep found none). So
 * `oe_env` has no provider callback and this twin has none either.
 *
 * The consequence is on the wire, and it is the whole reason this file is in the
 * corpus. Every task route here answers 501, exactly as the counter does, so the
 * Python twin's real 200s and its 400 (corpus cases 97-102) are a divergence we
 * REFUSE on evidence — a decision, not a to-do, and not out-of-scope. What the
 * corpus exercises against OUR code on port 8907 is GET /list_environments
 * (which needs no provider — case 96, `["task_env"]`, a REPLAY) and the five
 * task routes reaching that 501. reset/step/state are ported faithfully but sit
 * on no 8907 exchange in the corpus.
 *
 *     class TaskAction(Action):           answer: str = ""
 *     class TaskObservation(Observation): prompt: str = ""
 *     class TaskState(State):             (base fields only)
 *     reset(...) -> TaskObservation(prompt="1 + 1", reward=None, done=False)
 *     step(a)    -> TaskObservation(prompt="1 + 1", reward=0.0, done=True)
 *     state      -> {"episode_id":"task","step_count":0}
 *
 * The prompt is constant because the Python twin sets `self._prompt` to the
 * first train task's prompt in reset() and returns it unchanged from step().
 *
 * ONE ENVIRONMENT, TWO FILES, HALF A PORT. interop/task_env.py owns the socket
 * and the provider; this copy owns neither, because the replay must link no
 * socket and the SDK declines the provider. Change one, change the other for the
 * env shape they share — the provider lives only in the Python one, on purpose.
 */
#ifndef OE_TESTS_TASK_ENV_H
#define OE_TESTS_TASK_ENV_H

#include "openenv/openenv.h"

/* clang-format off */
static const oe_field OE_TASK_ACTION_FIELDS[] = {
    { "answer", OE_F_STR, "\"\"", NULL },
    OE_FIELDS_END
};

static const oe_field OE_TASK_OBS_FIELDS[] = {
    { "prompt", OE_F_STR, "\"\"", NULL },
    OE_FIELDS_END
};
/* clang-format on */

typedef struct {
    int64_t steps;
} oe_task_state;

static oe_err oe_task_reset(void *self, const oe_json *params, oe_obs *out)
{
    oe_task_state *s = (oe_task_state *) self;

    (void) params;
    s->steps = 0;
    oe_obj_set_str(out->fields, "prompt", "1 + 1");
    return OE_OK;
}

static oe_err oe_task_step(void *self, const oe_json *action, oe_obs *out)
{
    oe_task_state *s = (oe_task_state *) self;

    (void) action;
    if (s->steps < INT64_MAX) {
        s->steps++;
    }
    oe_obj_set_str(out->fields, "prompt", "1 + 1");
    out->reward = OE_REWARD_REAL(0.0);
    out->done   = 1;
    return OE_OK;
}

static oe_err oe_task_state_fn(void *self, oe_json *out)
{
    (void) self;
    oe_obj_set_str(out, "episode_id", "task");
    oe_obj_set_int(out, "step_count", 0);
    return OE_OK;
}

/* `name` is the Python CLASS name reported at GET /metadata; `task_env_name` is
 * the manifest name passed to create_app and the one the Task API answers to. */
static const oe_env OE_TASK_ENV = {
    .name          = "TaskEnvironment",
    .description   = "TaskEnvironment environment",
    .task_env_name = "task_env",

    .action_fields      = OE_TASK_ACTION_FIELDS,
    .observation_fields = OE_TASK_OBS_FIELDS,

    .state_size = sizeof(oe_task_state),
    .reset      = oe_task_reset,
    .step       = oe_task_step,
    .state      = oe_task_state_fn
};

#endif /* OE_TESTS_TASK_ENV_H */
