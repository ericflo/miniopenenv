/* ARCADE — built ON the OpenEnv protocol, not part of the teaching core.
 * envs/ is the other side of this boundary: corpus-coupled oracles that may
 * not change, because tests diff their bytes against recordings. Delete this
 * directory and no corpus case, oracle verdict or generated ledger in this
 * repository changes: the one oracle that names a file here skips without it.
 * These are ordinary downstream environments, written with the same public
 * API any stranger gets: <openenv/openenv.h>, oe_main, and nothing else. */

/* kuhn.c — three cards, two chips, and the smallest poker worth the name.
 * Not protocol; see docs/TOUR.md.
 *
 * ONE SESSION PLAYS BOTH SEATS. This file is the dealer and the table and
 * never a player: it deals, it takes each seat's decision in turn, and it
 * pays out. Every observation names the seat that speaks next and carries
 * THAT seat's card and never the other's — private information kept private
 * on a public wire, which is most of what makes a poker a poker. Both cards
 * arrive together in `deal`, once the hand is over and nobody can use them.
 *
 * kuhn_settle is the file: the five ways a hand ends and the chips each moves.
 * Kuhn's equilibrium is famous enough that a sign error there would be a lie
 * about a known quantity, so the arithmetic is written out in full.
 *
 *     build/rel/bin/kuhn --port 8810 &
 *     oe_probe http://127.0.0.1:8810 --episode --action '{"bet":1}' --past-done
 */

#include <openenv/openenv.h>

#include <stdint.h>
#include <string.h>

/* Three cards, six deals. J Q K, one to each seat and one left face down, and
 * both seats ante before a word is said: the pot opens at two, and the whole
 * game is what happens to the third chip. */
#define KUHN_CARDS 3
#define KUHN_DEALS 6 /* the ordered pairs of distinct cards: 3 x 2 */
#define KUHN_ANTE  1
#define KUHN_MOVES 3 /* pbp and pbb are the longest hands there are */

/* 1 J, 2 Q, 3 K, both facts in the schema: `card` is an integer a learner
 * indexes with, `deal` a line a human reads. kuhn_init makes `- 1` safe. */
static const char KUHN_RANKS[] = "JQK";

/* The same three cards spelled out, for the one field a language client reads.
 * Same index, same `- 1`, so a card cannot be named one thing as a letter and
 * another as a word. */
static const char *const KUHN_NAMES[KUHN_CARDS] = { "jack", "queen", "king" };

/* The longest `input_text` this file can write, counted rather than guessed.
 * The opening line is 133 bytes. The situation line is 58 of prose — a seat
 * digit, the longest card name and a pot digit are inside that — plus the
 * betting so far and a stop. A THIRD DECISION ALWAYS ENDS THE HAND, so the
 * live path sees at most two of them, `pass, bet`, 9: line two is 68 live and
 * 74 once `pass, bet, pass` is possible. The rules line is 112, the reply line
 * is 45 and the reveal that replaces it is 33, so the live form is the long
 * one: 133 + 1 + 68 + 1 + 112 + 1 + 45 = 361, against 355 terminal. The buffer
 * is 384 and a NUL, and the pen below carries its ceiling anyway. */
#define KUHN_TEXT_MAX 384

/* splitmix64 — the arcade's generator, the same six lines as
 * examples/oe_agent.c, copied rather than shared because no arcade file
 * includes another. One draw per hand: which of the six deals it is, and after
 * that there is nothing left in this game to be random about. */
static uint64_t kuhn_random(uint64_t *s)
{
    uint64_t z = (*s += 0x9E3779B97F4A7C15ULL);

    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

/* One session's hand, zeroed by the server before any callback sees it.
 * `history` is the game tree written down, three characters at most: `over`
 * latches on the decision that ends the hand and kuhn_step returns early
 * afterwards, so a fourth character cannot be appended. */
typedef struct {
    int  card[2];                 /* seat 0's card, then seat 1's         */
    char history[KUHN_MOVES + 1]; /* 'p' passed, 'b' bet a chip           */
    int  moves;                   /* decisions taken; strlen(history)     */
    int  pot;                     /* chips in the middle                  */
    int  payoff;                  /* SEAT 0's chips, once the hand is over */
    bool over;
} kuhn;

/* Deal. The draw is `% KUHN_DEALS`, whose modulo bias on a six-way split of
 * sixty-four random bits is under one part in 2^61 — said once, here, for the
 * file. What the seed buys is only WHICH of the six deals this is; nothing else
 * in this environment is random, which is what makes a hand replayable. */
static void kuhn_deal(kuhn *k, uint64_t seed)
{
    uint64_t i;

    memset(k, 0, sizeof *k);
    i = kuhn_random(&seed) % KUHN_DEALS;

    /* i / 2 names seat 0's card and i % 2 picks one of the two left over,
     * counting up and wrapping past the king, so the six ordered pairs each come
     * up once and neither seat can be holding the other's card. */
    k->card[0] = (int) (i / 2) + 1;
    k->card[1] = k->card[0] + 1 + (int) (i % 2);
    if (k->card[1] > KUHN_CARDS) {
        k->card[1] -= KUHN_CARDS;
    }
    k->pot = 2 * KUHN_ANTE;
}

/* A cursor that carries its own ceiling, copied from arcade/dyna.c rather than
 * shared: `words.h` is the one file an arcade file may include, and a bounded
 * pen is twenty lines. Every byte it writes is chosen in this file — prose we
 * typed, a seat and a pot in digits, and a card name off KUHN_NAMES — so
 * nothing off a socket reaches it. */
typedef struct {
    char *at;
    char *end; /* the last index a NUL may land on */
} kuhn_pen;

static void kuhn_put(kuhn_pen *w, const char *s)
{
    while (*s != '\0' && w->at < w->end) {
        *w->at++ = *s++;
    }
    *w->at = '\0';
}

/* One digit. A seat is 0 or 1 and a pot is 2, 3 or 4; this file prints nothing
 * else numeric. */
static void kuhn_digit(kuhn_pen *w, int v)
{
    char d[2];

    d[0] = (char) ('0' + v);
    d[1] = '\0';
    kuhn_put(w, d);
}

/* THE WHOLE DECISION AS TEXT, AND THE ONE PLACE IN THIS FILE WHERE A PROMPT
 * COULD LEAK A HAND. Kuhn is imperfect information, so this text is written
 * from the two values kuhn_observe is about to publish and from nothing else:
 * `seat` is what `to_act` says, and `shown` is what `deal` says — empty while
 * the hand is live, both cards once it cannot be played on. They are passed in
 * rather than recomputed so that the field and the sentence CANNOT disagree,
 * and `k->card` is indexed by `seat` alone. Read the other seat's card here,
 * or spell `shown` out early, and the prompt hands over the hole card while it
 * is still worth something. arcade/ has no tests by charter, so that invariant
 * is stated here and nowhere else.
 *
 * The reveal is switched on `shown` being non-empty rather than on `over`, so
 * there is no second condition that could come to disagree with the field's.
 *
 * The betting is the `history` field in words: `pb` reads `pass, bet`, and an
 * unopened hand reads `nothing` rather than an empty tail. */
static void kuhn_text(const kuhn *k, int seat, const char *shown, char *out, size_t cap)
{
    kuhn_pen w = { out, out + cap - 1 };
    int      i;

    kuhn_put(&w, "Kuhn poker, three cards: 1 jack, 2 queen, 3 king. One to each "
                 "seat, one face down, a chip anted by both. You play both seats "
                 "in turn.\nYou are seat ");
    kuhn_digit(&w, seat);
    kuhn_put(&w, " and hold the ");
    kuhn_put(&w, KUHN_NAMES[k->card[seat] - 1]);
    kuhn_put(&w, ". Pot ");
    kuhn_digit(&w, k->pot);
    kuhn_put(&w, ". Betting so far: ");
    for (i = 0; i < k->moves; i++) {
        kuhn_put(&w, i > 0 ? ", " : "");
        kuhn_put(&w, k->history[i] == 'b' ? "bet" : "pass");
    }
    kuhn_put(&w, k->moves == 0 ? "nothing.\n" : ".\n");
    kuhn_put(&w, "Facing a bet, 0 folds and 1 calls. Pass-pass or a call goes to "
                 "showdown, and the higher card takes half the pot.\n");
    if (shown[0] == '\0') {
        kuhn_put(&w, "Reply with one digit: 0 pass, 1 bet one chip.");
        return;
    }
    /* Done, so the last line states the outcome instead of asking for a move
     * that no longer exists — and the reveal is `deal`'s own bytes, so the text
     * names both cards on the same step the field does and never a step
     * earlier. */
    kuhn_put(&w, "The hand is over. Both cards: ");
    kuhn_put(&w, shown);
    kuhn_put(&w, ".");
}

/* Every observation this environment emits, written from one place so a live
 * one and a terminal one cannot drift apart.
 *
 * THE SEATS ALTERNATE AND NOBODY EVER SPEAKS TWICE RUNNING, so the count of
 * decisions taken is the whole of the turn order — seat 0 opens, seat 1
 * answers, seat 0 answers a bet made into its check — and `moves % 2` is the
 * seat to act. Indexing `card` with it is the one line in this file that keeps
 * the hole card off the wire: the other seat's card is right there in the
 * struct and is simply never written. Once the hand is over that seat is the
 * one that WOULD have spoken next, and `deal` has shown both cards by then, so
 * there is nothing left for it to give away. */
static void kuhn_observe(const kuhn *k, oe_obs *out)
{
    int  seat = k->moves % 2;
    char deal[3];
    char text[KUHN_TEXT_MAX];
    /* Wordle's `answer` rule, applied to a hole card: empty while it could
     * still be used, both cards the moment the hand cannot be played on. */
    const char *shown;

    deal[0] = KUHN_RANKS[k->card[0] - 1];
    deal[1] = KUHN_RANKS[k->card[1] - 1];
    deal[2] = '\0';
    shown   = k->over ? deal : "";

    kuhn_text(k, seat, shown, text, sizeof text);
    oe_obj_set_str(out->fields, "input_text", text);
    oe_obj_set_int(out->fields, "to_act", seat);
    oe_obj_set_int(out->fields, "card", k->card[seat]);
    oe_obj_set_str(out->fields, "history", k->history);
    oe_obj_set_int(out->fields, "pot", k->pot);
    oe_obj_set_str(out->fields, "deal", shown);
    out->done = k->over;
}

/* WHERE THE CHIPS GO, which is the one thing in this file worth checking twice.
 *
 * A hand ends the moment two decisions in a row settle it, so only the last two
 * matter, and the four pairs are the whole game tree:
 *
 *   pb  a bet made into a check. THE ONE PAIR THAT SETTLES NOTHING: seat 0 is
 *       still owed an answer, and the hand runs to a third decision.
 *   pp  both passed. Two chips in the middle, one anted by each; the higher
 *       card takes them and is one chip up.
 *   bp  a bet and then a pass, which is a fold. The bettor has two chips in and
 *       the folder one, the bettor takes all three, and a fold therefore costs
 *       exactly one chip — cards unseen, every time.
 *   bb  a bet called. Four chips, two from each; the higher card takes them and
 *       is two chips up.
 *
 * So a showdown pays half the pot and a fold pays one, which is exactly the
 * classic Kuhn payoff table: 1 on a fold or a check-through, 2 on a called bet.
 * BOTH CHARACTERS ARE TESTED IN EVERY BRANCH BELOW, which is not
 * belt-and-braces. The first version tested only `last == 'p'` for the fold,
 * reasoning that a pass must have been made into a bet — so pass-pass took the
 * fold branch, and a jack losing to a king was paid +1.
 *
 * `payoff` is always SEAT 0's chips. The game is zero-sum — seat 1's number is
 * this one negated — and a client that plays both seats flips the sign itself
 * rather than being handed two rewards for one pot. */
static void kuhn_settle(kuhn *k)
{
    char prev;
    char last;

    if (k->moves < 2) {
        return;
    }
    prev = k->history[k->moves - 2];
    last = k->history[k->moves - 1];

    if (prev == 'p' && last == 'b') {
        return; /* pb: a bet into a check, and seat 0 still owes an answer */
    }
    if (prev == 'b' && last == 'p') {
        /* Decision number `moves` was made by seat (moves - 1) % 2, and that
         * seat is the one that folded: bp folds seat 1 and seat 0 is a chip up,
         * pbp folds seat 0 and seat 0 is a chip down. */
        k->payoff = ((k->moves - 1) % 2 == 0) ? -1 : 1;
    } else {
        /* pp or bb: a showdown, and half the pot is the winner's own stake. */
        k->payoff = (k->card[0] > k->card[1] ? 1 : -1) * (k->pot / 2);
    }
    k->over = true;
}

/* A session that steps before it resets is dealt hand zero rather than a hand
 * whose two cards are a zeroed struct. `self` arrives zeroed; this deals. */
static oe_err kuhn_init(void *self)
{
    kuhn_deal((kuhn *) self, 0);
    return OE_OK;
}

static oe_err kuhn_reset(void *self, const oe_json *params, oe_obs *out)
{
    kuhn *k = (kuhn *) self;

    /* Absent, null, wrong-typed and too large for an int64 all answer 0, so an
     * unseeded run deals hand zero rather than whatever arrived. POST /reset has
     * already refused a negative seed (MUST 8.A.8); a WebSocket reset is not
     * validated at all (WART-08), and a -1 names a deal as well as any. */
    kuhn_deal(k, (uint64_t) oe_obj_get_int(params, "seed", 0));
    kuhn_observe(k, out);
    return OE_OK;
}

static oe_err kuhn_step(void *self, const oe_json *action, oe_obs *out)
{
    kuhn   *k   = (kuhn *) self;
    int64_t bet = oe_obj_get_int(action, "bet", -1);

    /* The framework checks the type on both transports — `bet` is required, so
     * a bare {} and a 0.5 never reach here, while `1.0`, `true` and `"1"` do,
     * as 1, 1 and 1. What no JSON Schema `type: integer` can say is 0..1, so
     * the range is ours and a well-formed request to bet two chips is an
     * EXECUTION_ERROR carrying `last_error`. The action is judged before the
     * hand is: a finished hand still owes a bad request an answer about the
     * request, not about the hand. */
    if (bet < 0 || bet > 1) {
        return OE_EENV;
    }

    /* Over and staying over (GAP-02: `done` fences nothing on the wire, so a
     * client may keep stepping). The terminal observation comes back byte for
     * byte with a null reward — a trainer bug draws a flat line rather than a
     * haunted one, and the recorded third bet is where you can see it. */
    if (k->over) {
        kuhn_observe(k, out);
        return OE_OK;
    }

    k->history[k->moves++] = bet ? 'b' : 'p';
    k->history[k->moves]   = '\0';
    k->pot                += (int) bet; /* a bet and a call are one chip each */

    kuhn_settle(k);
    kuhn_observe(k, out);
    /* An INT reward, the honest type for a pot counted in chips: the WebSocket
     * carries -2 as `-2`, POST /step coerces it to `-2.0`, and the environment
     * never learns which door asked (WART-03). Zero while the hand runs on. */
    out->reward = OE_REWARD_INT(k->over ? k->payoff : 0);
    return OE_OK;
}

/* `episode_id` is null because this environment does not name its hands: the
 * seed already does, and one of six deals is the whole of a hand's identity.
 * `pot` is the headline number, the one figure that says how far a hand got. */
static oe_err kuhn_state(void *self, oe_json *out)
{
    kuhn *k = (kuhn *) self;

    oe_obj_set_null(out, "episode_id");
    oe_obj_set_int(out, "step_count", k->moves);
    oe_obj_set_int(out, "pot", k->pot);
    return OE_OK;
}

/* `bet` has no default, and that one fact is what publishes it as required. The
 * observation table is for GET /schema alone — kuhn_observe writes the bytes. */
/* clang-format off */
static const oe_field KUHN_ACTION[] = {
    { "bet", OE_F_INT, NULL,
      "0 to pass, 1 to bet one chip. Facing a bet, 0 folds and 1 calls." },
    OE_FIELDS_END
};

static const oe_field KUHN_OBS[] = {
    { "input_text", OE_F_STR, "\"\"",
      "The whole decision as text: the situation, the legal moves, and how to "
      "answer. It carries nothing this observation does not also carry as a field." },
    { "to_act",  OE_F_INT, "0",    "The seat to speak, 0 or 1; seat 0 opens." },
    { "card",    OE_F_INT, "1",
      "The card THAT seat holds: 1 jack, 2 queen, 3 king. Never the other's." },
    { "history", OE_F_STR, "\"\"", "Decisions so far: p passed, b bet a chip." },
    { "pot",     OE_F_INT, "2",
      "Chips in the middle: 2 at the deal, 3 after a bet, 4 after a call."    },
    { "deal",    OE_F_STR, "\"\"",
      "Both cards as letters, seat 0 first, once `done`; empty until then."  },
    OE_FIELDS_END
};
/* clang-format on */

/* `last_error` is borrowed by the framework and must outlive the callback that
 * failed, which a string literal does. There is exactly one bad action in this
 * game, and one sentence that describes it. */
static const oe_env KUHN = {
    .name        = "KuhnPokerEnvironment",
    .description = "Kuhn poker. Three cards (1 jack, 2 queen, 3 king), one dealt to "
                   "each seat and one left face down, with a chip anted by both. Seat "
                   "0 speaks first and the seats alternate; every decision is 0 to "
                   "pass or 1 to bet one chip. A bet that is passed folds the hand and "
                   "the bettor takes one chip, cards unseen; pass-pass and a called "
                   "bet go to showdown, where the higher card takes half the pot: one "
                   "chip after pass-pass, two after a call. ONE SESSION PLAYS BOTH "
                   "SEATS. The observation names the seat to act and carries that "
                   "seat's card and never the other's, until the hand is over and "
                   "`deal` shows both. The reward is seat 0's chips, on the terminal "
                   "step; the game is zero-sum, so seat 1's is that number negated. "
                   "reset {\"seed\": N} picks one of the six deals.",
    .task_env_name = "kuhn",

    .action_fields      = KUHN_ACTION,
    .observation_fields = KUHN_OBS,

    .state_size = sizeof(kuhn),
    .init       = kuhn_init,
    .reset      = kuhn_reset,
    .step       = kuhn_step,
    .state      = kuhn_state,
    .last_error = "bet must be 0 (pass) or 1 (bet one chip)"
};

int main(int argc, char **argv)
{
    return oe_main(argc, argv, &KUHN);
}
