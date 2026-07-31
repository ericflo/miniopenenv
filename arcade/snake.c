/* ARCADE — built ON the OpenEnv protocol, not part of the teaching core.
 * envs/ is the other side of this boundary: corpus-coupled oracles that may
 * not change, because tests diff their bytes against recordings. Delete this
 * directory and no corpus case, oracle verdict or generated ledger in this
 * repository changes: the one oracle that names a file here skips without it.
 * These are ordinary downstream environments, written with the same public
 * API any stranger gets: <openenv/openenv.h>, oe_main, and nothing else. */

/* snake.c — the arcade one: a snake on a 12x12 grid, one turn per step. The
 * upstream reference ships snake_env in Python; this is the C twin. It reads
 * no clock and allocates nothing, so how fast it runs is a fact about the
 * recording and not a sentence in this banner. Not protocol; see docs/TOUR.md.
 *
 * HOW TO READ IT, three ideas in the order they appear. `snake_feed` places
 * food on the k-th empty cell, which is how a growing body stays uniform
 * without a retry loop. `snake_step` is the whole game: turn, look, die or
 * move. And the observation is a picture — `snake_render` draws the board into
 * twelve rows of ASCII, because a learner that can parse three characters can
 * play this, and a human reading a transcript can see what it saw.
 *
 * THE ONE RULE PEOPLE GET WRONG is in `snake_step`: moving onto the cell your
 * own TAIL TIP is leaving is legal, because it leaves in the same step.
 *
 *     build/rel/bin/snake --port 8803 &
 *     build/rel/bin/train snake http://127.0.0.1:8803
 */

#include <openenv/openenv.h>

#include <stdint.h>

/* The board, and the picture of it. A row of the picture is twelve cells plus
 * one newline; the last row has no newline, so the string is one byte shorter
 * than twelve full rows. */
#define SNAKE_W     12
#define SNAKE_N     (SNAKE_W * SNAKE_W)
#define SNAKE_ROW   (SNAKE_W + 1)
#define SNAKE_CHARS (SNAKE_N + SNAKE_W - 1)

#define SNAKE_START  3   /* segments at reset, head included */
#define SNAKE_HUNGER 200 /* steps without food before the episode is called */

/* THE WHOLE DECISION AS TEXT, COUNTED RATHER THAN GUESSED. The rules line is
 * 111 bytes and the picture is SNAKE_CHARS, 155. The situation line is at most
 * 91 — every number on it is two digits or three, and the food's -1 is two like
 * any other — and the reply line is 83. Live is
 * 111 + 1 + 155 + 1 + 91 + 1 + 83 = 443. Terminal drops the last two for one
 * line of at most 82, so 111 + 1 + 155 + 1 + 82 = 350. The buffer is 480 and a
 * NUL, and the pen below carries its ceiling anyway, because a bound you can
 * see beats one you have to prove. */
#define SNAKE_TEXT_MAX 480

/* Heading 0 up, 1 right, 2 down, 3 left — clockwise, so a right turn is +1 and
 * a left turn is +3, which is the whole of the turn arithmetic below. */
static const int SNAKE_DX[4] = { 0, 1, 0, -1 };
static const int SNAKE_DY[4] = { -1, 0, 1, 0 };

/* The same four headings in words. `dir` carries the digit and the text carries
 * the word, because a reader of a prompt should not have to hold the key. */
static const char *const SNAKE_HEADING[4] = { "up", "right", "down", "left" };

/* clang-format off */
static const oe_field SNAKE_ACTION[] = {
    { "turn", OE_F_INT, "1", "0 left, 1 straight, 2 right, relative to the heading" },
    OE_FIELDS_END
};

static const oe_field SNAKE_OBS[] = {
    { "input_text", OE_F_STR, "\"\"",
      "The whole decision as text: the situation, the legal moves, and how to "
      "answer. It carries nothing this observation does not also carry as a field." },
    { "grid",   OE_F_STR, "\"\"", "the board as twelve newline-joined rows" },
    { "head_x", OE_F_INT, "0",    "head column, 0 at the left" },
    { "head_y", OE_F_INT, "0",    "head row, 0 at the top" },
    { "food_x", OE_F_INT, "0",    "food column, -1 when the board is full" },
    { "food_y", OE_F_INT, "0",    "food row, -1 when the board is full" },
    { "dir",    OE_F_INT, "0",    "heading: 0 up, 1 right, 2 down, 3 left" },
    { "length", OE_F_INT, "0",    "segments, head included" },
    { "score",  OE_F_INT, "0",    "food eaten this episode" },
    OE_FIELDS_END
};
/* clang-format on */

/* The body is a RING of packed cells, oldest behind newest, so growing is one
 * increment and moving is two writes — no shifting, whatever the length. `occ`
 * is the same body indexed the other way round, which turns "did I just bite
 * myself" into one array read. The server zeroes this block per session, and
 * `snake_init` lays out a real game over it before any callback can be
 * surprised by a snake of length zero. */
typedef struct {
    uint64_t rng;
    uint8_t  cells[SNAKE_N]; /* ring buffer; cells[head] is the head        */
    uint8_t  occ[SNAKE_N];   /* 1 where a segment sits                      */
    int      head;           /* index into `cells`, not a board cell        */
    int      len;
    int      dir;
    int      food; /* packed cell, -1 only when the board is full */
    int      hunger;
    int64_t  score;
    int64_t  steps;
    bool     over;
    char     text[SNAKE_TEXT_MAX];
} snake;

/* A cursor that carries its own ceiling, COPIED from arcade/dyna.c rather than
 * shared, for the reason splitmix64 below is copied: no arcade file includes
 * another, and twenty lines read in place beat an include. Every byte it writes
 * is chosen in this file — sentences typed here, digits made below, and a
 * picture drawn out of three characters by snake_render — so nothing off a
 * socket reaches it. */
typedef struct {
    char *at;
    char *end;                     /* the last index a NUL may land on */
} snake_pen;

#define SNAKE_PEN(buf) ((snake_pen){ (buf), (buf) + sizeof (buf) - 1 })

static void snake_put(snake_pen *w, const char *s)
{
    while (*s != '\0' && w->at < w->end) {
        *w->at++ = *s++;
    }
    *w->at = '\0';
}

/* -1 through 999 in digits. A column stops at 11, a length at 144 and a score
 * at 141, and the -1 is the food's when a full board leaves nowhere to put it. */
static void snake_num(snake_pen *w, int64_t v)
{
    char d[5];
    int  n = 0;

    if (v < 0) {
        d[n++] = '-';
        v      = -v;
    }
    if (v >= 100) {
        d[n++] = (char) ('0' + v / 100);
    }
    if (v >= 10) {
        d[n++] = (char) ('0' + v / 10 % 10);
    }
    d[n++] = (char) ('0' + v % 10);
    d[n]   = '\0';
    snake_put(w, d);
}

/* splitmix64. Six lines, no library, no state anywhere but the caller's, and
 * every seed including zero is a good one. Draws are bounded with `%`, which
 * biases the low residues — at n <= 144 by under one part in 2^56, which is
 * nothing beside the fact that this is a game and not a lottery. */
static uint64_t snake_rand(uint64_t *s)
{
    uint64_t z = (*s += 0x9E3779B97F4A7C15ULL);

    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

static int snake_cell(int x, int y)
{
    return y * SNAKE_W + x;
}

/* Where a board cell lands in the picture: the newlines shift every row. */
static int snake_at(int cell)
{
    return cell / SNAKE_W * SNAKE_ROW + cell % SNAKE_W;
}

static int snake_dist(int a, int b)
{
    int dx = a % SNAKE_W - b % SNAKE_W;
    int dy = a / SNAKE_W - b / SNAKE_W;

    return (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);
}

/* Uniform over the empty cells, in one pass and with no rejection loop: draw k
 * below the number of empties, then walk to the k-th of them. A full board has
 * nowhere to put food and says so with -1; the caller ends the episode. */
static void snake_feed(snake *s)
{
    int empty = SNAKE_N - s->len;
    int k, i;

    s->food = -1;
    if (empty <= 0) {
        return;
    }
    k = (int) (snake_rand(&s->rng) % (uint64_t) empty);
    for (i = 0; i < SNAKE_N; i++) {
        if (s->occ[i] == 0 && k-- == 0) {
            s->food = i;
            return;
        }
    }
}

/* Three segments in the middle row, head on the centre cell and the other two
 * to its left, heading right — so the first move is never forced into a wall
 * and never into the neck. */
static void snake_begin(snake *s, int64_t seed)
{
    int i;

    for (i = 0; i < SNAKE_N; i++) {
        s->occ[i] = 0;
    }
    s->rng    = (uint64_t) seed;
    s->len    = SNAKE_START;
    s->head   = SNAKE_START - 1;
    s->dir    = 1;
    s->hunger = 0;
    s->score  = 0;
    s->steps  = 0;
    s->over   = false;
    for (i = 0; i < SNAKE_START; i++) {
        int c = snake_cell(SNAKE_W / 2 - (SNAKE_START - 1 - i), SNAKE_W / 2);

        s->cells[i] = (uint8_t) c;
        s->occ[c]   = 1;
    }
    snake_feed(s);
}

static void snake_render(const snake *s, char *out)
{
    int i;

    for (i = 0; i < SNAKE_CHARS; i++) {
        out[i] = '.';
    }
    for (i = 1; i < SNAKE_W; i++) {
        out[i * SNAKE_ROW - 1] = '\n';
    }
    if (s->food >= 0) {
        out[snake_at(s->food)] = '@';
    }
    for (i = 0; i < s->len; i++) {
        int c = s->cells[(s->head - i + SNAKE_N) % SNAKE_N];

        out[snake_at(c)] = (i == 0) ? 'O' : 'o';
    }
    out[SNAKE_CHARS] = '\0';
}

/* The whole decision as text, so a language client reads one field and answers:
 * what the game is, the board VERBATIM, where everything stands, and how to
 * reply. The picture is repeated rather than referred to — "the board is in the
 * `grid` field" would hand the per-env rendering back to the consumer, which is
 * the job this field exists to take away — and it is repeated whole, because a
 * summary is the thing arcade/train.c reads out of `grid` for itself.
 *
 * Once the game is over the last two lines become one that names the ending.
 * The ending is READ BACK OFF THE STATE rather than remembered in a flag: a
 * full board and a starved snake each latch a condition snake_step tests, and
 * the crash path returns before either can move, so the crash is the case left
 * over. */
static void snake_write(snake *s, const char *grid)
{
    snake_pen p    = SNAKE_PEN(s->text);
    int       head = s->cells[s->head];

    snake_put(&p, "Snake, 12x12. 'O' head, 'o' body, '@' food, '.' empty. Eating "
                  "grows you; a wall or your own body ends the game.\n");
    snake_put(&p, grid);
    if (s->over) {
        snake_put(&p, "\nThe game is over: ");
        if (s->len >= SNAKE_N) {
            snake_put(&p, "the board is full");
        } else if (s->hunger >= SNAKE_HUNGER) {
            snake_put(&p, "200 steps without food");
        } else {
            snake_put(&p, "the snake ran into a wall or into itself");
        }
    } else {
        snake_put(&p, "\nHead at column ");
        snake_num(&p, head % SNAKE_W);
        snake_put(&p, ", row ");
        snake_num(&p, head / SNAKE_W);
        snake_put(&p, ", heading ");
        snake_put(&p, SNAKE_HEADING[s->dir]);
        snake_put(&p, ". Food at column ");
        snake_num(&p, (s->food >= 0) ? s->food % SNAKE_W : -1);
        snake_put(&p, ", row ");
        snake_num(&p, (s->food >= 0) ? s->food / SNAKE_W : -1);
    }
    snake_put(&p, ". Length ");
    snake_num(&p, s->len);
    snake_put(&p, ", score ");
    snake_num(&p, s->score);
    snake_put(&p, ".");
    if (!s->over) {
        snake_put(&p, "\nReply with one digit, a turn relative to your heading: "
                      "0 left, 1 straight, 2 right.");
    }
}

/* `input_text` goes first, where the task servers put theirs, so a reader
 * comparing the arcade's schemas sees one shape. The picture is rendered ONCE
 * and handed to both writers, so the board in the text and the board in `grid`
 * cannot be two boards. */
static void snake_observe(snake *s, oe_obs *out)
{
    char grid[SNAKE_CHARS + 1];
    int  head = s->cells[s->head];

    snake_render(s, grid);
    snake_write(s, grid);
    oe_obj_set_str(out->fields, "input_text", s->text);
    oe_obj_set_str(out->fields, "grid", grid);
    oe_obj_set_int(out->fields, "head_x", head % SNAKE_W);
    oe_obj_set_int(out->fields, "head_y", head / SNAKE_W);
    oe_obj_set_int(out->fields, "food_x", (s->food >= 0) ? s->food % SNAKE_W : -1);
    oe_obj_set_int(out->fields, "food_y", (s->food >= 0) ? s->food / SNAKE_W : -1);
    oe_obj_set_int(out->fields, "dir", s->dir);
    oe_obj_set_int(out->fields, "length", s->len);
    oe_obj_set_int(out->fields, "score", s->score);
}

/* A step that arrives before any reset gets a game rather than an empty
 * board, and it is the seed-0 game, so even that path replays. */
static oe_err snake_init(void *self)
{
    snake_begin((snake *) self, 0);
    return OE_OK;
}

static oe_err snake_reset(void *self, const oe_json *params, oe_obs *out)
{
    snake *s = (snake *) self;

    snake_begin(s, oe_obj_get_int(params, "seed", 0));
    snake_observe(s, out);
    return OE_OK;
}

static oe_err snake_step(void *self, const oe_json *action, oe_obs *out)
{
    snake  *s    = (snake *) self;
    int64_t turn = oe_obj_get_int(action, "turn", 1);
    int     head, nx, ny, cell, tail, before;
    bool    ate;

    if (turn < 0 || turn > 2) {
        return OE_EENV; /* EXECUTION_ERROR, with the sentence in SNAKE below */
    }
    if (s->over) {
        /* The terminal observation, unchanged, with a null reward. A trainer
         * that forgets to reset therefore draws a flat line rather than a
         * haunted one. */
        snake_observe(s, out);
        out->done = true;
        return OE_OK;
    }

    s->steps++;
    s->dir = (s->dir + (int) turn + 3) % 4; /* 0 -> -1, 1 -> 0, 2 -> +1 */

    head = s->cells[s->head];
    nx   = head % SNAKE_W + SNAKE_DX[s->dir];
    ny   = head / SNAKE_W + SNAKE_DY[s->dir];
    cell = (nx >= 0 && nx < SNAKE_W && ny >= 0 && ny < SNAKE_W) ? snake_cell(nx, ny) : -1;
    tail = s->cells[(s->head - s->len + 1 + SNAKE_N) % SNAKE_N];

    /* The tail tip is not an obstacle: it vacates during this same step, and
     * the classic chase-your-own-tail loop depends on that being legal. It
     * cannot be the food either — food only ever sits on an empty cell — so
     * the growth case never reaches this test. */
    if (cell < 0 || (s->occ[cell] != 0 && cell != tail)) {
        s->over     = true;
        out->reward = OE_REWARD_REAL(-1.0);
        /* The snake does not move into what killed it. The last picture is the
         * board it was looking at when it chose. */
        snake_observe(s, out);
        out->done = true;
        return OE_OK;
    }

    before = snake_dist(head, s->food);
    ate    = (cell == s->food);
    if (!ate) {
        s->occ[tail] = 0; /* clear before the head claims it: they can be one cell */
    }
    s->head           = (s->head + 1) % SNAKE_N;
    s->cells[s->head] = (uint8_t) cell;
    s->occ[cell]      = 1;

    if (ate) {
        s->len++;
        s->score++;
        s->hunger = 0;
        snake_feed(s);
        out->reward = OE_REWARD_REAL(1.0);
    } else {
        /* One move changes the Manhattan distance by exactly one, so this
         * shaping term is a sign and never a magnitude. It is what turns a
         * reward the learner meets once every twenty steps into one it meets
         * every step. */
        s->hunger++;
        out->reward = OE_REWARD_REAL(snake_dist(cell, s->food) < before ? 0.01 : -0.01);
    }

    s->over = (s->len >= SNAKE_N) || (s->hunger >= SNAKE_HUNGER);
    snake_observe(s, out);
    out->done = s->over;
    return OE_OK;
}

static oe_err snake_state(void *self, oe_json *out)
{
    snake *s = (snake *) self;

    oe_obj_set_null(out, "episode_id");
    oe_obj_set_int(out, "step_count", s->steps);
    oe_obj_set_int(out, "score", s->score);
    return OE_OK;
}

/* `last_error` is a constant because the table is const and this environment
 * has exactly one thing to refuse. A per-session sentence would need writable
 * file-scope memory shared by every session, which is a worse trade than a
 * message that never varies. */
static const oe_env SNAKE = {
    .name = "SnakeEnvironment",
    .description
    = "Snake on a 12x12 grid. One action, `turn`: 0 left, 1 straight, 2 right, "
      "relative to the current heading. The `grid` observation is the board drawn "
      "as twelve newline-joined rows, '.' empty, 'o' body, 'O' head, '@' food. "
      "Eating food scores 1 and grows the body; reward is +1.0 for food, -1.0 for "
      "a wall or your own body, and +/-0.01 otherwise as the Manhattan distance "
      "to the food shrinks or grows. An episode ends on death, on a full board, "
      "or after 200 steps without food. `reset` takes {\"seed\": N} and the whole "
      "game replays from it.",
    .task_env_name = "snake",

    .action_fields      = SNAKE_ACTION,
    .observation_fields = SNAKE_OBS,

    .state_size = sizeof(snake),
    .init       = snake_init,
    .reset      = snake_reset,
    .step       = snake_step,
    .state      = snake_state,

    .last_error = "turn must be 0 (left), 1 (straight) or 2 (right)"
};

int main(int argc, char **argv)
{
    return oe_main(argc, argv, &SNAKE);
}
