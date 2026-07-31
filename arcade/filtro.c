/* ARCADE — built ON the OpenEnv protocol, not part of the teaching core.
 * envs/ is the other side of this boundary: corpus-coupled oracles that may
 * not change, because tests diff their bytes against recordings. Delete this
 * directory and no corpus case, oracle verdict or generated ledger in this
 * repository changes: the one oracle that names a file here skips without it.
 * These are ordinary downstream environments, written with the same public
 * API any stranger gets: <openenv/openenv.h>, oe_main, and nothing else. */

/* filtro.c — two graphs in one sequence, and only one of them is the task.
 * Not protocol; see docs/TOUR.md.
 *
 * THE INTERESTING PART IS THE PAIR OF SHUFFLES IN filtro_make. Stream B is
 * half the text, shares no name with A and is never read: suppressing it
 * costs this file one division and an attention mechanism a whole job. The
 * -50M rows print each stream's cycle in WALK order, so `hops=k` collapsed to
 * "read k edges down the list" and a reader that never separated the streams
 * scored 100% — the one skill the family exists to test, untested. Here each
 * stream's edge list is shuffled before the deal and `hops` is uniform on
 * 1..n-1: list order proves nothing about ring order, and no fixed offset
 * beats one over the answer space. The walk runs before the text exists and
 * is re-walked over the successors that text spells, so nothing grades blind.
 *
 *     build/rel/bin/filtro --port 8824 &
 *     oe_probe http://127.0.0.1:8824 --episode --action '{"answer":"alpha"}'
 */

#include <openenv/openenv.h>

#include <assert.h>
#include <stdint.h>
#include <string.h>

#define FILTRO_VOCAB    20 /* names per stream; the presets reach fifteen */
#define FILTRO_NODES    15 /* preset 3's ceiling, and every array's width */
#define FILTRO_EDGES    (2 * FILTRO_NODES)
#define FILTRO_LEVELS   3
#define FILTRO_TEXT_MAX 768 /* the widest task is 519 bytes; see filtro_put */

/* The two vocabularies, twenty names each and not one name in common, typed
 * out the way words.h is. A task takes the first `num_nodes` names of each. */
/* clang-format off */
static const char *const FILTRO_A[FILTRO_VOCAB] = {
    "alpha", "beta", "gamma", "delta", "epsilon", "zeta", "eta", "theta", "iota",
    "kappa", "lambda", "mu", "nu", "xi", "omicron", "pi", "rho", "sigma", "tau",
    "upsilon"
};

static const char *const FILTRO_B[FILTRO_VOCAB] = {
    "red", "blue", "green", "yellow", "orange", "purple", "pink", "black", "white",
    "gray", "brown", "cyan", "magenta", "lime", "navy", "teal", "maroon", "olive",
    "silver", "gold"
};

enum { FILTRO_ALT = 0, FILTRO_RND, FILTRO_BLK };
static const char *const FILTRO_PATTERN[] = { "alternating", "random", "blocked" };

/* The three presets, knob for knob — MINUS THE HOP COLUMN, and that retirement
 * is the one place this file leaves the specification's own table (1-2 / 2-4 /
 * 4-8) on purpose. Both ends of that table leak. The FLOOR of two teaches "the
 * answer is never the immediate successor" for free: the shipped file's
 * one-hop reader scored a flat 0.0% at levels 2 and 3, and a heuristic pinned
 * at zero is as much of a tell as one pinned at one — invert it and a guesser
 * who drops the printed successor pays one in n-2 where the ring should pay
 * one in n-1. The CEILING of eight is worse, because it is narrow: level 3
 * drew hops from five values, so a reader that always walked six was right one
 * time in five against a chance near one in twelve. `hops` is drawn uniform on
 * 1..n-1 at every level instead. The target is then uniform over the n-1 nodes
 * that are not the start, so a uniform guess over that space is one in n-1 and
 * no fixed k beats it — measured over 12,000 tasks a level, the best k pays
 * 19.2 / 11.6 / 9.4% where a uniform node pays 15.9 / 10.2 / 8.2, and the
 * whole family fits inside four points of chance. Difficulty is then moving
 * one honest knob, the node count — and with it the answer space, the context
 * length and the mean walk (3.2 / 5.0 / 6.2 hops measured over the same run).
 * Level 1 lists its one pattern twice so the draw needs no
 * special case, and a level outside 1..3 is level 1 rather than an error,
 * because the specification reads `configs.get(level, configs[1])` and a
 * copied spec keeps its warts instead of improving them. */
typedef struct {
    int nodes_lo, nodes_hi, pattern[2], patterns;
} filtro_preset;

static const filtro_preset FILTRO_PRESET[FILTRO_LEVELS] = {
    {  5,  8, { FILTRO_ALT, FILTRO_ALT }, 1 },
    {  8, 12, { FILTRO_ALT, FILTRO_RND }, 2 },
    { 10, 15, { FILTRO_RND, FILTRO_BLK }, 2 }
};

static const oe_field FILTRO_ACTION[] = {
    { "answer", OE_F_STR, "\"\"",
      "The stream-A node the query reaches. Whitespace at the ends is stripped, then "
      "the match is byte-exact and case-sensitive. There is no illegal answer, only a "
      "wrong one: an absent field is the empty string and scores 0. A non-string is a "
      "VALIDATION_ERROR from the framework, which never reaches this environment." },
    OE_FIELDS_END
};

static const oe_field FILTRO_OBS[] = {
    { "input_text", OE_F_STR, "\"\"",
      "The task: interleaved edges, then `|| QUERY A:node hops=K ->`." },
    { "difficulty", OE_F_INT, "1",    "The preset in force, 1 to 3." },
    { "num_nodes",  OE_F_INT, "0",    "Nodes per stream; both streams have this many." },
    { "num_hops",   OE_F_INT, "0",
      "Edges the query walks, in stream A only. Uniform on 1..num_nodes-1, so the "
      "answer is uniform over the nodes that are not the start." },
    { "pattern",    OE_F_STR, "\"\"",
      "The mixing: alternating, random or blocked. Presentation texture, not "
      "protection — each stream's own edges are shuffled at every pattern." },
    { "answer",     OE_F_STR, "\"\"",
      "The stream-A walk, once `done` is true. Empty while the task is live." },
    { "distractor", OE_F_STR, "\"\"",
      "The same walk in stream B from the mirrored start — the answer the noise was "
      "selling. Empty while the task is live." },
    OE_FIELDS_END
};
/* clang-format on */

/* splitmix64, the arcade's generator, one copy per file rather than a shared
 * header. Bounded draws are `% n` with n at most thirty here, where the bias
 * is under one part in 2^59 — said once, for the file. */
static uint64_t filtro_random(uint64_t *s)
{
    uint64_t z = (*s += 0x9E3779B97F4A7C15ULL);

    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

/* randint(lo, hi), inclusive at both ends, the way the specification's own
 * draws read. Every knob in this file is chosen here. */
static int filtro_between(int lo, int hi, uint64_t *s)
{
    return lo + (int) (filtro_random(s) % (uint64_t) (hi - lo + 1));
}

/* Fisher-Yates: twice for the two cycles, twice more for the two emission
 * orders, once more to mix the deal. */
static void filtro_shuffle(int *v, int n, uint64_t *s)
{
    int i;

    for (i = n - 1; i > 0; i--) {
        int j    = filtro_between(0, i, s);
        int held = v[i];

        v[i] = v[j];
        v[j] = held;
    }
}

/* One session's task, zeroed by the server before any callback sees it and
 * filled by filtro_init, so a step arriving before a reset (GAP-01) answers a
 * real task rather than an empty string. `answer` and `distractor` are
 * vocabulary indices, which is also how the mirrored start is said: the same
 * integer, read out of the other vocabulary. */
typedef struct {
    char text[FILTRO_TEXT_MAX]; /* the task, the specification's eval form */
    int  difficulty;
    int  nodes;
    int  hops;
    int  pattern;
    int  answer;                /* index into FILTRO_A                     */
    int  distractor;            /* index into FILTRO_B                     */
    int  steps;
    bool over;
} filtro;

/* THE INTERLEAVING. A slot is one edge of one stream, encoded
 * `stream * FILTRO_NODES + position`, where the position is a place in that
 * stream's own PRINTED list and no longer a place on its ring — filtro_make
 * puts a permutation between the two, which is what makes the deal below pure
 * presentation. Each pattern keeps its warts, because the warts are what the
 * published grammar is: `random` shuffles all 2n slots together, so the two
 * streams' edges arrive braided where the other two keep them in strict
 * counts; `blocked` draws a fresh run length every pass and then points itself
 * at whichever stream still has edges, so its first run is always stream A's,
 * its last can be longer than three, and a stream that runs out mid-run leaves
 * a run of one. That last line is also the termination argument: `cur` always
 * names a stream with edges left, so every pass appends at least one slot. */
static void filtro_deal(int n, int pattern, int *slot, uint64_t *s)
{
    int i;

    if (pattern == FILTRO_BLK) {
        int a = 0, b = 0, cur = 0, k = 0;

        while (a < n || b < n) {
            int  run    = filtro_between(2, 3, s);
            int *cursor = cur ? &b : &a;

            for (i = 0; i < run && *cursor < n; i++) {
                slot[k++] = cur * FILTRO_NODES + (*cursor)++;
            }
            cur = (a < n && b < n) ? 1 - cur : (a < n ? 0 : 1);
        }
        return;
    }
    for (i = 0; i < 2 * n; i++) {
        slot[i] = (i % 2) * FILTRO_NODES + i / 2; /* alternating: A B A B */
    }
    if (pattern == FILTRO_RND) {
        filtro_shuffle(slot, 2 * n, s);
    }
}

/* Append to the task text. At the widest preset every one of the thirty names
 * in play appears once as a source and once as a target, which with the
 * prefixes, arrows, separators and a two-digit query comes to 519 bytes and a
 * NUL — the arithmetic is in the two tables above and the number is measured —
 * so the bound below is never reached. It is written anyway: a bound argued
 * only in a comment is a defect waiting for a longer vocabulary, and this file
 * is one edit from twenty nodes. */
static void filtro_put(char *buf, size_t *n, const char *s)
{
    while (*s != '\0' && *n + 1 < (size_t) FILTRO_TEXT_MAX) {
        buf[(*n)++] = *s++;
    }
    buf[*n] = '\0';
}

/* Mint a task: draw the knobs, wire two cycles, mix them, walk one. A cycle is
 * a shuffle read as a ring — `order[i]` points at `order[i+1]` and the last
 * points back at the first — and that is why every query has an answer: one
 * successor per node, so a walk of any length lands somewhere.
 *
 * AND THE SECOND SHUFFLE IS THE POINT OF THE REVISION. `emit` is an
 * independent permutation per stream: the edge dealt into list position p is
 * ring edge `emit[p]`, so presentation order carries no information about path
 * order, at every pattern and every level. The specification's generator
 * iterates its cycle dictionary — insertion order, which is walk order — and
 * that is the shortcut this file exists to close. Both streams are shuffled,
 * not just A: one stream printed in ring order beside one that is not would
 * separate the two by shape, and shape is exactly what may not separate them.
 *
 * THE WALK IS A LOOP AND NOT ARITHMETIC. On a single cycle the answer is
 * `(position + hops) mod n`, and the loop below refuses that shortcut: this
 * environment's claim is that it FOLLOWS the edges it printed, and a closed
 * form would be a second implementation quietly replacing the first. Both
 * streams walk in the same loop from the same index. */
static void filtro_make(filtro *f, uint64_t seed, int difficulty)
{
    const filtro_preset *p        = &FILTRO_PRESET[difficulty - 1];
    const char *const   *vocab[2] = { FILTRO_A, FILTRO_B };
    int                  order[2][FILTRO_NODES], next[2][FILTRO_NODES];
    int                  emit[2][FILTRO_NODES], spelt[2][FILTRO_NODES];
    int                  slot[FILTRO_EDGES];
    char                 hops[3];
    size_t               n = 0;
    int                  i, b, start, walk;

    memset(f, 0, sizeof *f);
    f->difficulty = difficulty;
    f->nodes      = filtro_between(p->nodes_lo, p->nodes_hi, &seed);
    f->hops       = filtro_between(1, f->nodes - 1, &seed);
    f->pattern    = p->pattern[filtro_between(0, p->patterns - 1, &seed)];

    for (b = 0; b < 2; b++) {
        for (i = 0; i < f->nodes; i++) {
            order[b][i] = i;
            emit[b][i]  = i;
            spelt[b][i] = -1;
        }
        filtro_shuffle(order[b], f->nodes, &seed);
        filtro_shuffle(emit[b], f->nodes, &seed);
        for (i = 0; i < f->nodes; i++) {
            next[b][order[b][i]] = order[b][(i + 1) % f->nodes];
        }
    }
    filtro_deal(f->nodes, f->pattern, slot, &seed);

    start         = filtro_between(0, f->nodes - 1, &seed);
    f->answer     = start;
    f->distractor = start;
    for (i = 0; i < f->hops; i++) {
        f->answer     = next[0][f->answer];
        f->distractor = next[1][f->distractor];
    }

    filtro_put(f->text, &n, "EDGES ");
    for (i = 0; i < 2 * f->nodes; i++) {
        int e;

        b = slot[i] / FILTRO_NODES;
        e = emit[b][slot[i] % FILTRO_NODES]; /* list position -> ring edge */
        filtro_put(f->text, &n, i > 0 ? " | " : "");
        filtro_put(f->text, &n, b ? "B:" : "A:");
        filtro_put(f->text, &n, vocab[b][order[b][e]]);
        filtro_put(f->text, &n, "->");
        filtro_put(f->text, &n, vocab[b][order[b][(e + 1) % f->nodes]]);
        spelt[b][order[b][e]] = order[b][(e + 1) % f->nodes];
    }
    /* `hops=K` is the only number in the grammar. K is 1..n-1 with n at most
     * fifteen, so it tops out at fourteen and two digits is exactly what this
     * can need — <stdio.h> stays out of a server with nothing else to print. */
    hops[0] = (char) ('0' + f->hops / 10);
    hops[1] = (char) ('0' + f->hops % 10);
    hops[2] = '\0';
    filtro_put(f->text, &n, " || QUERY A:");
    filtro_put(f->text, &n, FILTRO_A[start]);
    filtro_put(f->text, &n, " hops=");
    filtro_put(f->text, &n, f->hops < 10 ? hops + 1 : hops);
    filtro_put(f->text, &n, " ->");

    /* THE SECOND WALK, over the graph the TEXT spells. `spelt` was filled one
     * line at a time by the loop above and knows nothing about `next`, so a
     * mistake in the emission permutation — a repeated ring index, an
     * off-by-one over the wrap — cannot reach a client as a task whose printed
     * edges disagree with the answer it will be graded against. This is the
     * one second implementation the file wants, and it only checks; the walk
     * that pays is still the one above. It can fire only for a bug in here,
     * which is the standing maze.c's carver asserts have. */
    for (b = 0; b < 2; b++) {
        for (i = 0; i < f->nodes; i++) {
            assert(spelt[b][i] >= 0); /* every node spelled exactly one edge */
        }
        for (i = 0, walk = start; i < f->hops; i++) {
            walk = spelt[b][walk];
        }
        assert(walk == (b ? f->distractor : f->answer));
    }
}

static bool filtro_space(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

/* The wing's matching rule: strip ASCII whitespace at both ends, collapse
 * internal runs to one space, then compare byte for byte with the case intact.
 * Every target here is one vocabulary word with no space in it, so collapsing
 * could only turn one mismatch into another and the rule reduces to the two
 * trims below — a sampled completion arrives with a newline on it often enough
 * to be worth that much, and nothing softer is offered, because the target
 * belongs to the task family and partial credit would be our invention. */
static bool filtro_matches(const char *sent, const char *truth)
{
    const char *end = sent + strlen(sent);
    size_t      len = strlen(truth);

    while (*sent != '\0' && filtro_space(*sent)) {
        sent++;
    }
    while (end > sent && filtro_space(end[-1])) {
        end--;
    }
    return (size_t) (end - sent) == len && memcmp(sent, truth, len) == 0;
}

/* Every observation this environment emits, from one place. The two reveals
 * follow wordle's rule — empty while they could still be used, spelled out the
 * moment the task cannot be answered again — and `distractor` is the one that
 * teaches, being what a reader who followed the wrong stream would have said. */
static void filtro_observe(const filtro *f, oe_obs *out)
{
    oe_obj_set_str(out->fields, "input_text", f->text);
    oe_obj_set_int(out->fields, "difficulty", f->difficulty);
    oe_obj_set_int(out->fields, "num_nodes", f->nodes);
    oe_obj_set_int(out->fields, "num_hops", f->hops);
    oe_obj_set_str(out->fields, "pattern", FILTRO_PATTERN[f->pattern]);
    oe_obj_set_str(out->fields, "answer", f->over ? FILTRO_A[f->answer] : "");
    oe_obj_set_str(out->fields, "distractor", f->over ? FILTRO_B[f->distractor] : "");
    out->done = f->over;
}

static oe_err filtro_init(void *self)
{
    filtro_make((filtro *) self, 0, 1);
    return OE_OK;
}

/* Seed and difficulty ride the same door, and what a parameter MEANS is the
 * environment's business: POST /reset validates `seed >= 0` and forwards the
 * rest untouched, the WebSocket validates nothing (WART-08). Same pair, same
 * bytes — and the claim is the determinism of this environment, never that a
 * seed reproduces a row of anybody's file. */
static oe_err filtro_reset(void *self, const oe_json *params, oe_obs *out)
{
    int64_t level = oe_obj_get_int(params, "difficulty", 1);

    if (level < 1 || level > FILTRO_LEVELS) {
        level = 1;
    }
    filtro_make((filtro *) self, (uint64_t) oe_obj_get_int(params, "seed", 0),
                (int) level);
    filtro_observe((filtro *) self, out);
    /* reward stays null: a reset has nothing to pay for yet. */
    return OE_OK;
}

/* One answer, one reward, and the task is over. There is no OE_EENV path here
 * and that is a decision: a wrong node is a legal move that scores nothing,
 * and the arcade's discrete-action games are where an out-of-range action
 * earns an EXECUTION_ERROR. A bare {} reaches here as "" and scores 0; a
 * non-string never reaches here at all, because a string field takes no
 * coercion and the framework answers VALIDATION_ERROR — which is why the
 * schema above says so rather than promising a reading this file never makes.
 * Stepping on (GAP-02: `done` fences nothing on the wire) returns the terminal
 * observation unchanged with a null reward, which in a one-step episode is the
 * shape of every step after the first. */
static oe_err filtro_step(void *self, const oe_json *action, oe_obs *out)
{
    filtro     *f    = (filtro *) self;
    const char *sent = oe_obj_get_str(action, "answer", "");

    if (f->over) {
        filtro_observe(f, out);
        return OE_OK;
    }
    f->steps++;
    out->reward = OE_REWARD_INT(filtro_matches(sent, FILTRO_A[f->answer]) ? 1 : 0);
    f->over     = true;

    filtro_observe(f, out);
    return OE_OK;
}

/* episode_id is null because the seed names the task, and a second name for
 * the sitting would be two ids for one thing. `num_hops` is the headline: the
 * number the difficulty is really about. */
static oe_err filtro_state(void *self, oe_json *out)
{
    filtro *f = (filtro *) self;

    oe_obj_set_null(out, "episode_id");
    oe_obj_set_int(out, "step_count", f->steps);
    oe_obj_set_int(out, "num_hops", f->hops);
    return OE_OK;
}

static const oe_env FILTRO = {
    .name        = "FiltroEnvironment",
    .description = "Two graphs in one sequence, and only one of them is the task. Stream "
                   "A's edges over alpha..upsilon and stream B's over red..gold are "
                   "interleaved into a single line — zipped, shuffled together, or dealt "
                   "in runs of two and three — and the query walks stream A for `hops` "
                   "edges. Every node has exactly one successor, so every query has an "
                   "answer; stream B shares no name with A and is noise, with a "
                   "plausible answer of its own at the end of it. reset {\"seed\": N, "
                   "\"difficulty\": 1|2|3} mints a fresh task — 1 is 5-8 nodes, 2 is "
                   "8-12, 3 is 10-15, any other level is 1 — and the environment walks "
                   "the hops itself before printing it, so the reward is INT 1 for an "
                   "exact match and 0 for anything else and the episode is one step "
                   "long. An original implementation of the family behind "
                   "huggingface.co/datasets/ericflo/filtro-50M, and it differs from that "
                   "file on purpose in two places, both inside the generator and neither "
                   "visible to the grammar: each stream's edges are emitted in shuffled "
                   "order rather than walk order, and `hops` is uniform on "
                   "1..num_nodes-1 and not the published 1-2/2-4/4-8. In those rows a "
                   "reader that "
                   "counts k edges down the list is right every time without ever "
                   "separating the streams; here it is at chance.",
    .task_env_name = "filtro",

    .action_fields      = FILTRO_ACTION,
    .observation_fields = FILTRO_OBS,

    .state_size = sizeof(filtro),
    .init       = filtro_init,
    .reset      = filtro_reset,
    .step       = filtro_step,
    .state      = filtro_state
};

int main(int argc, char **argv)
{
    return oe_main(argc, argv, &FILTRO);
}
