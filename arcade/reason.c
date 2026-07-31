/* ARCADE — built ON the OpenEnv protocol, not part of the teaching core.
 * envs/ is the other side of this boundary: corpus-coupled oracles that may
 * not change, because tests diff their bytes against recordings. Delete this
 * directory and no corpus case, oracle verdict or generated ledger in this
 * repository changes: the one oracle that names a file here skips without it.
 * These are ordinary downstream environments, written with the same public
 * API any stranger gets: <openenv/openenv.h>, oe_main, and nothing else. */

/* reason.c — a tiny proof or countermodel kernel for finite Horn rules. A
 * proof is replayed rule by rule from the stated facts. A countermodel is
 * evaluated against every fact, implication, and the claim. Neither path asks
 * a language model whether another language model sounded convincing. */

#include <openenv/openenv.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define REASON_TEXT_MAX 1280
#define REASON_ANS_MAX   192
#define REASON_ATOMS_MAX   7
#define REASON_RULES_MAX   6

typedef struct {
    char          text[REASON_TEXT_MAX];
    char          truth[REASON_ANS_MAX];
    unsigned char p1[REASON_RULES_MAX];
    signed char   p2[REASON_RULES_MAX];
    unsigned char conclusion[REASON_RULES_MAX];
    unsigned char fact[REASON_ATOMS_MAX];
    int           difficulty;
    int           atoms;
    int           rules;
    int           claim;
    int           steps;
    bool          entailed;
    bool          done;
} reason;

static uint64_t reason_random(uint64_t *s)
{
    uint64_t z = (*s += 0x9E3779B97F4A7C15ULL);

    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

static int reason_between(uint64_t *s, int lo, int hi)
{
    return lo + (int) (reason_random(s) % (uint64_t) (hi - lo + 1));
}

static void reason_shuffle(int *v, int n, uint64_t *s)
{
    int i;

    for (i = n - 1; i > 0; i--) {
        int j    = reason_between(s, 0, i);
        int held = v[i];

        v[i] = v[j];
        v[j] = held;
    }
}

static void reason_shuffle_rules(reason *r, uint64_t *s)
{
    int i;

    for (i = r->rules - 1; i > 0; i--) {
        int           j = reason_between(s, 0, i);
        unsigned char p1 = r->p1[i];
        signed char   p2 = r->p2[i];
        unsigned char conclusion = r->conclusion[i];

        r->p1[i]         = r->p1[j];
        r->p2[i]         = r->p2[j];
        r->conclusion[i] = r->conclusion[j];
        r->p1[j]         = p1;
        r->p2[j]         = p2;
        r->conclusion[j] = conclusion;
    }
}

static bool reason_white(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

static bool reason_lit(const char **p, const char *end, const char *lit)
{
    size_t n = strlen(lit);

    if ((size_t) (end - *p) < n || memcmp(*p, lit, n) != 0) {
        return false;
    }
    *p += n;
    return true;
}

static void reason_closure(const reason *r, unsigned char *value)
{
    bool moved = true;
    int  i;

    memcpy(value, r->fact, (size_t) r->atoms);
    while (moved) {
        moved = false;
        for (i = 0; i < r->rules; i++) {
            bool ready = value[r->p1[i]] != 0
                         && (r->p2[i] < 0 || value[(int) r->p2[i]] != 0);

            if (ready && value[r->conclusion[i]] == 0) {
                value[r->conclusion[i]] = 1;
                moved                   = true;
            }
        }
    }
}

static bool reason_proof(const reason *r, const char *p, const char *end)
{
    unsigned char known[REASON_ATOMS_MAX];
    unsigned char used[REASON_RULES_MAX];
    int           count = 0;

    memcpy(known, r->fact, (size_t) r->atoms);
    memset(used, 0, sizeof used);
    if (!reason_lit(&p, end, "PROOF: r")) {
        return false;
    }
    while (p < end) {
        int id = 0;

        if (*p < '1' || *p > '9') {
            return false;
        }
        while (p < end && *p >= '0' && *p <= '9') {
            id = id * 10 + (*p - '0');
            if (id > REASON_RULES_MAX) {
                return false;
            }
            p++;
        }
        id--;
        if (id < 0 || id >= r->rules || used[id] != 0
            || known[r->p1[id]] == 0
            || (r->p2[id] >= 0 && known[(int) r->p2[id]] == 0)) {
            return false;
        }
        used[id]                  = 1;
        known[r->conclusion[id]] = 1;
        count++;
        if (p == end) {
            break;
        }
        if (!reason_lit(&p, end, ",r")) {
            return false;
        }
    }
    return count > 0 && known[r->claim] != 0;
}

static bool reason_countermodel(const reason *r, const char *p, const char *end)
{
    unsigned char value[REASON_ATOMS_MAX];
    int           i;

    memset(value, 0, sizeof value);
    if (!reason_lit(&p, end, "COUNTERMODEL: ")) {
        return false;
    }
    for (i = 0; i < r->atoms; i++) {
        if (p >= end || *p != (char) ('A' + i)) {
            return false;
        }
        p++;
        if (!reason_lit(&p, end, "=") || p >= end || (*p != '0' && *p != '1')) {
            return false;
        }
        value[i] = (unsigned char) (*p++ - '0');
        if (i + 1 < r->atoms && !reason_lit(&p, end, ",")) {
            return false;
        }
    }
    if (p != end || value[r->claim] != 0) {
        return false;
    }
    for (i = 0; i < r->atoms; i++) {
        if (r->fact[i] != 0 && value[i] == 0) {
            return false;
        }
    }
    for (i = 0; i < r->rules; i++) {
        bool premises = value[r->p1[i]] != 0
                        && (r->p2[i] < 0 || value[(int) r->p2[i]] != 0);

        if (premises && value[r->conclusion[i]] == 0) {
            return false;
        }
    }
    return true;
}

static bool reason_grade(const reason *r, const oe_json *action)
{
    const char *p;
    const char *end;
    size_t      n;

    if (!oe_as_slice(oe_obj_get(action, "answer"), &p, &n) || n >= REASON_ANS_MAX) {
        return false;
    }
    end = p + n;
    while (p < end && reason_white(*p)) {
        p++;
    }
    while (end > p && reason_white(end[-1])) {
        end--;
    }
    return r->entailed ? reason_proof(r, p, end) : reason_countermodel(r, p, end);
}

static void reason_build(reason *r, uint64_t seed, int difficulty)
{
    unsigned char closure[REASON_ATOMS_MAX];
    int           chain;
    int           unreachable;
    int           atom[REASON_ATOMS_MAX];
    size_t        at;
    int           i;

    if (difficulty < 1 || difficulty > 3) {
        difficulty = 1;
    }
    memset(r, 0, sizeof *r);
    r->difficulty = difficulty;
    chain         = difficulty + 1;
    r->atoms      = chain + 3; /* A, B, chain conclusions, one unreachable */
    r->rules      = chain + 2;
    for (i = 0; i < r->atoms; i++) {
        atom[i] = i;
    }
    reason_shuffle(atom, r->atoms, &seed);
    r->fact[atom[0]] = 1;
    r->fact[atom[1]] = 1;

    for (i = 0; i < chain; i++) {
        r->p1[i]         = (unsigned char) (i == 0 ? atom[0] : atom[i + 1]);
        r->p2[i]         = (signed char) ((i % 2 == 0) ? -1 : atom[1]);
        r->conclusion[i] = (unsigned char) atom[i + 2];
    }
    unreachable             = atom[r->atoms - 1];
    r->p1[chain]            = (unsigned char) unreachable;
    r->p2[chain]            = -1;
    r->conclusion[chain]    = (unsigned char) atom[1];
    r->p1[chain + 1]        = (unsigned char) unreachable;
    r->p2[chain + 1]        = (signed char) atom[0];
    r->conclusion[chain + 1] = (unsigned char) atom[chain + 1];

    r->entailed = reason_between(&seed, 0, 1) != 0;
    r->claim    = r->entailed ? atom[chain + 1] : unreachable;
    reason_shuffle_rules(r, &seed);
    reason_closure(r, closure);

    at = (size_t) snprintf(
        r->text, sizeof r->text,
        "REASON — prove the claim from the stated facts, or refute it with a model.\n"
        "Facts: %c, %c\nRules:\n",
        (char) ('A' + atom[0]), (char) ('A' + atom[1]));
    for (i = 0; i < r->rules; i++) {
        int wrote;

        if (r->p2[i] < 0) {
            wrote = snprintf(r->text + at, sizeof r->text - at, "  r%d: %c -> %c\n",
                             i + 1, (char) ('A' + r->p1[i]),
                             (char) ('A' + r->conclusion[i]));
        } else {
            wrote = snprintf(r->text + at, sizeof r->text - at,
                             "  r%d: %c & %c -> %c\n", i + 1,
                             (char) ('A' + r->p1[i]), (char) ('A' + r->p2[i]),
                             (char) ('A' + r->conclusion[i]));
        }
        if (wrote < 0 || (size_t) wrote >= sizeof r->text - at) {
            r->text[0] = '\0';
            return;
        }
        at += (size_t) wrote;
    }
    (void) snprintf(
        r->text + at, sizeof r->text - at,
        "Claim: %c\n"
        "A proof lists applicable rule numbers in order. A countermodel assigns "
        "every atom and must make the facts and every rule true while the claim is "
        "false.\n"
        "Data: atoms=A-%c; facts=%c,%c; claim=%c; rules=%d\n"
        "Return exactly one of:\n"
        "PROOF: r1,r2,...\n"
        "COUNTERMODEL: A=<0|1>,B=<0|1>,...,%c=<0|1>",
        (char) ('A' + r->claim), (char) ('A' + r->atoms - 1),
        (char) ('A' + atom[0]), (char) ('A' + atom[1]),
        (char) ('A' + r->claim), r->rules, (char) ('A' + r->atoms - 1));

    if (r->entailed) {
        unsigned char known[REASON_ATOMS_MAX];
        unsigned char used[REASON_RULES_MAX];
        bool          progress = true;

        memcpy(known, r->fact, (size_t) r->atoms);
        memset(used, 0, sizeof used);
        at = (size_t) snprintf(r->truth, sizeof r->truth, "PROOF: ");
        while (known[r->claim] == 0 && progress) {
            progress = false;
            for (i = 0; i < r->rules && known[r->claim] == 0; i++) {
                bool ready = used[i] == 0 && known[r->p1[i]] != 0
                             && (r->p2[i] < 0
                                 || known[(int) r->p2[i]] != 0);

                if (ready && known[r->conclusion[i]] == 0) {
                    int wrote = snprintf(r->truth + at, sizeof r->truth - at,
                                         "%sr%d",
                                         at > strlen("PROOF: ") ? "," : "", i + 1);

                    if (wrote < 0 || (size_t) wrote >= sizeof r->truth - at) {
                        r->truth[0] = '\0';
                        return;
                    }
                    at += (size_t) wrote;
                    used[i]                  = 1;
                    known[r->conclusion[i]] = 1;
                    progress                 = true;
                }
            }
        }
        if (known[r->claim] == 0) {
            r->truth[0] = '\0';
        }
    } else {
        at = (size_t) snprintf(r->truth, sizeof r->truth, "COUNTERMODEL: ");
        for (i = 0; i < r->atoms; i++) {
            int wrote = snprintf(r->truth + at, sizeof r->truth - at, "%s%c=%d",
                                 i == 0 ? "" : ",", (char) ('A' + i), closure[i]);

            if (wrote < 0 || (size_t) wrote >= sizeof r->truth - at) {
                r->truth[0] = '\0';
                return;
            }
            at += (size_t) wrote;
        }
    }
}

static void reason_observe(const reason *r, oe_obs *out)
{
    oe_obj_set_str(out->fields, "input_text", r->text);
    oe_obj_set_int(out->fields, "difficulty", r->difficulty);
    oe_obj_set_int(out->fields, "atoms", r->atoms);
    oe_obj_set_int(out->fields, "rules", r->rules);
    oe_obj_set_str(out->fields, "task_kind", "proof_or_countermodel");
    oe_obj_set_str(out->fields, "answer", r->done ? r->truth : "");
    out->done = r->done;
}

static oe_err reason_init(void *self)
{
    reason_build((reason *) self, 0, 1);
    return OE_OK;
}

static oe_err reason_reset(void *self, const oe_json *params, oe_obs *out)
{
    reason_build((reason *) self, (uint64_t) oe_obj_get_int(params, "seed", 0),
                 (int) oe_obj_get_int(params, "difficulty", 1));
    reason_observe((reason *) self, out);
    return OE_OK;
}

static oe_err reason_step(void *self, const oe_json *action, oe_obs *out)
{
    reason *r = (reason *) self;

    if (r->done) {
        reason_observe(r, out);
        return OE_OK;
    }
    r->steps++;
    r->done      = true;
    out->reward = OE_REWARD_INT(reason_grade(r, action) ? 1 : 0);
    reason_observe(r, out);
    return OE_OK;
}

static oe_err reason_state(void *self, oe_json *out)
{
    reason *r = (reason *) self;

    oe_obj_set_null(out, "episode_id");
    oe_obj_set_int(out, "step_count", r->steps);
    oe_obj_set_int(out, "rules", r->rules);
    return OE_OK;
}

static const oe_field REASON_ACTION[] = {
    { "answer", OE_F_STR, "\"\"",
      "A bounded proof rule sequence or complete countermodel in the exact grammar "
      "shown. The environment checks the certificate, not a preferred string." },
    OE_FIELDS_END
};

static const oe_field REASON_OBS[] = {
    { "input_text", OE_F_STR, "\"\"", "The complete facts, rules, claim, and grammar." },
    { "difficulty", OE_F_INT, "1", "The requested curriculum preset, 1 to 3." },
    { "atoms", OE_F_INT, "0", "Propositional atoms that a countermodel must assign." },
    { "rules", OE_F_INT, "0", "Horn implications available to a proof." },
    { "task_kind", OE_F_STR, "\"proof_or_countermodel\"",
      "The accepted certificate forms. It does not reveal whether the claim follows." },
    { "answer", OE_F_STR, "\"\"", "One valid certificate, revealed only after done." },
    OE_FIELDS_END
};

static const oe_env REASON = {
    .name = "ReasonEnvironment",
    .description =
        "Proof or refutation in a small, explicit Horn-rule kernel. Facts and rules "
        "are printed in full. A proof is replayed one rule at a time from known facts; "
        "a countermodel must satisfy every fact and implication while falsifying the "
        "claim. Difficulty lengthens the dependency chain. No natural-language judge "
        "or true/false-only reward is used, and seeded resets are deterministic.",
    .task_env_name = "reason",
    .action_fields = REASON_ACTION,
    .observation_fields = REASON_OBS,
    .state_size = sizeof(reason),
    .init = reason_init,
    .reset = reason_reset,
    .step = reason_step,
    .state = reason_state
};

int main(int argc, char **argv)
{
    return oe_main(argc, argv, &REASON);
}
