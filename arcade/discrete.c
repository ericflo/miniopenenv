/* ARCADE — built ON the OpenEnv protocol, not part of the teaching core.
 * envs/ is the other side of this boundary: corpus-coupled oracles that may
 * not change, because tests diff their bytes against recordings. Delete this
 * directory and no corpus case, oracle verdict or generated ledger in this
 * repository changes: the one oracle that names a file here skips without it.
 * These are ordinary downstream environments, written with the same public
 * API any stranger gets: <openenv/openenv.h>, oe_main, and nothing else. */

/* discrete.c — deterministic finite structures: recurrence evaluation,
 * shortest paths in a small DAG, and combinatorial selection. It is separate
 * from chance because no event is random once the task has been printed. */

#include <openenv/openenv.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define DISCRETE_TEXT_MAX 1024
#define DISCRETE_ANS_MAX    64
#define DISCRETE_NODES_MAX   7

typedef struct {
    char text[DISCRETE_TEXT_MAX];
    char truth[DISCRETE_ANS_MAX];
    int  difficulty;
    int  kind;
    int  size;
    int  steps;
    bool done;
} discrete;

static uint64_t discrete_random(uint64_t *s)
{
    uint64_t z = (*s += 0x9E3779B97F4A7C15ULL);

    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

static int discrete_between(uint64_t *s, int lo, int hi)
{
    return lo + (int) (discrete_random(s) % (uint64_t) (hi - lo + 1));
}

static bool discrete_space(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

static bool discrete_match(const oe_json *action, const char *truth)
{
    const char *p;
    const char *end;
    size_t      n;

    if (!oe_as_slice(oe_obj_get(action, "answer"), &p, &n) || n >= DISCRETE_ANS_MAX) {
        return false;
    }
    end = p + n;
    while (p < end && discrete_space(*p)) {
        p++;
    }
    while (end > p && discrete_space(end[-1])) {
        end--;
    }
    return (size_t) (end - p) == strlen(truth)
           && memcmp(p, truth, (size_t) (end - p)) == 0;
}

static int discrete_choose(int n, int k)
{
    int64_t v = 1;
    int     i;

    if (k > n - k) {
        k = n - k;
    }
    for (i = 1; i <= k; i++) {
        v = v * (n - k + i) / i;
    }
    return (int) v;
}

static void discrete_build(discrete *d, uint64_t seed, int difficulty)
{
    int kind;

    if (difficulty < 1 || difficulty > 3) {
        difficulty = 1;
    }
    memset(d, 0, sizeof *d);
    d->difficulty = difficulty;
    kind          = discrete_between(&seed, 0, difficulty - 1);
    d->kind       = kind;

    if (kind == 0) {
        int first = discrete_between(&seed, -20, 20);
        int mul   = 0;
        int add   = discrete_between(&seed, -20, 20);
        int index = discrete_between(&seed, 3, 5 + difficulty * 2);
        int value = first;
        int i;

        while (mul == 0) {
            mul = discrete_between(&seed, -2, 3);
        }
        for (i = 1; i <= index; i++) {
            value = mul * value + add;
        }
        d->size = index + 1;
        (void) snprintf(d->text, sizeof d->text,
                        "DISCRETE — advance the rule one exact state at a time.\n"
                        "A sequence starts with x_0=%d and follows x_n=%d*x_(n-1) %+d. "
                        "Find x_%d.\n"
                        "Data: kind=recurrence; first=%d; mul=%d; add=%d; index=%d\n"
                        "Return exactly: FINAL: <integer>",
                        first, mul, add, index, first, mul, add, index);
        (void) snprintf(d->truth, sizeof d->truth, "FINAL: %d", value);
    } else if (kind == 1) {
        int    weight[DISCRETE_NODES_MAX][DISCRETE_NODES_MAX];
        int    dist[DISCRETE_NODES_MAX];
        int    nodes = 4 + difficulty;
        int    edges = 0;
        size_t at;
        int    i;
        int    j;

        memset(weight, 0, sizeof weight);
        for (i = 0; i < nodes; i++) {
            dist[i] = 1000000;
        }
        for (i = 0; i + 1 < nodes; i++) {
            for (j = i + 1; j < nodes; j++) {
                if (j == i + 1 || discrete_between(&seed, 0, 99) < 38) {
                    weight[i][j] = discrete_between(&seed, 1, 9 + difficulty * 3);
                }
            }
        }
        dist[0] = 0;
        for (i = 0; i < nodes; i++) {
            for (j = i + 1; j < nodes; j++) {
                if (weight[i][j] > 0
                    && dist[j] > dist[i] + weight[i][j]) {
                    dist[j] = dist[i] + weight[i][j];
                }
            }
        }

        d->size = nodes;
        at = (size_t) snprintf(
            d->text, sizeof d->text,
            "DISCRETE — compare complete routes, not just the cheapest next edge.\n"
            "The following directed roads go from earlier letters to later letters. "
            "Find the minimum travel cost from A to %c.\n"
            "Data: kind=path; nodes=%d; edges=",
            (char) ('A' + nodes - 1), nodes);
        for (i = 0; i < nodes; i++) {
            for (j = i + 1; j < nodes; j++) {
                if (weight[i][j] > 0) {
                    int wrote = snprintf(d->text + at, sizeof d->text - at,
                                         "%s%c>%c:%d", edges == 0 ? "" : ",",
                                         (char) ('A' + i), (char) ('A' + j),
                                         weight[i][j]);

                    if (wrote < 0 || (size_t) wrote >= sizeof d->text - at) {
                        at = sizeof d->text;
                        break;
                    }
                    at += (size_t) wrote;
                    edges++;
                }
            }
        }
        if (at < sizeof d->text) {
            int wrote = snprintf(d->text + at, sizeof d->text - at,
                                 "; start=A; goal=%c\n"
                                 "Return exactly: FINAL: <integer>",
                                 (char) ('A' + nodes - 1));

            if (wrote < 0 || (size_t) wrote >= sizeof d->text - at) {
                d->text[0] = '\0';
            }
        } else {
            d->text[0] = '\0';
        }
        (void) snprintf(d->truth, sizeof d->truth, "FINAL: %d", dist[nodes - 1]);
    } else {
        int n        = discrete_between(&seed, 12, 32);
        int k        = discrete_between(&seed, 2, n / 2);
        int required = discrete_between(&seed, 0, k < 4 ? k - 1 : 3);
        int ans      = discrete_choose(n - required, k - required);

        d->size = n;
        if (required == 0) {
            (void) snprintf(d->text, sizeof d->text,
                            "DISCRETE — order does not matter in this selection.\n"
                            "A committee of %d people must be chosen from %d distinct "
                            "people. How many different committees are possible?\n"
                            "Data: kind=choose; n=%d; k=%d; required=0; labeled=yes; "
                            "order=no\n"
                            "Return exactly: FINAL: <integer>",
                            k, n, n, k);
        } else {
            (void) snprintf(
                d->text, sizeof d->text,
                "DISCRETE — satisfy the named constraint before counting choices.\n"
                "A committee of %d people must be chosen from %d distinct people. "
                "%d particular %s %s already been named and must serve. "
                "How many different committees are possible?\n"
                "Data: kind=choose; n=%d; k=%d; required=%d; labeled=yes; order=no\n"
                "Return exactly: FINAL: <integer>",
                k, n, required, required == 1 ? "person" : "people",
                required == 1 ? "has" : "have", n, k, required);
        }
        (void) snprintf(d->truth, sizeof d->truth, "FINAL: %d", ans);
    }
}

static void discrete_observe(const discrete *d, oe_obs *out)
{
    static const char *const kinds[] = { "recurrence", "path", "choose" };

    oe_obj_set_str(out->fields, "input_text", d->text);
    oe_obj_set_int(out->fields, "difficulty", d->difficulty);
    oe_obj_set_str(out->fields, "task_kind", kinds[d->kind]);
    oe_obj_set_int(out->fields, "size", d->size);
    oe_obj_set_str(out->fields, "answer", d->done ? d->truth : "");
    out->done = d->done;
}

static oe_err discrete_init(void *self)
{
    discrete_build((discrete *) self, 0, 1);
    return OE_OK;
}

static oe_err discrete_reset(void *self, const oe_json *params, oe_obs *out)
{
    discrete_build((discrete *) self, (uint64_t) oe_obj_get_int(params, "seed", 0),
                   (int) oe_obj_get_int(params, "difficulty", 1));
    discrete_observe((discrete *) self, out);
    return OE_OK;
}

static oe_err discrete_step(void *self, const oe_json *action, oe_obs *out)
{
    discrete *d = (discrete *) self;

    if (d->done) {
        discrete_observe(d, out);
        return OE_OK;
    }
    d->steps++;
    d->done      = true;
    out->reward = OE_REWARD_INT(discrete_match(action, d->truth) ? 1 : 0);
    discrete_observe(d, out);
    return OE_OK;
}

static oe_err discrete_state(void *self, oe_json *out)
{
    discrete *d = (discrete *) self;

    oe_obj_set_null(out, "episode_id");
    oe_obj_set_int(out, "step_count", d->steps);
    oe_obj_set_int(out, "size", d->size);
    return OE_OK;
}

static const oe_field DISCRETE_ACTION[] = {
    { "answer", OE_F_STR, "\"\"",
      "The exact count, recurrence value, or optimum in the requested `FINAL:` "
      "grammar. Only ASCII whitespace at the two ends is ignored." },
    OE_FIELDS_END
};

static const oe_field DISCRETE_OBS[] = {
    { "input_text", OE_F_STR, "\"\"", "The complete finite-structure problem." },
    { "difficulty", OE_F_INT, "1", "The requested curriculum preset, 1 to 3." },
    { "task_kind", OE_F_STR, "\"\"", "Recurrence, shortest path, or selection." },
    { "size", OE_F_INT, "0", "Terms, nodes, or selectable people in the instance." },
    { "answer", OE_F_STR, "\"\"", "The exact result, revealed only after done." },
    OE_FIELDS_END
};

static const oe_env DISCRETE = {
    .name = "DiscreteEnvironment",
    .description =
        "Deterministic finite mathematics: recurrence evaluation, shortest paths in "
        "small directed acyclic graphs, and combinations of labeled objects. "
        "Difficulty adds structure and a wider answer space, every convention is "
        "stated in text, reward is exact-match INT 1 or 0, and reset "
        "{\"seed\":N,\"difficulty\":1|2|3} is deterministic.",
    .task_env_name = "discrete",
    .action_fields = DISCRETE_ACTION,
    .observation_fields = DISCRETE_OBS,
    .state_size = sizeof(discrete),
    .init = discrete_init,
    .reset = discrete_reset,
    .step = discrete_step,
    .state = discrete_state
};

int main(int argc, char **argv)
{
    return oe_main(argc, argv, &DISCRETE);
}
