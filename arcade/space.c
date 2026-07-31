/* ARCADE — built ON the OpenEnv protocol, not part of the teaching core.
 * envs/ is the other side of this boundary: corpus-coupled oracles that may
 * not change, because tests diff their bytes against recordings. Delete this
 * directory and no corpus case, oracle verdict or generated ledger in this
 * repository changes: the one oracle that names a file here skips without it.
 * These are ordinary downstream environments, written with the same public
 * API any stranger gets: <openenv/openenv.h>, oe_main, and nothing else. */

/* space.c — coordinate geometry and linear transformations under one roof.
 * There is no picture to guess at: every fact is stated, and the tasks ask for
 * an invariant or an image that exact integer arithmetic can check. */

#include <openenv/openenv.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define SPACE_TEXT_MAX 768
#define SPACE_ANS_MAX   96

typedef struct {
    char text[SPACE_TEXT_MAX];
    char truth[SPACE_ANS_MAX];
    int  difficulty;
    int  kind;
    int  objects;
    int  steps;
    bool done;
} space_env;

static uint64_t space_random(uint64_t *s)
{
    uint64_t z = (*s += 0x9E3779B97F4A7C15ULL);

    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

static int space_between(uint64_t *s, int lo, int hi)
{
    return lo + (int) (space_random(s) % (uint64_t) (hi - lo + 1));
}

static bool space_white(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

static bool space_match(const oe_json *action, const char *truth)
{
    const char *p;
    const char *end;
    size_t      n;

    if (!oe_as_slice(oe_obj_get(action, "answer"), &p, &n) || n >= SPACE_ANS_MAX) {
        return false;
    }
    end = p + n;
    while (p < end && space_white(*p)) {
        p++;
    }
    while (end > p && space_white(end[-1])) {
        end--;
    }
    return (size_t) (end - p) == strlen(truth)
           && memcmp(p, truth, (size_t) (end - p)) == 0;
}

static void space_build(space_env *e, uint64_t seed, int difficulty)
{
    int kind;
    int n;

    if (difficulty < 1 || difficulty > 3) {
        difficulty = 1;
    }
    memset(e, 0, sizeof *e);
    e->difficulty = difficulty;
    kind          = space_between(&seed, 0, difficulty - 1);
    e->kind       = kind;

    if (kind == 0) {
        int x1  = space_between(&seed, -8, 8);
        int y1  = space_between(&seed, -8, 8);
        int dx  = space_between(&seed, 1, 4 + difficulty * 2);
        int dy  = space_between(&seed, -5 - difficulty, 5 + difficulty);
        int x2  = x1 + dx;
        int y2  = y1 + dy;
        int ans = dx * dx + dy * dy;

        e->objects = 2;
        n = snprintf(e->text, sizeof e->text,
                     "SPACE — coordinates replace an unreliable sketch.\n"
                     "Point A is (%d,%d) and point B is (%d,%d). What is the square "
                     "of the distance AB?\n"
                     "Data: kind=distance2; x1=%d; y1=%d; x2=%d; y2=%d\n"
                     "Return exactly: FINAL: <integer>",
                     x1, y1, x2, y2, x1, y1, x2, y2);
        (void) snprintf(e->truth, sizeof e->truth, "FINAL: %d", ans);
    } else if (kind == 1) {
        int a = space_between(&seed, -4, 4);
        int b = space_between(&seed, -4, 4);
        int c = space_between(&seed, -4, 4);
        int d = space_between(&seed, -4, 4);
        int x = space_between(&seed, -7, 7);
        int y = space_between(&seed, -7, 7);
        int u = a * x + b * y;
        int v = c * x + d * y;

        e->objects = 2;
        n = snprintf(e->text, sizeof e->text,
                     "SPACE — follow a linear transformation, component by component.\n"
                     "The matrix [[%d,%d],[%d,%d]] acts on the column vector (%d,%d). "
                     "What image vector results?\n"
                     "Data: kind=image; a=%d; b=%d; c=%d; d=%d; x=%d; y=%d\n"
                     "Return exactly: FINAL: (<integer>,<integer>)",
                     a, b, c, d, x, y, a, b, c, d, x, y);
        (void) snprintf(e->truth, sizeof e->truth, "FINAL: (%d,%d)", u, v);
    } else {
        int width  = space_between(&seed, 2, 8);
        int height = space_between(&seed, 2, 8);
        int a;
        int b;
        int c;
        int d;
        int det;
        int ans;

        do {
            a   = space_between(&seed, -4, 4);
            b   = space_between(&seed, -4, 4);
            c   = space_between(&seed, -4, 4);
            d   = space_between(&seed, -4, 4);
            det = a * d - b * c;
        } while (det == 0);
        if (det < 0) {
            det = -det;
        }
        ans        = width * height * det;
        e->objects = 4;
        n = snprintf(e->text, sizeof e->text,
                     "SPACE — area changes by the absolute determinant.\n"
                     "A rectangle has width %d and height %d. Every point is transformed "
                     "by [[%d,%d],[%d,%d]]. What is the area of its image?\n"
                     "Data: kind=area_image; width=%d; height=%d; a=%d; b=%d; c=%d; d=%d\n"
                     "Return exactly: FINAL: <integer>",
                     width, height, a, b, c, d, width, height, a, b, c, d);
        (void) snprintf(e->truth, sizeof e->truth, "FINAL: %d", ans);
    }
    if (n < 0 || (size_t) n >= sizeof e->text) {
        e->text[0] = '\0';
    }
}

static void space_observe(const space_env *e, oe_obs *out)
{
    static const char *const kinds[] = { "distance2", "image", "area_image" };

    oe_obj_set_str(out->fields, "input_text", e->text);
    oe_obj_set_int(out->fields, "difficulty", e->difficulty);
    oe_obj_set_str(out->fields, "task_kind", kinds[e->kind]);
    oe_obj_set_int(out->fields, "objects", e->objects);
    oe_obj_set_str(out->fields, "answer", e->done ? e->truth : "");
    out->done = e->done;
}

static oe_err space_init(void *self)
{
    space_build((space_env *) self, 0, 1);
    return OE_OK;
}

static oe_err space_reset(void *self, const oe_json *params, oe_obs *out)
{
    space_build((space_env *) self, (uint64_t) oe_obj_get_int(params, "seed", 0),
                (int) oe_obj_get_int(params, "difficulty", 1));
    space_observe((space_env *) self, out);
    return OE_OK;
}

static oe_err space_step(void *self, const oe_json *action, oe_obs *out)
{
    space_env *e = (space_env *) self;

    if (e->done) {
        space_observe(e, out);
        return OE_OK;
    }
    e->steps++;
    e->done      = true;
    out->reward = OE_REWARD_INT(space_match(action, e->truth) ? 1 : 0);
    space_observe(e, out);
    return OE_OK;
}

static oe_err space_state(void *self, oe_json *out)
{
    space_env *e = (space_env *) self;

    oe_obj_set_null(out, "episode_id");
    oe_obj_set_int(out, "step_count", e->steps);
    oe_obj_set_int(out, "objects", e->objects);
    return OE_OK;
}

static const oe_field SPACE_ACTION[] = {
    { "answer", OE_F_STR, "\"\"",
      "The exact invariant or image in the requested `FINAL:` grammar. Only ASCII "
      "whitespace at the two ends is ignored." },
    OE_FIELDS_END
};

static const oe_field SPACE_OBS[] = {
    { "input_text", OE_F_STR, "\"\"", "The complete coordinate or transformation task." },
    { "difficulty", OE_F_INT, "1", "The requested curriculum preset, 1 to 3." },
    { "task_kind", OE_F_STR, "\"\"", "Squared distance, image, or transformed area." },
    { "objects", OE_F_INT, "0", "Points or geometric objects named in the task." },
    { "answer", OE_F_STR, "\"\"", "The exact result, revealed only after done." },
    OE_FIELDS_END
};

static const oe_env SPACE = {
    .name = "SpaceEnvironment",
    .description =
        "Coordinate geometry and linear transformations with every fact stated in "
        "text. Difficulty 1 asks a squared distance, 2 also applies a two-dimensional "
        "matrix to a vector, and 3 also asks how determinant changes area. Diagrams "
        "are never evidence, all arithmetic is exact, reward is exact-match INT 1 or "
        "0, and reset {\"seed\":N,\"difficulty\":1|2|3} is deterministic.",
    .task_env_name = "space",
    .action_fields = SPACE_ACTION,
    .observation_fields = SPACE_OBS,
    .state_size = sizeof(space_env),
    .init = space_init,
    .reset = space_reset,
    .step = space_step,
    .state = space_state
};

int main(int argc, char **argv)
{
    return oe_main(argc, argv, &SPACE);
}
