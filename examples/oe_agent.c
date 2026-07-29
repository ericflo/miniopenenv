/* oe_agent.c — a random agent that has never heard of your environment.
 *
 * WHAT THIS IS. The claim this repository is written to make, as a program you
 * can run: a non-Python client can drive an ARBITRARY OpenEnv environment. It
 * fetches GET /schema, reads the action half of it, synthesises actions that
 * satisfy it, and drives episodes to `done` over WS /ws.
 *
 * WHAT THIS IS NOT, AND THIS IS THE WHOLE POINT. It contains no
 * environment-specific knowledge of any kind. There is no field name, no
 * default and no special case for any environment in this file, and there is no
 * fallback action to reach for when the schema does not say enough. Check it:
 *
 *     grep -in 'counter\|amount\|last_note\|echoed' examples/oe_agent.c
 *
 * returns nothing outside this banner. When /schema is not enough to build a
 * valid action the agent SAYS SO, loudly, and stops — because an agent with a
 * hardcoded fallback proves nothing about the protocol and everything about the
 * one environment it was tested against.
 *
 * WHAT IT USES. <openenv/openenv.h> and <openenv/embed.h>, and nothing else
 * from this tree: it is exactly the program a consumer writes after
 * `make install`. Compare it with examples/oe_probe.c, which is the same
 * conversation one layer down and with every byte printed.
 *
 * WHERE ITS RANDOMNESS COMES FROM, AND WHY NOT THE KERNEL. A few lines below
 * there is a hand-written splitmix64 seeded by --seed, which defaults to a
 * constant, so two runs of this program against the same server produce the
 * same episode. That is a feature: a reinforcement-learning demonstration you
 * cannot replay is a demonstration you cannot debug. The one place in this
 * conversation where unpredictability is a security property — the WebSocket
 * masking key — is inside the library and comes from the kernel, which is why
 * the C library's `rand` is banned repository-wide and this file still gets to
 * be random.
 *
 *     oe_agent [URL] [--episodes N] [--max-steps N] [--seed N]
 */

#include <openenv/embed.h>   /* oe_buf_new / oe_buf_bytes, to print a value */
#include <openenv/openenv.h> /* the client, the value type, the memory rule */

#include <float.h> /* DBL_MAX — a peer's schema may span the whole double range */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define EXIT_OK      0
#define EXIT_FAIL    1
#define EXIT_USAGE   2
#define EXIT_NOSCHEMA 3 /* the schema did not say enough. A distinct code, so a
                         * script can tell "the environment is unreachable" from
                         * "the environment is undescribed". */

/* Two arenas, which is the whole of this program's memory management.
 *
 *   keep     the action schema, duplicated out of the client and held for the
 *            entire run. This is THE ONE ESCAPE from the memory rule, and it is
 *            here because the rule ("everything dies at your next call on that
 *            handle") is exactly what would otherwise happen to it.
 *   scratch  one action. Reset before each step, so the number of steps does
 *            not decide how much memory this program uses. */
#define KEEP_MAX    ((size_t) 262144)
#define SCRATCH_MAX ((size_t) 65536)

/* =============================================================================
 * 1. Randomness that is ours, not the kernel's
 * ========================================================================== */

typedef struct {
    uint64_t s;
} rng;

/* splitmix64. Six lines, no library, no state anywhere but here, and — unlike
 * the xorshift family it is usually seen beside — every bit of its output is
 * equally well mixed and every seed including zero is a good one. That matters
 * for a generator whose caller asks it for single bits. It is not a
 * cryptographic generator and nothing in this program needs one. */
static uint64_t rng_next(rng *r)
{
    uint64_t z = (r->s += 0x9E3779B97F4A7C15ULL);

    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

/* Inclusive on both ends. The subtraction is done in unsigned arithmetic
 * because `hi - lo` on two int64_t is undefined behaviour when the range spans
 * more than half the type, and a schema is free to say minimum: INT64_MIN. */
static int64_t rng_between(rng *r, int64_t lo, int64_t hi)
{
    uint64_t span;

    if (hi <= lo) {
        return lo;
    }
    span = (uint64_t) hi - (uint64_t) lo;
    if (span < UINT64_MAX) {
        span += 1;
    }
    return (int64_t) ((uint64_t) lo + rng_next(r) % span);
}

static double rng_unit(rng *r)
{
    /* 53 bits is exactly what a double's significand holds, so every value in
     * [0,1) is reachable and none is reachable twice. */
    return (double) (rng_next(r) >> 11) / 9007199254740992.0;
}

static bool rng_bool(rng *r)
{
    return (rng_next(r) & 1u) != 0;
}

/* =============================================================================
 * 2. Printing
 * ========================================================================== */

static void print_json(oe_arena *a, const oe_json *v)
{
    oe_buf     *b = oe_buf_new(a);
    const char *p = NULL;
    size_t      n = 0;

    if (oe_json_write(v, b) != OE_OK) {
        printf("<could not be written>");
        return;
    }
    oe_buf_bytes(b, &p, &n);
    (void) fwrite(p, 1, n, stdout);
}

static void rule(const char *title)
{
    size_t i;

    printf("\n--- %s ", title);
    for (i = strlen(title) + 5; i < 74; i++) {
        putchar('-');
    }
    putchar('\n');
}

/* =============================================================================
 * 3. Reading a JSON Schema, which is the only thing this agent knows
 *
 * Three keywords carry everything an action needs: `type`, `enum` and `anyOf`,
 * plus `default` — from which OpenEnv derives `required`, so its ABSENCE is
 * what makes a property mandatory. Everything else in a published schema is
 * documentation for a human.
 * ========================================================================== */

typedef enum {
    SYN_MADE = 0, /* a value was written                                   */
    SYN_STUCK     /* the schema does not say enough. See the loud failure.  */
} syn_result;

/* The framework injects this key into every action schema in OpenEnv; it
 * belongs to the protocol rather than to the environment author, and an agent
 * has nothing to say in it. Skipping it is not environment knowledge: it is the
 * same key in every environment there has ever been. */
static bool is_framework_key(const char *name)
{
    return strcmp(name, "metadata") == 0;
}

static const char *type_of(const oe_json *prop)
{
    return oe_obj_get_str(prop, "type", NULL);
}

/* `anyOf` is how a schema spells a union — `reward` is the famous one. Pick a
 * branch at random and let the caller synthesise against it. */
static const oe_json *pick_branch(rng *r, const oe_json *prop)
{
    const oe_json *any = oe_obj_get(prop, "anyOf");
    size_t         n   = oe_len(any);

    if (oe_kind_of(any) != OE_ARR || n == 0) {
        return NULL;
    }
    return oe_at(any, (size_t) rng_between(r, 0, (int64_t) n - 1));
}

/* A short pronounceable token, for a string property whose schema says only
 * "string". Deliberately not a word from any environment's vocabulary. */
static void random_token(rng *r, char *out, size_t cap)
{
    static const char alphabet[] = "abcdefghijklmnopqrstuvwxyz";
    size_t            n          = (size_t) rng_between(r, 3, 6);
    size_t            i;

    if (n + 1 > cap) {
        n = cap - 1;
    }
    for (i = 0; i < n; i++) {
        out[i] = alphabet[rng_next(r) % (sizeof alphabet - 1)];
    }
    out[n] = '\0';
}

static int64_t bound_int(const oe_json *prop, const char *key, int64_t fallback)
{
    const oe_json *v = oe_obj_get(prop, key);

    if (oe_kind_of(v) == OE_INT || oe_kind_of(v) == OE_REAL) {
        return oe_as_int(v, fallback);
    }
    return fallback;
}

static syn_result synthesise(rng *r, const oe_json *prop, oe_json *dst, const char *key)
{
    const oe_json *choices = oe_obj_get(prop, "enum");
    const char    *type    = type_of(prop);

    /* An enum is the strongest thing a schema can say, so it is read first and
     * it makes every other keyword irrelevant. */
    if (oe_kind_of(choices) == OE_ARR && oe_len(choices) > 0) {
        size_t i = (size_t) rng_between(r, 0, (int64_t) oe_len(choices) - 1);

        oe_obj_set_json(dst, key, oe_at(choices, i));
        return SYN_MADE;
    }
    if (type == NULL) {
        const oe_json *branch = pick_branch(r, prop);

        if (branch == NULL) {
            return SYN_STUCK;
        }
        return synthesise(r, branch, dst, key);
    }

    if (strcmp(type, "integer") == 0) {
        int64_t lo = bound_int(prop, "minimum", 0);
        /* SATURATING, AND THE OVERFLOW IS THE PEER'S TO CAUSE. `lo + 5` is
         * evaluated whether or not the schema publishes a `maximum`, because C
         * evaluates arguments before it calls — and `lo` is whatever the server
         * put in `minimum`. A schema saying {"minimum": 9223372036854775807} is
         * signed overflow, which is undefined behaviour and not a large number:
         * reproduced, `runtime error: signed integer overflow` under UBSan,
         * from a remote peer's self-description. rng_between two lines below
         * does its own subtraction unsigned for the same reason. */
        int64_t hi = bound_int(prop, "maximum",
                               (lo > INT64_MAX - 5) ? INT64_MAX : lo + 5);

        oe_obj_set_int(dst, key, rng_between(r, lo, hi));
    } else if (strcmp(type, "number") == 0) {
        double lo = oe_obj_get_real(prop, "minimum", 0.0);
        double hi = oe_obj_get_real(prop, "maximum", lo + 1.0);

        /* THE SAME LESSON IN FLOATING POINT, WHERE THERE IS NO UB AND THE BUG
         * IS ON THE WIRE INSTEAD. A schema spanning the double range — minimum
         * -1e308, maximum 1e308 — makes `hi - lo` infinite, the product
         * infinite, and json_write correctly refuses a non-finite number (RFC
         * 8259 has no production for one) and emits `null`. Observed: the agent
         * sent a bare JSON `null` for a property it had just been told is a
         * number. A degenerate span is narrowed to a unit one, so the value on
         * the wire is always a value the schema named. */
        if (!(hi - lo > 0.0) || (hi - lo) > DBL_MAX / 2.0) {
            hi = lo + 1.0;
        }
        oe_obj_set_real(dst, key, lo + rng_unit(r) * (hi - lo));
    } else if (strcmp(type, "boolean") == 0) {
        oe_obj_set_bool(dst, key, rng_bool(r));
    } else if (strcmp(type, "string") == 0) {
        /* A schema that publishes a default has told us one value it accepts,
         * and a string property with no enum has told us nothing else. So half
         * the time we send that value and half the time we send noise: an agent
         * that only ever sent the default would not be testing anything, and
         * one that only ever sent noise would look broken against every
         * environment whose strings mean something. */
        const char *dflt = oe_obj_get_str(prop, "default", NULL);
        char        token[8];

        if (dflt != NULL && rng_bool(r)) {
            oe_obj_set_str(dst, key, dflt);
        } else {
            random_token(r, token, sizeof token);
            oe_obj_set_str(dst, key, token);
        }
    } else if (strcmp(type, "object") == 0) {
        (void) oe_obj_set_obj(dst, key);
    } else if (strcmp(type, "array") == 0) {
        (void) oe_obj_set_arr(dst, key);
    } else if (strcmp(type, "null") == 0) {
        oe_obj_set_null(dst, key);
    } else {
        return SYN_STUCK;
    }
    return SYN_MADE;
}

/* Required is DERIVED, exactly as pydantic derives it and exactly as
 * src/proto/schema.c publishes it: a property with no `default` is required.
 * The `required` array is honoured too when the server sends one. */
static bool is_required(const oe_json *action, const char *name, const oe_json *prop)
{
    const oe_json *req = oe_obj_get(action, "required");
    size_t         i;

    for (i = 0; i < oe_len(req); i++) {
        if (strcmp(oe_as_str(oe_at(req, i), ""), name) == 0) {
            return true;
        }
    }
    return oe_obj_get(prop, "default") == NULL;
}

/* =============================================================================
 * 4. The loud failure
 *
 * The instruction this program is written to obey: if /schema is not enough to
 * synthesise a valid action, SAY SO — do not guess, and do not carry a fallback
 * for the environment you happen to be pointed at. A silent fallback would make
 * every run look like a success and would make this program's one claim false.
 * ========================================================================== */

static void report_stuck(oe_arena *a, const char *name, const oe_json *prop)
{
    printf("\n");
    printf("=====================================================================\n");
    printf("  THIS AGENT CANNOT SYNTHESISE AN ACTION FOR THIS ENVIRONMENT.\n");
    printf("=====================================================================\n");
    printf("  The action property `%s` is REQUIRED, and its schema says nothing\n", name);
    printf("  this agent can act on — no `type`, no `enum`, no usable `anyOf`:\n\n");
    printf("      ");
    print_json(a, prop);
    printf("\n\n");
    printf("  GET /schema is the ONLY machine-readable typing channel OpenEnv\n");
    printf("  publishes. When it does not describe an action, a non-Python client\n");
    printf("  cannot drive that environment, and no cleverness in this file\n");
    printf("  changes that — it would only hide it.\n\n");
    printf("  So this program stops. The alternative is a hardcoded fallback,\n");
    printf("  which would prove that this agent knows one environment rather than\n");
    printf("  that the protocol is self-describing. That is the whole claim.\n");
    printf("=====================================================================\n");
}

/* =============================================================================
 * 5. The plan, printed before anything is sent
 * ========================================================================== */

/* What a property's schema says its type is, in one word, for the plan table.
 * A property that says nothing at all is named as such rather than guessed at:
 * "(untyped)" is a finding, and the whole plan exists to surface it before a
 * single frame goes out. */
static const char *type_word(const oe_json *prop)
{
    const char *type = type_of(prop);

    if (type != NULL) {
        return type;
    }
    if (oe_kind_of(oe_obj_get(prop, "enum")) == OE_ARR) {
        return "(enum)";
    }
    if (oe_kind_of(oe_obj_get(prop, "anyOf")) == OE_ARR) {
        return "(union)";
    }
    return "(untyped)";
}

static bool print_plan(oe_arena *a, const oe_json *action, const char **stuck_name,
                       const oe_json **stuck_prop)
{
    const oe_json *props = oe_obj_get(action, "properties");
    size_t         n     = oe_len(props);
    bool           can   = true;
    size_t         i;

    rule("what GET /schema says an action is");
    printf("  title: %s\n", oe_obj_get_str(action, "title", "(none)"));
    if (n == 0) {
        printf("  no properties at all — the action is an empty object, and `{}`\n");
        printf("  is the whole of what this environment accepts.\n");
    }
    for (i = 0; i < n; i++) {
        const char    *name = oe_key_at(props, i);
        const oe_json *prop = oe_val_at(props, i);
        const char    *word = type_word(prop);
        const oe_json *dflt = oe_obj_get(prop, "default");

        printf("  %-14s %-10s ", name, word);
        if (is_framework_key(name)) {
            printf("the framework's, not the environment's — left alone\n");
            continue;
        }
        if (dflt != NULL) {
            printf("default ");
            print_json(a, dflt);
            printf("\n");
        } else {
            printf("no default, therefore REQUIRED\n");
        }
        if (strcmp(word, "(untyped)") == 0 && is_required(action, name, prop) && can) {
            can         = false;
            *stuck_name = name;
            *stuck_prop = prop;
        }
    }
    return can;
}

/* =============================================================================
 * 6. One action
 * ========================================================================== */

static syn_result build_action(rng *r, const oe_json *schema, oe_json *out,
                               const char **out_stuck_name,
                               const oe_json **out_stuck_prop)
{
    const oe_json *props = oe_obj_get(schema, "properties");
    size_t         n     = oe_len(props);
    size_t         i;

    for (i = 0; i < n; i++) {
        const char    *name = oe_key_at(props, i);
        const oe_json *prop = oe_val_at(props, i);
        syn_result     st;

        if (is_framework_key(name)) {
            continue;
        }
        st = synthesise(r, prop, out, name);
        if (st == SYN_STUCK) {
            if (!is_required(schema, name, prop)) {
                /* Optional and undescribed: omit it. The server will apply the
                 * default it published, which is a better guess than ours. */
                continue;
            }
            *out_stuck_name = name;
            *out_stuck_prop = prop;
            return SYN_STUCK;
        }
    }
    return SYN_MADE;
}

/* =============================================================================
 * 7. The four shapes a reward arrives in
 *
 * A tally rather than a sum, because the interesting fact about `reward` is not
 * its magnitude — it is that one field arrives as four different JSON types and
 * that this transport does not coerce them. A client written against `double`
 * silently loses two of the four.
 * ========================================================================== */

typedef struct {
    int    nulls, bools, ints, reals;
    double total;
} tally;

static void tally_add(tally *t, oe_reward r)
{
    switch (r.tag) {
    case OE_R_NULL:
        t->nulls++;
        break;
    case OE_R_BOOL:
        t->bools++;
        t->total += r.as.b ? 1.0 : 0.0;
        break;
    case OE_R_INT:
        t->ints++;
        t->total += (double) r.as.i;
        break;
    case OE_R_REAL:
        t->reals++;
        t->total += r.as.d;
        break;
    }
}

/* THE TYPE HAS TO BE VISIBLE IN THE LINE A READER WATCHES SCROLL BY, or this
 * whole section is a paragraph nobody can check. `%g` renders 5.0 as `5`,
 * character for character what `%ld` renders an integer 5 as — so against
 * an environment returning a whole-numbered float this printed `reward 5` for a
 * value the tally on the last screen then reported as `0 integer, 1 float`. The distinction that section 7 exists
 * to teach was erased in the one place it could have been seen. So the tag is
 * printed beside it, which needs no knowledge of what `%g` does. */
static void print_reward(oe_reward r)
{
    /* All four arms are the same width — "reward ", a five-wide value, two
     * spaces, a seven-wide tag, one space — so the `done=` that follows lines
     * up whichever type arrived. It did not: the float arm was one short and
     * ran `(float)` straight into `done=true`, which is the default-visible
     * case because HTTP coerces every reward to a float. Four literals with a
     * shared shape want a check that they still share it; the one available
     * here is that they are adjacent and the same length. */
    switch (r.tag) {
    case OE_R_NULL:
        printf("reward %-5s  %-7s ", "null", "");
        break;
    case OE_R_BOOL:
        printf("reward %-5s  %-7s ", r.as.b ? "true" : "false", "(bool)");
        break;
    case OE_R_INT:
        printf("reward %-5ld  %-7s ", (long) r.as.i, "(int)");
        break;
    case OE_R_REAL:
        printf("reward %-5.3g  %-7s ", r.as.d, "(float)");
        break;
    }
}

/* An error frame is a normal thing to receive and a client branches on the
 * CODE, never on the message, which is prose. Three of the seven mean the
 * socket is closing and retrying on one of those is how a client spins. */
static bool report_error(const oe_result *res)
{
    if (res->error == OE_WSERR_NONE) {
        return false;
    }
    printf("  server said %s: %s\n", oe_wserr_name(res->error),
           (res->message != NULL) ? res->message : "");
    if (oe_wserr_terminal(res->error)) {
        printf("  that code is TERMINAL — the socket is closing. Not retrying.\n");
    }
    return true;
}

/* =============================================================================
 * 8. An episode
 * ========================================================================== */

/* `*out_done` is set when this episode actually reached `done`. It is threaded
 * out rather than inferred at the end because the closing paragraph of this
 * program makes a claim — "drove this to done" — and a claim printed whether or
 * not it happened is not a demonstration. Against envs/echo, which can never
 * terminate, the honest sentence is a different one. */
static bool run_episode(oe_client *c, rng *r, const oe_json *schema, oe_arena *scratch,
                        int max_steps, tally *t, int number, bool *out_done)
{
    oe_result      res;
    const char    *stuck_name = NULL;
    const oe_json *stuck_prop = NULL;
    int            step       = 0;
    oe_err         e;

    printf("\n--- episode %d %s\n", number,
           "------------------------------------------------");
    memset(&res, 0, sizeof res);

    /* An empty object rather than NULL. `data` is optional on reset and both
     * spellings are conformant, so this needs no agreement with the client
     * about what a NULL params means — and an agent that sends the same reset
     * to every environment is exactly the point of this program. */
    oe_arena_reset(scratch);
    e = oe_client_reset(c, oe_json_obj(scratch), &res);
    if (e != OE_OK) {
        printf("  reset failed: %s (%s)\n", oe_err_name(e), oe_client_error(c));
        return false;
    }
    if (report_error(&res)) {
        return false;
    }
    printf("  reset  -> done=%s\n", res.done ? "true" : "false");

    for (step = 1; step <= max_steps; step++) {
        oe_json *action;

        /* One action per step, and the arena that held the last one is
         * released first. The result of the PREVIOUS call lives in the
         * client's arena, not this one, so nothing here is still in use. */
        oe_arena_reset(scratch);
        action = oe_json_obj(scratch);
        if (build_action(r, schema, action, &stuck_name, &stuck_prop) == SYN_STUCK) {
            report_stuck(scratch, stuck_name, stuck_prop);
            return false;
        }
        printf("  step %-3d ", step);
        print_json(scratch, action);
        printf("\n           -> ");

        e = oe_client_step(c, action, &res);
        if (e != OE_OK) {
            printf("failed: %s (%s)\n", oe_err_name(e), oe_client_error(c));
            return false;
        }
        if (report_error(&res)) {
            return false;
        }
        tally_add(t, res.reward);
        print_reward(res.reward);
        printf("done=%s\n", res.done ? "true" : "false");
        if (res.done) {
            *out_done = true;
            printf("  the episode ended after %d step%s. `done` is the only\n", step,
                   (step == 1) ? "" : "s");
            printf("  terminal signal OpenEnv has: no terminated/truncated pair,\n");
            printf("  no episode object, no info dict.\n");
            return true;
        }
    }
    printf("  %d steps without `done`. Not an error: nothing in the protocol\n",
           max_steps);
    printf("  bounds an episode, and no environment is obliged to end one.\n");
    return true;
}

/* =============================================================================
 * 9. main
 * ========================================================================== */

static void usage(FILE *out)
{
    fprintf(out,
            "oe_agent — a random agent that drives any OpenEnv environment using\n"
            "           only GET /schema.\n\n"
            "usage: oe_agent [URL] [--episodes N] [--max-steps N] [--seed N]\n\n"
            "  URL           http://host:port. Default http://127.0.0.1:8000.\n"
            "                https:// and wss:// are refused: no TLS. Put a local\n"
            "                reverse proxy in front and point this at it.\n"
            "  --episodes N  how many episodes to run. Default 1.\n"
            "  --max-steps N give up on an episode after N steps. Default 20.\n"
            "  --seed N      the agent's own generator. Default 1: two runs\n"
            "                against the same server take the same actions.\n\n"
            "It contains no environment-specific code. If /schema does not\n"
            "describe the action, it says so and exits %d rather than guessing.\n",
            EXIT_NOSCHEMA);
}

static const char *value_of(int argc, char **argv, int *i)
{
    if (*i + 1 >= argc) {
        return NULL;
    }
    *i += 1;
    return argv[*i];
}

/* Small non-negative decimals, parsed here because `atoi` cannot tell 0 from a
 * parse failure and is banned repository-wide for exactly that. */
static bool parse_count(const char *text, int64_t lo, int64_t hi, int64_t *out)
{
    int64_t v = 0;
    size_t  i;

    if (text == NULL || text[0] == '\0') {
        return false;
    }
    for (i = 0; text[i] != '\0'; i++) {
        if (text[i] < '0' || text[i] > '9' || v > (INT64_MAX - 9) / 10) {
            return false;
        }
        v = v * 10 + (text[i] - '0');
    }
    if (v < lo || v > hi) {
        return false;
    }
    *out = v;
    return true;
}

int main(int argc, char **argv)
{
    const char    *url      = "http://127.0.0.1:8000";
    oe_client     *c        = NULL;
    oe_arena      *keep     = NULL;
    oe_arena      *scratch  = NULL;
    const oe_json *doc      = NULL;
    const oe_json *schema   = NULL;
    int64_t        episodes = 1;
    int64_t        steps    = 20;
    int64_t        seed     = 1;
    bool           any_done = false;
    tally          t;
    rng            r;
    int            i;
    int            status = EXIT_OK;
    oe_err         e;

    memset(&t, 0, sizeof t);
    for (i = 1; i < argc; i++) {
        const char *a = argv[i];

        if (strcmp(a, "--help") == 0) {
            usage(stdout);
            return EXIT_OK;
        } else if (strcmp(a, "--episodes") == 0) {
            if (!parse_count(value_of(argc, argv, &i), 1, 1000, &episodes)) {
                fprintf(stderr, "oe_agent: --episodes needs 1..1000\n");
                return EXIT_USAGE;
            }
        } else if (strcmp(a, "--max-steps") == 0) {
            if (!parse_count(value_of(argc, argv, &i), 1, 100000, &steps)) {
                fprintf(stderr, "oe_agent: --max-steps needs 1..100000\n");
                return EXIT_USAGE;
            }
        } else if (strcmp(a, "--seed") == 0) {
            if (!parse_count(value_of(argc, argv, &i), 0, INT64_MAX, &seed)) {
                fprintf(stderr, "oe_agent: --seed needs a non-negative number\n");
                return EXIT_USAGE;
            }
        } else if (a[0] == '-' && a[1] == '-') {
            fprintf(stderr, "oe_agent: unknown flag\n");
            usage(stderr);
            return EXIT_USAGE;
        } else {
            url = a;
        }
    }
    r.s = (uint64_t) seed;

    keep    = oe_arena_new(0, KEEP_MAX);
    scratch = oe_arena_new(0, SCRATCH_MAX);
    if (keep == NULL || scratch == NULL) {
        fprintf(stderr, "oe_agent: out of memory before we started\n");
        return EXIT_FAIL;
    }

    /* REFUSED BY NAME, BEFORE A SOCKET IS OPENED. This used to be discovered
     * three lines down, where `oe_client_wait_healthy` answered OE_EUSAGE and
     * this program reported "never became healthy" — a sentence about a server
     * for a URL it had never dialled. The library knows the difference and now
     * says so; all this does is print the answer. `oe_probe` refuses the same
     * two schemes in the same words, with its own string compare, because it
     * links none of our protocol code. */
    switch (oe_client_url_verdict(url)) {
    case OE_URL_NO_TLS:
        fprintf(stderr, "oe_agent: no TLS. This program speaks plaintext only;\n"
                        "          put a local reverse proxy in front of the\n"
                        "          server and point this at it. The transcript\n"
                        "          is docs/PACKAGING.md section 5.\n");
        oe_arena_free(keep);
        oe_arena_free(scratch);
        return EXIT_USAGE;
    case OE_URL_MALFORMED:
        fprintf(stderr, "oe_agent: cannot read that URL\n");
        oe_arena_free(keep);
        oe_arena_free(scratch);
        return EXIT_USAGE;
    case OE_URL_OK:
        break;
    }

    printf("oe_agent — a random agent that has never heard of this environment.\n");
    printf("  target      %s\n", url);
    printf("  it knows    GET /schema, and nothing else\n");
    printf("  it contains no field name and no fallback for any environment\n");

    /* The readiness contract, before anything else: a container is not
     * answering until /health says 200, and connecting first is how a client
     * turns a slow start into a mysterious failure. The body is not read.
     *
     * Every URL that reaches here WILL be dialled, so this sentence is now only
     * ever printed about a server. */
    e = oe_client_wait_healthy(url, 0);
    if (e != OE_OK) {
        fprintf(stderr, "oe_agent: %s never became healthy (%s)\n", url, oe_err_name(e));
        oe_arena_free(keep);
        oe_arena_free(scratch);
        return EXIT_FAIL;
    }
    e = oe_client_open(url, NULL, &c);
    if (e != OE_OK) {
        fprintf(stderr, "oe_agent: cannot open %s (%s)\n", url, oe_err_name(e));
        oe_arena_free(keep);
        oe_arena_free(scratch);
        return EXIT_FAIL;
    }

    e = oe_client_get(c, "/schema", &doc);
    if (e != OE_OK) {
        fprintf(stderr, "oe_agent: GET /schema failed: %s (%s)\n", oe_err_name(e),
                oe_client_error(c));
        status = EXIT_FAIL;
    } else {
        /* THE MEMORY RULE, AND ITS ONE ESCAPE. Everything the client hands back
         * dies at the next call on that handle, and the very next call is a
         * reset. So the schema is deep-copied into an arena this program owns,
         * which is exactly what oe_json_dup exists for. */
        schema = oe_json_dup(oe_obj_get(doc, "action"), keep);
        if (schema == NULL) {
            fprintf(stderr, "oe_agent: /schema has no `action` object to read\n");
            status = EXIT_NOSCHEMA;
        }
    }

    if (status == EXIT_OK) {
        const char    *stuck_name = "";
        const oe_json *stuck_prop = NULL;

        /* The plan is printed BEFORE a single frame goes out, so a schema this
         * agent cannot act on is a refusal to start rather than a failure three
         * steps in. */
        if (!print_plan(scratch, schema, &stuck_name, &stuck_prop)) {
            report_stuck(scratch, stuck_name, stuck_prop);
            status = EXIT_NOSCHEMA;
        }
    }
    for (i = 0; status == EXIT_OK && (int64_t) i < episodes; i++) {
        if (!run_episode(c, &r, schema, scratch, (int) steps, &t, i + 1, &any_done)) {
            status = EXIT_FAIL;
        }
    }

    if (status == EXIT_OK) {
        int kinds = (t.ints > 0) + (t.reals > 0) + (t.bools > 0) + (t.nulls > 0);

        rule("what arrived, which is the part worth reading");
        printf("  rewards: %d integer, %d float, %d boolean, %d null\n", t.ints, t.reals,
               t.bools, t.nulls);
        printf("  total (counting true as 1 and null as 0): %g\n", t.total);

        /* EVERY SENTENCE BELOW IS GATED ON WHAT ACTUALLY HAPPENED. Both of them
         * used to be printed unconditionally, which meant this program could
         * announce "four JSON types passed through unchanged" directly beneath
         * a tally reading `0 integer, 0 float, 0 boolean, 4 null`, and "drove
         * this to done" against an environment that cannot end an episode. A
         * demonstration that asserts its conclusion regardless of its output is
         * not a demonstration. */
        if (kinds > 1) {
            printf("  one wire field, %d different JSON types, and this transport\n",
                   kinds);
            printf("  passed every one of them through unchanged. POST /step would\n");
            printf("  have coerced them all to a float, and a client written against\n");
            printf("  `double` would be right on one transport and wrong on the other.\n");
        } else {
            /* AND THE HONEST REASON, WHICH IS A BETTER LESSON THAN THE ONE THIS
             * PARAGRAPH FIRST CLAIMED. Sending a reader to envs/rewards does
             * not help: it publishes its one action property as a plain string
             * with a default and no `enum`, so nothing in GET /schema names the
             * values that select each reward type, and an agent driven by the
             * schema alone cannot find them. That is this program's FINDING
             * rather than its failure — and no property name appears below, for
             * the same reason none appears anywhere else in this file. */
            printf("  only one reward type appeared here, so this run does not show\n");
            printf("  `reward` arriving as four different JSON types.\n");
            printf("  Not a bug, and not fixable from here: an agent that reads only\n");
            printf("  GET /schema can send only what the schema NAMES, and the reward\n");
            printf("  environment publishes its one action property as a plain string\n");
            printf("  with no `enum` — so the values that select each reward type are\n");
            printf("  undiscoverable. That is the sharpest thing this program has to\n");
            printf("  say about how far a self-describing protocol describes itself.\n");
            printf("  The recipe for seeing all four by hand is in the banner of\n");
            printf("  envs/rewards.c; examples/oe_probe.c --action runs it live.\n");
        }

        if (any_done) {
            printf("\n  An agent with no environment-specific code drove this to done.\n");
            printf("  That is the claim, and you just watched it.\n");
        } else {
            printf("\n  No episode reached `done`, and that is not a failure: nothing\n");
            printf("  in the protocol bounds an episode and this environment does not\n");
            printf("  end one. What the agent proved is the other half of the claim —\n");
            printf("  every action it sent was composed from GET /schema alone.\n");
        }
    }

    /* Best-effort {"type":"close"}, awaiting nothing: it is the one message the
     * server answers with silence. */
    oe_client_close(c);
    oe_arena_free(scratch);
    oe_arena_free(keep);
    return status;
}
