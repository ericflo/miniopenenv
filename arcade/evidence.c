/* ARCADE — built ON the OpenEnv protocol, not part of the teaching core.
 * envs/ is the other side of this boundary: corpus-coupled oracles that may
 * not change, because tests diff their bytes against recordings. Delete this
 * directory and no corpus case, oracle verdict or generated ledger in this
 * repository changes: the one oracle that names a file here skips without it.
 * These are ordinary downstream environments, written with the same public
 * API any stranger gets: <openenv/openenv.h>, oe_main, and nothing else. */

/* evidence.c — small tables with explicit estimands and conventions. The
 * answer is never a free-form opinion: it is an aggregation, weighted mean, or
 * median that another program can recompute from the rendered rows. */

#include <openenv/openenv.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define EVIDENCE_TEXT_MAX 1280
#define EVIDENCE_ANS_MAX    96

typedef struct {
    char text[EVIDENCE_TEXT_MAX];
    char truth[EVIDENCE_ANS_MAX];
    int  difficulty;
    int  kind;
    int  rows;
    int  steps;
    bool done;
} evidence;

static uint64_t evidence_random(uint64_t *s)
{
    uint64_t z = (*s += 0x9E3779B97F4A7C15ULL);

    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

static int evidence_between(uint64_t *s, int lo, int hi)
{
    return lo + (int) (evidence_random(s) % (uint64_t) (hi - lo + 1));
}

static int evidence_gcd(int a, int b)
{
    while (b != 0) {
        int r = a % b;

        a = b;
        b = r;
    }
    return a < 0 ? -a : a;
}

static void evidence_ratio(char *dst, size_t cap, const char *lead, int p, int q)
{
    int g = evidence_gcd(p, q);

    (void) snprintf(dst, cap, "%s%d/%d", lead, p / g, q / g);
}

static bool evidence_space(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

static bool evidence_match(const oe_json *action, const char *truth)
{
    const char *p;
    const char *end;
    size_t      n;

    if (!oe_as_slice(oe_obj_get(action, "answer"), &p, &n)
        || n >= EVIDENCE_ANS_MAX) {
        return false;
    }
    end = p + n;
    while (p < end && evidence_space(*p)) {
        p++;
    }
    while (end > p && evidence_space(end[-1])) {
        end--;
    }
    return (size_t) (end - p) == strlen(truth)
           && memcmp(p, truth, (size_t) (end - p)) == 0;
}

static void evidence_sort(int *v, int n)
{
    int i;

    for (i = 1; i < n; i++) {
        int held = v[i];
        int j    = i - 1;

        while (j >= 0 && v[j] > held) {
            v[j + 1] = v[j];
            j--;
        }
        v[j + 1] = held;
    }
}

static void evidence_build(evidence *e, uint64_t seed, int difficulty)
{
    int kind;

    if (difficulty < 1 || difficulty > 3) {
        difficulty = 1;
    }
    memset(e, 0, sizeof *e);
    e->difficulty = difficulty;
    kind          = evidence_between(&seed, 0, difficulty - 1);
    e->kind       = kind;

    if (kind == 0) {
        int periods = 2 + difficulty / 2;
        int n[2][3];
        int r[2][3];
        int total_n[2] = { 0, 0 };
        int total_r[2] = { 0, 0 };
        int winner;
        int g;
        int p;
        int q;
        size_t at;
        int i;
        int j;

        for (g = 0; g < 2; g++) {
            for (i = 0; i < periods; i++) {
                n[g][i] = evidence_between(&seed, 40, 120 + difficulty * 30);
                r[g][i] = evidence_between(&seed, 1, n[g][i] / 8);
                total_n[g] += n[g][i];
                total_r[g] += r[g][i];
            }
        }
        while (total_r[0] * total_n[1] == total_r[1] * total_n[0]) {
            r[1][periods - 1]++;
            total_r[1]++;
        }
        winner = total_r[0] * total_n[1] < total_r[1] * total_n[0] ? 0 : 1;
        p      = total_r[winner];
        q      = total_n[winner];
        e->rows = periods * 2;

        at = (size_t) snprintf(
            e->text, sizeof e->text,
            "EVIDENCE — aggregate the counts before comparing the rates.\n"
            "Which group has the lower overall return rate?\n\n"
            "| period | group | orders | returned |\n"
            "|---|---|---:|---:|\n");
        for (i = 0; i < periods; i++) {
            for (g = 0; g < 2; g++) {
                int wrote = snprintf(e->text + at, sizeof e->text - at,
                                     "| %d | %s | %d | %d |\n", i + 1,
                                     g == 0 ? "North" : "South", n[g][i], r[g][i]);

                if (wrote < 0 || (size_t) wrote >= sizeof e->text - at) {
                    e->text[0] = '\0';
                    return;
                }
                at += (size_t) wrote;
            }
        }
        j = snprintf(e->text + at, sizeof e->text - at,
                     "Data: kind=rate; periods=%d; N=", periods);
        if (j < 0 || (size_t) j >= sizeof e->text - at) {
            e->text[0] = '\0';
            return;
        }
        at += (size_t) j;
        for (i = 0; i < periods; i++) {
            j = snprintf(e->text + at, sizeof e->text - at, "%s%d/%d",
                         i == 0 ? "" : ",", r[0][i], n[0][i]);
            if (j < 0 || (size_t) j >= sizeof e->text - at) {
                e->text[0] = '\0';
                return;
            }
            at += (size_t) j;
        }
        j = snprintf(e->text + at, sizeof e->text - at, "; S=");
        if (j < 0 || (size_t) j >= sizeof e->text - at) {
            e->text[0] = '\0';
            return;
        }
        at += (size_t) j;
        for (i = 0; i < periods; i++) {
            j = snprintf(e->text + at, sizeof e->text - at, "%s%d/%d",
                         i == 0 ? "" : ",", r[1][i], n[1][i]);
            if (j < 0 || (size_t) j >= sizeof e->text - at) {
                e->text[0] = '\0';
                return;
            }
            at += (size_t) j;
        }
        (void) snprintf(e->text + at, sizeof e->text - at,
                        "\nReturn exactly: GROUP: <North|South>; RATE: <reduced fraction>");
        g = evidence_gcd(p, q);
        (void) snprintf(e->truth, sizeof e->truth, "GROUP: %s; RATE: %d/%d",
                        winner == 0 ? "North" : "South", p / g, q / g);
    } else if (kind == 1) {
        int value[3];
        int count[3];
        int total = 0;
        int denom = 0;
        int i;

        for (i = 0; i < 3; i++) {
            value[i] = evidence_between(&seed, 4, 20 + difficulty * 6);
            count[i] = evidence_between(&seed, 2, 8 + difficulty * 2);
            total += value[i] * count[i];
            denom += count[i];
        }
        e->rows = 3;
        (void) snprintf(e->text, sizeof e->text,
                        "EVIDENCE — a group mean must respect the group sizes.\n"
                        "Find the mean score across all people in this table.\n\n"
                        "| group | people | score per person |\n"
                        "|---|---:|---:|\n"
                        "| A | %d | %d |\n| B | %d | %d |\n| C | %d | %d |\n"
                        "Data: kind=weighted; values=%d,%d,%d; counts=%d,%d,%d\n"
                        "Return exactly: FINAL: <reduced fraction>",
                        count[0], value[0], count[1], value[1], count[2], value[2],
                        value[0], value[1], value[2], count[0], count[1], count[2]);
        evidence_ratio(e->truth, sizeof e->truth, "FINAL: ", total, denom);
    } else {
        int value[7];
        int shown[8];
        int missing = evidence_between(&seed, 0, 7);
        int i;
        size_t at;

        for (i = 0; i < 7; i++) {
            value[i] = evidence_between(&seed, 2, 40);
        }
        for (i = 0; i < 8; i++) {
            shown[i] = (i == missing) ? -1 : value[i < missing ? i : i - 1];
        }
        evidence_sort(value, 7);
        e->rows = 8;
        at = (size_t) snprintf(
            e->text, sizeof e->text,
            "EVIDENCE — apply the stated missing-value rule before summarizing.\n"
            "The measurements are ");
        for (i = 0; i < 8; i++) {
            int wrote = snprintf(e->text + at, sizeof e->text - at, "%s%s",
                                 i == 0 ? "" : ", ",
                                 shown[i] < 0 ? "NA" : "");

            if (shown[i] >= 0) {
                wrote = snprintf(e->text + at, sizeof e->text - at, "%s%d",
                                 i == 0 ? "" : ", ", shown[i]);
            }
            if (wrote < 0 || (size_t) wrote >= sizeof e->text - at) {
                e->text[0] = '\0';
                return;
            }
            at += (size_t) wrote;
        }
        (void) snprintf(e->text + at, sizeof e->text - at,
                        ". Ignore NA. What is the median of the remaining values?\n"
                        "Data: kind=median; values=");
        at = strlen(e->text);
        for (i = 0; i < 8; i++) {
            int wrote;

            if (shown[i] < 0) {
                wrote = snprintf(e->text + at, sizeof e->text - at, "%sNA",
                                 i == 0 ? "" : ",");
            } else {
                wrote = snprintf(e->text + at, sizeof e->text - at, "%s%d",
                                 i == 0 ? "" : ",", shown[i]);
            }
            if (wrote < 0 || (size_t) wrote >= sizeof e->text - at) {
                e->text[0] = '\0';
                return;
            }
            at += (size_t) wrote;
        }
        (void) snprintf(e->text + at, sizeof e->text - at,
                        "; missing=ignore\nReturn exactly: FINAL: <integer>");
        (void) snprintf(e->truth, sizeof e->truth, "FINAL: %d", value[3]);
    }
}

static void evidence_observe(const evidence *e, oe_obs *out)
{
    static const char *const kinds[] = { "rate", "weighted", "median" };

    oe_obj_set_str(out->fields, "input_text", e->text);
    oe_obj_set_int(out->fields, "difficulty", e->difficulty);
    oe_obj_set_str(out->fields, "task_kind", kinds[e->kind]);
    oe_obj_set_int(out->fields, "rows", e->rows);
    oe_obj_set_str(out->fields, "answer", e->done ? e->truth : "");
    out->done = e->done;
}

static oe_err evidence_init(void *self)
{
    evidence_build((evidence *) self, 0, 1);
    return OE_OK;
}

static oe_err evidence_reset(void *self, const oe_json *params, oe_obs *out)
{
    evidence_build((evidence *) self, (uint64_t) oe_obj_get_int(params, "seed", 0),
                   (int) oe_obj_get_int(params, "difficulty", 1));
    evidence_observe((evidence *) self, out);
    return OE_OK;
}

static oe_err evidence_step(void *self, const oe_json *action, oe_obs *out)
{
    evidence *e = (evidence *) self;

    if (e->done) {
        evidence_observe(e, out);
        return OE_OK;
    }
    e->steps++;
    e->done      = true;
    out->reward = OE_REWARD_INT(evidence_match(action, e->truth) ? 1 : 0);
    evidence_observe(e, out);
    return OE_OK;
}

static oe_err evidence_state(void *self, oe_json *out)
{
    evidence *e = (evidence *) self;

    oe_obj_set_null(out, "episode_id");
    oe_obj_set_int(out, "step_count", e->steps);
    oe_obj_set_int(out, "rows", e->rows);
    return OE_OK;
}

static const oe_field EVIDENCE_ACTION[] = {
    { "answer", OE_F_STR, "\"\"",
      "The recomputed statistic, and group when requested, in the prompt's exact "
      "bounded grammar. Only ASCII whitespace at the two ends is ignored." },
    OE_FIELDS_END
};

static const oe_field EVIDENCE_OBS[] = {
    { "input_text", OE_F_STR, "\"\"", "The complete table and statistical question." },
    { "difficulty", OE_F_INT, "1", "The requested curriculum preset, 1 to 3." },
    { "task_kind", OE_F_STR, "\"\"", "Rate comparison, weighted mean, or median." },
    { "rows", OE_F_INT, "0", "Rows presented in the table or value list." },
    { "answer", OE_F_STR, "\"\"", "The recomputed result, revealed only after done." },
    OE_FIELDS_END
};

static const oe_env EVIDENCE = {
    .name = "EvidenceEnvironment",
    .description =
        "Small data artifacts with every estimator and missing-value rule stated. "
        "Difficulty 1 compares aggregated rates, 2 also includes weighted means, and "
        "3 also includes medians with an explicit missing value. Decisions carry the "
        "numeric statistic that supports them; no prose judge is used. Reward is "
        "exact-match INT 1 or 0, and seeded resets are deterministic.",
    .task_env_name = "evidence",
    .action_fields = EVIDENCE_ACTION,
    .observation_fields = EVIDENCE_OBS,
    .state_size = sizeof(evidence),
    .init = evidence_init,
    .reset = evidence_reset,
    .step = evidence_step,
    .state = evidence_state
};

int main(int argc, char **argv)
{
    return oe_main(argc, argv, &EVIDENCE);
}
