/* ARCADE — built ON the OpenEnv protocol, not part of the teaching core.
 * envs/ is the other side of this boundary: corpus-coupled oracles that may
 * not change, because tests diff their bytes against recordings. Delete this
 * directory and no corpus case, oracle verdict or generated ledger in this
 * repository changes: the one oracle that names a file here skips without it.
 * These are ordinary downstream environments, written with the same public
 * API any stranger gets: <openenv/openenv.h>, oe_main, and nothing else. */

/* connect4.c — seven columns, six rows, and the opponent lives in here with
 * the rules. Upstream ships connect4_env; this is the same game in one C file,
 * with its adversary on the SERVER side of the socket, so one step is a whole
 * turn: your disc lands, then the env answers. Not protocol; see docs/TOUR.md.
 *
 * WHAT THIS FILE IS REALLY ABOUT IS ONE FIELD. `legal_actions` is an ORDINARY
 * observation field, invented here because this action space shrinks as columns
 * fill. The wire spec has never heard of it and has no action-mask concept to
 * hang it on: C4_OBS declares it beside `board`, GET /schema publishes the two
 * with nothing to tell them apart, and c4_observe fills it with the call g2048
 * uses for its tiles. Upstream's connect4_env publishes one because its author
 * hit the same problem, not because a standard said to: the protocol carries
 * observations, and what one MEANS belongs to the environment.
 *
 * `c4_four` counts outwards FROM THE CELL JUST PLAYED, the only one that can
 * have made a line, so the diagonals cost two table entries and no code.
 * `c4_reply` is the whole opponent; `c4_step` is one turn of Connect Four.
 *
 *     build/rel/bin/connect4 --port 8809 &
 *     build/rel/bin/train connect4 http://127.0.0.1:8809
 */

#include <openenv/openenv.h>

#include <stdint.h>

/* A rendered row is seven cells plus a newline and the last row has none, so
 * the string is a byte shorter than six full rows. Row 0 is the TOP row. */
#define C4_W     7
#define C4_H     6
#define C4_N     (C4_W * C4_H)
#define C4_ROW   (C4_W + 1)
#define C4_CHARS (C4_N + C4_H - 1)

#define C4_EMPTY 0
#define C4_YOU   1 /* 'X', and you move first every game */
#define C4_ENV   2 /* 'O', the three rules in c4_reply   */

/* The glyph each cell renders as, then the four directions a line can run in —
 * the opposite four are absent because c4_four walks each one both ways. */
static const char C4_GLYPH[3] = { '.', 'X', 'O' };
static const int  C4_DR[4]    = { 0, 1, 1, 1 };
static const int  C4_DC[4]    = { 1, 0, 1, -1 };

/* The longest `input_text` this file can write, counted rather than guessed.
 * The opening line is 142 bytes, the column ruler is 7, the picture is 47 —
 * six rows of seven and five newlines — the situation line is at most 58 (18
 * of prose, a space and a digit for each of seven columns, and the longer of
 * the two clauses about the opponent at 26), and the reply line is 46:
 * 142 + 1 + 7 + 1 + 47 + 1 + 58 + 1 + 46 = 304. The terminal form replaces the
 * last two lines with one of at most 54, for 253, so the live form is the long
 * one. The buffer is 320 and a NUL, and the pen carries its ceiling anyway. */
#define C4_TEXT_MAX 320

/* clang-format off */
static const oe_field C4_ACTION[] = {
    { "col", OE_F_INT, NULL, "the column to drop your disc into, 0 at the left "
                             "through 6. Required. A full column is in range and "
                             "still refused, so read `legal_actions` first." },
    OE_FIELDS_END
};

static const oe_field C4_OBS[] = {
    { "input_text",    OE_F_STR, "\"\"", "The whole decision as text: the situation, "
                                         "the legal moves, and how to answer. It "
                                         "carries nothing this observation does not "
                                         "also carry as a field." },
    { "board",         OE_F_STR, "\"\"", "six newline-joined rows, top row first; "
                                         "'.' empty, 'X' yours, 'O' the env's" },
    { "legal_actions", OE_F_ARR, "[]",   "the columns that are not yet full, "
                                         "ascending. An ordinary field of this "
                                         "environment, not a protocol action mask." },
    { "last_env_col",  OE_F_INT, "-1",   "the column the env dropped its answer "
                                         "into, -1 before it has moved" },
    OE_FIELDS_END
};
/* clang-format on */

/* Forty-two bytes of board, a disc count so the draw test is a comparison and
 * not a scan, and a generator whose only consumer is the opponent's rule 3. */
typedef struct {
    uint64_t rng;
    uint8_t  cells[C4_N]; /* row-major; cells[0] is the top-left cell */
    int      last_env_col;
    int      outcome;     /* +1 your four, -1 its four, 0 a draw or unfinished */
    int      discs;
    int64_t  steps;
    bool     over;
} c4;

/* splitmix64. Six lines, no library, no state anywhere but the caller's, and
 * every seed including zero is a good one. Draws are bounded with `%`, which
 * biases the low residues — at n <= 7 by under one part in 2^61, nothing
 * beside the fact that this is a game and not a lottery. */
static uint64_t c4_rand(uint64_t *s)
{
    uint64_t z = (*s += 0x9E3779B97F4A7C15ULL);

    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

/* Where a disc dropped into `col` comes to rest, or -1 when the column is full
 * — which is also the definition of legal that `legal_actions` publishes. */
static int c4_land(const c4 *g, int col)
{
    int row;

    for (row = C4_H - 1; row >= 0; row--) {
        if (g->cells[row * C4_W + col] == C4_EMPTY) {
            return row;
        }
    }
    return -1;
}

/* Four in a line THROUGH (row, col) — after a drop, the only cell that can have
 * made one, so this is constant work and not a board scan. Each direction is
 * walked backwards then forwards (`s` is -1, then +1), both runs added on. */
static bool c4_four(const c4 *g, int row, int col, int who)
{
    int d;

    for (d = 0; d < 4; d++) {
        int run = 1, s;

        for (s = -1; s <= 1; s += 2) {
            int r = row + s * C4_DR[d], c = col + s * C4_DC[d];

            while (r >= 0 && r < C4_H && c >= 0 && c < C4_W
                   && g->cells[r * C4_W + c] == (uint8_t) who) {
                run++;
                r += s * C4_DR[d];
                c += s * C4_DC[d];
            }
        }
        if (run >= 4) {
            return true;
        }
    }
    return false;
}

/* Drop a disc into `col` and say whether it completed four. `keep` false takes
 * it straight back out, which is how the opponent asks both of its questions —
 * a hypothetical on a forty-two byte board costs two writes. A full or absent
 * column answers false untouched, so either rule's column always has room. */
static bool c4_drop(c4 *g, int col, int who, bool keep)
{
    int  row = (col >= 0 && col < C4_W) ? c4_land(g, col) : -1;
    bool four;

    if (row < 0) {
        return false;
    }
    g->cells[row * C4_W + col] = (uint8_t) who;
    four                       = c4_four(g, row, col, who);
    if (keep) {
        g->discs++;
    } else {
        g->cells[row * C4_W + col] = C4_EMPTY;
    }
    return four;
}

/* THE OPPONENT, ALL OF IT, IN THE ORDER IT THINKS. Win if it can; else block
 * the column you would win in; else drop into a uniformly chosen legal one.
 *
 * IT SETTLES ITS OWN FOUR BEFORE IT LOOKS AT YOURS, AND THAT IS ITS CEILING:
 * shown two threats it answers only one, so a fork beats it — and the env's
 * description says so, because a win rate against a machine that never forks
 * may not be read as one against a strong player. The thinking rules take the
 * LOWEST qualifying column, the tie-break that makes "same seed, same game"
 * true of the two thirds of this opponent the generator never sees. */
static int c4_reply(c4 *g)
{
    int col, legal = 0, k;

    for (col = 0; col < C4_W; col++) {
        if (c4_drop(g, col, C4_ENV, false)) {
            return col;
        }
    }
    for (col = 0; col < C4_W; col++) {
        if (c4_drop(g, col, C4_YOU, false)) {
            return col;
        }
    }
    for (col = 0; col < C4_W; col++) {
        legal += (c4_land(g, col) >= 0) ? 1 : 0;
    }
    if (legal == 0) {
        return -1; /* `% 0` is undefined; "cannot happen" is not a bounds check */
    }
    k = (int) (c4_rand(&g->rng) % (uint64_t) legal);
    for (col = 0; col < C4_W; col++) {
        if (c4_land(g, col) >= 0 && k-- == 0) {
            return col;
        }
    }
    return -1;
}

/* A cursor that carries its own ceiling, copied from arcade/dyna.c rather than
 * shared: `words.h` is the one file an arcade file may include, and a bounded
 * pen is twenty lines. Every byte it writes is chosen in this file — prose we
 * typed, a column digit, and a picture drawn from C4_GLYPH — so nothing off a
 * socket reaches it. */
typedef struct {
    char *at;
    char *end; /* the last index a NUL may land on */
} c4_pen;

static void c4_put(c4_pen *w, const char *s)
{
    while (*s != '\0' && w->at < w->end) {
        *w->at++ = *s++;
    }
    *w->at = '\0';
}

/* One digit. A column is 0 through 6 and this file prints no other number. */
static void c4_digit(c4_pen *w, int v)
{
    char d[2];

    d[0] = (char) ('0' + v);
    d[1] = '\0';
    c4_put(w, d);
}

/* The whole decision as text, for a client that reads English and not a schema.
 * The picture goes in VERBATIM under a ruler of column numbers, so a column can
 * be chosen from the text alone; summarising it would be the per-environment
 * renderer this field exists to delete. The columns with room are the same set
 * `legal_actions` publishes, walked the same way, because a text naming a
 * column the array does not would be the field's second promise broken. */
static void c4_text(const c4 *g, const char *board, char *out, size_t cap)
{
    c4_pen w = { out, out + cap - 1 };
    int    col;

    c4_put(&w, "Connect Four, seven columns by six rows. You are 'X' and move "
               "first; the environment is 'O' and answers inside your step. Four "
               "in a line wins.\n0123456\n");
    c4_put(&w, board);
    c4_put(&w, "\n");
    if (g->over) {
        /* Done, so the last line states the outcome instead of asking for a
         * move that no longer exists — and it replaces the situation line too,
         * because a finished game has no columns worth naming. */
        c4_put(&w, g->outcome > 0   ? "You made four in a line. The game is over."
                   : g->outcome < 0 ? "The environment made four in a line. The "
                                      "game is over."
                                    : "The board is full. The game is a draw.");
        return;
    }
    /* At least one column has room here: a board with none latches `over` in
     * c4_step, so the live text can never print an empty list. */
    c4_put(&w, "Columns with room:");
    for (col = 0; col < C4_W; col++) {
        if (c4_land(g, col) >= 0) {
            c4_put(&w, " ");
            c4_digit(&w, col);
        }
    }
    if (g->last_env_col < 0) {
        c4_put(&w, ". It has not answered yet.");
    } else {
        c4_put(&w, ". It last played column ");
        c4_digit(&w, g->last_env_col);
        c4_put(&w, ".");
    }
    c4_put(&w, "\nReply with one digit, the column to drop into.");
}

static void c4_observe(const c4 *g, oe_obs *out)
{
    char     board[C4_CHARS + 1];
    char     text[C4_TEXT_MAX];
    oe_json *legal;
    int      i;

    for (i = 1; i < C4_H; i++) {
        board[i * C4_ROW - 1] = '\n';
    }
    for (i = 0; i < C4_N; i++) {
        board[i / C4_W * C4_ROW + i % C4_W] = C4_GLYPH[g->cells[i]];
    }
    board[C4_CHARS] = '\0';
    c4_text(g, board, text, sizeof text);
    oe_obj_set_str(out->fields, "input_text", text);
    oe_obj_set_str(out->fields, "board", board);

    /* Nothing about the loop below is special, and that IS the lesson: the
     * array lands in the observation beside `board`, and no protocol message
     * anywhere says these integers mean "legal". This env's schema does. */
    legal = oe_obj_set_arr(out->fields, "legal_actions");
    for (i = 0; i < C4_W; i++) {
        if (c4_land(g, i) >= 0) {
            oe_arr_add_int(legal, i);
        }
    }
    oe_obj_set_int(out->fields, "last_env_col", g->last_env_col);
}

static void c4_begin(c4 *g, int64_t seed)
{
    int i;

    for (i = 0; i < C4_N; i++) {
        g->cells[i] = C4_EMPTY;
    }
    g->rng          = (uint64_t) seed;
    g->last_env_col = -1;
    g->outcome      = 0;
    g->discs        = 0;
    g->steps        = 0;
    g->over         = false;
}

/* A step before any reset plays the seed-0 game, so even that path replays. */
static oe_err c4_init(void *self)
{
    c4_begin((c4 *) self, 0);
    return OE_OK;
}

static oe_err c4_reset(void *self, const oe_json *params, oe_obs *out)
{
    c4 *g = (c4 *) self;

    c4_begin(g, oe_obj_get_int(params, "seed", 0));
    c4_observe(g, out);
    return OE_OK;
}

/* ONE STEP IS ONE FULL TURN. Your disc lands, the board is judged, and only if
 * the game is alive does the env answer, so what comes back is the position you
 * choose from next — with `last_env_col` naming what just happened to you. */
static oe_err c4_step(void *self, const oe_json *action, oe_obs *out)
{
    c4     *g   = (c4 *) self;
    int64_t col = oe_obj_get_int(action, "col", -1);
    int     reply;

    /* Two refusals, one sentence, in this order for a reason. Out of range is a
     * malformed action, judged first, the way cart-pole judges `push`. A FULL
     * COLUMN is the arcade's first STATE-dependent error — in range, spelled
     * right, still not a move — and it comes after the after-done rule, which
     * owes a finished game's every in-range column the terminal board. */
    if (col < 0 || col >= C4_W) {
        return OE_EENV;
    }
    if (g->over) {
        /* The terminal board, unchanged, with a null reward, so a trainer that
         * forgets to reset draws a flat line rather than a haunted one. */
        c4_observe(g, out);
        out->done = true;
        return OE_OK;
    }
    if (c4_land(g, (int) col) < 0) {
        return OE_EENV; /* EXECUTION_ERROR, with the sentence in CONNECT4 below */
    }

    g->steps++;
    g->last_env_col = -1;
    out->reward     = OE_REWARD_INT(0);

    if (c4_drop(g, (int) col, C4_YOU, true)) {
        g->over     = true;
        g->outcome  = 1;
        out->reward = OE_REWARD_INT(1);
    } else if (g->discs >= C4_N) {
        g->over = true; /* your disc filled the board: a draw, and it pays 0 */
    } else {
        /* c4_reply answers -1 only for a full board, which the test above has
         * ruled out; c4_drop range-checks the column regardless, because
         * "cannot happen" is not a bounds check. */
        reply           = c4_reply(g);
        g->last_env_col = reply;
        if (c4_drop(g, reply, C4_ENV, true)) {
            g->over     = true;
            g->outcome  = -1;
            out->reward = OE_REWARD_INT(-1);
        } else if (g->discs >= C4_N) {
            g->over = true;
        }
    }

    c4_observe(g, out);
    out->done = g->over;
    return OE_OK;
}

static oe_err c4_state(void *self, oe_json *out)
{
    c4 *g = (c4 *) self;

    oe_obj_set_null(out, "episode_id");
    oe_obj_set_int(out, "step_count", g->steps);
    oe_obj_set_int(out, "discs", g->discs);
    return OE_OK;
}

/* One `last_error` sentence covers both refusals, because the table is const: a
 * per-session message would need writable file-scope memory shared by every
 * session, a worse trade than one sentence that names both faults. */
static const oe_env CONNECT4 = {
    .name = "Connect4Environment",
    .description
    = "Connect Four, seven columns by six rows. You are 'X' and move first every game, "
      "which is a real edge and belongs to any win rate measured here. Required action "
      "`col`: the column to drop into, 0 at the left through 6. A full column is in "
      "range and still refused as an execution error, which is why the observation "
      "carries `legal_actions` — the columns with room left, an ordinary field of this "
      "environment and not part of the OpenEnv protocol, which has no action mask. "
      "`board` is six newline-joined rows, top first: '.' empty, 'X' yours, 'O' the "
      "environment's. THE OPPONENT MOVES INSIDE YOUR STEP, after your disc lands, and "
      "is three rules in order: complete four of its own; else block the column where "
      "you would complete four next turn; else drop into a uniformly chosen legal "
      "column, taking the lower of any tie. It settles its own four before it looks at "
      "yours, so it can answer only one threat and a fork beats it: that is its "
      "ceiling, stated so no result recorded against it implies a stronger opponent. "
      "Every step pays 0 except the last, which pays +1 for your four, -1 for its "
      "four and 0 for a full board. `reset` takes {\"seed\": N}, which drives the "
      "random rule: same seed, same drops, same game.",
    .task_env_name = "connect4",

    .action_fields      = C4_ACTION,
    .observation_fields = C4_OBS,

    .state_size = sizeof(c4),
    .init       = c4_init,
    .reset      = c4_reset,
    .step       = c4_step,
    .state      = c4_state,

    .last_error = "col must be 0..6 and name a column that is not already full"
};

int main(int argc, char **argv)
{
    return oe_main(argc, argv, &CONNECT4);
}
