/* ARCADE — built ON the OpenEnv protocol, not part of the teaching core.
 * envs/ is the other side of this boundary: corpus-coupled oracles that may
 * not change, because tests diff their bytes against recordings. Delete this
 * directory and no corpus case, oracle verdict or generated ledger in this
 * repository changes: the one oracle that names a file here skips without it.
 * These are ordinary downstream environments, written with the same public
 * API any stranger gets: <openenv/openenv.h>, oe_main, and nothing else. */

/* blackjack.c — Sutton & Barto's Example 5.1, dealt over a socket. Upstream
 * ships a grpo_blackjack example; this is the same hand in one C file, quick
 * enough that forty thousand of them fit in a few seconds of a curve. Not
 * protocol; see docs/TOUR.md.
 *
 * HOW TO READ IT. `bj_take` and `bj_total` are the whole of the ace: a hand
 * keeps its total with every ace counted ONE and lends ten of it back while
 * that still fits under twenty-two, so "usable" is recomputed from the cards
 * and can never go stale. Only one ace is ever usable, because two elevens is
 * twenty-two. `bj_settle` is the dealer, who has no choices at all — hit
 * sixteen, stand on seventeen, soft ones included. The environment holds no
 * policy anywhere: the only decision at this table is the client's, which is
 * what makes the curve the client's too.
 *
 *     build/rel/bin/blackjack --port 8806 &
 *     build/rel/bin/train blackjack http://127.0.0.1:8806
 */

#include <openenv/openenv.h>

#include <stdint.h>

#define BJ_TARGET 21 /* over this and the hand is dead                   */
#define BJ_STAND  17 /* the dealer draws below it and stands on or above */

/* The longest `input_text` this file can write, counted rather than guessed.
 * Line one is 46 bytes of prose, two digits of total, 19 more, two of up card,
 * two, and the longer of the two ace clauses at 31: 102. Line two is 86. The
 * reply line is 45 and the reveal that replaces it is 36, so the live form is
 * the long one: 102 + 1 + 86 + 1 + 45 = 235. The buffer is 256 and a NUL, and
 * the pen below carries its ceiling anyway. */
#define BJ_TEXT_MAX 256

/* clang-format off */
static const oe_field BJ_ACTION[] = {
    { "hit", OE_F_INT, NULL, "1 to take a card, 0 to stand. Required." },
    OE_FIELDS_END
};

static const oe_field BJ_OBS[] = {
    { "input_text", OE_F_STR,  "\"\"",
      "The whole decision as text: the situation, the legal moves, and how to "
      "answer. It carries nothing this observation does not also carry as a field." },
    { "player_sum", OE_F_INT,  "0",     "your total, an ace counted 11 while that fits" },
    { "dealer_up",  OE_F_INT,  "0",     "the dealer's face-up card, 1 (ace) to 10" },
    { "usable_ace", OE_F_BOOL, "false", "true while one of your aces is worth 11" },
    { "dealer_sum", OE_F_INT,  "0",     "0 until the hand ends, then the dealer total" },
    OE_FIELDS_END
};
/* clang-format on */

/* A hand is three small facts and no list of cards. `hard` is the total with
 * every ace counted one, `ace` says whether there is an ace to lend ten back,
 * and `cards` serves one rule: a two-card 21 beats a 21 that took three. */
typedef struct {
    int  hard;
    int  cards;
    bool ace;
} bj_hand;

/* One session's table. `up` is kept by name because the hand above forgets
 * which card was which, and this is the one the player may see. */
typedef struct {
    uint64_t rng; /* the card stream, reseeded by every reset */
    bj_hand  player;
    bj_hand  dealer;
    int      up;
    int64_t  steps;
    bool     over;
} blackjack;

/* splitmix64, the same six lines as examples/oe_agent.c, copied rather than
 * shared because no arcade file includes another. Every seed is a good one. */
static uint64_t bj_random(uint64_t *s)
{
    uint64_t z = (*s += 0x9E3779B97F4A7C15ULL);

    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

/* THE DECK IS INFINITE, the textbook's simplification and the reason this
 * table needs no shoe: every draw is uniform over the thirteen ranks, so the
 * cards already dealt change nothing and there is no counting to be done. Jack,
 * queen, king and ten are one value, which is why a ten arrives four times as
 * often as anything else; an ace arrives as 1 and `bj_take` decides what it is
 * worth. The `% 13` biases the low ranks by under one part in 2^52 — the
 * modulo bias, said once here, and nothing forty thousand hands will notice. */
static int bj_draw(uint64_t *s)
{
    int rank = (int) (bj_random(s) % 13u) + 1;

    return (rank > 10) ? 10 : rank;
}

static void bj_clear(bj_hand *h)
{
    h->hard  = 0;
    h->cards = 0;
    h->ace   = false;
}

static void bj_take(bj_hand *h, int card)
{
    h->hard += card;
    h->cards++;
    if (card == 1) {
        h->ace = true;
    }
}

/* The ace, and the whole reason blackjack is not addition. Eleven while eleven
 * fits, one after that, so the total is the hard count plus a ten borrowed
 * back whenever the loan clears twenty-one. Recomputed on every read, so a soft
 * hand that draws too much stops being soft with no field to update: the same
 * ace that made 18 a moment ago makes 8 now. */
static bool bj_usable(const bj_hand *h)
{
    return h->ace && h->hard + 10 <= BJ_TARGET;
}

static int bj_total(const bj_hand *h)
{
    return bj_usable(h) ? h->hard + 10 : h->hard;
}

/* A natural: twenty-one in the two cards dealt, and the one place where the
 * COUNT of cards settles anything. */
static bool bj_natural(const bj_hand *h)
{
    return h->cards == 2 && bj_total(h) == BJ_TARGET;
}

/* Dealt the way a table deals: one to the player, one face up to the dealer,
 * one to the player, one face down. The round order matters only because it
 * fixes which card the seed puts where, and a recording promises that. */
static void bj_deal(blackjack *b, uint64_t seed)
{
    b->rng = seed;
    bj_clear(&b->player);
    bj_clear(&b->dealer);

    bj_take(&b->player, bj_draw(&b->rng));
    b->up = bj_draw(&b->rng);
    bj_take(&b->dealer, b->up);
    bj_take(&b->player, bj_draw(&b->rng));
    bj_take(&b->dealer, bj_draw(&b->rng)); /* the hole card, face down until done */

    b->steps = 0;
    b->over  = false;
}

/* The dealer plays and the hand is scored, with nothing to decide in here:
 * draw at sixteen or less, stand at seventeen or more, and a SOFT seventeen
 * stands with the rest — the textbook's dealer rather than every casino's, so
 * whatever a curve shows belongs to the player. Returns the player's chips.
 * The player is never busted here: a bust ends the hand where it happens and
 * the dealer never draws for it. */
static int bj_settle(blackjack *b)
{
    int mine;
    int theirs;

    while (bj_total(&b->dealer) < BJ_STAND) {
        bj_take(&b->dealer, bj_draw(&b->rng));
    }
    mine   = bj_total(&b->player);
    theirs = bj_total(&b->dealer);

    if (theirs > BJ_TARGET || mine > theirs) {
        return 1;
    }
    if (mine < theirs) {
        return -1;
    }
    /* Equal totals push, unless exactly one of them is a natural: two cards
     * beat three at the same twenty-one, and two naturals push. */
    if (bj_natural(&b->player) != bj_natural(&b->dealer)) {
        return bj_natural(&b->player) ? 1 : -1;
    }
    return 0;
}

/* A cursor that carries its own ceiling, copied from arcade/dyna.c rather than
 * shared: `words.h` is the one file an arcade file may include, and a bounded
 * pen is twenty lines. Every byte it writes is chosen in this file — prose we
 * typed and digits we made — so nothing off a socket reaches it. */
typedef struct {
    char *at;
    char *end; /* the last index a NUL may land on */
} bj_pen;

static void bj_put(bj_pen *w, const char *s)
{
    while (*s != '\0' && w->at < w->end) {
        *w->at++ = *s++;
    }
    *w->at = '\0';
}

/* 0..99, which covers every number this file prints: an up card is 1 to 10 and
 * a hand that busts on a ten stops at 31. */
static void bj_num(bj_pen *w, int v)
{
    char d[3];
    int  n = 0;

    if (v >= 10) {
        d[n++] = (char) ('0' + v / 10);
    }
    d[n++] = (char) ('0' + v % 10);
    d[n]   = '\0';
    bj_put(w, d);
}

/* The whole decision as text, for a client that reads English and not a schema.
 * `dealer` is the number the `dealer_sum` field publishes and is passed in
 * rather than read off the hand, so the text CANNOT name the hole card a step
 * before the field does: one guard, one value, both readings. arcade/ has no
 * tests by charter, so that invariant is stated here and nowhere else. */
static void bj_text(const blackjack *b, int dealer, char *out, size_t cap)
{
    bj_pen w = { out, out + cap - 1 };

    bj_put(&w, "Blackjack from an infinite deck. Your hand is ");
    bj_num(&w, bj_total(&b->player));
    bj_put(&w, "; the dealer shows ");
    bj_num(&w, b->up);
    bj_put(&w, bj_usable(&b->player) ? ". An ace of yours is counting 11."
                                     : ". You have no ace worth 11.");
    bj_put(&w, "\nOver 21 loses at once. On a stand the dealer draws to 17 and "
               "stands, soft 17 included.\n");
    if (!b->over) {
        bj_put(&w, "Reply with one digit: 0 stand, 1 take a card.");
        return;
    }
    /* Done, so the last line states the outcome instead of asking for a move
     * that no longer exists — the after-done rule hands this observation back
     * for every later step, and a prompt still calling for a decision is the
     * one thing this field could get actively wrong. */
    bj_put(&w, "The hand is over: you ");
    bj_num(&w, bj_total(&b->player));
    bj_put(&w, ", dealer ");
    bj_num(&w, dealer);
    bj_put(&w, ".");
}

static void bj_observe(const blackjack *b, oe_obs *out)
{
    char text[BJ_TEXT_MAX];
    /* The hole card stays down until the hand is over — arcade/wordle.c's
     * `answer` rule, applied to a card. After a bust what is revealed is the
     * two cards it was dealt, because it never drew a third. */
    int  dealer = b->over ? bj_total(&b->dealer) : 0;

    bj_text(b, dealer, text, sizeof text);
    oe_obj_set_str(out->fields, "input_text", text);
    oe_obj_set_int(out->fields, "player_sum", bj_total(&b->player));
    oe_obj_set_int(out->fields, "dealer_up", b->up);
    oe_obj_set_bool(out->fields, "usable_ace", bj_usable(&b->player));
    oe_obj_set_int(out->fields, "dealer_sum", dealer);
}

/* A session that steps before it resets plays the seed-0 hand, rather than a
 * hand of zeroed struct, which is a hand with no cards in it. */
static oe_err bj_init(void *self)
{
    bj_deal((blackjack *) self, 0);
    return OE_OK;
}

static oe_err bj_reset(void *self, const oe_json *params, oe_obs *out)
{
    blackjack *b = (blackjack *) self;

    /* Absent, null and wrong-typed all answer 0. POST /reset has already
     * refused a negative seed (MUST 8.A.8); the WebSocket validates nothing
     * (WART-08), so a -1 arrives intact and names a card stream of its own —
     * well defined and reproducible, which is all this asks of a seed. */
    bj_deal(b, (uint64_t) oe_obj_get_int(params, "seed", 0));
    bj_observe(b, out);
    return OE_OK;
}

static oe_err bj_step(void *self, const oe_json *action, oe_obs *out)
{
    blackjack *b   = (blackjack *) self;
    int64_t    hit = oe_obj_get_int(action, "hit", -1);

    /* The framework has already refused a missing `hit`, a null and a 4.5 on
     * both transports, and coerced `1.0`, `true` and `"1"` to 1. What no JSON
     * Schema type can say is "0 or 1", so that is ours: a well-formed request
     * to do something that is not a blackjack decision earns the
     * EXECUTION_ERROR frame carrying the sentence in BLACKJACK below. */
    if (hit != 0 && hit != 1) {
        return OE_EENV;
    }
    if (b->over) {
        /* The terminal observation, unchanged, reward null, done true, so a
         * trainer that forgot to reset draws a flat line and not a haunted one.
         * Hands are short enough that a three-step probe walks into this,
         * which is why the recording can show it. */
        bj_observe(b, out);
        out->done = true;
        return OE_OK;
    }

    b->steps++;
    if (hit == 1) {
        /* No step cap, and none is needed: every card adds at least one to the
         * hard total, so a player who never stands busts within twenty-one
         * hits and the hand ends itself. */
        bj_take(&b->player, bj_draw(&b->rng));
        if (bj_total(&b->player) > BJ_TARGET) {
            b->over     = true;
            out->reward = OE_REWARD_INT(-1);
        } else {
            out->reward = OE_REWARD_INT(0);
        }
    } else {
        b->over     = true;
        out->reward = OE_REWARD_INT(bj_settle(b));
    }

    bj_observe(b, out);
    out->done = b->over;
    return OE_OK;
}

static oe_err bj_state(void *self, oe_json *out)
{
    blackjack *b = (blackjack *) self;

    oe_obj_set_null(out, "episode_id");
    oe_obj_set_int(out, "step_count", b->steps);
    oe_obj_set_int(out, "player_sum", bj_total(&b->player));
    return OE_OK;
}

static const oe_env BLACKJACK = {
    .name = "BlackjackEnvironment",
    .description
    = "Blackjack from an infinite deck: every card is drawn uniformly from the "
      "thirteen ranks, a face counts ten, and an ace counts eleven while that "
      "does not bust you and one afterwards. One action, `hit`: 1 takes a card, "
      "0 stands. THE DEALER HAS NO CHOICES: on a stand it turns the hole card "
      "up, draws on any total of sixteen or less and stands on seventeen or "
      "more, soft seventeens included. A bust loses at once and the dealer never "
      "draws; otherwise the higher total wins, equal totals push, and a two-card "
      "21 beats a 21 that took three (two of them push). Reward is +1, 0 or -1 "
      "on the terminal step and 0 on a hit that survives. `dealer_sum` reads 0 "
      "until the hand is over. `reset` takes {\"seed\": N} and the whole card "
      "stream, both deals and every later draw, replays from it.",
    .task_env_name = "blackjack",

    .action_fields      = BJ_ACTION,
    .observation_fields = BJ_OBS,

    .state_size = sizeof(blackjack),
    .init       = bj_init,
    .reset      = bj_reset,
    .step       = bj_step,
    .state      = bj_state,

    .last_error = "hit must be 1 (take a card) or 0 (stand)"
};

int main(int argc, char **argv)
{
    return oe_main(argc, argv, &BLACKJACK);
}
