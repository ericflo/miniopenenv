/* ARCADE — built ON the OpenEnv protocol, not part of the teaching core.
 * envs/ is the other side of this boundary: corpus-coupled oracles that may
 * not change, because tests diff their bytes against recordings. Delete this
 * directory and no corpus case, oracle verdict or generated ledger in this
 * repository changes: the one oracle that names a file here skips without it.
 * These are ordinary downstream environments, written with the same public
 * API any stranger gets: <openenv/openenv.h>, oe_main, and nothing else. */

/* chance.c — finite probability with every sampling convention stated. The
 * tasks use exact counts and reduced fractions; no simulation, tolerance, or
 * unspoken replacement rule sits in the reward path. */

#include <openenv/openenv.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define CHANCE_TEXT_MAX 896
#define CHANCE_ANS_MAX   64

typedef struct {
    char text[CHANCE_TEXT_MAX];
    char truth[CHANCE_ANS_MAX];
    int  difficulty;
    int  kind;
    int  outcomes;
    int  steps;
    bool done;
} chance;

static uint64_t chance_random(uint64_t *s)
{
    uint64_t z = (*s += 0x9E3779B97F4A7C15ULL);

    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

static int chance_between(uint64_t *s, int lo, int hi)
{
    return lo + (int) (chance_random(s) % (uint64_t) (hi - lo + 1));
}

static int chance_gcd(int a, int b)
{
    while (b != 0) {
        int r = a % b;

        a = b;
        b = r;
    }
    return a < 0 ? -a : a;
}

static int chance_choose(int n, int k)
{
    int v = 1;
    int i;

    if (k < 0 || k > n) {
        return 0;
    }
    if (k > n - k) {
        k = n - k;
    }
    for (i = 1; i <= k; i++) {
        v = v * (n - k + i) / i;
    }
    return v;
}

static void chance_fraction(char *dst, size_t cap, int p, int q)
{
    int g = chance_gcd(p, q);

    (void) snprintf(dst, cap, "FINAL: %d/%d", p / g, q / g);
}

static bool chance_space(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

static bool chance_match(const oe_json *action, const char *truth)
{
    const char *p;
    const char *end;
    size_t      n;

    if (!oe_as_slice(oe_obj_get(action, "answer"), &p, &n) || n >= CHANCE_ANS_MAX) {
        return false;
    }
    end = p + n;
    while (p < end && chance_space(*p)) {
        p++;
    }
    while (end > p && chance_space(end[-1])) {
        end--;
    }
    return (size_t) (end - p) == strlen(truth)
           && memcmp(p, truth, (size_t) (end - p)) == 0;
}

static void chance_build(chance *c, uint64_t seed, int difficulty)
{
    int kind;

    if (difficulty < 1 || difficulty > 3) {
        difficulty = 1;
    }
    memset(c, 0, sizeof *c);
    c->difficulty = difficulty;
    kind          = chance_between(&seed, 0, difficulty - 1);
    c->kind       = kind;

    if (kind == 0) {
        int red   = chance_between(&seed, 1, 80);
        int blue  = chance_between(&seed, 1, 80);
        int total = red + blue;

        c->outcomes = total;
        (void) snprintf(c->text, sizeof c->text,
                        "CHANCE — begin with the sample space the process actually uses.\n"
                        "A bag contains %d red and %d blue tokens. One token is drawn "
                        "uniformly. What is the probability it is red?\n"
                        "Data: kind=one; red=%d; blue=%d; draws=1; replacement=no; "
                        "order=no\n"
                        "Return exactly: FINAL: <reduced fraction>",
                        red, blue, red, blue);
        chance_fraction(c->truth, sizeof c->truth, red, total);
    } else if (kind == 1) {
        int red   = chance_between(&seed, 2, 60);
        int blue  = chance_between(&seed, 1, 60);
        int total = red + blue;
        int p     = chance_choose(red, 2);
        int q     = chance_choose(total, 2);

        c->outcomes = q;
        (void) snprintf(c->text, sizeof c->text,
                        "CHANCE — the second draw depends on the first.\n"
                        "A bag contains %d red and %d blue tokens. Two are drawn without "
                        "replacement. What is the probability both are red?\n"
                        "Data: kind=two_red; red=%d; blue=%d; draws=2; replacement=no; "
                        "order=no\n"
                        "Return exactly: FINAL: <reduced fraction>",
                        red, blue, red, blue);
        chance_fraction(c->truth, sizeof c->truth, p, q);
    } else {
        int red   = chance_between(&seed, 2, 30);
        int blue  = chance_between(&seed, 1, 30);
        int green = chance_between(&seed, 1, 30);
        int total = red + blue + green;
        int p     = chance_choose(red, 2) * green;
        int q     = chance_choose(total, 3) - chance_choose(red + blue, 3);

        c->outcomes = q;
        (void) snprintf(
            c->text, sizeof c->text,
            "CHANCE — conditioning changes which outcomes remain possible.\n"
            "A bag contains %d red, %d blue, and %d green tokens. Three are drawn "
            "without replacement. Given that at least one drawn token is green, what "
            "is the probability that exactly two are red?\n"
            "Data: kind=conditional; red=%d; blue=%d; green=%d; draws=3; "
            "given=green>=1; event=red==2; replacement=no; order=no\n"
            "Return exactly: FINAL: <reduced fraction>",
            red, blue, green, red, blue, green);
        chance_fraction(c->truth, sizeof c->truth, p, q);
    }
}

static void chance_observe(const chance *c, oe_obs *out)
{
    static const char *const kinds[] = { "one", "two_red", "conditional" };

    oe_obj_set_str(out->fields, "input_text", c->text);
    oe_obj_set_int(out->fields, "difficulty", c->difficulty);
    oe_obj_set_str(out->fields, "task_kind", kinds[c->kind]);
    oe_obj_set_int(out->fields, "outcomes", c->outcomes);
    oe_obj_set_str(out->fields, "answer", c->done ? c->truth : "");
    out->done = c->done;
}

static oe_err chance_init(void *self)
{
    chance_build((chance *) self, 0, 1);
    return OE_OK;
}

static oe_err chance_reset(void *self, const oe_json *params, oe_obs *out)
{
    chance_build((chance *) self, (uint64_t) oe_obj_get_int(params, "seed", 0),
                 (int) oe_obj_get_int(params, "difficulty", 1));
    chance_observe((chance *) self, out);
    return OE_OK;
}

static oe_err chance_step(void *self, const oe_json *action, oe_obs *out)
{
    chance *c = (chance *) self;

    if (c->done) {
        chance_observe(c, out);
        return OE_OK;
    }
    c->steps++;
    c->done     = true;
    out->reward = OE_REWARD_INT(chance_match(action, c->truth) ? 1 : 0);
    chance_observe(c, out);
    return OE_OK;
}

static oe_err chance_state(void *self, oe_json *out)
{
    chance *c = (chance *) self;

    oe_obj_set_null(out, "episode_id");
    oe_obj_set_int(out, "step_count", c->steps);
    oe_obj_set_int(out, "outcomes", c->outcomes);
    return OE_OK;
}

static const oe_field CHANCE_ACTION[] = {
    { "answer", OE_F_STR, "\"\"",
      "One exact reduced fraction in the requested `FINAL:` grammar. Only ASCII "
      "whitespace at the two ends is ignored." },
    OE_FIELDS_END
};

static const oe_field CHANCE_OBS[] = {
    { "input_text", OE_F_STR, "\"\"", "The complete finite probability problem." },
    { "difficulty", OE_F_INT, "1", "The requested curriculum preset, 1 to 3." },
    { "task_kind", OE_F_STR, "\"\"", "One draw, dependent draws, or conditioning." },
    { "outcomes", OE_F_INT, "0", "Equally weighted outcomes in the grading denominator." },
    { "answer", OE_F_STR, "\"\"", "The reduced probability, revealed only after done." },
    OE_FIELDS_END
};

static const oe_env CHANCE = {
    .name = "ChanceEnvironment",
    .description =
        "Finite exact probability with ordering, replacement, labeling, and "
        "conditioning written into every prompt. Difficulty 1 asks one draw, 2 also "
        "includes dependent draws without replacement, and 3 also includes a "
        "conditional event. Answers are reduced fractions, reward is exact-match INT "
        "1 or 0, and reset {\"seed\":N,\"difficulty\":1|2|3} is deterministic.",
    .task_env_name = "chance",
    .action_fields = CHANCE_ACTION,
    .observation_fields = CHANCE_OBS,
    .state_size = sizeof(chance),
    .init = chance_init,
    .reset = chance_reset,
    .step = chance_step,
    .state = chance_state
};

int main(int argc, char **argv)
{
    return oe_main(argc, argv, &CHANCE);
}
