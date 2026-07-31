/* ARCADE — built ON the OpenEnv protocol, not part of the teaching core.
 * envs/ is the other side of this boundary: corpus-coupled oracles that may
 * not change, because tests diff their bytes against recordings. Delete this
 * directory and no corpus case, oracle verdict or generated ledger in this
 * repository changes: the one oracle that names a file here skips without it.
 * These are ordinary downstream environments, written with the same public
 * API any stranger gets: <openenv/openenv.h>, oe_main, and nothing else. */

/* change.c — one-variable functions on declared domains. The first release
 * stays inside exact polynomial families: derivatives at a point, definite
 * integrals, and global maxima. It does not call approximate arithmetic a
 * calculus engine, and it does not ask a generic simplifier for equivalence. */

#include <openenv/openenv.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define CHANGE_TEXT_MAX 768
#define CHANGE_ANS_MAX   96

typedef struct {
    char text[CHANGE_TEXT_MAX];
    char truth[CHANGE_ANS_MAX];
    int  difficulty;
    int  kind;
    int  degree;
    int  steps;
    bool done;
} change;

static uint64_t change_random(uint64_t *s)
{
    uint64_t z = (*s += 0x9E3779B97F4A7C15ULL);

    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

static int change_between(uint64_t *s, int lo, int hi)
{
    return lo + (int) (change_random(s) % (uint64_t) (hi - lo + 1));
}

static bool change_space(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

static bool change_match(const oe_json *action, const char *truth)
{
    const char *p;
    const char *end;
    size_t      n;

    if (!oe_as_slice(oe_obj_get(action, "answer"), &p, &n) || n >= CHANGE_ANS_MAX) {
        return false;
    }
    end = p + n;
    while (p < end && change_space(*p)) {
        p++;
    }
    while (end > p && change_space(end[-1])) {
        end--;
    }
    return (size_t) (end - p) == strlen(truth)
           && memcmp(p, truth, (size_t) (end - p)) == 0;
}

static void change_build(change *c, uint64_t seed, int difficulty)
{
    int kind;
    int n;

    if (difficulty < 1 || difficulty > 3) {
        difficulty = 1;
    }
    memset(c, 0, sizeof *c);
    c->difficulty = difficulty;
    kind          = change_between(&seed, 0, difficulty - 1);
    c->kind       = kind;

    if (kind == 0) {
        int a   = change_between(&seed, 1, 3 + difficulty * 2);
        int b   = change_between(&seed, -9, 9);
        int d   = change_between(&seed, -12, 12);
        int k   = change_between(&seed, -8, 8);
        int at  = change_between(&seed, -5, 7);
        int ans = 3 * a * at * at + 2 * b * at + d;

        c->degree = 3;
        n = snprintf(c->text, sizeof c->text,
                     "CHANGE — read a function as a rule for how a quantity varies.\n"
                     "Let f(t) = %d*t^3 %+d*t^2 %+d*t %+d.\n"
                     "What is the instantaneous rate f'(t) at t=%d?\n"
                     "Data: kind=derivative; a=%d; b=%d; c=%d; d=%d; at=%d\n"
                     "Return exactly: FINAL: <integer>",
                     a, b, d, k, at, a, b, d, k, at);
        (void) snprintf(c->truth, sizeof c->truth, "FINAL: %d", ans);
    } else if (kind == 1) {
        int a     = change_between(&seed, 1, 30) * 2;
        int b     = change_between(&seed, -50, 50);
        int upper = change_between(&seed, 2, 20);
        int ans   = a * upper * upper / 2 + b * upper;

        c->degree = 1;
        n = snprintf(c->text, sizeof c->text,
                     "CHANGE — accumulate a rate over a stated interval.\n"
                     "Let f(t) = %d*t %+d. Find the exact value of the definite "
                     "integral of f from t=0 through t=%d.\n"
                     "Data: kind=integral; a=%d; b=%d; lower=0; upper=%d\n"
                     "Return exactly: FINAL: <integer>",
                     a, b, upper, a, b, upper);
        (void) snprintf(c->truth, sizeof c->truth, "FINAL: %d", ans);
    } else {
        int h     = change_between(&seed, -4, 8);
        int peak  = change_between(&seed, 8, 40);
        int scale = change_between(&seed, 1, 5);
        int lo    = h - change_between(&seed, 1, 5);
        int hi    = h + change_between(&seed, 1, 5);

        c->degree = 2;
        n = snprintf(c->text, sizeof c->text,
                     "CHANGE — a global answer must respect the whole domain.\n"
                     "For %d <= t <= %d, let f(t) = %d - %d*(t - %d)^2.\n"
                     "Where is f greatest, and what is that value?\n"
                     "Data: kind=maximum; peak=%d; scale=%d; center=%d; lower=%d; "
                     "upper=%d\n"
                     "Return exactly: ARGMAX: <integer>; MAXIMUM: <integer>",
                     lo, hi, peak, scale, h, peak, scale, h, lo, hi);
        (void) snprintf(c->truth, sizeof c->truth, "ARGMAX: %d; MAXIMUM: %d", h,
                        peak);
    }
    if (n < 0 || (size_t) n >= sizeof c->text) {
        c->text[0] = '\0';
    }
}

static void change_observe(const change *c, oe_obs *out)
{
    static const char *const kinds[] = { "derivative", "integral", "maximum" };

    oe_obj_set_str(out->fields, "input_text", c->text);
    oe_obj_set_int(out->fields, "difficulty", c->difficulty);
    oe_obj_set_str(out->fields, "task_kind", kinds[c->kind]);
    oe_obj_set_int(out->fields, "degree", c->degree);
    oe_obj_set_str(out->fields, "answer", c->done ? c->truth : "");
    out->done = c->done;
}

static oe_err change_init(void *self)
{
    change_build((change *) self, 0, 1);
    return OE_OK;
}

static oe_err change_reset(void *self, const oe_json *params, oe_obs *out)
{
    change_build((change *) self, (uint64_t) oe_obj_get_int(params, "seed", 0),
                 (int) oe_obj_get_int(params, "difficulty", 1));
    change_observe((change *) self, out);
    return OE_OK;
}

static oe_err change_step(void *self, const oe_json *action, oe_obs *out)
{
    change *c = (change *) self;

    if (c->done) {
        change_observe(c, out);
        return OE_OK;
    }
    c->steps++;
    c->done     = true;
    out->reward = OE_REWARD_INT(change_match(action, c->truth) ? 1 : 0);
    change_observe(c, out);
    return OE_OK;
}

static oe_err change_state(void *self, oe_json *out)
{
    change *c = (change *) self;

    oe_obj_set_null(out, "episode_id");
    oe_obj_set_int(out, "step_count", c->steps);
    oe_obj_set_int(out, "degree", c->degree);
    return OE_OK;
}

static const oe_field CHANGE_ACTION[] = {
    { "answer", OE_F_STR, "\"\"",
      "The exact value or value pair in the requested bounded grammar. Only "
      "ASCII whitespace at the two ends is ignored." },
    OE_FIELDS_END
};

static const oe_field CHANGE_OBS[] = {
    { "input_text", OE_F_STR, "\"\"", "The complete text-only function problem." },
    { "difficulty", OE_F_INT, "1", "The requested curriculum preset, 1 to 3." },
    { "task_kind", OE_F_STR, "\"\"", "Derivative, definite integral, or maximum." },
    { "degree", OE_F_INT, "0", "The polynomial degree." },
    { "answer", OE_F_STR, "\"\"", "The exact result, revealed only after done." },
    OE_FIELDS_END
};

static const oe_env CHANGE = {
    .name = "ChangeEnvironment",
    .description =
        "Functions and change in small exact polynomial families. Difficulty 1 asks "
        "for a derivative at a point, 2 also includes a definite integral, and 3 "
        "also includes a global maximum on a compact domain. Domains and conventions "
        "are written into the prompt, no generic symbolic equivalence is attempted, "
        "reward is exact-match INT 1 or 0, and seeded resets are deterministic.",
    .task_env_name = "change",
    .action_fields = CHANGE_ACTION,
    .observation_fields = CHANGE_OBS,
    .state_size = sizeof(change),
    .init = change_init,
    .reset = change_reset,
    .step = change_step,
    .state = change_state
};

int main(int argc, char **argv)
{
    return oe_main(argc, argv, &CHANGE);
}
