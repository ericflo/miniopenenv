/* ARCADE — built ON the OpenEnv protocol, not part of the teaching core.
 * envs/ is the other side of this boundary: corpus-coupled oracles that may
 * not change, because tests diff their bytes against recordings. Delete this
 * directory and no corpus case, oracle verdict or generated ledger in this
 * repository changes: the one oracle that names a file here skips without it.
 * These are ordinary downstream environments, written with the same public
 * API any stranger gets: <openenv/openenv.h>, oe_main, and nothing else. */

/* measure.c — practical quantities, with the units kept attached. Each prompt
 * has friendly prose and a compact Data line carrying the same facts. The
 * duplication is for readers, not for the grader: mathlab parses the text and
 * independently recomputes the answer from that line. */

#include <openenv/openenv.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define MEASURE_TEXT_MAX 768
#define MEASURE_ANS_MAX   64

typedef struct {
    char text[MEASURE_TEXT_MAX];
    char truth[MEASURE_ANS_MAX];
    int  difficulty;
    int  kind;
    int  operations;
    int  steps;
    bool done;
} measure;

static uint64_t measure_random(uint64_t *s)
{
    uint64_t z = (*s += 0x9E3779B97F4A7C15ULL);

    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

static int measure_between(uint64_t *s, int lo, int hi)
{
    return lo + (int) (measure_random(s) % (uint64_t) (hi - lo + 1));
}

static bool measure_space(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

static bool measure_match(const oe_json *action, const char *truth)
{
    const oe_json *v = oe_obj_get(action, "answer");
    const char    *p;
    const char    *end;
    size_t         n;

    if (!oe_as_slice(v, &p, &n) || n >= MEASURE_ANS_MAX) {
        return false;
    }
    end = p + n;
    while (p < end && measure_space(*p)) {
        p++;
    }
    while (end > p && measure_space(end[-1])) {
        end--;
    }
    return (size_t) (end - p) == strlen(truth)
           && memcmp(p, truth, (size_t) (end - p)) == 0;
}

static void measure_build(measure *m, uint64_t seed, int difficulty)
{
    int kind;
    int n;

    if (difficulty < 1 || difficulty > 3) {
        difficulty = 1;
    }
    memset(m, 0, sizeof *m);
    m->difficulty = difficulty;
    kind          = measure_between(&seed, 0, difficulty - 1);
    m->kind       = kind;

    if (kind == 0) {
        int rate    = measure_between(&seed, 3, 90);
        int elapsed = measure_between(&seed, 5, 90);
        int idle    = (difficulty == 1) ? 0 : measure_between(&seed, 1, elapsed / 3);
        int answer  = rate * (elapsed - idle);

        m->operations = idle == 0 ? 1 : 2;
        n = snprintf(m->text, sizeof m->text,
                     "MEASURE — keep every quantity with its unit.\n"
                     "A pump moves %d liters each minute. It has a %d-minute window "
                     "with %d minutes of downtime. How many liters does it move?\n"
                     "Data: kind=rate; rate=%d L/min; elapsed=%d min; idle=%d min\n"
                     "Return exactly: FINAL: <integer> L",
                     rate, elapsed, idle, rate, elapsed, idle);
        (void) snprintf(m->truth, sizeof m->truth, "FINAL: %d L", answer);
    } else if (kind == 1) {
        int base   = measure_between(&seed, 2, 8);
        int scale  = measure_between(&seed, 2, 12);
        int target = base * scale;
        int grams  = measure_between(&seed, 4, 100) * base;
        int answer = grams * target / base;

        m->operations = 2;
        n = snprintf(m->text, sizeof m->text,
                     "MEASURE — scale the relationship, not just one number.\n"
                     "A recipe uses %d grams of oats for %d servings. The same recipe "
                     "must make %d servings. How many grams of oats are needed?\n"
                     "Data: kind=scale; amount=%d g; base=%d servings; "
                     "target=%d servings\n"
                     "Return exactly: FINAL: <integer> g",
                     grams, base, target, grams, base, target);
        (void) snprintf(m->truth, sizeof m->truth, "FINAL: %d g", answer);
    } else {
        int quarters = measure_between(&seed, 1, 24);
        int hours    = quarters / 4;
        int minutes  = (quarters % 4) * 15;
        int speed    = measure_between(&seed, 3, 60) * 4;
        int pause    = (difficulty == 3) ? 15 : 0;
        int active_q = quarters - pause / 15;
        int answer   = speed * active_q / 4;

        if (active_q < 1) {
            active_q = 1;
            quarters = active_q + pause / 15;
            hours    = quarters / 4;
            minutes  = (quarters % 4) * 15;
            answer   = speed * active_q / 4;
        }
        m->operations = pause == 0 ? 2 : 3;
        n = snprintf(m->text, sizeof m->text,
                     "MEASURE — convert the clock before using the rate.\n"
                     "A cyclist travels at %d kilometers per hour for %d hour%s and "
                     "%d minutes%s. How far does the cyclist travel?\n"
                     "Data: kind=conversion; speed=%d km/h; hours=%d; minutes=%d; "
                     "pause=%d min\n"
                     "Return exactly: FINAL: <integer> km",
                     speed, hours, hours == 1 ? "" : "s", minutes,
                     pause == 0 ? "" : ", including a 15-minute pause", speed, hours,
                     minutes, pause);
        (void) snprintf(m->truth, sizeof m->truth, "FINAL: %d km", answer);
    }
    if (n < 0 || (size_t) n >= sizeof m->text) {
        m->text[0] = '\0';
    }
}

static void measure_observe(const measure *m, oe_obs *out)
{
    static const char *const kinds[] = { "rate", "scale", "conversion" };

    oe_obj_set_str(out->fields, "input_text", m->text);
    oe_obj_set_int(out->fields, "difficulty", m->difficulty);
    oe_obj_set_str(out->fields, "task_kind", kinds[m->kind]);
    oe_obj_set_int(out->fields, "operations", m->operations);
    oe_obj_set_str(out->fields, "answer", m->done ? m->truth : "");
    out->done = m->done;
}

static oe_err measure_init(void *self)
{
    measure_build((measure *) self, 0, 1);
    return OE_OK;
}

static oe_err measure_reset(void *self, const oe_json *params, oe_obs *out)
{
    measure_build((measure *) self, (uint64_t) oe_obj_get_int(params, "seed", 0),
                  (int) oe_obj_get_int(params, "difficulty", 1));
    measure_observe((measure *) self, out);
    return OE_OK;
}

static oe_err measure_step(void *self, const oe_json *action, oe_obs *out)
{
    measure *m = (measure *) self;

    if (m->done) {
        measure_observe(m, out);
        return OE_OK;
    }
    m->steps++;
    m->done     = true;
    out->reward = OE_REWARD_INT(measure_match(action, m->truth) ? 1 : 0);
    measure_observe(m, out);
    return OE_OK;
}

static oe_err measure_state(void *self, oe_json *out)
{
    measure *m = (measure *) self;

    oe_obj_set_null(out, "episode_id");
    oe_obj_set_int(out, "step_count", m->steps);
    oe_obj_set_int(out, "operations", m->operations);
    return OE_OK;
}

static const oe_field MEASURE_ACTION[] = {
    { "answer", OE_F_STR, "\"\"",
      "One bounded answer in the exact `FINAL: value unit` form requested by the "
      "prompt. ASCII whitespace at the two ends is ignored." },
    OE_FIELDS_END
};

static const oe_field MEASURE_OBS[] = {
    { "input_text", OE_F_STR, "\"\"", "The complete text-only quantity problem." },
    { "difficulty", OE_F_INT, "1", "The requested curriculum preset, 1 to 3." },
    { "task_kind", OE_F_STR, "\"\"", "Rate, scale, or conversion." },
    { "operations", OE_F_INT, "0", "The shortest intended arithmetic chain." },
    { "answer", OE_F_STR, "\"\"", "The canonical answer, revealed only after done." },
    OE_FIELDS_END
};

static const oe_env MEASURE = {
    .name = "MeasureEnvironment",
    .description =
        "Practical quantitative reasoning with units attached. Each seeded episode "
        "asks one rate, scaling, or time-conversion question in ordinary prose, "
        "followed by a compact Data line that makes every assumption explicit. "
        "Difficulty adds a second or third operation rather than merely inflating "
        "the numbers. The answer is a typed integer and unit, reward is exact-match "
        "INT 1 or 0, and reset {\"seed\":N,\"difficulty\":1|2|3} is deterministic.",
    .task_env_name = "measure",
    .action_fields = MEASURE_ACTION,
    .observation_fields = MEASURE_OBS,
    .state_size = sizeof(measure),
    .init = measure_init,
    .reset = measure_reset,
    .step = measure_step,
    .state = measure_state
};

int main(int argc, char **argv)
{
    return oe_main(argc, argv, &MEASURE);
}
