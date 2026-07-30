# arcade/CHARTER.md — the arcade charter

Binding on every agent that builds under `arcade/`. Where this file is silent, CONVENTIONS.md
and site/BRIEF.md decide; where it conflicts with either, fix it here first. The commission in
one sentence: ten environments people compile and train against for real, one trainer that
visibly learns over the real WebSocket, and a site page whose every number is recorded output.
The count was five. The wave-2 amendment doubles it — §2b holds the five new designs — and
makes the three calls that doubling forces: the trainer's shape at ten policies (§3), the
recorder's budget at ten games (§4), and how ten plates read without becoming a slog (§5).

## 0. The marking

`envs/` teaches the protocol and is corpus-coupled; `arcade/` is built ON it and is free. The
repo now holds both sides of its own boundary: every `.c` and `.h` under `arcade/` opens with
this banner, verbatim — tools/check.sh reads the seven lines out of the fence below and
`cmp`s them against the first seven lines of every arcade source, so this file is the master
copy and a drifted banner fails the gate — then adds its own short header (CONVENTIONS §8:
twenty-five-line ceiling, banner included).

```c
/* ARCADE — built ON the OpenEnv protocol, not part of the teaching core.
 * envs/ is the other side of this boundary: corpus-coupled oracles that may
 * not change, because tests diff their bytes against recordings. Delete this
 * directory and no corpus case, oracle verdict or generated ledger in this
 * repository changes: the one oracle that names a file here skips without it.
 * These are ordinary downstream environments, written with the same public
 * API any stranger gets: <openenv/openenv.h>, oe_main, and nothing else. */
```

**WHAT THAT SENTENCE USED TO SAY, AND WHY IT DOES NOT SAY IT ANY MORE.** It read "Nothing in
`arcade/` is cited by a corpus case, an oracle, or a generated ledger — delete this directory
and every proof in the repository still holds," and both halves were false. `make interop`'s
eighth oracle names `arcade/bandit.c` (it skips when the binary is absent, which is why no
verdict depends on it). And the deletion experiment — `mv arcade /tmp && sh tools/check.sh` —
fails two rules, cited here by the names check.sh prints because ordinals shift when a rule
is inserted above them: *every citation resolves, in the index and not only on disk*, because
the root README links here twice and docs/TOUR.md once; and *the check sum is stated only
where make test asserts it*, because the counter behind README.md's program count (`40
programs` when the experiment was run; wave 2's five sources move it to 45, and the pin moves
with a re-run) counts `arcade/*.c`. `make site` fails too, on the missing README and recording. Those are
document-consistency gates, not proofs — `make test` prints the same 11,200 checks with the
directory gone — and the narrowed sentence above survives the experiment. **Run the
experiment before amending this banner again.**

**The fun allowance.** These files may have personality where the oracles may not. Welcome:
comments that teach with delight (name why the pole falls; enjoy the two-pass Wordle rule),
and the trainer's dry wit. Out: exclamation marks, emoji, ANSI color, marketing adjectives,
any number not produced by a run, and CONVENTIONS §7's banned words. Personality lives in
comments and stdout; wire bytes stay boring — snake_case fields, no jokes in JSON.

## 1. What every arcade program is

- One self-contained `.c` file: an `oe_main` server (envs) or an `oe_client` program (the
  trainer). No arcade file includes another, with one named exception: `words.h` (§2).
- **Seed.** `reset` reads `oe_obj_get_int(params, "seed", 0)` and reseeds all randomness from
  it; absent or wrong-typed means 0, so every run is reproducible by default. `POST /reset`
  validates `seed >= 0` (MUST 8.A.8); the WebSocket validates nothing (WART-08) and the env
  takes whatever 64-bit value arrives.
- **PRNG.** splitmix64 — the six lines already in `examples/oe_agent.c` — one copy per file.
  Bounded draws by `% n`; at n <= 4096 the bias is under one part in 2^52, said once per file.
- **Determinism.** Same seed, same actions, byte-identical observations. Envs never read a
  clock or the kernel; only the trainer times.
- **After done:** steps return the terminal observation unchanged, reward null, `done` true —
  a trainer bug shows as a flat line, not a haunted curve. Reset starts the next episode.
- **Bad discrete actions** (out-of-range `arm`, `push`, `dir`) set `last_error` and return
  `OE_EENV`: the EXECUTION_ERROR frame, exercised honestly. Defaultable ones accept `{}`.
- **State callback:** `episode_id` null, `step_count`, plus the env's headline number.
- **Registrations, all in the first PR:** `arcade` joins ALL_SRC / NONWIRE_SRC / NOALLOC_SRC
  in tools/check.sh (banned functions, no goto, no OE_TRY, allocator confinement then bind
  automatically); `arcade/*.c` joins the Makefile build and ALL_C (the portability gate) but
  NOT INSTALL_BIN — `make install` publishes the library and the examples a consumer needs,
  and five game servers are not that; the clause that said "installed as `openenv-*`" was
  amended by the closer after the exclusion turned out to be the right call. `make arcade`
  builds all eleven — ten games and the trainer — and depends on `oe_probe` too, because
  every plate on the page pokes a server with it before training; its own echo line says the
  count, the recording quotes the echo, and that is how "eleven binaries" stays a produced
  number. `make check`, `make test` and `make site` stay green after
  every merge. Size, soft: envs <= 300 lines (snake, g2048 and wordle may reach 360, and of
  wave 2 maze and connect4 may too — a carved world and a scripted opponent each buy the same
  allowance), train.c <= 2800; words.h is excluded from counts. The first two ceilings
  were 350 and 1200 and are raised here rather than quietly exceeded — the closer's
  amendments, and then the review's, spend most of their lines on comments that name what an
  earlier version got wrong (the tick, the baseline's own best tile, the bar scale), which is
  the one kind of length this charter's fun allowance is for. train.c's ceiling was 1700, and
  wave 2 re-raises it BEFORE the first new policy is written rather than after the last one
  has quietly exceeded it: the arithmetic, and the refusal to split the file instead, are
  written in §3 where builders will read them.

## 2. The first five, exactly (ports 8801-8805 are the recording pins)

### arcade/bandit.c — the smallest complete RL loop
name `BanditEnvironment` · binary/task `bandit` · port 8801
action `arm` int required 0..9 · obs `pulls` int, `last_arm` int (-1 after reset),
`last_payout` real · reward INT 0|1, Bernoulli(p[arm]) where p is the ladder
.05,.15,...,.95 Fisher-Yates-shuffled by seed (the ladder is stated in the env description) ·
done after 100 pulls; the seed decides where the .95 arm hides.
trainer: epsilon-greedy sample-average, eps .10 fixed, 200 episodes, a FRESH player on a
FRESH machine (`seed + episode`) each visit, and the curve's x axis is PULL NUMBER — see
§3. Amended by the closer, twice, because the first two shapes drew honest-looking flat
lines: carrying estimates across visits converged inside episode one, and keeping one
machine made two hundred players replay one deterministic coin sequence. Claim: the mean
payout rises from the first ten pulls to the last in under a second of wall clock; extra
finale line `first ten pulls .6x · last ten .8x · favourite arm paid .8x · ladder .50
average, .95 best`.

### arcade/cartpole.c — classic control, the standard equations
name `CartPoleEnvironment` · `cartpole` · port 8802
action `push` int required, 0=left 1=right · obs `x` `x_dot` `theta` `theta_dot` real ·
physics: Barto-Sutton-Anderson constants (g 9.8, cart 1.0, pole 0.1, half-length 0.5, force
10.0, tau 0.02, Euler) · reward REAL 1.0 every step · done at |x| > 2.4, |theta| > 0.2095
rad, or step 500 · seed draws the start state uniform in [-0.05, 0.05]^4.
trainer: tabular Q over 162 boxes (x 3, x_dot 3, theta 6, theta_dot 3), eps 1.0->.05, alpha
.10, gamma .99, 2000 episodes, seed = base + episode. Claim: average balance rises from ~20
steps toward 200+; it improves, it does not certify "solved".

### arcade/snake.c — the upstream twin (their snake_env, ours in fast C)
name `SnakeEnvironment` · `snake` · port 8803 · 12x12, start length 3, centered heading
right, food placed by the PRNG.
action `turn` int, default "1" (0=left 1=straight 2=right) · obs `grid` str of 12 rows
joined by `\n` ('.' empty, 'o' body, 'O' head, '@' food) plus `head_x` `head_y` `food_x`
`food_y` `dir` `length` `score` int · reward REAL: +1.0 food, -1.0 wall or self, else
+/-0.01 as Manhattan distance to food shrinks or grows (a move always changes it by one) ·
done on death, full board, or 200 steps without food.
trainer: Q-learning, 288 states (3 danger bits parsed from `grid`, dir, sign(food dx),
sign(food dy)) x 3 actions, eps 1.0->.05, alpha .20, gamma .90, 5000 episodes, seed = base +
episode. Claim: learns to chase food and dodge walls; does not plan around its own tail.

### arcade/g2048.c — the upstream tutorial's training target, compiled
name `Game2048Environment` · `g2048` · port 8804
action `dir` int required (0=up 1=right 2=down 3=left); a move that shifts nothing is legal:
board unchanged, `moved` false, reward 0 · obs `board` arr of 16 ints row-major (0 empty,
tiles as values), `score` int, `max_tile` int, `moved` bool · merges: the real rules, one
merge per tile per move, scored by the merged value; spawn 2 (90%) or 4 (10%) on a uniform
empty cell, two at reset · reward INT, score gained this step · done when no direction moves.
trainer: tabular Q over 200 coarse states x 4, eps .20->.02, alpha .02, gamma .95, 6000
episodes, seed = base + episode. Amended by the closer: the specified state — log2
max_tile, empties quartile, max-in-corner — is three facts about the POSITION and none
about a DIRECTION, so the table could only learn a fixed favourite push, which jams the
board; the recorded run finished under the random baseline printed beside it. The state now
carries the last direction pushed and whether anything moved (5 x 2), which corner holds
the biggest tile (5), and the empty quarter (4). Claim: clearly beats random's average
score; it will not reach 2048 — that is what your GPU is for, and this server will not keep
it waiting.

### arcade/wordle.c — strings in, colors back (their wordle-GRPO, our fast target)
name `WordleEnvironment` · `wordle` · port 8805
`arcade/words.h`: `ARCADE_WORDS`, >= 800 sorted lowercase [a-z]{5} entries, typed for this
repository from common vocabulary, never scraped or downloaded, so the table ships under this
repository's own licence — it is not public-domain and it was not vendored. tools/check.sh
rule 19e enforces shape, strict order (which is uniqueness too) and count. It is the one
shared include: the dictionary is public vocabulary, not env internals — a player knows the
words; the secret is the answer.
action `guess` str required, lowercased before judging · obs `feedback` str of five G/Y/X
("" after reset or invalid guess), `valid` bool, `guesses` int (valid only), `history` str
(newline-joined "crane XYGXX" lines), `solved` bool, `answer` str ("" until done) ·
feedback: the real two-pass rule, greens first, then yellows against remaining letter
counts, so duplicates behave exactly as the game · reward REAL: greens*0.10 + yellows*0.05
per valid guess, on solve +1.0 plus 0.50 for every attempt not needed, -0.20 for a non-list
guess (attempt not consumed). The spare-attempt bonus was added by the closer: greens and
yellows are paid PER GUESS, so without it a player who took five tries out-earned one who
took three, and the reward argued for dawdling ·
done: solved, 6 valid guesses, or 40 total steps · seed picks the answer.
trainer: the in-game deduction is programmed (filter the list by all feedback, guess a
seeded-random consistent word); what LEARNS is the opener — epsilon-greedy (eps 1.00->0.05)
over 40 words sampled at even intervals across the WHOLE distinct-letter-frequency ranking,
scored by episode return; 10000 games, seed = base + game. Amended by the closer: the
specified pool was the 40 HIGHEST-ranked words, which are all excellent openers and all
solve in about the same number of guesses, so the curve was flat because there was nothing
to choose between — the arms' fault, not the learner's. Claim states the split, then the
computed finale line `solved P% in N.NN guesses · favourite opener "word" solves in N.NN ·
worst of the 40 "word" N.NN`.

## 2b. The five more, exactly (wave 2 — ports 8806-8810 are the recording pins)

Five new learning stories, not five more of the same one: a reward you can only sample
(blackjack), a sparse reward in a world the seed grew (maze), a metric that IS the game
(pong), an opponent that lives inside the env (connect4), and an algorithm that is not
Q-learning at all (kuhn). Everything §0 and §1 bind still binds, unchanged: the seven-line
banner byte-identical to §0's fence, splitmix64 reseeded at every reset, after-done frozen,
OE_EENV on bad discrete actions, the state door's headline number, and stdout as the site's
medium. Each design below ends with its trainer and the claim that trainer is allowed.

### arcade/blackjack.c — Sutton & Barto's Example 5.1, dealt over a socket
name `BlackjackEnvironment` · binary/task `blackjack` · port 8806
action `hit` int required, 1=take a card 0=stand · obs `player_sum` int, `dealer_up` int
(1..10, the ace counts 1 here), `usable_ace` bool, `dealer_sum` int (0 until the hand is
over, then the dealer's final total — wordle's `answer` rule, applied to a hole card) ·
deck: infinite — every draw uniform over the thirteen ranks, faces count ten, an ace counts
eleven while that does not bust ("usable") and one thereafter · THE DEALER'S POLICY, STATED:
reveal the hole card, draw on every sum of sixteen or less, stand on every seventeen or
more, soft seventeens included — the textbook's fixed dealer, no choices anywhere ·
resolution: a player bust loses at once and the dealer never draws; otherwise higher total
wins, equal totals push, and a two-card 21 beats a drawn one (two of them push) · reward INT
on the terminal step only, +1 win 0 push -1 loss; 0 on a non-terminal hit · done: bust, or
stand once the dealer finishes · seed: the whole card stream — both deals and every later
draw — is splitmix64 from reset's seed · state door headline: `player_sum`.
trainer: every-visit Monte Carlo control, sample-average returns per state-action — the
textbook's method for the textbook's game; no alpha and no gamma, because a hand is one
undiscounted return. The table is the textbook's too: player 12-21 x dealer up-card x usable
ace, 200 states x 2 actions; below twelve it hits by RULE, as the book does, because no
single card busts eleven — and the couplet must say so, since a programmed choice dressed as
a learned one is the exact dishonesty §3 exists to refuse. eps 1.00->0.05, 40000 hands, seed
= base + hand, rows `hands` / `avg return`. Claim, and the shape of its honesty: the curve
climbs and then STOPS BELOW ZERO — from the random player's losses to a small negative
number — because against this dealer the best a by-the-book player earns is still a loss.
Learning here is losing less; the plateau is the lesson; the finale prints the split:
`won P% · pushed P% · lost P% over the last bucket · the dealer stands on every 17`.

### arcade/maze.c — the world is the seed
name `MazeEnvironment` · `maze` · port 8807 · 15x15 characters: '#' wall, '.' floor, 'A' you
at (1,1), 'G' the goal at (13,13).
generation, stated: reset carves the 7x7 cell grid with an iterative depth-first backtracker
driven entirely by the reset seed — start at a seeded cell, walk to seeded unvisited
neighbours knocking walls through, back up when stuck, an explicit stack and no recursion.
THE SOLVABILITY GUARANTEE IS A THEOREM, NOT A HOPE: the carver produces a spanning tree of
the 49 cells, so every cell is reachable from every other by exactly one corridor path and
start-to-goal is walkable for EVERY 64-bit seed; the env description states the guarantee,
because a procedurally generated env that cannot promise a way out is a slot machine wearing
a maze costume.
action `move` int required 0..3 (0=up 1=right 2=down 3=left); walking into a wall stays put
and costs the step — a bump is how a blind walker finds the walls, not an error; only
out-of-range is OE_EENV · obs `grid` str of 15 rows joined by `\n`, `x` `y` `goal_x`
`goal_y` int · reward REAL: +1.0 stepping onto the goal, -0.01 every other step, bumps
included — sparse on purpose, the signal lives at the end · done: the goal, or 250 steps ·
state door headline: `manhattan`, |x-gx| + |y-gy|.
trainer: tabular Q over the position and nothing else — state y*15+x, 225 of the shared
table's 288 slots — eps 1.00->0.05, alpha 0.20, gamma 0.95, 2000 episodes, and THE SEED DOES
NOT ADVANCE: every reset replays seed = base, unlike every other game here, because a table
indexed by (x,y) is a map of ONE maze and this plate is about watching a map get drawn. The
couplet must charge for that: learns this maze, by bumping into it; does not transfer — pass
a different --seed and it is lost again, which is the honest reading of "procedurally
generated". Claim: from wandering out the 250-step cap to walking to the goal in tens of
steps. The finale frames the walk against the maze's own answer, computed by the trainer
with a BFS over the grid it was already shown — reporting, not policy, the same licence as
bandit's ladder line: `shortest path N steps · best walk N · first bucket averaged N steps
to done, last N`.

### arcade/pong.c — the most famous rally in computing, one paddle of it
name `PongEnvironment` · `pong` · port 8808
court [0,1]^2 · paddle on the left wall at x=0, half-height 0.08, moves 0.05 per step,
clamped to the court · ball: |vx| 0.04 always, |vy| clamped to 0.06 · top and bottom reflect
vy · the right wall reflects vx · crossing the paddle's plane within its half-height
reflects vx and adds english, 0.04 x (offset / half-height), onto vy — where the ball meets
the paddle changes where it goes, which is what makes placement worth learning · serve: the
seed draws ball_y in [0.2, 0.8] and vy in [-0.03, 0.03]; the ball serves toward the paddle.
action `paddle` int, default "1" (0=up 1=stay 2=down — wave 2's defaultable action, snake's
rule) · obs `ball_x` `ball_y` `ball_vx` `ball_vy` `paddle_y` real, `rally` int (returns this
episode) · reward REAL: +1.0 the step the paddle returns the ball, -1.0 the step it misses,
0.0 otherwise · done: a miss, or 2000 steps — a rally that long has stopped being news ·
state door headline: `rally`.
trainer: tabular Q over 126 boxes — (ball_y - paddle_y) in 7 slices, ball_x in 3, sign of vx
in 2, sign of vy in 3 — x 3 actions, eps 1.00->0.05, alpha 0.20, gamma 0.95, 2500 episodes,
seed = base + episode. THE CURVE IS RALLY LENGTH BY CONSTRUCTION: the return is
returns-per-episode minus the one miss that ends it, so `avg return` rising IS the rally
growing and no second metric is invented. Claim: rallies grow from under a return per serve
to double digits; the finale prints `longest rally N returns · first bucket averaged N.N,
last N.N · N of 126 boxes visited`. It learns to be where the ball will arrive; it does not
aim the english anywhere in particular.

### arcade/connect4.c — the opponent lives in the env, and legal_actions is just a field
name `Connect4Environment` · `connect4` · port 8809 · seven columns, six rows; you are X and
move first every game — the first-move edge is real, and the recorded win rate owns it.
action `col` int required 0..6 · a drop into a FULL column is in-range and still refused:
last_error set, OE_EENV, the protocol's EXECUTION_ERROR frame — the arcade's first
STATE-dependent error, which is exactly why this observation must carry the legal set · obs
`board` str of 6 rows joined by `\n`, top row first ('.' empty, 'X' yours, 'O' the env's),
`legal_actions` arr of int — the columns not yet full — and `last_env_col` int (-1 until the
env has replied) · state door headline: `discs`.
THE BOUNDARY NUGGET, WHICH THIS PLATE EXISTS TO CARRY: `legal_actions` is an ordinary
observation field, invented by this env because its action space shrinks as columns fill. It
is NOT protocol. The wire spec does not know the field exists; the schema advertises it like
any other field; the trainer reads it out of the observation like any other field and masks
its choice with it; upstream's connect4_env publishes one because its author had the same
problem, not because a standard told either of us to. That is the lesson, live: the protocol
carries observations, and what an observation MEANS is the env's own business.
the opponent, stated exactly: it moves inside your step, after your disc lands, and it is
three rules tried in order — (1) if a drop completes ITS four, play it; (2) else if a drop
would complete YOUR four next turn, block that column; (3) else a seeded-uniform legal
column. It checks its own win before your threat, so a double threat beats it: a fork is
this opponent's stated ceiling, written in the env description so the win rate cannot imply
a stronger foe.
reward INT on the terminal step: +1 your four, -1 its four, 0 a full board; 0 otherwise ·
done: either four, or the board fills · seed: the opponent's rule-(3) stream — same seed,
same drops, same game.
trainer: AFTERSTATE VALUES, 72 positions x one value, argmax MASKED to the observation's
`legal_actions` and nothing wider (§3). The state is read out of `board` client-side,
snake's rule: can-I-complete-four-now (2) x must-I-block-now (2) x my longest line 1..3 x
its longest line 1..3 x centre column still open (2). eps 1.00->0.05, alpha 0.15, gamma
0.95, 5000 games, seed = base + game. **Amended by the closer, and written here late — the
review found the code honest and this paragraph stale.** This specified `tabular Q, 72
states x 7 actions`, a Q(state, column) table over the five facts above as the board STOOD,
and it lost 91% of its games. Not one of the five names a COLUMN, so "there is a four to be
taken" cannot tell a table WHICH column takes it: the most that shape can hold is a
favourite column per kind of position, and it won 8.6% of its last five hundred games on a
flat line with noise on it — 2048's defect (§2) in a game where it is easier to see. So the
table is indexed by the position MY DROP WOULD LEAVE: the same five facts, still 72, read
off the board with my disc already in it, so every column gets its own answer and "take the
four" and "fill the square it needed" become things this shape can say. Sutton & Barto's
afterstate value, 6.8 — which is also why this game does not ride play_q, and why the run
line says `afterstate values, 72 positions after the drop, masked`. The FACTS did not move,
so the 72 did not; the board they are read from did. Claim: the last bucket's win rate
clearly beats the
first's, and blocking is measured, never vibed — the finale prints `won P% · lost P% · drew
P% over the last bucket · blocked P% of the threats it was shown`, where a threat is a step
whose must-block bit was up and blocked means it played that column. Learns when the winning
or the blocking column outbids its habits; does not see a fork coming, and never sees most
of the board.

### arcade/kuhn.c — the smallest real poker, and a different algorithm entirely
name `KuhnPokerEnvironment` · `kuhn` · port 8810 · three cards J Q K (1 2 3), one dealt to
each seat, one chip anted by both; seat 0 speaks first; every decision is pass (0) or bet
one chip (1); bet-then-pass folds, pass-pass and called bets show down, the higher card
takes the pot. Terminal pots are the classic ones: one chip won or lost on folds and
pass-pass, two on a called bet.
ONE SESSION PLAYS BOTH SEATS. The env is the dealer and the table; the observation always
describes the seat to act — `to_act` int 0|1, `card` int 1..3 (THAT seat's card and never
the other's: private information done properly on a public wire), `history` str of 'p' and
'b', `pot` int, `deal` str ("" until done, then both cards seat 0 first — wordle's `answer`
rule again) · action `bet` int required 0|1 · reward INT, seat 0's chips, terminal step
only; the game is zero-sum and the trainer flips the sign for seat 1 itself · done: a fold,
pass-pass, or a called bet · seed: the deal — there are six — splitmix64 from reset's seed;
the trainer resets with base + hand · state door headline: `pot`.
trainer: REGRET MATCHING, NOT Q-LEARNING — outcome-sampling Monte Carlo counterfactual
regret minimisation over Kuhn's twelve information sets (each seat: its card x the histories
where it acts, two actions each). Each hand is played over the wire by the current
regret-matching strategy — probabilities proportional to positive cumulative regret, uniform
where none is — with a 0.10 exploration floor and the standard importance-weighted
outcome-sampling update; both seats update every hand; and separately it accumulates the
AVERAGE strategy, because the average is the object that converges toward equilibrium — the
current strategy wanders and never has to. It keeps its twelve sets honestly: neither seat's
choice ever conditions on the other seat's card, which is what makes the average comparable
to Nash at all.
EXPLOITABILITY, DEFINED SO THE CURVE MEANS SOMETHING: after every hand the trainer computes,
client-side over the game's public rules (a tree of a few dozen nodes across six deals —
wordle's licence: the RULES are public vocabulary, the env's private state is not), the
best-response value against the current average strategy for each seat, and adds the two.
That sum is nonnegative, is zero exactly at an equilibrium, and is measured in chips per
hand; it is the quantity the curve buckets. THE CURVE FALLS — rows `hands` /
`exploitability`, printed by §3's falling-curve branch, bars filling toward the run's best
bucket, header `(bars span N.NN down to N.NN)`. 60000 hands. Claim, written the only way it
may be: the average strategy converges TOWARD Nash — never "reaches", never "plays" — and
the printed distance is the whole claim: exploitability falls from tenths of a chip to a few
hundredths and is still MOVING when the run stops. (Amended by the review, which is the
whole point of writing claims down before the run exists: this said "still FALLING", and
the recorded curve disproves it three rows from the end — it bottoms at 0.02 in bucket
four, wanders up to 0.06 and finishes at 0.04. That is sampling variance at 60000 hands
against a 0.10 exploration floor, not a fall, and the algorithm is not at fault. Doubling
to 120000 hands was tried first and did NOT flatten the tail — 0.01 in bucket seven, then
0.03, 0.04, 0.03 — so the run stays at 60000 and the WORD moves instead, which is the right
way round: a claim shape the number beside it disproves is exactly the defect §3 warns
about. The page's caption already had it: "still moving", "toward", "a distance, never an
arrival".) The finale frames the measurements
against known facts of the game, bandit's-ladder style: `exploitability 0.0NN chips a hand ·
seat 0 averaged -0.0NN (the equilibrium pays -1/18) · bluffs a jack P% · bets a king P% ·
calls a bet with the queen P% (one in three at equilibrium)` — the known equilibria are a
one-parameter family (bluff a jack at a in [0, 1/3], bet a king at 3a), and NEAR them is the
strongest word any document gets.

## 3. The trainer — one binary, ten subcommands

**ONE FILE AT 2800 LINES, NOT TWO FILES, NOT TEN** (wave 2's structural call, made here
before the first new policy so ten builders do not make it ten ways). train.c closed wave 1
at 1,657 lines against a 1,700 ceiling, and five more policies do not fit under it. The
options were a second file, per-policy files, or a raised ceiling, and the ceiling wins
because it is the only option that keeps the file's two load-bearing properties. First:
every split manufactures a shared header — session, curve, qtable, the tick — which is a
private ABI inside arcade/ and the seed of a framework, and this directory's whole marking
is that it is NOT one; `words.h` stays the only shared include because a dictionary is
public vocabulary, not plumbing. Second: ten algorithms side by side in one buffer is the
file's teaching value — pole_eyes against maze_eyes, Q against regret matching, one diff
apart — and a reader was never asked to read it end to end; the header's "READ IT IN
PIECES" is the reading model and it scales by sections, not pages. The arithmetic, measured
on the file as it stands: the machinery, preamble and main cost 925 lines, the five policies
732 (146 each); ten policies at that density land near 2,600 once kuhn's tree walk and
connect4's mask pay their way, and 2,800 is that plus the room the fun allowance exists for
— comments that name what an earlier version got wrong. The mechanism does not change:
ceilings are raised in the open with the reason written down, never quietly exceeded. And
the escape is named now, while nobody needs it: if a wave 3 ever threatens 2,800, the next
amendment splits by ALGORITHM FAMILY — the bandit-family, the q-family, the regret-family —
and never by wave, because a wave seam is a changelog and an algorithm seam is a fact about
the code.

One file, `arcade/train.c`, binary `train`: ten algorithms side by side, one curve printer,
one clock. It speaks `<openenv/openenv.h>` and nothing else of ours (plus `words.h`, §2);
features come from observations alone, and training happens over the real WebSocket — the
whole point. `train <env> [URL] [--episodes N] [--seed N]`: URL defaults to
`http://127.0.0.1:8000`; episodes and seed default to §2's and §2b's recording values, so
quoted commands stay short. Before training it GETs `/metadata` and refuses a mismatched name (exit
2) — the server says what it is, so the trainer never grades the wrong game. Stdout is the
site's chart, designed to be read: no ANSI, no exclamation marks, and no character outside
ASCII except the two house separators `·` and `—` (site/BRIEF.md), which appear only in the
header and finale lines; the curve itself is plain hashes. The charter used to say "ASCII
only" while the block below it used both separators — the implementation was right and this
sentence was the violation. Exactly:

```
train snake — tabular Q-learning, 288 states x 3 actions
learns    which turn to take from local danger and food direction
does not  see the whole board, plan ahead, or manage its tail
server    http://127.0.0.1:8803 — SnakeEnvironment
run       5000 episodes · seed 7 · eps 1.00->0.05 · alpha 0.20 · gamma 0.90

episodes          avg return   curve  (bars span -0.94 to 4.31)
   1- 500              -0.94
 501-1000              -0.52   ########
4501-5000               4.31   ########################################

5000 episodes · 214380 steps · 9.6 s · 22331 steps/s · final avg 4.31
```

Ten buckets of episodes/10, one row each (the block above abridges three of the ten);
`avg return` is the mean episode reward sum, `%8.2f`. THE X AXIS IS NAMED BY THE GAME
(closer's amendment): seven of the ten learn across episodes and print exactly the header
above, while bandit's player is new every episode, so its learning is inside one and its
rows are `pulls` / `avg payout`; blackjack's rows are `hands` / `avg return`, because a
blackjack player deals hands, not episodes; kuhn's are `hands` / `exploitability`, the
falling curve below. The range column is twenty characters wide whatever the
episode count, so a five-digit run does not shift the number column. Bars are
`round(40 * (avg - min) / (max - min))` hashes over bucket averages; if max == min, one `#`
each and the header says `curve` with no span. THE HEADER NAMES THE SPAN (review's
amendment) because a min-max scale that does not say so flatters the smallest improvement on
the page: wordle's 3.06->3.16 and snake's -0.76->8.05 otherwise draw the same forty hashes.
The finale counts step calls only, timed by CLOCK_MONOTONIC around the whole loop,
resets included. One extra per-env finale line is allowed and must be computed facts (§2,
§2b). AND THE FINALE BORROWS THE CURVE'S WORD (review's amendment) when the curve counts
what the run counts: blackjack and kuhn head their rows `hands` and used to sign off `40000
episodes` under `40000 hands`, one number wearing two names eleven lines apart. The
condition is that the two spans agree, and it is bandit that makes it a condition rather
than a substitution — bandit's rows are PULLS, a hundred of them inside each of two hundred
episodes, so its curve's word is not its run's word and its finale still says `episodes`.
Nothing else moved: the other eight print the bytes they printed before.

**A CURVE THAT WINS DOWNWARD** (wave 2). kuhn's number is exploitability and its falling is
the story, so its chart may not let a tall bar mean "worst bucket" on a page where nine
plates read tall as best. A game may declare that its value FALLS; for such a game the bars
fill toward the run's own best bucket — `round(40 * (hi - avg) / (hi - lo))` — and the
header writes the span top-first: `curve  (bars span 0.31 down to 0.02)`. Forty hashes then
keeps one meaning on every plate, "the best this run reached", and the words `down to` name
the direction so nobody reads a fall as a climb. `exploitability` is the one value-column
label wider than ten characters; it shifts only the word `curve` on its own header line, and
nowhere else.

**WAVE 2 GROWS THE MACHINERY WITHOUT RESHAPING WAVE 1'S OUTPUT.** The falling-curve branch
is a branch, not a format: when `make record-arcade` is re-run, the five wave-1 transcripts
must come back byte-identical but for the wall-clock figures, same as any re-recording.
Q_ACTIONS_MAX STAYED 4 — this said it would grow 4 -> 7 for connect4's columns, and the
connect4 that shipped holds one value per POSITION rather than a row per column (§2b), so
the widest row in the table is still 2048's four pushes and maze's four steps. Q_STATES_MAX
stays 288, because maze's
15x15 indexes 225 and blackjack's textbook table 200 — the constants are sized by the
largest member of the family and say so where they are defined. eps_greedy learns to be
masked: connect4's choice must range over the observation's `legal_actions` and nothing
wider — a masked variant beside eps_greedy or a hook on the shared loop is the builder's
call, but the mask's only source is the observation, because a trainer that computes
legality from the rules has stopped demonstrating the boundary the plate exists to teach.
blackjack (Monte Carlo) and kuhn (regret matching) write their own short loops, as bandit
and wordle already do; maze and pong ride play_q with their own eyes, and connect4 does not
— an afterstate value is not a Q row, and §2b says why.

**THE PROGRESS TICK GOES TO STDERR AND ONLY TO A TERMINAL** (review's amendment). g2048's
recorded run is twelve seconds of a million round trips, and a program whose pitch is
watching something learn may not spend that silent and then print a finished chart. So it
redraws `  episode 2400/6000 · 85319 steps/s · avg return 1703.13` in place about eight times
a second, wiped before anything reaches stdout. Stderr because tools/arcade.sh captures
stdout, so recordings stay reproducible; only on a terminal (`isatty(2)`) because `\r` erases
on a terminal and accumulates in a log — and the ratio section of the recorder redirects both
streams to one file before diffing two runs. The number shown is `curve_final`, the newest
bucket the curve already has, so the tick states no quantity the finished chart does not.

The `learns` / `does not` couplet is mandatory. **No "solves" or "solved" as a claim about a
LEARNER** — no trainer here solves its game, and none of them may say it did. Wordle's own
verb for finding the answer is exempt, and is the only exemption: `solved` is a wire field in
arcade/wordle.c's observation and the programmed deduction genuinely solves Wordles, which
the finale line reports and the page attributes to the deduction rather than to the curve.
The ban used to read "No 'solves', anywhere, ever", which the trainer's own wordle finale
then broke while two documents were still promising it — an absolute rule that the recording
beside it disproves is worse than a scoped one that holds. Wave 2 scopes two more verbs
before their plates exist. Maze's learner REACHES or WALKS TO the goal; "solved the maze" is
a claim about a learner and stays banned, and the finale's `shortest path` line belongs to
the trainer's BFS, which the page attributes to reporting the way it attributes wordle's
deduction. And kuhn converges TOWARD Nash: "reaches Nash", "at equilibrium", "optimal",
"unexploitable" are refused AS CLAIMS ABOUT THE LEARNER, because the trainer's own
transcript prints the distance still left and a claim of arrival would be disproved by the
number beside it. Facts about the GAME's equilibrium are the scoped exemption, wordle's rule
again: the finale says "the equilibrium pays -1/18" and "one in three at equilibrium" the
way bandit's finale says the ladder averages .50 — the frame the measurement sits in, never
the achievement. Learn from the ban this paragraph already records: an absolute ban here
would be broken by §2b's own specified finale line.

## 4. Recording — where every published number is born

`make record-arcade`: per env, start the binary on its pinned port, wait healthy, run
`train <env> http://127.0.0.1:880N`, kill the server. It writes `arcade/recordings.txt`: the
two `$ ` command lines, then the trainer's stdout verbatim, a blank line between envs.
Then two sections whose judge is not ours (closer's addition, both skipping in writing when
the reference virtualenv is absent): `openenv validate` run against bandit, snake and
connect4 — the third is wave 2's addition, because its observation carries `legal_actions`
and a conformance pass over that server is the boundary nugget graded by upstream's own code
— and the same trainer at the same seed pointed at `interop/bandit_env.py` — arcade/bandit.c
ported onto the reference's own create_app under uvicorn — which prints a steps/s ratio
only after diffing the two curves and finding them identical. Committed, regenerated only
by this target, and the sole source of every number and transcript line on the arcade page
— site-check already refuses a quoted line the file does not contain, and now refuses a
block that reorders one (§5). Budget, re-set for ten: the whole run stays under two minutes
of wall clock, and no single game may out-spend g2048's recorded twelve seconds — a plate is
a demonstration, not a vigil, and §2b's episode counts were chosen under this line.

Wave 2's recorder changes are mechanical: five more GAMES/PORTS pairs and five more
`hand_action` rows in tools/arcade.sh — `{"hit":1}`, `{"move":1}`, `{"paddle":1}`,
`{"col":3}`, `{"bet":1}`. One of the new games is SHORT enough to spend a step past the end,
and that is a feature: a Kuhn hand is over after two bets, so its third one is taken AFTER
`done` and the committed transcript SHOWS §1's after-done rule — terminal observation
unchanged, reward null, `done` true — instead of promising it. The page points at that
exchange; until wave 2 no recording contained one.

**AND THE FIRST VERSION OF THAT PARAGRAPH PROMISED WHAT THE RECORDER COULD NOT PRINT**
(review's amendment, and the defect that earned it). It read "blackjack's third hit and
kuhn's third bet usually land after `done`", and neither did: `oe_probe` STOPPED at the
terminal frame — its own `--help` said so, and it had no flag to continue — so kuhn's block
ended after two steps and blackjack's third hit landed exactly ON done. The committed file
held two `done: true` frames and not one step after either. THE ENVS WERE NEVER THE
PROBLEM: drive any of them past `done` by hand and the terminal observation comes back
unchanged with a null reward, exactly as §1 says. The recorder was, and a binding document
that promises an exchange its own tools cannot produce is the same defect as a claim its
own numbers disprove. So `oe_probe` grew `--past-done` (keep stepping after the terminal
frame, and annotate what comes back — the rule is now demonstrable against anybody's
server, not just ours), and tools/arcade.sh passes it to kuhn and to nothing else:
blackjack busts on exactly its third hit, so the flag would add no frame there and a
published command would be carrying an argument that did no work.

**Every printed command must produce the output printed under it.** The recorder runs `make
--no-print-directory arcade` (review's amendment): it is itself invoked by make, so a bare
`make arcade` emitted two `make[1]: Entering directory` lines that a reader typing the same
command at a shell never sees — a transcript that could only be quoted by inventing a cut.
(While drafting this charter,
envs/counter answered 100,000 lock-step WS steps in 1.082 s — 92,402 steps/s on one core —
so §2's episode counts spend well under half of that per env.)

## 5. The page — site/arcade.html

Registered in `tools/site.py` HAND_WRITTEN as `("site/arcade.html", "arcade.html",
"arcade/recordings.txt", False, <standfirst>)` — `ours=False`: the page may not put a word
in the trainer's mouth. The masthead gains `arcade` after `annotated episode`, every page.
In order: (1) h1 `The arcade`; standfirst, plain-first: "Ten small game servers built on
the OpenEnv protocol, and one trainer that learns to play them over a real WebSocket. Every
transcript and number on this page is the recorded output of programs in `arcade/`." Mono
byline `built on the protocol · not part of the teaching core · Apache-2.0`. (2) The
boundary in three sentences, the banner quoted, links to `envs/` and the README door —
`arcade/README.md`, rendered at `arcade/index.html` like every sub-README. (3) Ten plates,
§2's five then §2b's five, ports ascending — the order is the recording's and the recording's
is this charter's. Each plate: kicker `PLATE N · SNAKE`; two sentences (what it is, what
learning it shows); a three-command `console` pre quoted from recordings.txt (`$ make arcade`,
`$ build/rel/bin/snake --port 8803 &`, `$ build/rel/bin/train snake http://127.0.0.1:8803`);
the recorded header, curve and finale verbatim; a small mono table of action / observation /
reward / done (page content, not transcript); a caption naming the assertion and its failure
mode, ending `— make record-arcade; site-check refuses any line arcade/recordings.txt does
not contain.` (4) Closer, aspirational and checkable: these are the fast twins of upstream's
snake_env, RL-training-2048 and wordle-GRPO material — and, after wave 2, of its
grpo_blackjack, maze_env / grid_world_env and connect4_env material too — twins, never the
things themselves, because the action names here are ours (§6); `max_sessions` (default 8)
parallel rollouts; bring a real learner and the server will not be the bottleneck. Links:
upstream, docs/TOUR.html, arcade/index.html. BRIEF.md's tokens and COPY-RULES.md bind the
page whole — fun is the material itself, a snake learning in a terminal, never the
adjectives.

**TEN PLATES, ONE PAGE, NO SLOG** (wave 2's page decision, made here so it is made once).
The page stays one page and the plate keeps wave 1's exact anatomy — the anatomy is the unit
of reading and its cost is fixed, because hand episodes stay three steps whatever the game.
What changes: (a) under the three-command section, a ten-row mono index — game · port ·
action · the one thing its plate shows — each row an anchor link, page content and not
transcript, so the reader hunting one game jumps and the reader scrolling meets the plates
in rising order. (b) between plates 5 and 6, one section break: kicker `WAVE 2`, an h2, and
a paragraph of at most four sentences naming only what is NEW — an opponent inside an env, a
world grown from a seed, a curve that wins downward, still one trainer and one wire. No
second standfirst, no recap of the boundary. (c) plate numbering continues, `PLATE 6 ·
BLACKJACK` through `PLATE 10 · KUHN`: tools/site.py pairs kickers with recording blocks by
name, and renumbering wave 1 would be churn with no reader. (d) ONE LESSON PER CAPTION, the
anti-slog rule: wave 1's captions already taught the bar scale, the x axis, the state door
and the whole-block rule, and wave 2's captions may point at those but never re-teach them —
each spends itself on its own plate's single lesson: blackjack the plateau below zero, maze
the seed-as-world, pong the metric that is the game, connect4 the `legal_actions` boundary,
kuhn the curve that falls. A caption that teaches two things has grown longer than its
transcript and gets cut. (e) counts move with their guards, in the same commit as the
recording: "five" becomes "ten" in the standfirst, arcade/README.md and the root README —
tools/site.py's count rule watches all three plus the meta description — the program pin
moves 40 -> 45 under check.sh, and `make arcade`'s echo says eleven binaries, which the
recording quotes, which is what licenses the page to repeat it.

**WHOLE BLOCKS, OR A VISIBLE CUT** (review's amendment, and the defect that earned it). Each
`<pre>` on this page must be a CONTIGUOUS, ORDERED run of arcade/recordings.txt, and
`tools/site.py`'s `quoted_transcripts` now enforces that for every `ours=False` page. All
five plates once showed a three-step episode with the middle steps dropped and the closing
`state` frame — which reports `step_count: 3` — kept, so the page printed exchanges that
contradicted themselves: cart-pole's last visible `theta` was -0.04641485888443257 and its
state door answered -0.06296002116486296, the value after a step the page never showed.
Every one of those lines WAS in the recording; the old check was set membership and could
not see order. A block that means to abridge writes a `...` line where it cut, which the
guard understands and the reader can see. Two places use it: the setup block, whose three
commands come from three sections, and the two-server ratio figure.

## 6. Claims — the register

Concrete, measured, exciting, in that order: algorithm, measured outcome, real transport,
real time. Fill the blanks only from recordings.txt.

- bandit: "Over a real WebSocket, in ___ s, the average pull goes from ___ to ___ against a
  ladder that pays .50 on average."
- cartpole: "162 Q-boxes go from falling in ___ steps to balancing for ___."
- snake: "288 states are enough to chase food and dodge walls: score ___ by the last bucket."
- g2048: "Coarse Q beats random's average score ___ to ___; 2048 itself is your GPU's job."
- wordle: "Its favourite opener solves in ___ guesses and the pool's worst takes ___ —
  learned from returns alone."
- blackjack: "After ___ hands over the socket the average return climbs from ___ to ___ and
  stops there — against a dealer that stands on every 17, the whole prize is losing less."
- maze: "One seed grows one maze, solvable by construction; Q goes from timing out at the
  250-step cap to walking to the goal in ___ steps, against a shortest path of ___. Change
  the seed and it is lost again."
- pong: "The rally is the curve: from ___ returns a serve to ___, longest ___, every bounce
  a round trip."
- connect4: "Against an opponent that wins-if-it-can and blocks-if-it-must, the win rate
  goes from ___% to ___%, and it blocked ___% of the threats it was shown — reading
  legal_actions out of the observation like the ordinary field it is."
- kuhn: "Exploitability falls from ___ to ___ chips a hand — regret matching walking toward
  an equilibrium it never claims to reach, seat 0 averaging ___ against a game whose
  equilibrium pays -1/18."
- the pair, added by the closer: "upstream's own client trains arcade/bandit.c (make
  interop, oracle 8), and our trainer trains the same game on upstream's own server
  (make record-arcade) — ___ steps/s against ___, one game, two implementations."

Refused, everywhere under arcade/ and on the page: "solves" or "solved" said of a LEARNER (§3
— the game's own verb for finding a Wordle answer is the one exemption), "superhuman",
"blazing", any capability word the curve does not show, any steps/s not in recordings.txt,
HTML/SVG charts, screenshots of terminals, emoji, ANSI color. Wave 2 adds its own refusals,
§3's, and they are scoped the same way the solves-ban is: "solved the maze", "reaches Nash",
"at equilibrium", "optimal", "unexploitable" said of a LEARNER — kuhn's claim is a distance
that shrinks and maze's is a walk that shortens, both exactly as large as the recorded
number, while facts about the game's own equilibrium (it pays -1/18) are frame, not
achievement, and stay legal. Also refused: naming an
upstream environment as though this were it. Upstream's `snake_env` is a marlenv wrapper whose
action is `action` with 0=noop/1=left/2=right over a numpy grid; ours is `turn` with
0=left/1=straight/2=right over a text grid, and pointing an upstream-shaped action at our
server earns a VALIDATION_ERROR. "The same game, written for this protocol" is true and is the
more interesting sentence; "their snake_env, in C" is not true and "drop-in" is not either.
The transcripts are the medium; if a claim is exciting, it is because the recorded number is.
