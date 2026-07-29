/* env.c — the smallest complete OpenEnv environment: a per-session running
 * total. This is the whole program. `make` (see README.md) turns it into a
 * server that answers every OpenEnv route, GET /schema, and WebSocket episodes.
 *
 * An environment is a field table and two callbacks. There is no allocator, no
 * ownership question and no error branch: the library zeroes state_size bytes
 * per session and hands them back as `self`, and every setter is safe on an
 * exhausted arena. The fully-commented version, with every line explained, is
 * envs/echo.c in the miniopenenv library this directory vendors. */

#include <openenv/openenv.h>

static const oe_field ACTION[] = {
    { "amount", OE_F_INT, "1", "How much to add this step" },
    OE_FIELDS_END
};

static const oe_field OBSERVATION[] = {
    { "total", OE_F_INT, "0", NULL },
    OE_FIELDS_END
};

typedef struct {
    int64_t total;
} starter;

static oe_err reset(void *self, const oe_json *params, oe_obs *out)
{
    (void) params;
    ((starter *) self)->total = 0;
    oe_obj_set_int(out->fields, "total", 0);
    return OE_OK;
}

static oe_err step(void *self, const oe_json *action, oe_obs *out)
{
    starter *s = (starter *) self;
    s->total += oe_obj_get_int(action, "amount", 1);
    oe_obj_set_int(out->fields, "total", s->total);
    return OE_OK;
}

static const oe_env ENV = {
    .name        = "StarterEnvironment",
    .description = "A per-session running total you add to.",

    .action_fields      = ACTION,
    .observation_fields = OBSERVATION,

    .state_size = sizeof(starter),
    .reset      = reset,
    .step       = step
};

int main(int argc, char **argv)
{
    return oe_main(argc, argv, &ENV);
}
