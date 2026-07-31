/* ARCADE — built ON the OpenEnv protocol, not part of the teaching core.
 * envs/ is the other side of this boundary: corpus-coupled oracles that may
 * not change, because tests diff their bytes against recordings. Delete this
 * directory and no corpus case, oracle verdict or generated ledger in this
 * repository changes: the one oracle that names a file here skips without it.
 * These are ordinary downstream environments, written with the same public
 * API any stranger gets: <openenv/openenv.h>, oe_main, and nothing else. */

/* maze.c — the world is the seed. Upstream ships maze_env and grid_world_env;
 * here the maze does not ship at all, it is carved by every reset out of the
 * number the client sent. Not protocol; see docs/TOUR.md.
 *
 * HOW TO READ IT. `maze_carve` is the world: a depth-first backtracker over
 * 7x7 cells with an explicit stack, knocking out the wall between a cell and a
 * seeded unvisited neighbour and backing up when it is boxed in. It leaves a
 * SPANNING TREE of the forty-nine cells, so there is a way from the corner
 * marked A to the corner marked G for every 64-bit seed there is — a theorem
 * about the algorithm, not a hope about the number, and checked anyway.
 *
 * `maze_step` is the rest. A wall does not refuse a move, it absorbs it: the
 * step is spent and you stay put, because bumping is how a thing with no map
 * finds walls.
 *
 *     build/rel/bin/maze --port 8807 &
 *     build/rel/bin/train maze http://127.0.0.1:8807
 */

#include <openenv/openenv.h>

#include <assert.h>
#include <stdint.h>

/* Seven cells across, fifteen characters across: a maze needs a wall between
 * every two neighbouring cells and a border around the lot, 2*7 + 1. Cell
 * (cx, cy) is the character at (2cx+1, 2cy+1) and the wall it shares with a
 * neighbour is the one between them — odd coordinates are cells, even ones
 * are walls, or the holes knocked through them. */
#define MAZE_CELLS 7
#define MAZE_CN    (MAZE_CELLS * MAZE_CELLS)
#define MAZE_W     (2 * MAZE_CELLS + 1)
#define MAZE_N     (MAZE_W * MAZE_W)
#define MAZE_ROW   (MAZE_W + 1)          /* fifteen characters and a newline    */
#define MAZE_CHARS (MAZE_N + MAZE_W - 1) /* the last row carries no newline     */

#define MAZE_START 1            /* (1,1): the top-left cell, every time    */
#define MAZE_GOAL  (MAZE_W - 2) /* (13,13): the bottom-right one           */
#define MAZE_STEPS 250          /* a wanderer's episode is called here     */

/* 0 up, 1 right, 2 down, 3 left. The same four vectors step from cell to cell
 * in the carver and character to character in the walker: one grid, two
 * scales. */
static const int MAZE_DX[4] = { 0, 1, 0, -1 };
static const int MAZE_DY[4] = { -1, 0, 1, 0 };

/* The longest `input_text` this file can write, counted rather than guessed.
 * The opening line is 114 bytes, the picture is 239 — fifteen rows of fifteen
 * and fourteen newlines — the situation line is at most 98 (two digits of
 * column and row, twice, and three of step number), and the reply line is 52:
 * 114 + 1 + 239 + 1 + 98 + 1 + 52 = 506. The terminal form replaces the last
 * two lines with one of at most 56, for 411, so the live form is the long one.
 * The buffer is 576 and a NUL, and the pen below carries its ceiling anyway. */
#define MAZE_TEXT_MAX 576

/* clang-format off */
static const oe_field MAZE_ACTION[] = {
    { "move", OE_F_INT, NULL, "0 up, 1 right, 2 down, 3 left. Required." },
    OE_FIELDS_END
};

static const oe_field MAZE_OBS[] = {
    { "input_text", OE_F_STR, "\"\"",
      "The whole decision as text: the situation, the legal moves, and how to "
      "answer. It carries nothing this observation does not also carry as a field." },
    { "grid",   OE_F_STR, "\"\"", "the maze as fifteen newline-joined rows" },
    { "x",      OE_F_INT, "1",    "your column, 0 at the left" },
    { "y",      OE_F_INT, "1",    "your row, 0 at the top" },
    { "goal_x", OE_F_INT, "13",   "the goal's column; the corner never moves" },
    { "goal_y", OE_F_INT, "13",   "the goal's row" },
    OE_FIELDS_END
};
/* clang-format on */

/* `grid` holds '#' and '.': 'A' and 'G' are drawn at render time, so a walker
 * cannot scribble on the world it walks through. */
typedef struct {
    uint64_t rng;
    char     grid[MAZE_N];
    int      x;
    int      y;
    int64_t  steps;
    bool     over;
} maze;

/* splitmix64, the same six lines as examples/oe_agent.c, copied rather than
 * shared because no arcade file includes another. Draws are bounded with `%`,
 * which biases the low residues at n <= 49 by under one part in 2^58: a maze
 * carved with a perfectly uniform coin looks exactly like this one. */
static uint64_t maze_rand(uint64_t *s)
{
    uint64_t z = (*s += 0x9E3779B97F4A7C15ULL);

    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

static bool maze_floor(const maze *m, int x, int y)
{
    if (x < 0 || x >= MAZE_W || y < 0 || y >= MAZE_W) {
        return false;
    }
    return m->grid[y * MAZE_W + x] != '#';
}

/* Is the goal walkable from the start, in the characters the client will be
 * shown? A flood fill asks a stronger question than "did the carver visit all
 * forty-nine cells": it also catches a wall knocked through at the wrong
 * coordinate. Nothing is pushed twice, so the stack cannot overflow. */
static bool maze_walkable(const maze *m)
{
    uint8_t seen[MAZE_N];
    int     stack[MAZE_N];
    int     top = 0, i;

    for (i = 0; i < MAZE_N; i++) {
        seen[i] = 0;
    }
    seen[MAZE_START * MAZE_W + MAZE_START] = 1;
    stack[top++]                           = MAZE_START * MAZE_W + MAZE_START;

    while (top > 0) {
        int here = stack[--top], d;

        if (here == MAZE_GOAL * MAZE_W + MAZE_GOAL) {
            return true;
        }
        for (d = 0; d < 4; d++) {
            int nx = here % MAZE_W + MAZE_DX[d];
            int ny = here / MAZE_W + MAZE_DY[d];

            if (maze_floor(m, nx, ny) && seen[ny * MAZE_W + nx] == 0) {
                seen[ny * MAZE_W + nx] = 1;
                stack[top++]           = ny * MAZE_W + nx;
            }
        }
    }
    return false;
}

/* THE CARVER. Start from a cell the seed picks, walk to a seeded unvisited
 * neighbour knocking the wall between them through, and when a cell has no
 * unvisited neighbour left, back up the stack and carry on from there. It
 * stops when the stack empties, which is when every cell has been reached.
 *
 * THE GUARANTEE, AND WHY IT IS CHECKED RATHER THAN HOPED FOR. A walk that only
 * ever steps into an UNVISITED cell knocks out exactly one wall per cell it
 * reaches, joining two components into one each time: forty-nine cells,
 * forty-eight walls gone, no cycles. That is a spanning tree, so every cell is
 * reachable from every other by exactly one corridor and start-to-goal is
 * walkable for EVERY seed — a property of the algorithm and not of the number,
 * which is the difference between a procedural maze and a slot machine wearing
 * one. The asserts below can only fire for a carver with a bug in it, and that
 * is what they are for: re-rolling until a way out turned up would be hoping. */
static void maze_carve(maze *m, uint64_t seed)
{
    uint8_t visited[MAZE_CN];
    uint8_t stack[MAZE_CN];
    int     open[4];
    int     top     = 0;
    int     reached = 1;
    bool    walkable;
    int     i, cur;

    for (i = 0; i < MAZE_N; i++) {
        m->grid[i] = '#';
    }
    for (i = 0; i < MAZE_CN; i++) {
        visited[i] = 0;
    }

    m->rng       = seed;
    cur          = (int) (maze_rand(&m->rng) % (uint64_t) MAZE_CN);
    visited[cur] = 1;
    stack[0]     = (uint8_t) cur;
    m->grid[(2 * (cur / MAZE_CELLS) + 1) * MAZE_W + 2 * (cur % MAZE_CELLS) + 1] = '.';

    while (top >= 0) {
        int cx = stack[top] % MAZE_CELLS;
        int cy = stack[top] / MAZE_CELLS;
        int n  = 0;
        int d, nx, ny;

        for (d = 0; d < 4; d++) {
            nx = cx + MAZE_DX[d];
            ny = cy + MAZE_DY[d];
            if (nx >= 0 && nx < MAZE_CELLS && ny >= 0 && ny < MAZE_CELLS
                && visited[ny * MAZE_CELLS + nx] == 0) {
                open[n++] = d;
            }
        }
        if (n == 0) {
            top--; /* boxed in: back up. An explicit stack, so no recursion */
            continue;
        }

        d  = open[(int) (maze_rand(&m->rng) % (uint64_t) n)];
        nx = cx + MAZE_DX[d];
        ny = cy + MAZE_DY[d];
        /* Two characters go from wall to floor: the one BETWEEN the cells and
         * the cell arrived in. Nothing else does, which is why the border
         * survives every carve. */
        m->grid[(2 * cy + 1 + MAZE_DY[d]) * MAZE_W + 2 * cx + 1 + MAZE_DX[d]] = '.';
        m->grid[(2 * ny + 1) * MAZE_W + 2 * nx + 1]                           = '.';

        visited[ny * MAZE_CELLS + nx] = 1;
        stack[++top]                  = (uint8_t) (ny * MAZE_CELLS + nx);
        reached++;
    }

    walkable = maze_walkable(m);
    assert(reached == MAZE_CN); /* a spanning tree of all forty-nine cells */
    assert(walkable);           /* and the picture of it really is walkable */
    (void) reached;             /* both stay used if a build defines NDEBUG */
    (void) walkable;
}

static void maze_begin(maze *m, int64_t seed)
{
    maze_carve(m, (uint64_t) seed);
    m->x     = MAZE_START;
    m->y     = MAZE_START;
    m->steps = 0;
    m->over  = false;
}

/* The picture. The goal is drawn before the walker, so the last frame of a won
 * episode shows 'A' standing where 'G' was; `goal_x` still says where. */
static void maze_render(const maze *m, char *out)
{
    int i;

    for (i = 0; i < MAZE_N; i++) {
        out[i / MAZE_W * MAZE_ROW + i % MAZE_W] = m->grid[i];
    }
    for (i = 1; i < MAZE_W; i++) {
        out[i * MAZE_ROW - 1] = '\n';
    }
    out[MAZE_GOAL * MAZE_ROW + MAZE_GOAL] = 'G';
    out[m->y * MAZE_ROW + m->x]           = 'A';
    out[MAZE_CHARS]                       = '\0';
}

/* A cursor that carries its own ceiling, copied from arcade/dyna.c rather than
 * shared: `words.h` is the one file an arcade file may include, and a bounded
 * pen is twenty lines. Every byte it writes is chosen in this file — prose we
 * typed, digits we made, and a picture drawn from '#' and '.' — so nothing off
 * a socket reaches it. */
typedef struct {
    char *at;
    char *end; /* the last index a NUL may land on */
} maze_pen;

static void maze_put(maze_pen *w, const char *s)
{
    while (*s != '\0' && w->at < w->end) {
        *w->at++ = *s++;
    }
    *w->at = '\0';
}

/* 0..999. A coordinate stops at 14 and the step cap at 250, so three digits is
 * every number this file prints. */
static void maze_num(maze_pen *w, int v)
{
    char d[4];
    int  n = 0;

    if (v >= 100) {
        d[n++] = (char) ('0' + v / 100);
    }
    if (v >= 10) {
        d[n++] = (char) ('0' + v / 10 % 10);
    }
    d[n++] = (char) ('0' + v % 10);
    d[n]   = '\0';
    maze_put(w, d);
}

/* The whole decision as text, for a client that reads English and not a schema.
 * The picture goes in VERBATIM, the same bytes `grid` publishes, because a
 * summary would be the per-environment renderer this field exists to delete.
 * The step cap is printed from MAZE_STEPS rather than typed, so the sentence
 * cannot outlive the number it describes. */
static void maze_text(const maze *m, const char *grid, char *out, size_t cap)
{
    maze_pen w = { out, out + cap - 1 };

    maze_put(&w, "A 15x15 maze. '#' wall, '.' floor, 'A' you, 'G' the goal. A "
                 "wall absorbs the move: the step is spent and you stay.\n");
    maze_put(&w, grid);
    maze_put(&w, "\n");
    if (m->over) {
        /* Done, so the last line states the outcome instead of asking for a
         * move that no longer exists. An episode ends at the goal or on the
         * cap and on nothing else, so the two branches are exhaustive. */
        if (m->x == MAZE_GOAL && m->y == MAZE_GOAL) {
            maze_put(&w, "Reached the goal in ");
            maze_num(&w, (int) m->steps);
            maze_put(&w, " steps.");
        } else {
            maze_put(&w, "The maze is over. The goal was not reached in ");
            maze_num(&w, MAZE_STEPS);
            maze_put(&w, " steps.");
        }
        return;
    }
    maze_put(&w, "You are at column ");
    maze_num(&w, m->x);
    maze_put(&w, ", row ");
    maze_num(&w, m->y);
    maze_put(&w, "; row 0 is the top. The goal is at column ");
    maze_num(&w, MAZE_GOAL);
    maze_put(&w, ", row ");
    maze_num(&w, MAZE_GOAL);
    maze_put(&w, ". Step ");
    maze_num(&w, (int) m->steps + 1);
    maze_put(&w, " of ");
    maze_num(&w, MAZE_STEPS);
    maze_put(&w, ".\nReply with one digit: 0 up, 1 right, 2 down, 3 left.");
}

static void maze_observe(const maze *m, oe_obs *out)
{
    char grid[MAZE_CHARS + 1];
    char text[MAZE_TEXT_MAX];

    maze_render(m, grid);
    maze_text(m, grid, text, sizeof text);
    oe_obj_set_str(out->fields, "input_text", text);
    oe_obj_set_str(out->fields, "grid", grid);
    oe_obj_set_int(out->fields, "x", m->x);
    oe_obj_set_int(out->fields, "y", m->y);
    oe_obj_set_int(out->fields, "goal_x", MAZE_GOAL);
    oe_obj_set_int(out->fields, "goal_y", MAZE_GOAL);
}

/* A step before any reset gets the seed-0 maze, which replays like the rest. */
static oe_err maze_init(void *self)
{
    maze_begin((maze *) self, 0);
    return OE_OK;
}

static oe_err maze_reset(void *self, const oe_json *params, oe_obs *out)
{
    maze *m = (maze *) self;

    /* THIS IS THE WHOLE ENVIRONMENT: one integer in, one world out. Absent,
     * null and wrong-typed all mean 0. POST /reset has already refused a
     * negative seed (MUST 8.A.8) and the WebSocket refuses nothing (WART-08),
     * so a -1 carves a maze of its own, walkable like every other. */
    maze_begin(m, oe_obj_get_int(params, "seed", 0));
    maze_observe(m, out);
    return OE_OK;
}

static oe_err maze_step(void *self, const oe_json *action, oe_obs *out)
{
    maze   *m    = (maze *) self;
    int64_t move = oe_obj_get_int(action, "move", -1);

    /* Out of range is the only bad `move`: walking into a wall is legal, and
     * costs a step. */
    if (move < 0 || move > 3) {
        return OE_EENV;
    }
    if (m->over) {
        /* Terminal observation unchanged, reward null, done true, so a trainer
         * that forgets to reset draws a flat line and not a haunted one. */
        maze_observe(m, out);
        out->done = true;
        return OE_OK;
    }

    m->steps++;

    /* A WALL ABSORBS THE MOVE: the step is spent, the -0.01 is paid, and the
     * walker is exactly where it was. The bounds half of `maze_floor` cannot
     * fire from here, because the border is never carved, and it stays anyway:
     * a bounds check resting on a proof two functions away is not one. */
    if (maze_floor(m, m->x + MAZE_DX[move], m->y + MAZE_DY[move])) {
        m->x += MAZE_DX[move];
        m->y += MAZE_DY[move];
    }

    /* Sparse on purpose: every step but the last is worth the same small
     * negative number, so nothing in the reward hints at where the goal is. */
    if (m->x == MAZE_GOAL && m->y == MAZE_GOAL) {
        m->over     = true;
        out->reward = OE_REWARD_REAL(1.0);
    } else {
        m->over     = (m->steps >= MAZE_STEPS);
        out->reward = OE_REWARD_REAL(-0.01);
    }

    maze_observe(m, out);
    out->done = m->over;
    return OE_OK;
}

static oe_err maze_state(void *self, oe_json *out)
{
    maze *m  = (maze *) self;
    int   dx = (m->x > MAZE_GOAL) ? m->x - MAZE_GOAL : MAZE_GOAL - m->x;
    int   dy = (m->y > MAZE_GOAL) ? m->y - MAZE_GOAL : MAZE_GOAL - m->y;

    oe_obj_set_null(out, "episode_id");
    oe_obj_set_int(out, "step_count", m->steps);
    /* As the crow flies, which the crow cannot: there are walls. */
    oe_obj_set_int(out, "manhattan", dx + dy);
    return OE_OK;
}

static const oe_env MAZE = {
    .name = "MazeEnvironment",
    .description
    = "A 15x15 maze, carved fresh by every reset out of the seed you send: '#' "
      "wall, '.' floor, 'A' you at (1,1), 'G' the goal at (13,13). The carver is "
      "a depth-first backtracker over a 7x7 grid of cells, and it leaves a "
      "spanning tree of the forty-nine, so THERE IS A WAY THROUGH FOR EVERY SEED, "
      "by construction rather than by luck, and exactly one corridor between any "
      "two cells. One action, `move`: 0 up, 1 right, 2 down, 3 left. "
      "Walking into a wall leaves you where you are and still spends the step. "
      "Reward is +1.0 for stepping onto the goal and -0.01 for every other step, "
      "bumps included; an episode ends at the goal or after 250 steps. `reset` "
      "takes {\"seed\": N}; one seed, one maze, every time.",
    .task_env_name = "maze",

    .action_fields      = MAZE_ACTION,
    .observation_fields = MAZE_OBS,

    .state_size = sizeof(maze),
    .init       = maze_init,
    .reset      = maze_reset,
    .step       = maze_step,
    .state      = maze_state,

    .last_error = "move must be 0 (up), 1 (right), 2 (down) or 3 (left)"
};

int main(int argc, char **argv)
{
    return oe_main(argc, argv, &MAZE);
}
