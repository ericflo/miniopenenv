/* ARCADE — built ON the OpenEnv protocol, not part of the teaching core.
 * envs/ is the other side of this boundary: corpus-coupled oracles that may
 * not change, because tests diff their bytes against recordings. Delete this
 * directory and no corpus case, oracle verdict or generated ledger in this
 * repository changes: the one oracle that names a file here skips without it.
 * These are ordinary downstream environments, written with the same public
 * API any stranger gets: <openenv/openenv.h>, oe_main, and nothing else. */

/* g2048.c — 2048, with the real merge rules. Upstream's RL-training-2048
 * tutorial trains against a Python board; this is the same game in one C file,
 * fast enough that the optimiser never waits on the environment. The shapes
 * here are ours: a client written for that notebook needs its action renamed,
 * because this server declares `dir` and refuses a field it does not know.
 * Not protocol; see docs/TOUR.md.
 *
 * HOW TO READ IT. `g2048_index` is the only clever line: it maps "the p-th
 * cell of line l, counting from the edge the tiles slide TOWARDS" onto a
 * board index, so one slide routine serves all four directions and there are
 * no four rotated copies to disagree with each other. `g2048_slide` is then
 * the rule everyone half-remembers — compact, merge PAIRWISE from the leading
 * edge, compact again — and the pairwise part is the whole subtlety: a row of
 * 2 2 2 2 becomes 4 4 and never 8, and a row of 2 2 4 becomes 4 4 and never 8,
 * because a tile created by a merge is finished for the move.
 *
 *     build/rel/bin/g2048 --port 8804 &
 *     build/rel/bin/train g2048 http://127.0.0.1:8804
 */

#include <openenv/openenv.h>

#include <stdint.h>

#define G2048_W 4
#define G2048_N (G2048_W * G2048_W)

/* THE WHOLE DECISION AS TEXT, COUNTED RATHER THAN GUESSED. The rules line is
 * 112 bytes. The picture is four rows of four cells right-aligned in five
 * columns and three newlines, 83 — and at most 99 if every cell held the
 * widest tile sixteen cells can build, 131072, which is one digit wider than
 * its column. The situation line is at most 91 and the reply line 52, so live
 * is 112 + 1 + 99 + 1 + 91 + 1 + 52 = 357. Terminal drops the last two for one
 * line of at most 79, so 112 + 1 + 99 + 1 + 79 = 292. The buffer is 384 and a
 * NUL, and the pen below carries its ceiling anyway, because a bound you can
 * see beats one you have to prove. */
#define G2048_TEXT_MAX 384

/* clang-format off */
static const oe_field G2048_ACTION[] = {
    { "dir", OE_F_INT, NULL, "0 up, 1 right, 2 down, 3 left. Required." },
    OE_FIELDS_END
};

static const oe_field G2048_OBS[] = {
    { "input_text", OE_F_STR, "\"\"",
      "The whole decision as text: the situation, the legal moves, and how to "
      "answer. It carries nothing this observation does not also carry as a field." },
    { "board",    OE_F_ARR,  "[]",    "sixteen tile values, row-major; 0 is empty" },
    { "score",    OE_F_INT,  "0",     "running total; a merge scores the tile it makes" },
    { "max_tile", OE_F_INT,  "0",     "the largest tile on the board" },
    { "moved",    OE_F_BOOL, "false", "false when that direction shifted nothing" },
    OE_FIELDS_END
};
/* clang-format on */

/* Tiles are stored as VALUES and not as exponents, because that is what goes
 * on the wire and a reader diffing two boards should not have to do powers in
 * their head. A 4x4 board cannot hold a tile above 131072 however long the
 * game runs — sixteen cells bound it — so int32_t has room to spare. */
typedef struct {
    uint64_t rng;
    int32_t  board[G2048_N];
    int64_t  score;
    int64_t  steps;
    bool     moved;
    bool     over;
    char     text[G2048_TEXT_MAX];
} g2048;

/* A cursor that carries its own ceiling, COPIED from arcade/dyna.c rather than
 * shared, for the reason splitmix64 below is copied: no arcade file includes
 * another, and twenty lines read in place beat an include. Every byte it writes
 * is chosen in this file — sentences typed here and digits made below — so
 * nothing off a socket reaches it. */
typedef struct {
    char *at;
    char *end;                     /* the last index a NUL may land on */
} g2048_pen;

#define G2048_PEN(buf) ((g2048_pen){ (buf), (buf) + sizeof (buf) - 1 })

static void g2048_put(g2048_pen *w, const char *s)
{
    while (*s != '\0' && w->at < w->end) {
        *w->at++ = *s++;
    }
    *w->at = '\0';
}

/* Digits, written back to front into a buffer with room for every one of them.
 * A tile stops at 131072 — sixteen cells cannot build a seventeenth doubling —
 * and the score that builds one is under four million, so seven digits is the
 * whole numeric range the text prints. */
static void g2048_num(g2048_pen *w, int64_t v)
{
    char d[24];
    int  n = (int) sizeof d;

    d[--n] = '\0';
    do {
        d[--n] = (char) ('0' + v % 10);
        v     /= 10;
    } while (v > 0 && n > 0);
    g2048_put(w, d + n);
}

/* How wide g2048_num will print this value, which is what the padding below
 * needs and what the byte count above is derived from. */
static int g2048_wide(int32_t v)
{
    int n = 1;

    while (v >= 10) {
        v /= 10;
        n++;
    }
    return n;
}

/* splitmix64. Six lines, no library, no state anywhere but the caller's, and
 * every seed including zero is a good one. Draws are bounded with `%`, which
 * biases the low residues — at n <= 16 by under one part in 2^59, which is
 * nothing beside the fact that this is a game and not a lottery. */
static uint64_t g2048_rand(uint64_t *s)
{
    uint64_t z = (*s += 0x9E3779B97F4A7C15ULL);

    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

/* The board index of position `pos` along line `line`, counting from the edge
 * the tiles are sliding towards. Four directions, one slide routine. */
static int g2048_index(int dir, int line, int pos)
{
    switch (dir) {
    case 0:
        return pos * G2048_W + line; /* up:    down each column      */
    case 1:
        return line * G2048_W + (G2048_W - 1 - pos); /* right: leftwards along a row */
    case 2:
        return (G2048_W - 1 - pos) * G2048_W + line; /* down:  up each column        */
    default:
        return line * G2048_W + pos; /* left:  rightwards along a row */
    }
}

/* One line, the real rules. Compact the non-zero tiles towards the leading
 * edge; then walk them once, merging a tile with its immediate neighbour when
 * the two are equal and SKIPPING BOTH — which is why 2 2 2 2 gives 4 4, why
 * 2 2 4 gives 4 4, and why 4 2 2 gives 4 4. Each merge scores the tile it
 * creates. Returns true when the line's bytes changed, because that is what
 * decides whether the move happened at all. */
static bool g2048_slide(g2048 *g, int dir, int line)
{
    int32_t in[G2048_W], out[G2048_W];
    int     n = 0, w = 0, p, i;
    bool    changed = false;

    for (p = 0; p < G2048_W; p++) {
        int32_t v = g->board[g2048_index(dir, line, p)];

        if (v != 0) {
            in[n++] = v;
        }
    }
    for (i = 0; i < G2048_W; i++) {
        out[i] = 0;
    }
    for (p = 0; p < n; w++) {
        if (p + 1 < n && in[p] == in[p + 1]) {
            out[w] = in[p] * 2;
            g->score += out[w];
            p += 2;
        } else {
            out[w] = in[p];
            p += 1;
        }
    }
    for (p = 0; p < G2048_W; p++) {
        i = g2048_index(dir, line, p);
        if (g->board[i] != out[p]) {
            g->board[i] = out[p];
            changed     = true;
        }
    }
    return changed;
}

/* A 2 nine times in ten, a 4 the tenth, on a uniformly chosen empty cell —
 * cell drawn first, then value, which is the order a replay depends on. */
static void g2048_spawn(g2048 *g)
{
    int empty = 0, k, i;

    for (i = 0; i < G2048_N; i++) {
        if (g->board[i] == 0) {
            empty++;
        }
    }
    if (empty == 0) {
        return;
    }
    k = (int) (g2048_rand(&g->rng) % (uint64_t) empty);
    for (i = 0; i < G2048_N; i++) {
        if (g->board[i] == 0 && k-- == 0) {
            g->board[i] = (g2048_rand(&g->rng) % 10 == 0) ? 4 : 2;
            return;
        }
    }
}

/* "Some direction moves something" without trying all four: a move exists if
 * there is an empty cell to slide into, or an equal pair side by side to
 * merge. Nothing else can change a board, so the two questions are one. */
static bool g2048_can_move(const g2048 *g)
{
    int i;

    for (i = 0; i < G2048_N; i++) {
        if (g->board[i] == 0) {
            return true;
        }
        if (i % G2048_W + 1 < G2048_W && g->board[i] == g->board[i + 1]) {
            return true;
        }
        if (i + G2048_W < G2048_N && g->board[i] == g->board[i + G2048_W]) {
            return true;
        }
    }
    return false;
}

static int32_t g2048_max(const g2048 *g)
{
    int32_t best = 0;
    int     i;

    for (i = 0; i < G2048_N; i++) {
        if (g->board[i] > best) {
            best = g->board[i];
        }
    }
    return best;
}

/* The board as four rows of four cells, each right-aligned in five columns and
 * '.' where a cell is empty, so a transcript's columns line up the way a
 * board's do. A tile of 131072 is six digits and overflows its column rather
 * than being cut: a picture that lied about a tile would be worse than a ragged
 * row, and the count above is taken at that width. */
static void g2048_picture(g2048_pen *w, const g2048 *g)
{
    int r, c, i;

    for (r = 0; r < G2048_W; r++) {
        g2048_put(w, (r > 0) ? "\n" : "");
        for (c = 0; c < G2048_W; c++) {
            int32_t v = g->board[r * G2048_W + c];

            for (i = (v == 0) ? 1 : g2048_wide(v); i < 5; i++) {
                g2048_put(w, " ");
            }
            if (v == 0) {
                g2048_put(w, ".");
            } else {
                g2048_num(w, v);
            }
        }
    }
}

/* The whole decision as text, so a language client reads one field and answers:
 * what the game is, the board VERBATIM, where the score stands, and how to
 * reply. The picture is repeated rather than referred to — "the board is in the
 * `board` field" would hand the per-env rendering back to the consumer, which
 * is the job this field exists to take away.
 *
 * Once no direction moves anything the last two lines become one that states
 * the outcome: a prompt that keeps asking for a push nobody may make is the one
 * thing this field could get actively wrong. */
static void g2048_write(g2048 *g)
{
    g2048_pen p = G2048_PEN(g->text);

    g2048_put(&p, "2048 on a 4x4 board, '.' empty. Equal neighbours merge once each "
                  "per move, and a merge scores the tile it makes.\n");
    g2048_picture(&p, g);
    g2048_put(&p, g->over ? "\nThe game is over: no direction moves anything. Score "
                          : "\nScore ");
    g2048_num(&p, g->score);
    g2048_put(&p, ", best tile ");
    g2048_num(&p, g2048_max(g));
    g2048_put(&p, ".");
    if (!g->over) {
        g2048_put(&p, " A direction that shifts nothing is legal and does nothing."
                      "\nReply with one digit: 0 up, 1 right, 2 down, 3 left.");
    }
}

/* `input_text` goes first, where the task servers put theirs, so a reader
 * comparing the arcade's schemas sees one shape. */
static void g2048_observe(g2048 *g, oe_obs *out)
{
    oe_json *board;
    int      i;

    g2048_write(g);
    oe_obj_set_str(out->fields, "input_text", g->text);
    board = oe_obj_set_arr(out->fields, "board");
    for (i = 0; i < G2048_N; i++) {
        oe_arr_add_int(board, g->board[i]);
    }
    oe_obj_set_int(out->fields, "score", g->score);
    oe_obj_set_int(out->fields, "max_tile", g2048_max(g));
    oe_obj_set_bool(out->fields, "moved", g->moved);
}

static void g2048_begin(g2048 *g, int64_t seed)
{
    int i;

    for (i = 0; i < G2048_N; i++) {
        g->board[i] = 0;
    }
    g->rng   = (uint64_t) seed;
    g->score = 0;
    g->steps = 0;
    g->moved = false;
    g->over  = false;
    g2048_spawn(g);
    g2048_spawn(g);
}

/* A step that arrives before any reset gets a real opening board rather than
 * sixteen zeros, and it is the seed-0 board, so even that path replays. */
static oe_err g2048_init(void *self)
{
    g2048_begin((g2048 *) self, 0);
    return OE_OK;
}

static oe_err g2048_reset(void *self, const oe_json *params, oe_obs *out)
{
    g2048 *g = (g2048 *) self;

    g2048_begin(g, oe_obj_get_int(params, "seed", 0));
    g2048_observe(g, out);
    return OE_OK;
}

static oe_err g2048_step(void *self, const oe_json *action, oe_obs *out)
{
    g2048  *g   = (g2048 *) self;
    int64_t dir = oe_obj_get_int(action, "dir", -1);
    int64_t before;
    int     line;
    bool    moved = false;

    if (dir < 0 || dir > 3) {
        return OE_EENV; /* EXECUTION_ERROR, with the sentence in G2048 below */
    }
    if (g->over) {
        /* The terminal board, unchanged, with a null reward. A trainer that
         * forgets to reset therefore draws a flat line rather than a haunted
         * one. */
        g2048_observe(g, out);
        out->done = true;
        return OE_OK;
    }

    g->steps++;
    before = g->score;
    for (line = 0; line < G2048_W; line++) {
        /* Written as a statement and not as `moved = slide(...) || moved`:
         * `||` would stop sliding the moment one line had moved. */
        if (g2048_slide(g, (int) dir, line)) {
            moved = true;
        }
    }
    /* A direction that shifts nothing is a legal move that does nothing: no
     * spawn, no reward, `moved` false. It is how a learner discovers a wall,
     * and it must not be an error — a full column is not a bad action. */
    if (moved) {
        g2048_spawn(g);
    }
    g->moved = moved;
    g->over  = !g2048_can_move(g);

    g2048_observe(g, out);
    out->reward = OE_REWARD_INT(g->score - before);
    out->done   = g->over;
    return OE_OK;
}

static oe_err g2048_state(void *self, oe_json *out)
{
    g2048 *g = (g2048 *) self;

    oe_obj_set_null(out, "episode_id");
    oe_obj_set_int(out, "step_count", g->steps);
    oe_obj_set_int(out, "score", g->score);
    return OE_OK;
}

/* `last_error` is a constant because the table is const and this environment
 * has exactly one thing to refuse. A per-session sentence would need writable
 * file-scope memory shared by every session, which is a worse trade than a
 * message that never varies. */
static const oe_env G2048 = {
    .name = "Game2048Environment",
    .description
    = "2048 on a 4x4 board. One required action, `dir`: 0 up, 1 right, 2 down, "
      "3 left. Tiles slide, equal neighbours merge once each per move, and the "
      "merged value is the reward for that step. A direction that shifts nothing "
      "is legal and pays 0 with `moved` false. A 2 (nine times in ten) or a 4 "
      "spawns on an empty cell after every move that shifted something, two at "
      "reset. The episode ends when no direction moves anything. `reset` takes "
      "{\"seed\": N} and the whole game replays from it.",
    .task_env_name = "g2048",

    .action_fields      = G2048_ACTION,
    .observation_fields = G2048_OBS,

    .state_size = sizeof(g2048),
    .init       = g2048_init,
    .reset      = g2048_reset,
    .step       = g2048_step,
    .state      = g2048_state,

    .last_error = "dir must be 0 (up), 1 (right), 2 (down) or 3 (left)"
};

int main(int argc, char **argv)
{
    return oe_main(argc, argv, &G2048);
}
