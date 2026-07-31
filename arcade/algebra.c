/* ARCADE — built ON the OpenEnv protocol, not part of the teaching core.
 * envs/ is the other side of this boundary: corpus-coupled oracles that may
 * not change, because tests diff their bytes against recordings. Delete this
 * directory and no corpus case, oracle verdict or generated ledger in this
 * repository changes: the one oracle that names a file here skips without it.
 * These are ordinary downstream environments, written with the same public
 * API any stranger gets: <openenv/openenv.h>, oe_main, and nothing else. */

/* algebra.c — exact expressions and complete solution sets. The generator
 * plants a solution to make a well-formed problem, then derives the displayed
 * coefficients from it. The grader stores the complete canonical result; the
 * independent mathlab client solves the printed coefficients afresh. */

#include <openenv/openenv.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define ALGEBRA_TEXT_MAX 768
#define ALGEBRA_ANS_MAX  96

typedef struct {
    char text[ALGEBRA_TEXT_MAX];
    char truth[ALGEBRA_ANS_MAX];
    int  difficulty;
    int  kind;
    int  variables;
    int  steps;
    bool done;
} algebra;

static uint64_t algebra_random(uint64_t *s)
{
    uint64_t z = (*s += 0x9E3779B97F4A7C15ULL);

    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

static int algebra_between(uint64_t *s, int lo, int hi)
{
    return lo + (int) (algebra_random(s) % (uint64_t) (hi - lo + 1));
}

static int algebra_nonzero(uint64_t *s, int span)
{
    int v = 0;

    while (v == 0) {
        v = algebra_between(s, -span, span);
    }
    return v;
}

static bool algebra_space(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

static bool algebra_match(const oe_json *action, const char *truth)
{
    const char *p;
    const char *end;
    size_t      n;

    if (!oe_as_slice(oe_obj_get(action, "answer"), &p, &n) || n >= ALGEBRA_ANS_MAX) {
        return false;
    }
    end = p + n;
    while (p < end && algebra_space(*p)) {
        p++;
    }
    while (end > p && algebra_space(end[-1])) {
        end--;
    }
    return (size_t) (end - p) == strlen(truth)
           && memcmp(p, truth, (size_t) (end - p)) == 0;
}

static void algebra_build(algebra *a, uint64_t seed, int difficulty)
{
    int kind;
    int n;

    if (difficulty < 1 || difficulty > 3) {
        difficulty = 1;
    }
    memset(a, 0, sizeof *a);
    a->difficulty = difficulty;
    kind          = algebra_between(&seed, 0, difficulty - 1);
    a->kind       = kind;

    if (kind == 0) {
        int x    = algebra_between(&seed, -40, 40);
        int mul  = algebra_nonzero(&seed, 6 + difficulty * 2);
        int add  = algebra_between(&seed, -50, 50);
        int rhs  = mul * x + add;

        a->variables = 1;
        n = snprintf(a->text, sizeof a->text,
                     "ALGEBRA — solve for the whole solution set.\n"
                     "Find the real value of x that satisfies\n"
                     "    %d*x %+d = %d\n"
                     "Data: kind=linear; a=%d; b=%d; c=%d\n"
                     "Return exactly: FINAL: x=<integer>",
                     mul, add, rhs, mul, add, rhs);
        (void) snprintf(a->truth, sizeof a->truth, "FINAL: x=%d", x);
    } else if (kind == 1) {
        int x   = algebra_between(&seed, -20, 20);
        int y   = algebra_between(&seed, -20, 20);
        int aa  = algebra_nonzero(&seed, 8);
        int bb  = algebra_nonzero(&seed, 8);
        int cc  = algebra_nonzero(&seed, 8);
        int dd  = algebra_nonzero(&seed, 8);
        int det = aa * dd - bb * cc;
        int ee;
        int ff;

        while (det == 0) {
            dd  = algebra_nonzero(&seed, 8);
            det = aa * dd - bb * cc;
        }
        ee = aa * x + bb * y;
        ff = cc * x + dd * y;
        a->variables = 2;
        n = snprintf(a->text, sizeof a->text,
                     "ALGEBRA — two constraints must hold at once.\n"
                     "Find the unique real pair (x,y):\n"
                     "    %d*x %+d*y = %d\n"
                     "    %d*x %+d*y = %d\n"
                     "Data: kind=system; a=%d; b=%d; c=%d; d=%d; e=%d; f=%d\n"
                     "Return exactly: FINAL: x=<integer>, y=<integer>",
                     aa, bb, ee, cc, dd, ff, aa, bb, cc, dd, ee, ff);
        (void) snprintf(a->truth, sizeof a->truth, "FINAL: x=%d, y=%d", x, y);
    } else {
        int r1 = algebra_between(&seed, -30, 28);
        int r2 = algebra_between(&seed, r1 + 1, 30);
        int b  = -(r1 + r2);
        int c  = r1 * r2;

        a->variables = 1;
        n = snprintf(a->text, sizeof a->text,
                     "ALGEBRA — give every real root, with no extras.\n"
                     "Solve\n"
                     "    x^2 %+d*x %+d = 0\n"
                     "Data: kind=quadratic; A=1; B=%d; C=%d\n"
                     "Return the roots in increasing order exactly as:\n"
                     "FINAL: x={<integer>,<integer>}",
                     b, c, b, c);
        (void) snprintf(a->truth, sizeof a->truth, "FINAL: x={%d,%d}", r1, r2);
    }
    if (n < 0 || (size_t) n >= sizeof a->text) {
        a->text[0] = '\0';
    }
}

static void algebra_observe(const algebra *a, oe_obs *out)
{
    static const char *const kinds[] = { "linear", "system", "quadratic" };

    oe_obj_set_str(out->fields, "input_text", a->text);
    oe_obj_set_int(out->fields, "difficulty", a->difficulty);
    oe_obj_set_str(out->fields, "task_kind", kinds[a->kind]);
    oe_obj_set_int(out->fields, "variables", a->variables);
    oe_obj_set_str(out->fields, "answer", a->done ? a->truth : "");
    out->done = a->done;
}

static oe_err algebra_init(void *self)
{
    algebra_build((algebra *) self, 0, 1);
    return OE_OK;
}

static oe_err algebra_reset(void *self, const oe_json *params, oe_obs *out)
{
    algebra_build((algebra *) self, (uint64_t) oe_obj_get_int(params, "seed", 0),
                  (int) oe_obj_get_int(params, "difficulty", 1));
    algebra_observe((algebra *) self, out);
    return OE_OK;
}

static oe_err algebra_step(void *self, const oe_json *action, oe_obs *out)
{
    algebra *a = (algebra *) self;

    if (a->done) {
        algebra_observe(a, out);
        return OE_OK;
    }
    a->steps++;
    a->done     = true;
    out->reward = OE_REWARD_INT(algebra_match(action, a->truth) ? 1 : 0);
    algebra_observe(a, out);
    return OE_OK;
}

static oe_err algebra_state(void *self, oe_json *out)
{
    algebra *a = (algebra *) self;

    oe_obj_set_null(out, "episode_id");
    oe_obj_set_int(out, "step_count", a->steps);
    oe_obj_set_int(out, "variables", a->variables);
    return OE_OK;
}

static const oe_field ALGEBRA_ACTION[] = {
    { "answer", OE_F_STR, "\"\"",
      "The complete solution in the exact `FINAL:` grammar requested by the prompt. "
      "Only ASCII whitespace at the two ends is ignored." },
    OE_FIELDS_END
};

static const oe_field ALGEBRA_OBS[] = {
    { "input_text", OE_F_STR, "\"\"", "The complete text-only algebra problem." },
    { "difficulty", OE_F_INT, "1", "The requested curriculum preset, 1 to 3." },
    { "task_kind", OE_F_STR, "\"\"", "Linear equation, system, or quadratic." },
    { "variables", OE_F_INT, "0", "The number of unknowns in the answer." },
    { "answer", OE_F_STR, "\"\"", "The complete solution, revealed only after done." },
    OE_FIELDS_END
};

static const oe_env ALGEBRA = {
    .name = "AlgebraEnvironment",
    .description =
        "Exact algebra over a deliberately bounded grammar. Difficulty 1 asks a "
        "linear equation, 2 mixes linear equations and unique two-variable systems, "
        "and 3 also includes monic quadratics with two distinct integer roots. The "
        "prompt asks for the complete solution set, not a planted witness. Answers "
        "are canonical bounded strings, reward is exact-match INT 1 or 0, and reset "
        "{\"seed\":N,\"difficulty\":1|2|3} reproduces the same problem.",
    .task_env_name = "algebra",
    .action_fields = ALGEBRA_ACTION,
    .observation_fields = ALGEBRA_OBS,
    .state_size = sizeof(algebra),
    .init = algebra_init,
    .reset = algebra_reset,
    .step = algebra_step,
    .state = algebra_state
};

int main(int argc, char **argv)
{
    return oe_main(argc, argv, &ALGEBRA);
}
