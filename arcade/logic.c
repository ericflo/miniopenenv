/* ARCADE — built ON the OpenEnv protocol, not part of the teaching core.
 * envs/ is the other side of this boundary: corpus-coupled oracles that may
 * not change, because tests diff their bytes against recordings. Delete this
 * directory and no corpus case, oracle verdict or generated ledger in this
 * repository changes: the one oracle that names a file here skips without it.
 * These are ordinary downstream environments, written with the same public
 * API any stranger gets: <openenv/openenv.h>, oe_main, and nothing else. */

/* logic.c — one boolean circuit per episode: input bits, gates, a query, and an
 * answer that is a single bit. The environment version of the owner's own
 * logic-50M dataset, an original C implementation of synthlm's task_logic.py
 * spec. Not protocol; see docs/TOUR.md.
 *
 * HOW TO READ IT. `logic_wire` and `logic_build` are the file, and wave 3b
 * turned them inside out twice. The first port did what task_logic.py does —
 * lay gates down layer by layer, then ask about the last one — and the audit
 * priced it: 41.4% of the -50M corpus's gates, and 56.9% of our own difficulty
 * 3's, sit OUTSIDE the queried gate's fan-in, padding no answer depends on. So
 * the circuit grows FROM the query OUTWARD: a gate exists only because a gate
 * already on a path to the query asked it for an operand, which makes "every
 * gate feeds the answer" true by construction and not by luck.
 *
 * THE SECOND INVERSION IS THE ANSWER'S. The review found that a cone whose
 * INPUT BITS were drawn first still hands the queried gate its OPERATOR's bias —
 * P(1) = .25 under AND, .75 under OR — so reading one token beat a coin by
 * twenty-two points and beat the -50M rows' own exploitability at difficulty 1.
 * So `want` is flipped before the circuit exists and the inputs are drawn LAST,
 * uniformly among the assignments that produce it; a queried gate no assignment
 * can move is redrawn rather than printed. The loop that writes the text still
 * evaluates it, AT RESET, and now agrees with a bit decided before it ran.
 *
 * THE DELTA (CHARTER §2d): the -50M circuits leave 41% of their gates outside
 * the queried cone and our old difficulty 3 left 57%; this one grows the
 * circuit from the cone outward and caps dead gates at 30% of the print. And a
 * one-token reader of the queried gate's operator scores 66.0% on the -50M rows
 * where it scores 51.4 / 49.9 / 48.7 here, because the answer bit is drawn
 * before the circuit rather than falling out of it. A queried gate no input bit
 * can move — 17.0% of published rows, where no coin can be forced — is 0.0%.
 * The grammar is byte-for-byte the one it always was.
 *
 * THE PRICE, named here rather than left to a diff, because §2c's rule is that
 * a ceiling is raised in the open and never quietly exceeded: this file shipped
 * at 373 lines, 254 of them code, under a 500-line ceiling written before the
 * cone construction existed. It is 683 and 428 now — the cone is a second
 * generator, a demand-driven grower with a redraw, a candidate enumerator and a
 * topological interleave, laid over the emitter that was already here, and the
 * coin adds an exhaustive evaluator and a second accept condition. §2d's fifth
 * amendment moves the ceiling to 700 and reconciles dyna's (560 -> 640) and
 * inducto's (700 -> 800) against the tree, which had quietly passed both.
 *
 *     build/rel/bin/logic --port 8823 &
 *     oe_probe http://127.0.0.1:8823 --episode --action '{"answer":"1"}' --past-done
 */

#include <openenv/openenv.h>

#include <stdint.h>
#include <string.h>

/* The largest preset, which sizes every array here. Nothing below is
 * bounds-checked and this buffer is the argument that nothing needs to be:
 * 6 + 6*5 + 10 + 22*17 + 21*3 + 16 is 499 bytes, the widest text there is. */
#define LOGIC_INPUTS_MAX 6
#define LOGIC_DEPTH_MAX  8  /* cone layers under the final gate       */
#define LOGIC_WIDTH_MAX  5  /* gates one layer may hold               */
#define LOGIC_CONE_MAX   16 /* cone gates, the final one included     */
#define LOGIC_PAD_MAX    6  /* 3*16/7 floored: the bound, spelled out */
#define LOGIC_GATES_MAX  (LOGIC_CONE_MAX + LOGIC_PAD_MAX)
#define LOGIC_NODES_MAX  (LOGIC_INPUTS_MAX + LOGIC_GATES_MAX)
#define LOGIC_TEXT_MAX   512
#define LOGIC_BINARY     5 /* AND OR XOR NAND NOR: the .py's BINARY_GATES */
#define LOGIC_TRIES      12 /* cone attempts before a short or constant one stands */

/* task_logic.py's own order: 0..4 are the gates a final one may be redrawn from.
 * LOGIC_TT is the six truth tables in six nibbles — bit (a<<1 | b) is the output,
 * and NOT's (0x3) ignores b, so no evaluation here branches on arity. */
enum { LOGIC_AND, LOGIC_OR, LOGIC_XOR, LOGIC_NAND, LOGIC_NOR, LOGIC_NOT };

/* clang-format off */
static const char *const   LOGIC_NAMES[6] = { "AND","OR","XOR","NAND","NOR","NOT" };
static const unsigned char LOGIC_TT[6]    = { 0x8, 0xE, 0x6, 0x7, 0x1, 0x3 };

/* generate_dataset's difficulty_configs, RE-CUT to name what difficulty buys
 * (CHARTER §2d): inputs, depth, width and XOR percent are the .py's columns,
 * `c_lo`/`c_hi` are wave 3b's and count the gates the ANSWER depends on.
 * Printed totals follow from the pad rule: 5-8, 9-14, 16-22. */
typedef struct {
    int in_lo, in_hi, d_lo, d_hi, w_lo, w_hi, c_lo, c_hi, xor_pct;
} logic_preset;

static const logic_preset LOGIC_PRESETS[3] = { { 3, 4, 2, 3, 2, 3,  4,  6, 10 },
                                               { 4, 5, 3, 5, 2, 4,  7, 10, 30 },
                                               { 5, 6, 5, 8, 3, 5, 12, 16, 50 } };
/* clang-format on */

/* The text IS the circuit: nothing else survives the build. */
typedef struct {
    char text[LOGIC_TEXT_MAX]; /* input_text, the .py's evaluation form */
    char truth[2];             /* "0" or "1", computed at reset         */
    int  difficulty, num_inputs, depth, width, num_gates, cone_gates, xor_count;
    int  steps;
    bool done;
} logic;

/* THE CONE, mid-build. Gate k is created before everything it feeds, so this is
 * REVERSE topological order and `lev` puts it right way round at emission: an
 * operand always sits on a lower layer, so ordering by layer IS a topological
 * sort. `open` holds the unfilled operand slots — the demands — as gate*2+slot. */
typedef struct {
    unsigned char type[LOGIC_CONE_MAX];
    signed char   lev[LOGIC_CONE_MAX];
    short         opnd[LOGIC_CONE_MAX][2];
    short         open[2 * LOGIC_CONE_MAX];
    int           fill[LOGIC_DEPTH_MAX + 1];
    int           ng, nopen;
} logic_cone;

/* splitmix64, the same six lines as examples/oe_agent.c: no arcade file
 * includes another. Draws are `% n`, n small, bias under one part in 2^57. */
static uint64_t logic_random(uint64_t *s)
{
    uint64_t z = (*s += 0x9E3779B97F4A7C15ULL);

    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

static int logic_below(uint64_t *s, int n)
{
    return (int) (logic_random(s) % (uint64_t) n);
}

static int logic_between(uint64_t *s, int lo, int hi) /* randint, inclusive */
{
    return lo + logic_below(s, hi - lo + 1);
}

/* THE XOR DENSITY KNOB: a draw under the preset is XOR, a miss steps over it. */
static int logic_pick(uint64_t *s, int xor_pct)
{
    int t = logic_below(s, LOGIC_BINARY); /* drawn whether or not it is used */
    return logic_below(s, 100) < xor_pct ? LOGIC_XOR : (t < LOGIC_XOR ? t : t + 1);
}

/* Print numbering IS the topological order: 0..ni-1 inputs, ni + j is gate gj,
 * later than every smaller number. Returns the length; g21 is the widest. */
static size_t logic_name(char *out, int node, int ni)
{
    int    i = node < ni ? node : node - ni;
    size_t n = 0;
    out[n++] = node < ni ? 'x' : 'g';
    if (i >= 10) {
        out[n++] = (char) ('0' + i / 10);
    }
    out[n++] = (char) ('0' + i % 10);
    return n;
}

static size_t logic_put(char *out, size_t n, const char *s)
{
    size_t k = strlen(s);
    memcpy(out + n, s, k);
    return n + k;
}

/* The .py's _format_gate: `g3=NOT(x1)`, `g3=XOR(x1,g0)`, no space anywhere. */
static size_t logic_emit(logic *l, unsigned char *val, size_t n, int t, int a, int b)
{
    int id = l->num_inputs + l->num_gates;

    if (l->num_gates > 0) {
        n = logic_put(l->text, n, " | ");
    }
    n            += logic_name(l->text + n, id, l->num_inputs);
    l->text[n++]  = '=';
    n             = logic_put(l->text, n, LOGIC_NAMES[t]);
    l->text[n++]  = '(';
    n            += logic_name(l->text + n, a, l->num_inputs);
    if (t != LOGIC_NOT) {
        l->text[n++]  = ',';
        n            += logic_name(l->text + n, b, l->num_inputs);
    }
    l->text[n++]  = ')';
    val[id]       = (unsigned char) ((LOGIC_TT[t] >> ((val[a] << 1) | val[b])) & 1);
    l->xor_count += (t == LOGIC_XOR) ? 1 : 0;
    l->num_gates++;
    return n;
}

/* A gate is born owing operands: the caller attaches it to somebody's slot at
 * once, and its own slots join the demands, so the cone only grows DOWN. */
static int logic_grow(logic_cone *c, int lev, int type)
{
    int k = c->ng++;

    c->type[k]          = (unsigned char) type;
    c->lev[k]           = (signed char) lev;
    c->opnd[k][0]       = c->opnd[k][1] = -1;
    c->fill[lev]       += 1;
    c->open[c->nopen++] = (short) (k * 2);
    if (type != LOGIC_NOT) {
        c->open[c->nopen++] = (short) (k * 2 + 1);
    }
    return k;
}

/* Fill demand `slot` and retire it. The list is order-free, so the hole closes
 * with the last entry — deterministic, and nothing has to move. */
static void logic_close(logic_cone *c, int slot, int node)
{
    int d = c->open[slot];

    c->opnd[d / 2][d % 2] = (short) node;
    c->open[slot]         = c->open[--c->nopen];
}

/* An unfilled slot of gate k, as an index into `open`. Which one is nobody's
 * business: every binary gate in the table is symmetric in its operands. */
static int logic_slot_of(const logic_cone *c, int k)
{
    int i = 0;

    while (i < c->nopen && c->open[i] / 2 != k) {
        i++;
    }
    return i;
}

/* THE CONE, EVALUATED IN BUILD SPACE, on one assignment of the input bits packed
 * into `bits`. `order` is the layer order, which is a topological order, so an
 * operand always already has a value. Returns the FINAL gate's bit — cone gate
 * 0, the one the query names. This exists so the answer can be known before the
 * inputs are printed; see the coin below. */
static int logic_value(const logic_cone *c, const short *order, int ni, unsigned bits)
{
    unsigned char v[LOGIC_NODES_MAX];
    int           i, k, t, a, b;

    for (i = 0; i < ni; i++) {
        v[i] = (unsigned char) ((bits >> i) & 1u);
    }
    for (i = 0; i < c->ng; i++) {
        k    = order[i];
        t    = c->type[k];
        a    = c->opnd[k][0];
        b    = (t == LOGIC_NOT) ? a : c->opnd[k][1];
        v[ni + k] = (unsigned char) ((LOGIC_TT[t] >> ((v[a] << 1) | v[b])) & 1);
    }
    return v[ni];
}

/* Free places on the layers below `lev`, summed. Zero means a demand only an
 * already-standing node can close; the sum is also the layer draw's weight. */
static int logic_room(const logic_cone *c, int lev, int width)
{
    int i, n = 0;

    for (i = 0; i < lev; i++) {
        n += width - c->fill[i];
    }
    return n;
}

/* Legal operands for a gate on layer `lev`: every input, and every gate on a
 * LOWER layer, minus `skip` — the sibling, because the .py samples two DISTINCT
 * nodes. `gates_only` is the final gate's exception, also the .py's: a
 * combining gate combines gates. `pick` < 0 counts, else the pick-th. */
static int logic_cand(const logic_cone *c, int ni, int lev, int gates_only, int skip,
                      int pick)
{
    int i, n = 0;

    for (i = gates_only ? ni : 0; i < ni + c->ng; i++) {
        if (i != skip && (i < ni || c->lev[i - ni] < lev) && n++ == pick) {
            return i;
        }
    }
    return n;
}

/* Build space to print space: an input keeps its number, a gate takes the one
 * the interleave handed it. */
static int logic_pid(const short *pos, int ni, int node)
{
    return node < ni ? node : ni + pos[node - ni];
}

/* THE CONE ITSELF, one attempt. Every gate is created FOR an operand slot of a
 * gate already standing, and the first gate standing is the one the query asks
 * about — the family's whole guarantee as an algorithm: nothing can be built
 * that the answer does not read. `c->ng` on return is what it managed. */
static void logic_wire(logic_cone *c, uint64_t *s, int xor_pct, int ni, int depth,
                       int width, int cone)
{
    int lev, i, j, k, t, cur, cnt;

    memset(c, 0, sizeof *c);
    /* The final gate is index 0, is the query, and is never NOT: a NOT drawn
     * here is redrawn over the five binary gates, the .py's own rule. Then THE
     * SPINE, one chain from it to a gate that reads only inputs, one gate per
     * layer, so the longest path is exactly `depth` long and the depth knob is
     * a fact about the ANSWER rather than about the print. */
    t   = logic_pick(s, xor_pct);
    t   = (t == LOGIC_NOT) ? logic_below(s, LOGIC_BINARY) : t;
    cur = logic_grow(c, depth, t);
    for (lev = depth - 1; lev >= 0; lev--) {
        k = logic_grow(c, lev, logic_pick(s, xor_pct));
        logic_close(c, logic_slot_of(c, cur), ni + k);
        cur = k;
    }
    /* Its other operand is a second top-layer gate, so it really does COMBINE
     * the last of the circuit the way the .py's `random.sample(recent_gates,
     * 2)` does. A budget of exactly depth+1 — difficulty 1's smallest — cannot
     * afford one, and there the CLOSE hands it a lower gate: a legal circuit. */
    if (c->ng < cone) {
        k = logic_grow(c, depth - 1, logic_pick(s, xor_pct));
        logic_close(c, logic_slot_of(c, 0), ni + k);
    }

    /* THE FILL. Demand and layer are both drawn, and the layer draw prefers the
     * one directly under the parent: that is what makes a layered circuit look
     * like one, and it is also the FEASIBLE choice, because a gate on layer 0
     * asks for nothing and a fill that scatters gates to the bottom strands its
     * own demands there. The fallback is uniform over the free PLACES below. */
    while (c->ng < cone) {
        cnt = 0;
        i   = -1;
        for (j = 0; j < c->nopen; j++) { /* reservoir: uniform over the eligible */
            if (logic_room(c, c->lev[c->open[j] / 2], width) > 0
                && logic_below(s, ++cnt) == 0) {
                i = j;
            }
        }
        if (i < 0) {
            return; /* every demand left is a leaf's: this attempt is short */
        }
        lev = c->lev[c->open[i] / 2];
        k   = lev - 1;
        if (c->fill[k] >= width) {
            j = logic_below(s, logic_room(c, lev, width));
            for (k = 0; k < lev; k++) {
                j -= width - c->fill[k];
                if (j < 0) {
                    break;
                }
            }
        }
        t = logic_grow(c, k, logic_pick(s, xor_pct));
        logic_close(c, i, ni + t);
    }
}

/* One task, minted whole — knobs, bits, cone, padding, text and answer in one
 * pass: `logic_wire` draws the cone, the CLOSE wires what it left open to nodes
 * already standing, the INTERLEAVE prints the lot with dead gates dealt in. */
static void logic_build(logic *l, uint64_t seed, int difficulty)
{
    const logic_preset *p;
    logic_cone          c;
    unsigned char       val[LOGIC_NODES_MAX];
    short               seq[LOGIC_CONE_MAX]; /* cone gates, layer order    */
    short               pos[LOGIC_CONE_MAX]; /* cone index -> print index  */
    unsigned char       ok[1u << LOGIC_INPUTS_MAX]; /* assignments answering `want` */
    unsigned            bits, span;
    size_t              n;
    int cone, depth, width, pads, left, lev, i, j, k, t, a, b, id, cnt, want, nok;

    memset(l, 0, sizeof *l);
    /* task_logic.py's `difficulty_configs.get(level, configs[1])`: 0, 4 and -9
     * are all levels the table does not hold. Warts kept, never improved. */
    if (difficulty < 1 || difficulty > 3) {
        difficulty = 1;
    }
    l->difficulty = difficulty;
    p             = &LOGIC_PRESETS[difficulty - 1];
    l->num_inputs = logic_between(&seed, p->in_lo, p->in_hi);
    depth         = logic_between(&seed, p->d_lo, p->d_hi);
    cone          = logic_between(&seed, p->c_lo, p->c_hi);
    width         = logic_between(&seed, p->w_lo, p->w_hi);
    /* WIDTH IS A CEILING AND IT BENDS, the one knob this construction
     * subordinates: `depth` layers of `width` gates must hold the cone's other
     * `cone`-1, so a width that cannot is raised — never past the preset's own
     * top, which is always enough (2*3 >= 5, 3*4 >= 9, 5*5 >= 15). The .py's
     * width was a per-layer cap too; here the cap answers to the cone. */
    while (width < p->w_hi && depth * width < cone + 1) {
        width++;
    }
    l->depth = depth;
    l->width = width;

    /* THE ANSWER IS A FAIR COIN, FLIPPED BEFORE THE CIRCUIT EXISTS — the review's
     * showstopper, and the reason nothing above this line has printed a byte yet.
     * A gate's truth table is not balanced: AND is 1 on one row of four and OR on
     * three, so a circuit whose INPUTS were drawn first hands the queried gate its
     * OPERATOR's bias, measured at P(1) = .25 under AND and NOR and .75 under NAND
     * and OR. One token — the name of the last gate, which the query always is —
     * was therefore worth 71.9 / 67.5 / 61.2% against a coin, four to five times
     * §2d's bar and, at difficulty 1, worse than the -50M rows this file was
     * rewritten to beat (66.0% there, same reader, no evaluation either side).
     *
     * `want` is drawn from nothing, and the inputs are drawn LAST to produce it.
     * Since `want` is independent of the circuit, P(answer = 1 | ANYTHING printed
     * except the circuit itself) is exactly one half — which kills the operator
     * prior and every variant of it at once rather than one reader at a time. */
    want = logic_below(&seed, 2);
    span = 1u << l->num_inputs;

    /* THE CONE, DRAWN UNTIL IT FITS AND UNTIL IT READS ITS INPUTS. `logic_wire`
     * can come up a gate or two short, and the tightest cell of the tightest
     * preset misses on 3.2% of attempts, measured; a preset range that holds 97%
     * of the time is not a preset range.
     *
     * THE SECOND CONDITION IS NEW AND IT IS WHAT MAKES THE COIN EXACT. The CLOSE
     * below reuses nodes, and reconvergence can make the queried gate CONSTANT
     * over the whole input space — OR(a, NAND(a,b)) is 1 whatever a and b are —
     * at a measured 24.1 / 14.6 / 6.7% of first attempts. A constant gate cannot
     * be made to answer `want`, and constants are not evenly split between the
     * operators (a constant OR is nearly always 1, a constant AND nearly always
     * 0), so leaving them in leaves the prior in: conditioning the inputs alone
     * only moved it from .25/.75 to .34/.65. A cone the input bits do not reach
     * is also not the task this family names, so the attempt is redrawn — and the
     * test is `0 < nok < span`, which asks only whether the gate is CONSTANT and
     * never whether it happens to answer `want`. That independence is the whole
     * argument: an accept rule that looked at `want` would put the prior back.
     *
     * Twelve attempts, up from six: the miss is now the harder of two conditions
     * and 0.241^12 is one in eighty million: zero constants in a measured 60,000
     * tasks, over which P(answer = 1) came back 0.4989. The last attempt is kept
     * whatever it built — the padding is taken from what was ACTUALLY built, so
     * the coverage bound holds regardless, and a task that exhausted the tries
     * keeps a constant answer that `nok == 0` then leaves alone. That residue is
     * the battery's `queried gate constant` row and nothing else. */
    i = 0;
    do {
        logic_wire(&c, &seed, p->xor_pct, l->num_inputs, depth, width, cone);

        /* THE CLOSE. Demands nobody grew into are wired to something already
         * standing — the .py's own `random.choice(available_nodes)`, restricted
         * to what a DAG allows. Reuse is what makes this a circuit and not a
         * tree: a gate read twice is a reconvergence. */
        while (c.nopen > 0) {
            k   = c.open[0] / 2;
            b   = c.opnd[k][(c.open[0] % 2) ^ 1]; /* the sibling, or -1 for none */
            lev = c.lev[k];
            j   = logic_below(&seed, logic_cand(&c, l->num_inputs, lev, k == 0, b, -1));
            logic_close(&c, 0, logic_cand(&c, l->num_inputs, lev, k == 0, b, j));
        }

        /* Layer order, which IS a topological order, so the evaluation under it
         * always has its operands in hand. The interleave below reuses it. */
        cnt = 0;
        for (lev = 0; lev <= depth; lev++) {
            for (k = 0; k < c.ng; k++) {
                if (c.lev[k] == lev) {
                    seq[cnt++] = (short) k;
                }
            }
        }

        /* Every assignment there is — eight to sixty-four, the whole space and
         * not a sample — kept where it answers `want`. */
        nok = 0;
        for (bits = 0; bits < span; bits++) {
            if (logic_value(&c, seq, l->num_inputs, bits) == want) {
                ok[nok++] = (unsigned char) bits;
            }
        }
    } while (++i < LOGIC_TRIES && (c.ng < cone || nok == 0 || nok == (int) span));

    bits = nok > 0 ? ok[logic_below(&seed, nok)] : (unsigned) logic_below(&seed, (int) span);

    n = logic_put(l->text, 0, "INPUTS");
    for (i = 0; i < l->num_inputs; i++) {
        val[i]        = (unsigned char) ((bits >> i) & 1u);
        l->text[n++]  = ' ';
        n            += logic_name(l->text + n, i, l->num_inputs);
        l->text[n++]  = '=';
        l->text[n++]  = (char) ('0' + val[i]);
    }

    /* THE INTERLEAVE. Cone gates in layer order — which IS a topological order
     * — with the dead gates dealt in among them by a seeded merge, never as a
     * block and never at a fixed address. Padding runs from a third of the cone
     * to three-sevenths of it, so the print is 70% to 80% cone on EVERY task
     * and not on average: the bound is the construction and the battery only
     * confirms it. A pad draws its operands from anything already printed, cone
     * gates included, and nothing on the cone ever reads a pad — which keeps a
     * pad dead without making it look, gate by gate, any different. The final
     * gate is last in `seq`, and `left == 1` keeps it there: it is the merge's
     * last place, where every pad still in hand must go out. */
    l->cone_gates = c.ng;
    pads          = logic_between(&seed, c.ng / 3, 3 * c.ng / 7);
    n             = logic_put(l->text, n, " || GATES ");
    left          = c.ng;
    cnt           = 0;
    while (left > 0) {
        if (pads > 0 && (left == 1 || logic_below(&seed, pads + left - 1) < pads)) {
            t  = logic_pick(&seed, p->xor_pct);
            a  = logic_below(&seed, l->num_inputs + l->num_gates);
            b  = t == LOGIC_NOT ? a : logic_below(&seed, l->num_inputs + l->num_gates - 1);
            b += (t != LOGIC_NOT && b >= a) ? 1 : 0;
            pads--;
        } else {
            k      = seq[cnt++];
            pos[k] = (short) l->num_gates;
            t      = c.type[k];
            a      = logic_pid(pos, l->num_inputs, c.opnd[k][0]);
            b      = t == LOGIC_NOT ? a : logic_pid(pos, l->num_inputs, c.opnd[k][1]);
            left--;
        }
        n = logic_emit(l, val, n, t, a, b);
    }

    /* The query is always that last gate, and the text stops at the arrow: the
     * .py's evaluation form. An env that shows the answer is not a task. */
    id          = l->num_inputs + l->num_gates - 1;
    n           = logic_put(l->text, n, " || QUERY ");
    n          += logic_name(l->text + n, id, l->num_inputs);
    n           = logic_put(l->text, n, " ->");
    l->text[n]  = '\0';
    l->truth[0] = (char) ('0' + val[id]);
    l->truth[1] = '\0';
}

/* Wave 3's shared answer rule, the wing's only tolerance: strip leading and
 * trailing ASCII whitespace, collapse an internal run to one space, then
 * byte-exact. A completion may arrive with a newline, not a different answer. */
#define LOGIC_WS(c) ((c) != '\0' && strchr(" \t\n\v\f\r", (c)) != NULL)

static bool logic_match(const char *ans, const char *truth)
{
    size_t i = 0, j = 0;

    while (LOGIC_WS(ans[i])) {
        i++;
    }
    while (ans[i] != '\0') {
        if (!LOGIC_WS(ans[i])) {
            /* truth[j] may be the NUL here, and a longer answer is a wrong one. */
            if (ans[i++] != truth[j++]) {
                return false;
            }
            continue;
        }
        while (LOGIC_WS(ans[i])) {
            i++;
        }
        /* A trailing run is stripped, so it never has to match anything. */
        if (ans[i] != '\0' && truth[j++] != ' ') {
            return false;
        }
    }
    return truth[j] == '\0';
}

static void logic_observe(const logic *l, oe_obs *out)
{
    oe_obj_set_str(out->fields, "input_text", l->text);
    oe_obj_set_int(out->fields, "difficulty", l->difficulty);
    oe_obj_set_int(out->fields, "num_inputs", l->num_inputs);
    oe_obj_set_int(out->fields, "depth", l->depth);
    oe_obj_set_int(out->fields, "width", l->width);
    oe_obj_set_int(out->fields, "num_gates", l->num_gates);
    /* NOT A REVEAL, which is why it is set here and not after `done`: the cone
     * is derivable from the prompt with the same pencil the answer is. It is
     * what the 70% bound is about, and a bound nobody can check is a slogan. */
    oe_obj_set_int(out->fields, "cone_gates", l->cone_gates);
    oe_obj_set_int(out->fields, "xor_count", l->xor_count);
    /* Wordle's `answer` rule: empty until the bit can no longer be guessed. */
    oe_obj_set_str(out->fields, "answer", l->done ? l->truth : "");
    out->done = l->done;
}

/* A step before any reset gets seed 0 at difficulty 1: a task like any other. */
static oe_err logic_init(void *self)
{
    logic_build((logic *) self, 0, 1);
    return OE_OK;
}

static oe_err logic_reset(void *self, const oe_json *params, oe_obs *out)
{
    logic *l = (logic *) self;

    /* Two integers in, one task out. `difficulty` rides the door `seed` does:
     * POST /reset validates only `seed >= 0` (MUST 8.A.8) and forwards the rest
     * untouched, WS validates nothing (WART-08), and a param's MEANING is ours. */
    logic_build(l, (uint64_t) oe_obj_get_int(params, "seed", 0),
                (int) oe_obj_get_int(params, "difficulty", 1));
    logic_observe(l, out);
    return OE_OK;
}

static oe_err logic_step(void *self, const oe_json *action, oe_obs *out)
{
    logic *l = (logic *) self;

    /* Over and staying over (GAP-02: `done` fences nothing on the wire). In a
     * one-step episode the frozen frame is the shape, not an edge case. */
    if (l->done) {
        logic_observe(l, out);
        return OE_OK;
    }

    /* No illegal answer here, only a wrong one, so nothing returns OE_EENV. The
     * reward is INT because a verdict is not a measurement: 1 exact, 0 not. */
    l->steps++;
    l->done = true;
    logic_observe(l, out);
    out->reward = OE_REWARD_INT(logic_match(oe_obj_get_str(action, "answer", ""), l->truth));
    return OE_OK;
}

/* `episode_id` null: seed and difficulty name the task. `num_gates` is the
 * headline — how much arithmetic the answer cost. */
static oe_err logic_state(void *self, oe_json *out)
{
    logic *l = (logic *) self;

    oe_obj_set_null(out, "episode_id");
    oe_obj_set_int(out, "step_count", l->steps);
    oe_obj_set_int(out, "num_gates", l->num_gates);
    return OE_OK;
}

/* clang-format off */
static const oe_field LOGIC_ACTION[] = {
    { "answer", OE_F_STR, "\"\"",
      "The queried gate's bit, \"0\" or \"1\". Any other string scores 0, and so does "
      "an absent field, which reads as the empty string. A non-string is a "
      "VALIDATION_ERROR from the framework and never reaches this environment." },
    OE_FIELDS_END
};

static const oe_field LOGIC_OBS[] = {
    { "input_text", OE_F_STR, "\"\"", "The whole task: INPUTS, GATES, QUERY."  },
    { "difficulty", OE_F_INT, "1",    "The preset in force: 1, 2 or 3."        },
    { "num_inputs", OE_F_INT, "0",    "Input variables x0..xN-1, 3 to 6."      },
    { "depth",      OE_F_INT, "0",    "Layers of gates, before the final one." },
    { "width",      OE_F_INT, "0",    "The most gates a layer may hold."       },
    { "num_gates",  OE_F_INT, "0",    "Gates in the circuit, final included."  },
    { "cone_gates", OE_F_INT, "0",    "How many of them the answer depends on."},
    { "xor_count",  OE_F_INT, "0",    "How many of them are XOR."              },
    { "answer",     OE_F_STR, "\"\"", "The correct bit, once `done`."          },
    OE_FIELDS_END
};
/* clang-format on */

static const oe_env LOGIC = {
    .name        = "LogicEnvironment",
    .description =
        "Boolean circuit evaluation, one circuit per episode. Input bits x0..xN-1 are "
        "assigned, then AND, OR, XOR, NAND, NOR and NOT gates in layers, and one final "
        "gate the query always asks about. The circuit is grown from that gate outward, "
        "so at least 70% of the gates printed are gates the answer depends on — "
        "`cone_gates` of `num_gates`, both in the observation and both countable from "
        "the prompt. The answer bit is drawn as a fair coin BEFORE the circuit and the "
        "input bits are drawn to produce it, so no gate name and no count in the prompt "
        "predicts it. `input_text` carries the circuit and ends `|| QUERY gN ->`; the "
        "answer is that gate's bit as a string. The environment evaluates the circuit "
        "at reset, so the reward is 1 for an exact match and 0 otherwise, on the one "
        "step the episode has. reset {\"seed\": N, \"difficulty\": 1|2|3} mints it: 1 "
        "is 3-4 inputs, 4-6 cone gates over 2-3 layers and one gate in ten an XOR; 2 is "
        "4-5, 7-10 over 3-5, three in ten; 3 is 5-6, 12-16 over 5-8, one in two; a "
        "difficulty the table does not hold reads as 1. Same seed and difficulty, same "
        "circuit — the logic-50M dataset's task family as the distribution, not the file.",
    .task_env_name = "logic",

    .action_fields      = LOGIC_ACTION,
    .observation_fields = LOGIC_OBS,

    .state_size = sizeof(logic),
    .init       = logic_init,
    .reset      = logic_reset,
    .step       = logic_step,
    .state      = logic_state
};

int main(int argc, char **argv)
{
    return oe_main(argc, argv, &LOGIC);
}
