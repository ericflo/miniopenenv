/* ARCADE — built ON the OpenEnv protocol, not part of the teaching core.
 * envs/ is the other side of this boundary: corpus-coupled oracles that may
 * not change, because tests diff their bytes against recordings. Delete this
 * directory and no corpus case, oracle verdict or generated ledger in this
 * repository changes: the one oracle that names a file here skips without it.
 * These are ordinary downstream environments, written with the same public
 * API any stranger gets: <openenv/openenv.h>, oe_main, and nothing else. */

/* wordle.c — five letters in, five colours back. Not protocol; see
 * docs/TOUR.md.
 *
 * THE INTERESTING PART IS wordle_judge, past the tables and the lookup: the
 * two-pass rule that makes "geese" against "xenon" answer one green e and two
 * grey ones, where a single pass hands out yellows for letters the answer does
 * not have. Above it is a binary search and below it is bookkeeping.
 *
 * The action is a STRING, which is why this game is in the set: an agent has to
 * produce a word rather than pick from three. words.h is shared with the
 * trainer deliberately — a player knows the word list — and the answer is the
 * one thing that is not.
 *
 *     build/rel/bin/wordle --port 8805 &
 *     oe_probe http://127.0.0.1:8805 --episode --steps 6 \
 *              --action '{"guess":"geese"}'
 */

#include <openenv/openenv.h>

#include "words.h"

#include <stdint.h>
#include <string.h>

#define WORDLE_LEN      5
#define WORDLE_TRIES    6   /* valid guesses per game            */
#define WORDLE_STEPS    40  /* step calls per game, valid or not */

/* The reward, in hundredths. A green is worth twice a yellow because knowing
 * WHERE a letter goes beats knowing it is in there somewhere; the solve bonus
 * outweighs a whole board of greens, so nothing beats winning; and an off-list
 * word costs something, or an agent learns that shouting is free.
 *
 * AND SOLVING SOONER HAS TO PAY MORE, WHICH THE FIRST VERSION GOT BACKWARDS.
 * Greens and yellows are paid PER GUESS, so a player who took five tries
 * collected five wages and one who took three collected three: the dawdler
 * earned more, and a trainer that learned to dawdle would have been right.
 * WORDLE_SPARE is the fix — every attempt you did NOT need pays.
 *
 * Hundredths summed as integers and divided once, because three greens at 0.10
 * apiece in floating point is 0.30000000000000004 — a true thing to put on a
 * wire and an unreadable one to put in a transcript. 30 over 100.0 is the
 * nearest double to 0.3, and prints as `0.3`. */
#define WORDLE_GREEN    10
#define WORDLE_YELLOW   5
#define WORDLE_SOLVE    100
#define WORDLE_SPARE    50   /* per attempt still unused when it solves */
#define WORDLE_OFFLIST  (-20)
#define WORDLE_HUNDRED  100.0

/* `crane XYGXX` is eleven bytes; six of those, five joining newlines and a NUL
 * is seventy-two. Six is the ceiling because `over` latches the moment the
 * sixth valid guess lands and a later step returns early, so the append below
 * cannot run a seventh time. */
#define WORDLE_HIST_MAX (WORDLE_TRIES * (2 * WORDLE_LEN + 2))

/* THE WHOLE DECISION AS TEXT, COUNTED RATHER THAN GUESSED. The rules sentence
 * is 301 bytes. `history` is at most six `crane XXXXX` lines and five joining
 * newlines, 71 — but the sixth valid guess latches `over`, so the live form
 * never sees more than five lines and four newlines, 59. Live is
 * 301 + 1 + 59 + 1 + 13 + 1 + 49 = 425; terminal is 301 + 1 + 71 + 1 + 40 = 414.
 * The buffer is 448 and a NUL, and the pen carries its ceiling anyway, because
 * a bound you can see beats one you have to prove. */
#define WORDLE_TEXT_MAX 448

/* splitmix64, the arcade's generator, one copy per file rather than a shared
 * header: six lines are cheaper to read than an include, every seed including
 * zero is a good one, and nothing here wants a cryptographic stream. This
 * environment draws once — the answer is the whole of its randomness. */
typedef struct {
    uint64_t s;
} rng;

static uint64_t rng_next(rng *r)
{
    uint64_t z = (r->s += 0x9E3779B97F4A7C15ULL);

    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

/* One session, zeroed by the server before any callback sees it — so a game
 * that has never been reset already reads as no guesses, no history, no
 * feedback, and answer index 0, the first word in the list. A `step` before a
 * `reset` is legal (GAP-01) and that is the game it plays. */
typedef struct {
    int    answer;                     /* index into ARCADE_WORDS          */
    int    guesses;                    /* valid guesses used               */
    int    steps;                      /* step calls, valid or not         */
    bool   valid;                      /* was the last guess a word        */
    bool   solved;
    bool   over;                       /* our word for the wire's `done`   */
    char   feedback[WORDLE_LEN + 1];
    char   history[WORDLE_HIST_MAX];
    size_t history_n;
    char   text[WORDLE_TEXT_MAX];
} wordle;

/* A cursor that carries its own ceiling, COPIED from arcade/dyna.c rather than
 * shared: `words.h` is still the one file an arcade file may include, and one
 * caller does not buy a second exception. Its bytes are sentences typed here,
 * rows of ARCADE_WORDS and colours out of wordle_judge — never the request,
 * which is the argument wordle_remember makes about the history it appends. */
typedef struct {
    char *at;
    char *end;                     /* the last index a NUL may land on */
} wordle_pen;

#define WORDLE_PEN(buf) ((wordle_pen){ (buf), (buf) + sizeof (buf) - 1 })

static void wordle_put(wordle_pen *w, const char *s)
{
    while (*s != '\0' && w->at < w->end) {
        *w->at++ = *s++;
    }
    *w->at = '\0';
}

/* One digit is the whole numeric range the text prints: a guess number and a
 * guess count both live in 1..6, because the sixth valid guess latches `over`. */
static void wordle_digit(wordle_pen *w, int v)
{
    char d[2];

    d[0] = (char) ('0' + v);
    d[1] = '\0';
    wordle_put(w, d);
}

/* clang-format off */
static const oe_field WORDLE_ACTION[] = {
    { "guess", OE_F_STR, NULL,
      "A five-letter word from the shared list, lowercased before judging. An "
      "off-list word is scored and costs no attempt." },
    OE_FIELDS_END
};

static const oe_field WORDLE_OBS[] = {
    { "input_text", OE_F_STR, "\"\"",
      "The whole decision as text: the situation, the legal moves, and how to "
      "answer. It carries nothing this observation does not also carry as a "
      "field." },
    { "feedback", OE_F_STR,  "\"\"",
      "Five of G (right place), Y (wrong place), X (absent). Empty after a "
      "reset or an off-list guess." },
    { "valid",    OE_F_BOOL, "false", "Whether the last guess was in the list." },
    { "guesses",  OE_F_INT,  "0",     "Valid guesses used, of six." },
    { "history",  OE_F_STR,  "\"\"",
      "One `crane XYGXX` line per valid guess, newline-joined." },
    { "solved",   OE_F_BOOL, "false", "Whether the answer has been guessed." },
    { "answer",   OE_F_STR,  "\"\"",
      "The answer, once `done` is true. Empty while the game is live." },
    OE_FIELDS_END
};
/* clang-format on */

/* Five bytes of [a-z] and nothing else. The scan stops at the first byte that
 * is not a letter, and a NUL is not a letter, so a short string ends it instead
 * of running off the end; the trailing test refuses a long one. oe_obj_get_str
 * answers "" for an absent key, a null, a wrong type and an interior NUL, and
 * all four fail on the first byte. */
static bool wordle_normalise(const char *raw, char *out)
{
    int i;

    for (i = 0; i < WORDLE_LEN; i++) {
        char c = raw[i];

        if (c >= 'A' && c <= 'Z') {
            c = (char) (c - 'A' + 'a');
        }
        if (c < 'a' || c > 'z') {
            return false;
        }
        out[i] = c;
    }
    out[WORDLE_LEN] = '\0';
    return raw[WORDLE_LEN] == '\0';
}

/* words.h promises ascending order, so the dictionary is a binary search: no
 * allocation, no table built at startup, no cost that grows with the list.
 * Returns the index, which is also how the answer is named. */
static int wordle_lookup(const char *guess)
{
    int lo = 0;
    int hi = ARCADE_WORDS_N - 1;

    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        int cmp = memcmp(guess, ARCADE_WORDS[mid], (size_t) WORDLE_LEN);

        if (cmp == 0) {
            return mid;
        }
        if (cmp < 0) {
            hi = mid - 1;
        } else {
            lo = mid + 1;
        }
    }
    return -1;
}

/* THE TWO-PASS RULE, and the reason this environment is more than a string
 * compare. Pass one marks the greens and SPENDS the answer letter each green
 * matched. Pass two hands out yellows from what is left, which is why a
 * repeated letter behaves the way the game does: "geese" against "xenon" has
 * its second e matched green, leaving no e for the other two, so they come back
 * grey. One pass would call them yellow — the letter is in the answer, after
 * all — and that is the bug every reimplementation of this game writes once.
 *
 * Both strings are rows of ARCADE_WORDS, so `- 'a'` indexes the tally in range
 * by construction: no byte off a socket reaches this arithmetic. */
static void wordle_judge(const char *answer, const char *guess, char *out,
                         int *greens, int *yellows)
{
    int left[26];               /* answer letters the greens did not spend */
    int i;

    memset(left, 0, sizeof left);
    *greens  = 0;
    *yellows = 0;

    for (i = 0; i < WORDLE_LEN; i++) {
        if (guess[i] == answer[i]) {
            out[i] = 'G';
            (*greens)++;
        } else {
            out[i] = 'X';
            left[answer[i] - 'a']++;
        }
    }
    for (i = 0; i < WORDLE_LEN; i++) {
        int c = guess[i] - 'a';

        if (out[i] == 'X' && left[c] > 0) {
            out[i] = 'Y';
            left[c]--;
            (*yellows)++;
        }
    }
    out[WORDLE_LEN] = '\0';
}

/* Append `word FEEDBACK` to the transcript the observation carries. The bytes
 * come from ARCADE_WORDS and from wordle_judge, never from the request, so a
 * history line is five letters and five colours and can be nothing else. */
static void wordle_remember(wordle *w, const char *word)
{
    size_t n = w->history_n;

    if (n > 0) {
        w->history[n++] = '\n';
    }
    memcpy(w->history + n, word, (size_t) WORDLE_LEN);
    n += WORDLE_LEN;
    w->history[n++] = ' ';
    memcpy(w->history + n, w->feedback, (size_t) WORDLE_LEN);
    n += WORDLE_LEN;
    w->history[n] = '\0';
    w->history_n  = n;
}

/* The whole decision as text, so a language client reads one field and answers:
 * the rules, the board so far when there is one, which guess this is, and how
 * to reply. Once the game is over the last two lines become one that states the
 * outcome — a prompt that keeps asking for a move nobody may make is the one
 * thing this field could get actively wrong.
 *
 * THE WORD MAY NOT APPEAR HERE ONE STEP EARLIER THAN IT APPEARS IN `answer`.
 * The same `w->over` guards both reveals, and moving this one out from behind
 * it turns the prompt into the answer key. arcade/ has no tests by charter, so
 * this comment is the guard. */
static void wordle_write(wordle *w)
{
    wordle_pen p = WORDLE_PEN(w->text);

    wordle_put(&p, "Wordle: guess the hidden five-letter word in six tries. Each "
                   "guess is scored letter by letter: G is the right letter in the "
                   "right place, Y the right letter in the wrong place, X a letter "
                   "the word does not have. A guess must be a word on the shared "
                   "list; one that is not is scored and costs no attempt.");
    if (w->history_n > 0) {
        wordle_put(&p, "\n");
        wordle_put(&p, w->history);
    }
    if (!w->over) {
        wordle_put(&p, "\nGuess ");
        wordle_digit(&p, w->guesses + 1);
        wordle_put(&p, " of 6.\nReply with one five-letter word and nothing else.");
        return;
    }
    if (w->solved) {
        wordle_put(&p, "\nSolved in ");
        wordle_digit(&p, w->guesses);
        wordle_put(&p, " guesses. The word was ");
    } else {
        wordle_put(&p, "\nThe game is over. The word was ");
    }
    wordle_put(&p, ARCADE_WORDS[w->answer]);
    wordle_put(&p, ".");
}

/* Every observation this environment emits, in one place: the same seven keys
 * after a reset, after a guess and after the game is over. A client that
 * branched on which keys arrived would be writing a branch for a wire that does
 * not vary. `input_text` goes first, where the four task servers put theirs, so
 * a reader comparing the arcade's schemas sees one shape. */
static void wordle_observe(wordle *w, oe_obs *out)
{
    wordle_write(w);
    oe_obj_set_str(out->fields, "input_text", w->text);
    oe_obj_set_str(out->fields, "feedback", w->feedback);
    oe_obj_set_bool(out->fields, "valid", w->valid);
    oe_obj_set_int(out->fields, "guesses", w->guesses);
    oe_obj_set_str(out->fields, "history", w->history);
    oe_obj_set_bool(out->fields, "solved", w->solved);
    oe_obj_set_str(out->fields, "answer", w->over ? ARCADE_WORDS[w->answer] : "");
    out->done = w->over;
}

/* The seed picks the answer, and that is the whole of the randomness here. The
 * draw is `% ARCADE_WORDS_N`, whose modulo bias is under one part in 2^52 for
 * any list this side of four thousand words — said once, here, for the file. */
static oe_err wordle_reset(void *self, const oe_json *params, oe_obs *out)
{
    wordle *w = (wordle *) self;
    rng     r;

    r.s = (uint64_t) oe_obj_get_int(params, "seed", 0);
    memset(w, 0, sizeof *w);
    w->answer = (int) (rng_next(&r) % (uint64_t) ARCADE_WORDS_N);

    wordle_observe(w, out);
    /* reward stays null: a reset has nothing to pay for yet. */
    return OE_OK;
}

/* One guess. There is no EXECUTION_ERROR path here and that is a decision, not
 * an omission: a word outside the list is a legal move with a price, not a
 * failure of the server, and the arcade's discrete-action games are where an
 * out-of-range action earns OE_EENV.
 *
 * The step fence is the other half of that decision. `done` after six VALID
 * guesses is the game; `done` after forty step calls is the fence, so an agent
 * that spends an episode sending "aaaaa" finishes it and shows up as a bad
 * score instead of hanging a trainer's curve forever. */
static oe_err wordle_step(void *self, const oe_json *action, oe_obs *out)
{
    wordle *w = (wordle *) self;
    char    guess[WORDLE_LEN + 1];
    int     idx     = -1;
    int     greens  = 0;
    int     yellows = 0;

    if (w->over) {
        /* GAP-02: `done` fences nothing at the protocol level, so a client may
         * keep stepping. It gets the terminal observation back unchanged with a
         * null reward — a flat line in a trainer, never a haunted one. */
        wordle_observe(w, out);
        return OE_OK;
    }
    w->steps++;

    if (wordle_normalise(oe_obj_get_str(action, "guess", ""), guess)) {
        idx = wordle_lookup(guess);
    }
    if (idx < 0) {
        w->valid       = false;
        w->feedback[0] = '\0';
        out->reward    = OE_REWARD_REAL((double) WORDLE_OFFLIST / WORDLE_HUNDRED);
    } else {
        int paid;

        w->valid = true;
        w->guesses++;
        wordle_judge(ARCADE_WORDS[w->answer], ARCADE_WORDS[idx], w->feedback,
                     &greens, &yellows);
        wordle_remember(w, ARCADE_WORDS[idx]);
        w->solved = (greens == WORDLE_LEN);

        paid = greens * WORDLE_GREEN + yellows * WORDLE_YELLOW;
        if (w->solved) {
            /* `guesses` already counts this one, so a first-guess solve leaves
             * five spare and a sixth-guess solve leaves none. */
            paid += WORDLE_SOLVE + WORDLE_SPARE * (WORDLE_TRIES - w->guesses);
        }
        out->reward = OE_REWARD_REAL((double) paid / WORDLE_HUNDRED);
    }
    w->over = w->solved || w->guesses >= WORDLE_TRIES || w->steps >= WORDLE_STEPS;

    wordle_observe(w, out);
    return OE_OK;
}

/* episode_id is null because this environment takes no id: the seed names the
 * game, and a name for the sitting as well would be two ids for one thing.
 * `guesses` is the headline number, the one figure worth a `state` frame. */
static oe_err wordle_state(void *self, oe_json *out)
{
    wordle *w = (wordle *) self;

    oe_obj_set_null(out, "episode_id");
    oe_obj_set_int(out, "step_count", w->steps);
    oe_obj_set_int(out, "guesses", w->guesses);
    return OE_OK;
}

static const oe_env WORDLE = {
    .name        = "WordleEnvironment",
    .description = "Guess the five-letter answer in six tries. G is a letter in the "
                   "right place, Y a letter in the wrong place, X a letter that is not "
                   "in the answer, judged by the two-pass rule so repeated letters "
                   "behave as the game does. A valid guess pays 0.10 a green and 0.05 "
                   "a yellow; solving pays 1.00 more, plus 0.50 for every attempt you "
                   "did not need, so a fast answer is worth more than a slow one. An "
                   "off-list word costs 0.20 and no attempt. reset {\"seed\": N} picks "
                   "the answer.",
    .task_env_name = "wordle",

    .action_fields      = WORDLE_ACTION,
    .observation_fields = WORDLE_OBS,

    .state_size = sizeof(wordle),
    .reset      = wordle_reset,
    .step       = wordle_step,
    .state      = wordle_state
};

int main(int argc, char **argv)
{
    return oe_main(argc, argv, &WORDLE);
}
