# arcade/CHARTER.md — the arcade charter

Binding on every agent that builds under `arcade/`. Where this file is silent, CONVENTIONS.md
and site/BRIEF.md decide; where it conflicts with either, fix it here first. The commission in
one sentence: ten environments people compile and train against for real, one trainer that
visibly learns over the real WebSocket, and a site page whose every number is recorded output.
The count was five. The wave-2 amendment doubles it — §2b holds the five new designs — and
makes the three calls that doubling forces: the trainer's shape at ten policies (§3), the
recorder's budget at ten games (§4), and how ten plates read without becoming a slog (§5).
The wave-3 amendment annexes a wing that is not games: §2c designs the synth lab — four task
servers that are the environment versions of the owner's own synthetic-pretraining datasets —
§3c makes the structural call their arrival forces at a trainer standing on its exact ceiling,
and §4, §5 and §6 extend the recorder, the page and the claim register to plates that verify
more than they learn, which §3c prices honestly. The wave-3b amendment is the owner's verdict
on that wing made binding: the four generators re-cut where the audit found the ORIGINAL
designs weak — §2d exactly — a battery of named cheap exploits added to the recorder that
must sit near chance on ours while the real rows' scores print beside it for contrast, and
one honest delta sentence per plate where the revised distribution deliberately leaves the
-50M sets. The wave-4 amendment adds no environment and no binary: §7 records the text
profile all fourteen now publish, the schema decision the wing declined to take and why, and
the launcher that hands a training run a manifest instead of a table typed into a document.
The wave-5 amendment adds the eight text-first math environments and their independent
reader: §8 records the taxonomy, bounded answer languages, curriculum presets, entropy gate,
and the hostile checks that keep a plausible-looking reward from being accepted on trust.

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
  allowance), train.c <= 2800; words.h is excluded from counts.
  **Wave 4 moves every game to 460, and states the synth lab's ceiling for the first time, at
  760.** All ten games now publish `input_text` — the whole decision as text, so a language
  client needs no hand-written rules — and that costs each of them a bounded pen, a builder
  and their counted comments. The games ran 244 to 360 lines before it and run 332 to 454
  after. The wing was not touched by wave 4 and has been over 300 since wave 3, at 467 to 751;
  §2c never restated the ceiling and this clause is where that omission is closed. THE GAMES'
  RAISE IS RECORDED AFTER THE CODE AND NOT BEFORE IT, which is the one thing this clause asks
  a builder not to do — wave 2 raised train.c's ceiling before writing a policy and said so.
  It is written down rather than left implicit, because a soft ceiling nobody restates has
  stopped being a ceiling. The first two ceilings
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
action `arm` int required 0..9 · obs `input_text` str (§7), `pulls` int,
`last_arm` int (-1 after reset), `last_payout` real · reward INT 0|1, Bernoulli(p[arm]) where p is the ladder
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
action `push` int required, 0=left 1=right · obs `input_text` str (§7), `x` `x_dot` `theta`
`theta_dot` real ·
physics: Barto-Sutton-Anderson constants (g 9.8, cart 1.0, pole 0.1, half-length 0.5, force
10.0, tau 0.02, Euler) · reward REAL 1.0 every step · done at |x| > 2.4, |theta| > 0.2095
rad, or step 500 · seed draws the start state uniform in [-0.05, 0.05]^4.
trainer: tabular Q over 162 boxes (x 3, x_dot 3, theta 6, theta_dot 3), eps 1.0->.05, alpha
.10, gamma .99, 2000 episodes, seed = base + episode. Claim: average balance rises from ~20
steps toward 200+; it improves, it does not certify "solved".

### arcade/snake.c — the upstream twin (their snake_env, ours in fast C)
name `SnakeEnvironment` · `snake` · port 8803 · 12x12, start length 3, centered heading
right, food placed by the PRNG.
action `turn` int, default "1" (0=left 1=straight 2=right) · obs `input_text` str (§7), `grid` str of 12
rows joined by `\n` ('.' empty, 'o' body, 'O' head, '@' food) plus `head_x` `head_y`
`food_x` `food_y` `dir` `length` `score` int · reward REAL: +1.0 food, -1.0 wall or self, else
+/-0.01 as Manhattan distance to food shrinks or grows (a move always changes it by one) ·
done on death, full board, or 200 steps without food.
trainer: Q-learning, 288 states (3 danger bits parsed from `grid`, dir, sign(food dx),
sign(food dy)) x 3 actions, eps 1.0->.05, alpha .20, gamma .90, 5000 episodes, seed = base +
episode. Claim: learns to chase food and dodge walls; does not plan around its own tail.

### arcade/g2048.c — the upstream tutorial's training target, compiled
name `Game2048Environment` · `g2048` · port 8804
action `dir` int required (0=up 1=right 2=down 3=left); a move that shifts nothing is legal:
board unchanged, `moved` false, reward 0 · obs `input_text` str (§7), `board` arr of 16
ints row-major (0 empty, tiles as values), `score` int, `max_tile` int, `moved` bool · merges: the real rules, one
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
(newline-joined "crane XYGXX" lines), `solved` bool, `answer` str ("" until done),
`input_text` str — the whole decision as text, FIRST key, so a language client reads one
field and answers: the rules, the history when there is one, which guess this is, and how to
reply; the reveal line replaces the reply line when `done`, and the word appears in the text
at the same step it appears in `answer` and never a step earlier (§7) ·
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
action `hit` int required, 1=take a card 0=stand · obs `input_text` str (§7), `player_sum` int,
`dealer_up` int (1..10, the ace counts 1 here), `usable_ace` bool, `dealer_sum` int (0 until
the hand is over, then the dealer's final total — wordle's `answer` rule, applied to a hole
card) ·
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
out-of-range is OE_EENV · obs `input_text` str (§7), `grid` str of 15 rows joined by
`\n`, `x` `y` `goal_x` `goal_y` int · reward REAL: +1.0 stepping onto the goal, -0.01 every other step, bumps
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
rule) · obs `input_text` str (§7), `ball_x` `ball_y` `ball_vx` `ball_vy` `paddle_y` real,
`rally` int (returns this episode) · reward REAL: +1.0 the step the paddle returns the ball, -1.0 the step it misses,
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
`input_text` str (§7), `board` str of 6 rows joined by `\n`, top row first ('.' empty, 'X'
yours, 'O' the env's), `legal_actions` arr of int — the columns not yet full — and
`last_env_col` int (-1 until the env has replied) · state door headline: `discs`.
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
describes the seat to act — `input_text` str (§7), `to_act` int 0|1, `card` int 1..3 (THAT
seat's card and never the other's: private information done properly on a public wire),
`history` str of 'p' and 'b', `pot` int, `deal` str ("" until done, then both cards seat 0
first — wordle's `answer` rule again) · action `bet` int required 0|1 · reward INT, seat 0's chips, terminal step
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

## 2c. The synth lab, exactly (wave 3 — ports 8821-8824 are the recording pins)

Four environments that are not games: the environment versions of the owner's own
synthetic-pretraining datasets — huggingface.co/datasets/ericflo/dyna-50M, inducto-50M,
logic-50M and filtro-50M, frozen 50-million-row samples generated by
github.com/ericflo/synthlm — commissioned in the owner's words: "I don't like the idea that
it's a dataset instead of an environment where we could generate infinite data." That sentence
is the wing's whole design. A dataset is a sample, and a frozen sample can be exhausted,
memorised, and contaminated against; an environment is the distribution itself. Here
reset `{"seed": N, "difficulty": 1|2|3}` mints a task no file has ever held, the env computes
the answer it will grade against in the same call, and the episode is one step long:
`input_text` in, `answer` out, reward INT 1 on exact match, 0 otherwise, `done` true. A
prompt, a completion, and a reward the env can defend — the verifiable-reward shape GRPO-style
trainers consume, and the page says so plainly with the TRL link in the sentence (§5).

**THE SOURCE WAS READ, NOT GUESSED, AND IT HELD A SURPRISE.** The four task_*.py files in
reference/synthlm define a grammar and three difficulty presets; the 100 saved rows per family
are the grammar's oracle. But the difficulty column in the frozen files is a label the knobs
never obeyed: generate_curriculum.py plans rows per level and then calls
task.generate_sample() with no arguments, so every published row drew its knobs from the
DEFAULT ranges whatever its label says. Measured over the saved rows: dyna's difficulty-1 rows
span state 5-15 and ops 5-29 where the preset says 5-7 and 5-10; inducto's difficulty-3 label
shows complexity-1 rules and 2-8 shots where the preset says complexity 2-3 and 1-3; one
difficulty-1 logic row carries 13 XOR gates, which the preset's depth 2-3 and width 2-3 could
not even hold; and all 100 saved filtro rows are `alternating` — the random and blocked
patterns its level 3 names never reached the file. The envs implement what each .py's
generate_dataset SAYS the levels are, knob values quoted per family below, so
`{"difficulty": 3}` actually moves the knobs — which the frozen files never did. That is the
dataset-vs-distribution point with a measurement on it, and the parity section prints it
beside the grammar verdict (§4).

**Shared design, all four.** One task per episode. reset reads `seed` as §1 says and
`difficulty` the same way — oe_obj_get_int, absent or wrong-typed means 1, and 0 or 4 or -9
also mean 1, because task_*.py's `difficulty_configs.get(level, configs[1])` does: the spec is
copied, warts kept, never improved. POST /reset still validates only `seed >= 0` (MUST 8.A.8)
and forwards the rest untouched; the WebSocket validates nothing (WART-08) — `difficulty`
rides the same door `seed` does, which is `legal_actions`' lesson pointed the other way: what
a param means is the env's business. Same (seed, difficulty) means byte-identical
`input_text`; the claim is determinism of THIS env, never that seed N reproduces a dataset
row — nothing here replays Python's Mersenne Twister, and parity is grammar, not bytes.
`input_text` is the .py's own evaluation form — the answer stripped, text ending `->` —
because the dataset's train rows carry their answers inline (pretraining format) and an
environment that shows the answer is not a task. The action is `answer`, a string; an ABSENT
one reads "" (snake's defaultable rule) and scores 0 — there is no illegal answer, only a
wrong one, so the wing has no OE_EENV step and §1's bad-discrete-action rule binds nothing
here: none of these actions is an int. **AND A WRONG-TYPED ONE IS THE OTHER CASE, WHICH THIS
SENTENCE USED TO SWALLOW** (review's amendment, and the defect that earned it). It read
"absent or wrong-typed reads '' and scores 0", which the wire does not do and three published
surfaces then copied: src/proto/validate.c's `coerce_str` does no coercion — "the number 5 is
not the string '5' to this protocol" — so `{"answer": 5}`, `{"answer": null}` and
`{"answer": ["a"]}` are each a VALIDATION_ERROR (`{"type":"string_type","loc":["answer"]}`,
HTTP 422) raised by the framework, and the environment never sees the step at all. Measured
against all four servers with curl: `{}` -> reward 0, done true; the other three -> 422. The
two cases are said APART everywhere from here on — arcade/filtro.c's schema already had it
right and is the wording the other three schemas now copy. §1's `seed` sentence is NOT this
defect and is left alone: `seed` is an int and `coerce_int` does coerce, so a wrong-typed seed
that gets past `POST /reset`'s own `seed >= 0` check (`"7"`, `true`) really does reach the env
and really does read 0 — measured — while one that cannot be read as an integer at all
(`"abc"`, `[1]`) is a 422 like any other. Same sentence, two field types, opposite behaviour:
which is precisely why the string case needed saying separately.
Matching: strip leading and trailing ASCII whitespace, collapse internal runs to one space,
then byte-exact and case-sensitive — a newline of tolerance for a sampled completion, no
partial credit, no shaping, because the target is synthlm's and the reward may not be our
invention. After done, `answer` turns from "" to the truth (wordle's rule), each family adds
the one reveal named below, and further steps stay frozen per §1. Cleanroom: these are
original C implementations of the owner's own task specifications, written from the .py files
and the saved rows; reference/synthlm is gitignored and stays so, no Python is copied or
vendored, and docs/PROVENANCE.md is untouched
— its claims are about huggingface/OpenEnv, and synthlm is the wing's spec, not this
repository's protocol reference. Ports: 8821-8824, a decade of their own, because 8811 is
already IN the committed recording — the ratio section serves interop/bandit_env.py there —
and one port number meaning two servers in one committed file is exactly the muddle pins
exist to prevent. Sizes, soft — **AND RAISED HERE, LATE, WITH THE MEASUREMENT THAT SHOULD HAVE
SET THEM** (review's amendment, and the rule this wave broke). This line read "dyna, logic and
filtro <= 300; inducto may reach 420", guessed before any of the four existed, and every one
of the four shipped over it: dyna 493, logic 373, filtro 405, inducto 559. §3 says ceilings are
raised in the open with the reason written down and never quietly exceeded, the games' were,
and the wing's were not — so they are now. The guess priced these as GAMES, and they are not:
a game env holds one step function and a small observation, while every file here holds a
GENERATOR that must emit an exact grammar, a SECOND implementation of the answer so the env
can grade what it minted, a three-level preset table and a schema carrying the reveal fields.
Measured, code lines only with comments and blanks excluded: dyna 302, logic 254, filtro 255,
inducto 386 — dyna's CODE alone exceeds the ceiling its whole FILE was given, which is how
badly the estimate was made rather than how far the files ran. The ceilings are therefore
dyna, logic and filtro <= 500 and inducto <= 600, measured against what shipped with room for
one more comment naming what an earlier version got wrong, which is what the remaining 19-27%
of each file already is (§1's fun allowance, spent exactly as written — inducto's newest
paragraph is the one that says its own draw is not uniform, because four documents believed it
was). Every file carries §0's banner and joins §1's registrations, and
`make arcade` grows to sixteen binaries — ten games, four tasks, two clients — the echo line
re-recorded, the §0 program pin moving 45 -> 50 with a re-run. And wave 3b re-cuts what these
four blocks GENERATE: §2d is the revision and carries its own measured bars; the grammars,
ports, obs fields, reveals, matching rule and banner below all stand, and where a block below
and §2d disagree — dyna's one query, inducto's 26-rule inventory and 1-shot floor, logic's
layer presets, filtro's hop columns — §2d is the spec and the block is the port as first
commissioned, kept so the delta stays visible.

### arcade/dyna.c — state tracking; the answer appears nowhere in the input
name `DynaEnvironment` · binary/task `dyna` · port 8821
task: the first `state_size` capitals (A..T at the largest preset), shuffled; then `num_ops`
operations — SWAP(i,j) with i != j, ROTATE_LEFT(k) and ROTATE_RIGHT(k) with k in 1..size-1,
REVERSE(i,j) with i < j; the .py spells REVERSE_SEGMENT `REVERSE` in text and keeps the long
name only in metadata, and each spelling survives where it lives — then ONE query, position or
element on an even seeded coin. `input_text`, exactly: `STATE [C, A, B] || OPS SWAP(0,2) |
ROTATE_LEFT(1) || QUERY position 1 ->` — elements joined `, `, ops joined ` | `, sections
joined ` || `. A position query answers the element standing there; an element query answers
its 0-based index, in digits. The dataset's train rows carry three answered queries; the env
serves the .py's evaluation form — one query, answer held back.
presets (task_dyna.py generate_dataset): 1: state_size 5-7, num_ops 5-10 · 2: 8-12, 10-20 ·
3: 13-20, 20-50. The op columns are the .py's and the env departs from them — 20-30 /
25-40 / 40-60, §2d amendment 2, measured; the state columns are shipped as written.
obs `input_text` str, `difficulty` `state_size` `num_ops` int, `answer` str, `final_state`
str (both "" until done — the reveal shows the whole permuted list, so a transcript teaches
the replay) · action `answer` str · reward INT 1|0 · done: the answer step · state door
headline: `num_ops`.
synthlab: programmed replay, a seeded chance arm beside it, presets 1-3 swept (§3c). Claim:
exact match 500/500 at every preset — anything less is a found bug, §3c says why — against a
chance arm near one in state_size, and the demo line mints a thousand distinct tasks at a
measured rate.

### arcade/inducto.c — rule induction; the wing's one honest learner
name `InductoEnvironment` · binary/task `inducto` · port 8822
task: a hidden rule drawn from the generator's fixed inventory of 26 instances — complexity 1:
REVERSE, ROTATE_LEFT_1, ROTATE_LEFT_2, ROTATE_RIGHT_1, ROTATE_RIGHT_2, DROP_FIRST_1,
DROP_FIRST_2, DROP_LAST_1, DROP_LAST_2, DUPLICATE_EACH; complexity 2: EVERY_2_FROM_0,
EVERY_2_FROM_1, EVERY_3_FROM_0, INTERLEAVE_HALVES, SWAP_PAIRS, REMOVE_CONSECUTIVE_DUPS, SORT,
MIRROR, CAESAR_SHIFT_1, CAESAR_SHIFT_2; complexity 3: REVERSE_CHUNKS_2, REVERSE_CHUNKS_3, and
the composites REVERSE_THEN_ROTATE_LEFT_1, SWAP_PAIRS_THEN_REVERSE, DROP_FIRST_1_THEN_REVERSE,
CAESAR_SHIFT_1_THEN_REVERSE — applied to `num_examples` sequences of 4-12 letters from A-J
(vocab_size 10), shown transformed; then the query, untransformed. `input_text`, exactly:
`Ex1: [B A] -> [A B] | Ex2: [C A D] -> [D A C] | Query: [B C] ->` — examples joined ` | `,
sequences space-joined inside brackets. The generator is faithful to the .py including what
the .py does not guarantee: the shots may fail to pin the rule down, and nothing dedupes an
uninformative example. That gap is not a defect, it is the task — the trainer below lives on
it.
presets (task_inducto.py generate_dataset): 1: 4-6 shots, complexity {1} · 2: 2-4 shots,
{1,2} · 3: 1-3 shots, {2,3}.
obs `input_text` str, `difficulty` `num_examples` int, `answer` str, `rule` str,
`rule_complexity` int (the last three "" and 0 until done — the rule name is the secret; the
reveal spells it exactly as the dataset's metadata does, DROP_FIRST_1_THEN_REVERSE and kin) ·
action `answer` str · reward INT 1|0 · done: the answer step · state door headline:
`num_examples`.
synthlab: programmed consistency filter, sample-average prior over the generator's own 26
rules (§3c) — wordle's split, re-run: the filter is programmed, only the bet among survivors
is learned. Claim: at difficulty 3 the exact-match curve on the ties rises from its
uniform-tie-break first bucket TOWARD — never to — the ceiling irreducible ambiguity sets,
which the run measures on its own ties rather than asserting (§3c), and the finale prices the
ten complexity-1 rules the preset never draws.

### arcade/logic.c — boolean circuits; a reward you can re-derive by hand
name `LogicEnvironment` · binary/task `logic` · port 8823
task: inputs x0..x{n-1} assigned seeded bits; `depth` layers of 1..width gates each over AND,
OR, XOR, NAND, NOR, NOT — XOR with the preset's probability, the rest uniform — every gate's
operands drawn from everything already named; then one final combining gate over two of the
last `width` gates (never NOT when it has two operands: the .py's rule), and the query is
always that final gate. `input_text`, exactly: `INPUTS x0=1 x1=0 || GATES g0=XOR(x0,x1) |
g1=NOT(g0) || QUERY g1 ->` — inputs space-joined, gates joined ` | `, sections ` || `.
presets (task_logic.py generate_dataset): 1: inputs 3-4, depth 2-3, width 2-3, xor .10 ·
2: 4-5, 3-5, 2-4, .30 · 3: 5-6, 5-8, 3-5, .50.
obs `input_text` str, `difficulty` `num_inputs` `depth` `width` `num_gates` `xor_count` int,
`answer` str ("" until done; the answer is one bit and the circuit is its own reveal) ·
action `answer` str · reward INT 1|0 · done: the answer step · state door headline:
`num_gates`.
synthlab: programmed evaluation, a coin arm beside it, depth and XOR density swept (§3c).
Claim: 500/500 at every preset against a coin's roughly half — and the plate's lesson is that
any reader can re-derive the reward from the transcript with a pencil.

### arcade/filtro.c — source separation; half the context is adversarial noise
name `FiltroEnvironment` · binary/task `filtro` · port 8824
task: two single-cycle graphs over disjoint spelled vocabularies — stream A the first
`num_nodes` of alpha..upsilon, stream B of red..gold, twenty names each, typed into the file
the way words.h was — their edges interleaved by the preset's pattern (alternating strictly
zips; random shuffles with balanced counts; blocked deals runs of 2-3); the query walks
stream A only. `input_text`, exactly: `EDGES A:alpha->beta | B:red->blue | A:beta->alpha |
B:blue->red || QUERY A:alpha hops=2 ->` — edges joined ` | `, `A:` and `B:` prefixes, one
` || ` before the query.
presets (task_filtro.py generate_dataset): 1: nodes 5-8, hops 1-2, alternating · 2: 8-12,
2-4, alternating or random · 3: 10-15, 4-8, random or blocked.
obs `input_text` str, `difficulty` `num_nodes` `num_hops` int, `pattern` str, `answer` str,
`distractor` str (both "" until done — the reveal is the B-walk from the mirrored start, the
answer the noise stream was selling) · action `answer` str · reward INT 1|0 · done: the
answer step · state door headline: `num_hops`.
synthlab: programmed walk of the queried stream, a uniform-node arm beside it, hops 1-8 swept
(§3c). Claim: 500/500 at every preset against roughly one in num_nodes, and the honest note
the plate must carry: this family is hard for attention that must SUPPRESS a stream, not for
a parser that never reads it — which is why the artifact here is a sweep, and no curve
pretends otherwise.

## 2d. The excellence revision, exactly (wave 3b — ports and grammar stand, the distributions move)

The owner's verdict on the wing, quoted because it is the commission: "filtro is totally
stupid, but maybe some of these other 4 are stupid too? revise these latest 4 to make them
not just good, but excellent." The measurement behind the revision is
reference/notes/SYNTHLAB-AUDIT.md — interop/exploit_battery.py, hundreds of tasks per family
per difficulty over the real wire beside 100 real rows per family, every real row first
stripped to its .py's own evaluation form, the battery's oracle agreeing with the shipped
answer on every task in both populations — and every number quoted below was re-run before
this section was written. The bar moves: §2c's bar was parity, and parity still binds (the
strict grammar regex passes 100/100 real rows and every task of ours, re-checked in the
recorded parity section); wave 3b adds HEURISTIC RESISTANCE, measured. For each family a
battery of named cheap exploits must sit near chance on the revised generator, with the same
battery scored on the real rows printed beside it — the contrast is the excellence story, and
the contrast columns are the only place the old numbers survive: as the thing each plate says
out loud it no longer is. What may not move: the surface grammar, seeded determinism, the
exact-match INT reward, the wing's reveals, the seven-line banner, and every shipped bar;
wave 1 and 2 transcripts come back byte-identical under re-recording because their files are
untouched, and the wing's four plates are re-recorded whole.

### filtro, re-cut — the F, and the two lines that earn it back

The measured hole (battery, this run): the A-stream prints in ring order — path-order A-links
100.0% on every real row and on every alternating or blocked row of ours — so a positional
reader that never separates the streams scores 100.0% on the real rows at every label, and
100.0 / 55.0 / 56.5 on ours d1/d2/d3 against 8-16% chance. The one skill the family exists to
test goes untested on every such row. And one-hop-ignore-K scores 54.0% at our d1, because d1
draws hops from {1,2}; at d2 and d3 it scores 0.0%, the mirror tell — a hop floor of 2
teaches "never the immediate successor" for free. Two changes, both inside filtro_make,
neither visible to the grammar:

- EMISSION ORDER. Each stream's edge list is Fisher-Yates-shuffled — one more seeded pass per
  stream, before the deal — so ring adjacency and list adjacency part company at EVERY
  difficulty and pattern. The interleave patterns keep their spellings, their preset column
  and their obs field, but they are presentation texture now; the shuffle does the
  protecting, and the plate says so.
- HOPS. Uniform on 1..n-1, n the task's drawn node count, at every difficulty; the preset hop
  columns (1-2 / 2-4 / 4-8) are retired. This is a bound by construction, not a tuning: the
  target is then uniform over the n-1 non-start nodes, so EVERY fixed-k reader — one-hop
  included — pays exactly 1/(n-1), which is chance, and no floor ever teaches "never k".
  K tops out at 14, so the two-digit print stands.

Considered and refused: splitting stream A into multiple cycles. Under hops <= n-1 the mod-n
shortcut is already worthless, and components shrink the reachable answer set — chance rises
toward one over the component, which weakens every bound above for no exploit killed. Kept
and promoted to a stated invariant: stream B is A's structural mirror — same node count, same
edge count, one cycle, disjoint vocabulary — so no count or shape separates signal from
noise; only the A:/B: prefixes do, which is the skill. Difficulty now moves one honest knob:
nodes 5-8 / 8-12 / 10-15 (unchanged), and with it the answer space, the context length and
the mean hop count (about 3.2 / 5.0 / 6.2). Battery bars, pre-registered: positional-reader,
one-hop, every fixed-k, first-A-edge, last-A-edge and most-frequent-node within four points
of chance at every difficulty, chance itself falling as d rises; path-order A-links at a
random permutation's baseline, with 100.0% standing in the real columns beside it. Delta
sentence, plate and README: "The -50M rows print stream A's cycle in walk order, so a reader
that counts k edges down the list scores 100% without ever separating the streams; this env
shuffles the emission order and draws hops uniform on 1..n-1, and the same reader scores
chance here." filtro.c stays under its 500 ceiling.

### logic, re-cut — the cone becomes the circuit

The measured defect is ratio, not exploits: every cheap heuristic already sits within four
points of 50% on ours at all three difficulties — better than the real rows, which pool at
54-55% — but dead padding, gates outside the queried gate's cone, runs 23.1 / 39.9 / 56.7%
of ours by difficulty against the corpus's 41.4%, and our d3 is the audit's worst cell: 17.1
gates printed, 7.1 read. Difficulty was buying decoration. The construction inverts: the
circuit grows FROM the queried cone OUTWARD. The generator draws the cone first — every gate
on a path to the final gate, asserted at mint — to the preset's size, then pads with dead
gates capped at three-sevenths of the cone, so THE BOUND IS STATED AND FLAT: the printed
circuit is at least 70% cone at every difficulty, measured in the recorded battery's
cone-over-gates row. Pad gates draw operands from inputs and any earlier gate; no cone gate
ever reads a pad gate, which is what keeps pads dead and the answer untouched; emission is a
seeded topological interleave, so padding is never a contiguous block with an address; the
final gate prints last, is the query, and is never NOT — the .py's rules, kept. Presets
re-cut to name what they now buy: inputs 3-4 / 4-5 / 5-6 (unchanged), CONE gates 4-6 / 7-10 /
12-16, cone depth 2-3 / 3-5 / 5-8, XOR .10 / .30 / .50 — printed totals 5-8 / 9-14 / 16-22,
so d3's context stays near the old seventeen while the gates that matter go 7 to 12-16. The
obs gains `cone_gates` int, set from reset: it is derivable from the prompt with the same
pencil as the answer, so it reveals nothing, and it is the number the bound is about. Battery
bars: majority-class, shallowest-gate, read-one-input, first-input-bit, always-0 and always-1
within four points of 50 at every difficulty — flat by design, a one-bit answer's chance
cannot fall, and amendment 1 below adds the two readers this list was missing, the
construction that flattens them and the constant-cone bound it needs — so this family's
gradient is structural and says so: cone gates, depth and xor_count monotone in d, coverage at
least 70% flat, P(target=1) within four points of even,
measured, never forced. Delta sentence: "The -50M circuits leave 41% of their gates outside
the queried cone and our old difficulty 3 left 57%; this generator grows the circuit from the
cone outward and caps dead gates at 30% of the print, so difficulty buys depth and XOR
density instead of decoration." logic.c's ceiling moves 500 -> 700 in the open (§2d amendment
1 below prices it: 667 shipped, and the cone construction plus the answer coin are a second
generator laid over the emitter that was already here).

### dyna, re-cut — the three queries the eval form threw away

No hole to close: every heuristic within 2.7 points of chance on ours at all three
difficulties, knobs monotone, grammar byte-exact, op mix untouched because the audit went
looking and found nothing — a fix without a defect is motion, not excellence. (THAT SENTENCE
WAS FALSE AND AMENDMENT 2 BELOW IS WHY: the audit went looking in the MIX, and the hole was in
the COUNTS. It is left standing because the paragraph it opens is otherwise the design that
shipped, and this charter amends by adding.) The one finding
is adopted as the feature it is, exactly as licensed. All 100 real training rows carry THREE
queries against one final state, at every label; task_dyna.py's evaluation form keeps query
one and discards two answered questions per row. The env now asks all three: the episode
becomes three steps — the wing's one-step sentence takes its single named exception here —
and each step's input_text is a complete row in the evaluation grammar, the same STATE and
OPS bytes with only the QUERY tail moved, ending `->`, no answer anywhere in any prompt (the
training rows print theirs inline; answer-in-raw-prompt measured 1.0, a pretraining format an
environment may not reproduce). Each answer grades 1|0 on its own step, so an episode pays
0..3 and partial credit means something in this wing for the first time. Query kinds stay an
even coin per query; no two queries may name the same PLACE in the final arrangement,
whichever form they wear (amendment 2 below — the first version excluded per KIND, which let
a position and an element be one question twice), so
copy-the-previous-answer buys only what genuinely shared answers pay — 7.5% on the real rows,
the audit's licence for the feature. Obs gains `query_index` int 1..3; `answer` and
`final_state` fill after the third step; step four is frozen, and the recorded hand episode
shows all of it for free: its three probe steps are now the three queries and `--past-done`
is the freeze. Battery bars: initial-symbol, most-mentioned-symbol and query-token identity
within four points of chance at every difficulty, and the battery grows a copy-previous row
for ours: within four points of chance across the multi-query episodes. Delta sentence: "The
-50M training rows ask three queries and print every answer inline; this env asks the same
three one step at a time with no answer in any prompt, and the copy-the-previous-answer
reader the inline format would feed stays at chance — 7.5% measured on the real rows."
dyna.c's ceiling moves 500 -> 640 in the open: 493 shipped against this line's first 560, and
600 after amendment 2 — the query array, the per-step re-print, the distinctness guard and
`query_index` are thirty-odd lines of real work, and the raised op floors cost the file its
dose curve written down where the preset is, which is the shape §2c asks a departure to
take.

### inducto, re-cut — the length classes break, and the shot floor rises

Two measured defects. First, output length alone identifies the rule outright on 13% of our
d2 and d3 tasks and 16% of real rows, because some length classes are singletons or pairs:
DUPLICATE_EACH is alone at 2n in d1's pool, EVERY_2_FROM_0 alone at ceil(n/2), and at d3
DROP_FIRST_1_THEN_REVERSE is the pool's only n-1 rule — one shot's length pins it. Second,
2.5% of our d3 prompts do not determine their own answer, and they live where the preset
draws ONE shot — a floor the real corpus, 2-8 shots at every label, never touches.

The rulebook grows 26 -> 36: ten lookalikes, named and fixed here, placed so that EVERY
fixed-output-length map in EVERY difficulty pool has at least two producers — a coverage
guarantee checkable by eye. Complexity 1 adds REPEAT_ALL (the whole sequence twice,
DUPLICATE_EACH's 2n twin — ABAB against AABB), DROP_MIDDLE_1 (the element at index
floor((n-1)/2) goes; a third n-1 producer beside DROP_FIRST_1 and DROP_LAST_1) and DROP_ENDS
(first and last go; a third n-2 producer). Complexity 2 adds MIRROR_REVERSED (the reverse,
then the sequence — MIRROR's 2n twin; both emit palindromes, different palindromes),
FIRST_HALF (first ceil(n/2), EVERY_2_FROM_0's twin), LAST_HALF (last floor(n/2),
EVERY_2_FROM_1's twin) and FIRST_THIRD (first ceil(n/3), EVERY_3_FROM_0's twin). Complexity 3
adds DROP_LAST_1_THEN_REVERSE, DROP_FIRST_2_THEN_REVERSE and DROP_LAST_2_THEN_REVERSE — the
drop composites difficulty 3 was missing. Pools become d1 13, d2 27, d3 23; coverage per
pool: d1 — n:5, n-1:3, n-2:3, 2n:2; d2 — n:10, n-1:3, n-2:3, 2n:4, ceil(n/2):2, floor(n/2):2,
ceil(n/3):2; d3 — n:10, n-1:2, n-2:2, 2n:2, ceil(n/2):2, floor(n/2):2, ceil(n/3):2.
REMOVE_CONSECUTIVE_DUPS is the one data-dependent map: its reachable lengths n, n-1 and n-2
each meet two fixed producers in every pool that holds it, and deeper removals — three
consecutive-duplicate hits inside twelve letters over ten symbols — are a measured residue
the battery prints, not a case argued away. All 26 dataset rules stay: an environment that
quietly dropped the corpus's own rules would be dodging the task, not hardening it. The
honest shape of the claim, then: length-only IDENTIFICATION falls to 0.0% at every difficulty
(the exploit, dead by construction, up to that printed residue), while output length remains
legitimate partial evidence — the length-only SOLVER keeps what class structure pays, a coin
flip inside a pair, and falls at every difficulty as pairs become triples and pools grow; the
battery prints both rows with the real columns beside them. The ten added names are spelled
the way the 26 are and declared by the reveal as this repository's own; no document may pass
them off as the dataset's.

And the difficulty-3 shot floor rises, 1-3 -> 2-3, which is where the 2.5% lived: at one shot
the consistent set is a swarm and a bet among survivors pays near-uniform — noise wearing a
curve — while at two and up a tie is almost always a lookalike pair split by nothing but the
prior, which is exactly the decision the wing's one learner exists to price. The floor also
rejoins the corpus's own: ours was the only population that ever printed a 1-shot prompt.
The twins are tie-generators by design, so the tie rate moves at every difficulty and is
re-measured, never assumed; §3c's fixed lines move with the pools and its 60,000-task run
stands under the guard written there. Battery bars, edited in place to the book and the preset
that SHIPPED (amendments 3 and 4 below carry the measurement that moved each): length-only
identifies 0.0% at every difficulty up to the printed residue; constant-rule best-of-52 within
four points of the generator's own single-rule draw mass — 1/20 at d1, 1/40 at d2, 1/24 at d3,
the exact numbers pools of 20/20/12 fix, and not a sampled modal share, which is itself noisy
to a point and a half on 500 rows; full-consistency solver at least 96% everywhere; AMBIGUOUS
answer at or under 5% at every difficulty, with the 1-shot share printed beside it. Delta
sentence: "The -50M inventory's output lengths pin the rule outright on 16% of real rows;
ours adds twenty-six declared lookalike rules so every output length in every pool has two
producers — identification by length alone falls to zero, measured — and keeps the
specification's own 1-3 shot floor at difficulty 3, so 3.1% of those tasks leave the surviving
rules disagreeing, which is the tie mass this wing's one learner is trained on."
inducto.c's ceiling moves 600 -> 800 in the open (732 shipped against the 559 this line
first counted, and against the 700 it first asked for; twenty-six rule rows, not ten, and no
new operations at all — every twin is one of the twelve already there with a different
argument or two of them in order — see amendment 5), and
synthlab.c's moves 2,000 -> 2,150 (2,045 shipped; its book grows the same rules and its
dyna arm grows the three-step loop).

**THE GRADIENT, PRE-REGISTERED.** Where the design says difficulty moves, the battery must
show it; where it says flat, flat is the claim. filtro and dyna: chance itself falls — the
answer spaces grow, 5-8 / 8-12 / 10-15 nodes and 5-7 / 8-12 / 13-20 elements — and every
named heuristic tracks it within four points. logic: heuristics flat at 50 by design; the
gradient is structural — cone gates, depth and xor_count monotone, coverage flat at 70-plus.
inducto: identification flat at zero; the constant floor near-halves from d1 to d2; the tie
rate moves where shots thin and pools grow, and is printed. A gradient the battery cannot see
did not happen — §3's rule for curves, applied to generators. The battery is a shipped gate
now: §4 grows the section, the bars above are graded there, and a heuristic over its
pre-registered distance is a red run the same way a failed rule is.

### §2d, AMENDED — four things the review found between pre-registration and the tree

This section is the wing's pre-registration, and its own rule is that a pre-registration may
not describe a run that will not ship. A review of the four re-cut generators found it
describing one in four places. Three of them are repairs to the CODE and one is a repair to
this document; all four are recorded here rather than folded silently into the paragraphs
above, because a charter that edits its own past leaves nothing to audit against.

**1. logic — the answer bit was not a coin, and the battery could not see it.** §2d above
pre-registered six cheap readers for this family, every one of them flat at 50, and concluded
that the family's exploits were closed. None of the six looked at the one gate the answer IS.
A truth table is not balanced — AND answers 1 on one row in four, OR on three — so a
generator that draws its INPUT BITS first hands the queried gate its operator's bias, measured
at P(target=1) = .246 under AND, .257 under NOR, .528 under XOR, .753 under NAND and .764
under OR. A reader that reads exactly one token, the operator name of the last gate defined,
therefore scored **71.9 / 67.5 / 61.2%** against a coin — four to five times this section's
own four-point bar, the strongest cheap exploit anywhere in the wing, and at difficulty 1
WORSE than the -50M corpus the family was re-cut to beat (66.0% there, same reader). The
repair inverts the draw: `want` is a fair bit flipped before the circuit exists, and the input
vector is drawn LAST, uniformly among the assignments that produce it, over the whole 2^ni
space and not a sample. Since `want` is independent of the circuit, P(target=1 | anything
printed but the circuit itself) is exactly one half, which is why this closes the family
rather than the reader. One extra condition makes it exact: a queried gate that is CONSTANT
over the input space cannot be forced, and constants are not evenly split between operators —
they ran 24.1 / 14.6 / 6.7% of first attempts and conditioning the inputs alone only moved the
prior from .25/.75 to .34/.65 — so a constant cone is redrawn, on a test that asks about
constancy and never about `want`. Two bars join the six: **final-gate operator prior** and
**gate-name vote**, within four points of 50 at every difficulty, plus **queried gate constant
under 0.5%**. Re-cut delta sentence: "A one-token reader of the queried gate's operator scores
66.0% on the -50M rows and 51.4 / 49.9 / 48.7 here, because the answer bit is drawn before
the circuit rather than falling out of it — and a queried gate no input bit can move, 17.0% of
published rows, is 0.0% of ours." Measured after the repair, 2,000 tasks a difficulty: the
operator prior +1.4 / -0.1 / -1.3 points from even and the gate-name vote +0.1 / -0.2 / -1.6,
the six older readers unmoved, none of the eight outside two points.

**2. dyna — the op counts were short enough to skip half the operations.** §2d above said the
op mix was left alone "because the audit went looking for a hole in it and found none". The
hole was in the COUNTS, not the mix. Sum every ROTATE_LEFT(k), subtract every ROTATE_RIGHT(k),
ignore SWAP and REVERSE outright, rotate the printed STATE by the net and read the query off
it — O(1) state, arithmetic on numbers already in the prompt, no list tracking at all — and
at the spec's own 5-10 / 10-20 / 20-50 operations it scored **28.4 / 15.9 / 8.0%** against
17.0 / 10.2 / 6.2 chance. It is a dose curve and was measured as one: +12.6 points at 5-9
operations, +4.8 at 10-14, +7.3 at 20-24, nothing past 30. The published rows are exploitable
by the same reader (16.0% against 12.1%), so this is a repair the corpus needs too, not a
regression ours introduced. The op FLOORS rise — 20-30 / 25-40 / 40-60, the mix untouched
because dropping a rotation would move the grammar's frequency profile for nothing — and the
floor at difficulty 1 is set by the sibling reader that skips only REVERSE, which pays +4.9 at
15-19 operations and +2.4 from twenty up. Two bars join the three: **net-rotation only** and
**all-but-REVERSE**, within four points of chance at every difficulty. Delta sentence: "The
-50M rows draw 5-30 operations whatever their label says, and a reader that sums the rotations
and ignores SWAP and REVERSE beats chance by eleven points there; this env draws 20-30 / 25-40
/ 40-60 and the same reader pays chance." Measured after, 6,000 graded queries a difficulty:
net-rotation -0.6 / -0.4 / +0.1 points from chance, all-but-REVERSE +1.2 / +1.4 / +0.5. This is
a distribution the -50M sets do not have, and dyna.c, the README and plate 11
each say so in a sentence.

**And its three questions were not three questions.** The exclusion that keeps the queries
distinct was indexed BY KIND, so `QUERY position 3` and `QUERY element C` could both be drawn
with C standing at index 3 — each question the other one read backwards, on 26.3 / 15.1 / 9.4%
of episodes. One bitmask over the FINAL arrangement's indices fixes it, and the element form
now names the letter STANDING at a free index rather than drawing a letter and searching: the
same draw under a permutation, so no distribution moved. New bar: **inverse-redundant episodes
zero**, which is a bound the construction holds rather than a rate to watch. The price is
named in dyna.c and on plate 11 rather than pocketed, because filtro.c retires the published
hop floor one file away with the argument that a reader pinned at zero is as much of a tell as
one pinned at one: copy-previous-answer buys 0.0% here and its inverse pays +0.9 / +0.4 / +0.1,
measured, printed as `uniform-minus-previous` and graded on the upper side like any other row.

**3. inducto — the book shipped at 52 and this section still said 36.** §2d above names a
36-rule book, ten specific twins, pools 13/27/23 and 14/9 tie arithmetic. arcade/inducto.c
shipped 52 rules in pools of 20/20/12 with a different twin set, and §3c's fixed lines, the
recording, the README and the plates are all consistent at 52 — this document alone was out of
sync, which is exactly the failure §2c exists to prevent. The second growth is recorded here:
26 -> 52, one twin per published rule per pool (ten, ten and six), the pools doubled in
PROPORTION so difficulty 3's five-to-three complexity draw survives unchanged (1/24 against
1/40 where the .py has 1/12 against 1/20). The twin names actually shipped are the rulebook in
arcade/inducto.c and the table in tools/synthlab_parity.py, and every one of them is either one
of task_inducto.py's own classes with a different argument or its own CompositeRule over two of
them — which is what lets the independent oracle build all 52 out of reference/synthlm rather
than reimplementing them. §3c's two banner lines, its tie arithmetic and §5's register are
edited in place to 52, 12-and-20 and 5/3; the historical paragraphs arguing from 26 and from
ten-and-six are left standing, because they are true sentences about task_inducto.py.

**4. inducto — the 2-3 shot floor was pre-registered and is NOT shipped, and here is why.**
§2d above raises difficulty 3's shot floor 1-3 -> 2-3 and registers "1-shot prompts zero" as a
graded bar. The shipped preset is the .py's own 1-3, and after weighing it the floor STAYS
there. The reason is measured, not preferred: at difficulty 3, 33.6% of tasks are one-shot and
3.1% of tasks leave the consistent rules disagreeing about the query — and **eleven of every
twelve of those ties are the one-shot draws** (8.05% ambiguous at one shot, 0.89% at two, 0.30%
at three). Those ties are not a defect in this family; they are its subject, and they are the
entire x axis of §3c's inducto curve, the wing's one plate where anything is learned. Raising
the floor would cut the tie rate to about 0.6%, turn a 1,890-tie chart into a 360-tie one, and
buy a rounder shot range at the cost of the only decision the learner ever makes. The answer
is never in doubt either way — the environment applies the rule it drew — and a solver that
keeps every consistent rule and bets among them still caps at 98.3% at difficulty 3.

So the bar is re-registered as the thing it was about rather than quietly dropped, which is
what the review caught: `grade()` carried neither "1-shot prompts zero" nor any ambiguity bar,
so the recording printed "23 bars, 0 failed" over a bar this document had pre-registered and
the code did not hold. The replacements are graded from now on: **AMBIGUOUS answer at or under
5%** at every difficulty, with the **1-shot share printed beside it** in the structural rows,
and the existing full-consistency floor of 96% unchanged. A bar deleted between pre-registration
and grading is worse than a bar failed; a bar re-registered in writing, with the measurement
that moved it, is neither.

**AND THE GRADED SAMPLE IS 2,000 A DIFFICULTY, NOT 500** (§4's line moves with it). A bar
must be about the generator and not about the sample: logic's answer is one bit, so a reader
sitting exactly at chance still lands 2.2 points either side of 50 on 500 tasks, which makes
the four-point bar 1.8 sigma and reds a row by luck about once a run — it did, on the first
re-run at a fresh seed base. At 2,000 that sigma is 1.1 and the bar is 3.6 of them; three
independent seed bases were run and each printed 30 bars, 0 failed. The whole battery costs
about nine seconds either way, so the only thing 500 was buying was noise.

**5. THE CEILINGS, RECONCILED, because §2c's rule is that one is raised in the open and never
quietly exceeded and two of them were.** §2d above said logic.c would stay under its 500 and it
shipped at 594; inducto.c's line raised 600 -> 700 and it shipped at 732. Both files named
their own overrun in their headers and neither raise reached this document, which is the exact
failure that rule exists to prevent — a governing document and a tree that disagree. The three
ceilings are set here against the tree as it stands: **logic.c 700** (683, and amendment 1's
coin is the growth), **dyna.c 640** (600, amendment 2's), **inducto.c 800** (751, whose
rulebook was already 732 before this wave and whose header now prices the closure's own
residue). filtro.c holds its 500 at 467 and synthlab.c its 2,150 at 2,046. A ceiling is a
budget stated before the work, so each of these is stated with the work that spent it, and the
next amendment that needs one says so before it writes the line.

**AND THE PROVER IS A GATE NOW.** tools/arcade.sh ran tools/synthlab_parity.py WITHOUT --prove
and discarded its exit status, so two red families — an inducto oracle that could not build the
env's own 52-rule book, and a dyna reveal read one step before it exists — sat under a green
`make check` and a green `make test` for a whole wave. The recorder runs `--prove` and carries
its status out beside the battery's, and the prover's inducto pool asserts its own size so a
future rulebook edit fails loudly instead of degrading to `<no consistent rule>`.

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

## 3c. synthlab — the wing's client, and §3's escape clause exercised

**train.c DOES NOT GROW, AND THE ARITHMETIC IS THE REASON.** The file stands at exactly 2,800
lines today, measured, against §3's 2,800 ceiling — zero headroom — and four more subcommands
at the file's own density would land near 3,600. §3 named the escape while nobody needed it: a
wave that threatens the ceiling splits by ALGORITHM FAMILY, never by wave. The wing is a new
family and the code says so: no member keeps a Q row, none discounts, three of the four learn
nothing at all — the family's algorithm is parse, compute, verify, with one 26-arm bandit
riding the ties. So the family gets its own file, whole: `arcade/synthlab.c`, binary
`synthlab`, subcommands dyna, inducto, logic, filtro. `synthlab <env> [URL] [--tasks N]
[--seed N]`, URL defaulting per §3's rule; `GET /metadata` refused on a name mismatch (exit
2); splitmix64; the clock only in the client; the x-axis rule extends — the wing counts
`tasks`, its own word, the way bandit counts pulls and blackjack hands. It shares nothing with
train.c but the idiom: the few dozen lines of session and printing it needs are duplicated,
because duplication is this directory's price for having no plumbing, and words.h stays the
only shared include. The seam is the family and not the wave, and the commitment cuts
forward: a later wave's solver-verifier joins this file, not train.c. **THE CEILING WAS 1,200
AND THE FILE IS 1,947, SO THE CEILING MOVES TO 2,000 HERE** (review's amendment; §3's mechanism
says in the open with the reason, and 62% over in silence is the thing that mechanism exists to
refuse). The 1,200 was arithmetic done before the file existed — four parsers and solvers near
500, the printers near 300, preamble and main near 200 — and every term of it was low. What
shipped, measured by section: preamble 66, randomness and hashing 73, the session 132, the demo
80, the sweep and curve printers 255, dyna 202, logic 156, filtro 133, inducto 627, main 223.
The estimate's error is concentrated in two places and both are real work rather than sprawl.
The four families cost 1,118 and not 500, because each one needs a PARSER for its own grammar
before it can need a solver — the client is handed `input_text` and nothing else, which is the
whole demonstration — and inducto alone is 627 of it: a 26-rule book written from the
specification rather than read off the wire, twelve operations behind it, the consistency
filter, the prior, and now the three tie oracles the review's ceiling correction required. And
the printers cost 255 and not 300 only because the sweep and the curve share one. 2,000 is what
shipped plus the room §1's fun allowance is for; if a later wave threatens it, the seam is
still the family and never the wave. Wave 1 and 2 transcripts come back byte-identical under
re-recording for free, because their file was not touched.

**The output keeps §3's anatomy, and the couplet keeps its teeth.** Header `synthlab <env> —
...`, then the mandatory learns / does-not couplet, server and run lines, §3's separator and
ASCII rules whole. Three of the four plates are fully programmed, and their couplets must open
`learns    nothing —` in those words before saying what the run demonstrates instead: the
wordle precedent (a programmed choice dressed as a learned one is the exact dishonesty §3
refuses) dialled to its limit. The wing never conjugates "solve": rows say `exact match`,
finales say `answered N/N`, so §3's scoped ban and wordle's single exemption stand exactly as
written. The four header lines and couplets, fixed here the way §2 fixes the trainer's:

- `synthlab dyna — programmed replay, a seeded chance arm, presets 1-3 swept`
  `learns    nothing — the replay is programmed: parse the text, apply the ops, answer`
  `does not  dress computation as learning; the chance arm beside it is what guessing pays`
- `synthlab inducto — programmed consistency filter, sample-average prior over 52 rules`
  `learns    which consistent rule to bet on when the shots leave a tie, from reward alone`
  `does not  see the rule name before done, or meet a rule outside the generator's 52`
- `synthlab logic — programmed evaluation, a coin arm, depth and XOR density swept`
  `learns    nothing — the evaluation is programmed, gate by gate in definition order`
  `does not  dress computation as learning; the coin beside it is what chance pays`
- `synthlab filtro — programmed walk of the queried stream, a uniform-node arm, hops 1..n-1 swept`
  `learns    nothing — the walk is programmed and reads only A: edges`
  `does not  dress computation as learning; suppressing B: costs a parser nothing, and says so`

**THE INFINITE DEMO, WHICH EVERY SUBCOMMAND PRINTS FIRST** — the recording's proof of the
commission's sentence. One thousand resets, seeds base..base+999 at difficulty 2 (the middle;
the sweep exercises both its neighbours), each `input_text` hashed 64-bit FNV-1a into a static
table, sorted, walked once. The lines print `1000 seeds -> 1000 distinct tasks · 0 repeats`
and NAME the judge — `distinct by 64-bit FNV-1a over input_text` — because a hash equality is
the check actually run and a claim should say what measured it. Then seed base is reset twice
and the two texts compared byte for byte: `seed 7 twice -> byte-identical`. Then the rate,
CLOCK_MONOTONIC around the thousand round trips: `___ tasks/s over the WebSocket`. Three
lines, and together they are the wing's thesis with numbers on: the 50M-row file is a sample;
this is the faucet, measured.

**The sweep (dyna, logic, filtro): three rows, not ten buckets.** Per preset 1, 2, 3: 500
solver tasks and 500 chance tasks, seed = base + task, one row per preset — the preset, its
knob ranges as §2c quotes them, `exact match` for both arms, tasks/s. The chance arm is the
same protocol with a seeded guess of the right SHAPE (dyna: a uniform element or index to
match the query's kind; logic: a coin; filtro: a uniform stream-A node), because a channel is
only shown to discriminate when something plausible fails it. The solver column's bar is
pre-registered: 500/500 at every preset, or the run has found a bug in env or solver — both
implement one spec, so any daylight between them is a defect to fix, never a result to
publish. Finale: `answered 1500/1500 · chance ___/1500 · two implementations agreed on every
task`.

**inducto trains for real, and its curve is the wing's one.** 60000 tasks at difficulty 3 (the
ambiguous preset — 1-3 shots, task_inducto.py's own, which §2d's fourth amendment kept and
said why), ten buckets of TIES, rows `ties` /
`exact match`, eps
1.00->0.05 over sample-average values per rule instance, the choice restricted to rules
consistent with every shot — the filter is exact: apply all 52 to every example input, keep
the ones whose outputs match. The first bucket IS the uniform-tie-break baseline, because eps
starts at 1.00, so the curve carries its own control and no second run is invented.

**THIS PARAGRAPH PRE-REGISTERED A DIFFERENT RUN, AND THE AMENDMENT IS THE POINT OF WRITING ONE
DOWN** (review's amendment). It said 6000 tasks, ten buckets of 600, rows `tasks` / `exact
match`, and the first run of that disproved its own claim: at difficulty 3 the programmed
filter leaves ONE consistent rule on 85% of tasks and a survivor set that agrees about the
query on 98%, so the overall exact-match column read 99.0% in the first bucket and 99.5% in
the last — flat, correctly, because almost nothing in it was ever a decision. A flat line
plotted as learning is the exact dishonesty §3 refuses, so the x axis moved to the decisions
that ARE decisions: the tasks where consistent rules disagreed about the query, which is where
the bet is the only thing that answers. That is also this paragraph's own sentence taken
literally — "rises from its uniform-tie-break first bucket" is a statement about TIE-BREAKS,
and on the overall column the first bucket is not one. The task count moved with it: ties run
about 1.9% of tasks, so 6,000 tasks yields about twelve ties a bucket, which is noise wearing
a chart; 60,000 yields about 1,100, a hundred-odd a bucket, and still costs a second and a
half. A charter whose whole function is pre-registration may not be left describing a run that
did not ship, however good the reason it changed.

**AND THE CEILING SENTENCE WAS FALSE AT THE ONLY PRESET THE RUN USES** (review's amendment, and
the worst defect the wing shipped). It read: the generator draws uniformly from the preset's
pool, so among consistent POOL rules uniform is already optimal. Read task_inducto.py:519 and
:432: difficulty 3 draws a COMPLEXITY from {2,3} half and half and only then a rule uniformly
inside that pool, and the pools are ten rules and six — so a complexity-3 rule arrives with
probability 1/12 and a complexity-2 rule with 1/20, a ratio of 5/3. Uniform is therefore NOT
the Bayes tie-break; the draw-probability-weighted argmax over the survivors' answers is. (The
sentence was true at difficulties 1 and 2 — one pool of ten, and two of ten mixed evenly —
which is how it survived: it was true everywhere except where it was used.) So the ceiling is
MEASURED rather than asserted, on the run's own ties, by three oracles the client scores
beside the learner and never lets it see: a uniform draw among survivors (the eps-1.00 control
the first bucket samples), a plurality of survivors, and the draw-weighted argmax. The last is
the ceiling; the page may say the curve rises TOWARD it and must print the distance still left.
Two things are learnable, not one: the POOL — the twenty complexity-1 instances difficulty 3
never draws (ten before §2d grew the book), which fit a short shot-list anyway and lose — and
the RATIO, that a complexity-3 survivor is the better bet. Finale, two lines: `___ ties · ___%
of tasks (consistent rules disagreed on the query) · first bucket ___% · last ___% ·
complexity-1 rules priced at ___ over ___ bets`, then `tie oracles · uniform draw ___% ·
plurality ___% · draw-weighted ___%, the Bayes ceiling (difficulty 3 mixes a 12-rule and a
20-rule pool half and half, so a complexity-3 survivor is 20/12 = 5/3 the bet a complexity-2 one
is)`. Two extra finale lines is one more than §3
allows train.c, and the wing gets it here, in the open, for the reason the second line exists:
a ceiling with no number beside it is the kind of sentence this amendment is repairing.

Budget, with inducto's figure corrected to the run that shipped (review's amendment; the old
number belonged to the pre-registered 6,000-task run). dyna, logic and filtro are unchanged at
near 7,000 round trips each — 3,000 resets and 3,000 steps for the sweep, plus the demo's
1,001 resets — and inducto spends 60,000 of each, near 121,000 with its demo, not the 13,000
this line first guessed. At the recording's measured tens of thousands of steps a second that
is a tenth of a second for each sweep and 1.5 s for the curve, so every subcommand still stays
far under g2048's twelve-second line and §4's two minutes holds without renegotiation — the
one number moved by an order of magnitude and the budget it was spending did not.

**WAVE 3B MOVES THIS SECTION'S NUMBERS WITH §2d, AND SAYS WHICH SENTENCES DID NOT MOVE.**
dyna's sweep keeps its three rows, but a task is now three graded queries, so the columns
count queries: 500 episodes and 1,500 graded answers per preset for each arm, the
pre-registered bar 4500/4500, finale `answered 4500/4500 · chance ___/4500 · two
implementations agreed on every query`, and the budget line above moves to near 13,000 round
trips for dyna with its demo — the same order, the same fraction of a second. inducto's fixed
lines were edited in place to the 52-rule book, the 1-3 shot preset and the 12-and-20 pools —
pre-registration may not describe a run that will not ship — but the historical paragraphs
around them still argue from 26, ten-and-six and 5/3, and they are left alone: they are true
sentences about task_inducto.py and about the run that DID ship, and this charter amends by
adding, not by rewriting its own past. The tie arithmetic is re-done, not assumed: §2d's
twins raise the tie rate and the raised shot floor lowers it, so the 60,000-task count stands
only until the re-measured rate is in hand — if ties come back under ~600 the count rises, in
the open, until the tie column holds a thousand-odd decisions, and the recorded header prints
whatever rate was measured. Every wing plate number is re-recorded; the honest-header
discipline — `learns nothing` where nothing learns, the first bucket as its own control — is
unchanged.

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

**Wave 3's recorder changes.** Four more GAMES/PORTS pairs (8821-8824) and four `hand_action`
rows in tools/arcade.sh — `{"answer":"B"}`, `{"answer":"A B C"}`, `{"answer":"1"}`,
`{"answer":"alpha"}` — and oe_probe passes `--past-done` to ALL FOUR, because a one-step
episode makes every probe step after the first a demonstration of §1's after-done rule: kuhn
showed one frozen frame, the wing shows freezing as the episode's normal shape. The canned
answers are fixed here, before any recording exists, and are not tuned to seed 7's tasks: the
frame prints whichever verdict the env returns, and a reward 0 in the hand episode beside the
trainer's 500/500 is the channel shown discriminating, not a blemish to edit out. After the
validate section, a PARITY section with the same skip-in-writing rule, because its oracle
needs reference/synthlm and reference/ is gitignored: tools/synthlab_parity.py holds one
grammar per family — every keyword, separator, op, gate and rule spelling, both vocabularies,
both query forms — strips each of the 100 saved rows to the .py's own evaluation form with
the .py's own rsplit, resets the running env a thousand times over HTTP, and parses both
sides under the one grammar. It prints per family `rows 100/100 · env 1000/1000`, then the
knob line §2c promised: rows sample the DEFAULT ranges at every label (the label quirk,
measured), env moves the knobs with the label. Grammar parity is the whole claim; byte
equality with any frozen row is not claimed, not checked, and not true. The section lives in
the recorder and not in check.sh because `make check` must pass on a stranger's clone, and a
stranger's clone has no reference/.

**Wave 3b's recorder change is one more section: BATTERY.** After PARITY, under the same
skip-in-writing rule (its real-row columns need reference/synthlm-rows), the recorder runs
`python3 interop/exploit_battery.py --tasks 2000 --grade` — the audit's own instrument, ports
9821-9824, one decade above the wing's pins, servers started and stopped by the script — and
appends the four family tables verbatim: the named heuristics on 2,000 of ours per difficulty
beside the 100 real rows, chance and the oracle row under them. The battery grows three
things for the revision — a copy-previous row for ours' dyna multi-query, the 52-rule inducto
book, and the cone-coverage row logic's bound is read from — and its oracle-agreement row
must stay at 100% on both populations, or the run is measuring its own bugs and stops there.
§2d's bars are graded HERE: a heuristic past its pre-registered distance from chance is a red
run the way a failed rule is, and each plate quotes its one contrast line from this section,
which is what licenses the page to print it — site-check's whole-block rule, unchanged.

## 5. The page — site/arcade.html

(Structure superseded: the page's section order, index map, grouped plates and owner-free
synth-lab framing are now specified by `site/ARCADE-IA.md`; the page decisions below stand
as the record of how the plates and their anatomy were arrived at.)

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

**FOUR MORE PLATES, ONE MARKED WING** (wave 3's page decision). The page stays one page and
the plate keeps its anatomy. Between plate 10 and the graded-by-somebody-else section: kicker
`THE SYNTH LAB`, an h2, and a paragraph of at most five sentences that does the framing once —
these four are the environment versions of the owner's four 50M-row synthetic-pretraining
datasets (huggingface.co/datasets/ericflo/dyna-50M, inducto-50M, logic-50M, filtro-50M,
generated by github.com/ericflo/synthlm, both linked); a dataset is a frozen sample and an
environment is the distribution itself; each env computes its own answer and pays exact
match, which is the verifiable-reward shape GRPO-style trainers consume — with the TRL link
(github.com/huggingface/trl; its GRPOTrainer is the tie-in docs/NOT-THE-PROTOCOL.md already
names) in the sentence that says so. **AND A SECOND PARAGRAPH OF AT MOST TWO SENTENCES**,
granted here in the open because the page shipped one and this rule said one paragraph (the
review found the break honest and this sentence short by a paragraph). It carries the wing's
one structural warning — that three of the four runs print `learns    nothing` because these
tasks were built to pretrain a language model and not to be learned by a table, and that only
inducto has a decision in it and only inducto gets a curve. That belongs BEFORE the first
plate and not inside plate 11's caption, because it is the reason plates 11, 13 and 14 have no
curve, and §5's one-lesson-per-caption rule is exactly what stops a caption from carrying it
three times. Wave 2's break stayed at one paragraph and needed to; this one does not, and a
ceiling raised in writing is this charter's mechanism, not an exception to it. Plates 11-14
follow in port order, kickers `PLATE 11 ·
DYNA` through `PLATE 14 · FILTRO`, each with the three-command console (`$ make arcade`, the
server on its pinned port, `$ build/rel/bin/synthlab <env> http://127.0.0.1:882N`), the
recorded demo lines and sweep or curve verbatim, the action / observation / reward / done
table, and a caption. One lesson per caption, assigned here: dyna the demo line (a file is a
sample, the server is the faucet); inducto the honest split (the filter is programmed, only
the bet is learned); logic self-verification (re-derive the reward from the transcript with a
pencil); filtro the architectural note (suppression is attention's problem, a parser never
reads the noise — why this plate shows a sweep and no curve pretends otherwise). The index
table under RUN ONE gains four rows and its lead sentence renames to count both kinds; counts
move with their guards in the recording commit, §5's rule as before: the standfirst,
arcade/README.md, the root README pin (45 -> 50 with a re-run), the meta description, and
`make arcade`'s echo (sixteen binaries), which the recording quotes, which is what licenses
the page to repeat it. And the word "infinite" is budgeted: the wing's framing paragraph may
use it once, with the measured line quoted beside it — everywhere else the number speaks
(`1000 seeds -> 1000 distinct tasks`), because an infinity is a claim about seed space and a
page quotes runs.

**WAVE 3B ADDS ONE SENTENCE PER WING PLATE, AND arcade/README.md CARRIES THE SAME FOUR.**
Each of plates 11-14 gains its §2d delta sentence — the one honest line naming where the
revised distribution deliberately leaves the -50M sets — set beside one battery contrast line
quoted from the recording's BATTERY section, the real column against ours, which is what
makes the delta a measurement instead of a boast. The one-lesson rule holds: the delta
sentence is page content, exactly one sentence, and the caption still teaches only its
plate's own lesson — filtro's lesson may now BE the contrast (the plate that was built to
test separation, showing the reader that on the real rows separation was never required).
The wing's plates re-record whole; inducto's header prints the re-measured tie rate, and no
number outlives the pools that produced it.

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
- dyna: "Reset is the generator: ___ seeds -> ___ distinct tasks at ___ tasks/s, three
  queries a task and every answer graded against one the env computed itself — the 50M-row
  file is a sample of this distribution; the server is the distribution."
- inducto: "The filter is programmed; the bet is learned: exact match on the ties at difficulty
  3 climbs from ___% to ___% as the prior prices the generator's 52 rules from reward alone —
  against a measured Bayes ceiling of ___%, which the run prints beside it and has not
  reached." The ceiling belongs IN the claim (review's amendment): the first version of this
  register let the page assert a ceiling it had not measured, and a claim whose bound is a
  sentence rather than a number is the shape §3 exists to refuse.
- logic: "Two implementations of one spec — the env's evaluator at reset, the client's from
  input_text alone — agreed on ___/___ circuits; a coin scored ___."
- filtro: "___/___ walks with half the context adversarial noise, hops 1 through n-1 — and
  the plate says out loud why there is no curve: suppression is the hard part for attention,
  and a parser never reads stream B at all."
- the wing's contrasts, added by wave 3b and filled only from the recorded BATTERY section:
  filtro "a positional reader that never separates the streams scores 100.0% on the real rows
  and ___% here, against ___% chance"; logic "___% of the printed circuit is the queried
  cone at difficulty 3 — the real rows carry 58.6% and the first port's d3 carried 43%";
  dyna "copy-the-previous-answer pays ___% across the three queries, chance ___%"; inducto
  "output length alone identifies the rule on ___% of tasks — 16% of the real rows".

Refused, everywhere under arcade/ and on the page: "solves" or "solved" said of a LEARNER (§3
— the game's own verb for finding a Wordle answer is the one exemption), "superhuman",
"blazing", any capability word the curve does not show, any steps/s not in recordings.txt,
HTML/SVG charts, screenshots of terminals, emoji, ANSI color. Wave 2 adds its own refusals,
§3's, and they are scoped the same way the solves-ban is: "solved the maze", "reaches Nash",
"at equilibrium", "optimal", "unexploitable" said of a LEARNER — kuhn's claim is a distance
that shrinks and maze's is a walk that shortens, both exactly as large as the recorded
number, while facts about the game's own equilibrium (it pays -1/18) are frame, not
achievement, and stay legal. Wave 3 adds its own, scoped the same
way: "learned" or "learns" said of a programmed solver — the three programmed plates print
`learns nothing` and no document may soften it; "infinite" anywhere the measured
distinct-count is not beside it (§5's budget); and any sentence that says or implies the env
reproduces dataset ROWS — seeds are not row ids, grammar parity is the whole claim, and the
parity section is its measurement. "Solves" stays wordle's word alone; the wing never borrows
it (rows say `exact match`, finales `answered N/N`). Wave 3b adds its own, scoped the same
way: "heuristic-proof", "exploit-free", "ungameable" — the battery grades NAMED readers at a
recorded distance from chance, and no claim may be wider than the named list; and any battery
number used as a comparison without its real-row column beside it — the contrast is the
story, and half a contrast is a boast. Also refused: naming an
upstream environment as though this were it. Upstream's `snake_env` is a marlenv wrapper whose
action is `action` with 0=noop/1=left/2=right over a numpy grid; ours is `turn` with
0=left/1=straight/2=right over a text grid, and pointing an upstream-shaped action at our
server earns a VALIDATION_ERROR. "The same game, written for this protocol" is true and is the
more interesting sentence; "their snake_env, in C" is not true and "drop-in" is not either.
The transcripts are the medium; if a claim is exciting, it is because the recorded number is.

## 7. Wave 4 — the text profile, the schema decision, and the launcher

(§6 is the claim register at the end of §5, which the opening paragraph names and which
never got a heading of its own. This section takes the next free number.)

Nothing new is built here. Wave 4 gives what is already built one promise, records one
decision it declined to take, and adds one target. The complaint behind all three is in
`docs/TRAINING.md`: the three walkthroughs made a reader hand-write the same five things
before they could train anything, and not one of the five was protocol. A table of ports and
action fields. A hand-written Wordle prompt. Action-field discovery. A reset special case.
An episode-return sum. Four of them are on the wire. The fifth is one line of arithmetic.

### 7a. The text profile — the promise the envs now make

All fourteen publish `input_text`, an ordinary observation field with a naming convention
around it. Nothing announces it. `GET /schema` shows `observation.properties.input_text` on
an environment that has one and does not on an environment that does not, and
`"input_text" in obs` gives the same answer one reset later. That is the position
`arcade/connect4.c` already took for `legal_actions`, applied unchanged: the wire spec has
never heard of the field, the schema advertises it like any other, and what an observation
MEANS is the environment's business.

An environment that publishes it promises five things.

1. **It is the whole decision.** The situation, the picture if there is one, and how to
   reply. A consumer pastes it and adds nothing. A field that looked complete and was not
   would be worse than no field at all.
2. **It carries nothing the other fields do not carry.** This is the load-bearing clause,
   and it is what lets a trainer put the field in a prompt without auditing the environment
   for a hole card. Wordle's reveal is the case that tests it: `w->over` guards the word in
   the text and in the `answer` field, and the same guard has to guard both.
3. **Newline-separated plain ASCII**, no trailing newline, in this order: what this is and
   what ends it; the picture, verbatim, if there is one; the situation; the reply, on the
   last line, naming the token and nothing else.
4. **When `done`, the last line states the outcome instead of asking for a move.** §1's
   after-done rule returns the terminal observation repeatedly, and a prompt that keeps
   asking for a move nobody may make is the one thing this field could get actively wrong.
5. **The buffer is counted, not guessed**, in the register `arcade/dyna.c` uses, and the
   count is written above the `#define`.

The field's `description` — published by `GET /schema`, never on the wire — is the same
sentence in every environment that has one: "The whole decision as text: the situation, the
legal moves, and how to answer. It carries nothing this observation does not also carry as a
field."

**THE ASYMMETRY THIS LEAVES, STATED ONCE.** The four task servers end their text with `->`,
the synthlm form, because `tools/synthlab_parity.py` parses it under one grammar per family
and the trailing arrow is part of that grammar. Rewording it would break the wing's only
parity claim to buy consistency of punctuation. The ten games end with a reply line in
English. Both are complete, which is what clause 1 requires; neither is a template for the
other.

**THE PEN IS COPIED TEN TIMES AND NOT SHARED.** `words.h` is still the one file an arcade
file may include, and a shared `arcade/text.h` would be a second exception to §1's first
rule. `words.h` earned its exception by being a dictionary a player is allowed to know; a
bounded-text cursor is not that. splitmix64 is copied ten times here on purpose and this is
the same trade, priced the same way: twenty lines read in place beat an include.

**THE BOARD IS REPEATED, NOT REFERRED TO.** Snake's text carries the grid and maze's carries
the maze, verbatim, beside the `grid` field that already carried them. That is deliberate. A
consumer pastes one field, so "the board is in the `grid` field" would reintroduce the
per-env renderer this wave exists to delete, and summarising instead ("the food is four rows
below") would be worse — that is exactly what `arcade/train.c` computes from `grid` itself,
and the snake plate's caption boasts that it does. The price is the page: snake's and maze's
recorded observation lines are now the two longest in `arcade/recordings.txt`, at about 806
and 926 bytes against wave 3's 720, and both are picture-bound so trimming prose does not
help. §5's plates carry it inside a `wrap` block and no caption changed.

**WHAT IT DOES NOT MOVE, CHECKED.** No figure in `site/arcade.html`'s prose, because
`_prose_of` strips `<pre>` before the figure scan and every byte this adds lands inside a
transcript. No `.c` is added, so README.md's program count stands. No binary is added, so
`make arcade`'s own echo stands. `arcade/train.c` reads wordle's `feedback` and snake's
`grid`, never `input_text`, so no trainer and no curve moved — `make train-wordle` was run
once before the re-record to confirm it.

### 7b. The schema decision — `required` versus a default, and why nothing moved

Recorded because the argument is worth keeping, not because a clause changed. §2c and §2d
stand exactly as written, and `arcade/dyna.c`'s comment stands with them.

**The case for changing it.** `verifiers`' OpenEnv taskset accepts a model reply with no
JSON around it, but only when the action schema names exactly one `required` field. Wordle
declares `required: ["guess"]`, so a bare `crane` works there. The four task servers declare
no `required` key, because their one `answer` field carries a default of `""`, so the same
reply raises. Four small edits would give the wing the same shortcut. And the second half of
that case is true and worth writing down: an unparseable reply does not stop the run, it
deletes the rollout, and the deletion shows only in an error rate nobody aborts on.

Four reasons it was refused, in order of weight.

**One. It would not work for two of the four it was meant to help.** `parse_action` calls
`json.loads` on the reply FIRST and keeps the raw string only on a decode error, so a bare
value arrives typed by JSON. `logic`'s entire answer alphabet is `{"0", "1"}` and both parse
as integers; `POST /step {"action":{"answer":1}}` against `build/rel/bin/logic` returns HTTP
422, measured. `dyna`'s element queries want an index in digits and do the same. The
shortcut would advertise a bare path that is broken for every one of logic's answers.

**Two. It cannot be expressed without diverging from the reference.** `required` is DERIVED
in `src/proto/schema.c`, never declared: a field is required exactly when its `json_default`
is `NULL`, which is how pydantic derives it, and the keyword is omitted entirely when the
list would be empty. A field carrying both a default and a `required` entry is not a
document this implementation can emit, and making it one is a change to the protocol layer
to please one convenience path in one trainer.

**Three. It establishes no rule.** Six environments are defaultable, not four: `snake.c` and
`pong.c` carry `default "1"` on their integer actions, and §2b derives the wing's rule from
snake's. Editing only the four would mark the environments that happen to appear in a
walkthrough, and a schema edited to match a document is the tail wagging the dog.

**Four. The comment it would overturn is right.** A string field is total: every string is a
legal answer, so an absent one is the empty string and scores zero. An absent `col` in
connect4 is not a wrong column — there is no such thing — and the 422 there is honest.

**What was done instead.** The shipped adapters read the schema's SHAPE and not its
`required` list. `interop/openenv_text.py`'s `action_of` sends a string field the raw text,
always, so a bare `0` works for logic and prose scores zero rather than raising.

### 7c. The launcher — `make arcade-up`, and the one fact the wire cannot carry

Every other arcade target starts a server and stops it again, because a target that returns
to the prompt with processes behind it has to be honest about them. These two are the
exception and the manifest is why. `arcade-up` starts all fourteen on the pinned ports,
leaves them running, and writes `$(OBJDIR)/arcade.json` — one object from a server's name to
its base URL. `arcade-down` reads the pidfile it wrote, signals exactly those pids, and takes
both files with it.

**The manifest carries name and URL and nothing else.** Not the action field, not the
episode length, not the concurrency cap. `GET /schema` carries the first, no conformant
environment publishes the second, and the third is the trainer's. A file that guessed them
would be the hand-typed table this wave exists to delete, one directory over and stale in a
new way.

**It carries all fourteen, not the five a walkthrough trains on.** Which servers a reader
wants is a question the schemas answer. A manifest that pre-filtered would be a second
opinion about the arcade with no way to correct it.

**It is not a tracked file and must not become one.** It names ports and a host, both of
which are a machine's business, and it is produced in about a second by a target that also
proves every one of them answered. `build/` is gitignored, so it adds no file to any count
and `make clean` takes it.

**The pins do not move.** `up` reads the same `ARCADE_PORT_*` variables the recording, the
plates and the `train-<game>` targets read, so the manifest cannot disagree with
`arcade/recordings.txt` about where wordle is. `HOST=`, `MANIFEST=` and any single
`ARCADE_PORT_*` override it, and the manifest is written from whatever the run actually
used.

**A partial start leaves nothing running.** An `up` on top of an `up` is refused by the
pidfile's existence, every port is proved free before anything starts, and a server that
fails to answer takes its already-started siblings down with it. The manifest is written
LAST, so its existence is a fact about the arcade and not a hope.

### 7d. What wave 4 adds outside `arcade/`

`interop/openenv_text.py` — the framework-free core — three shipped adapters, and
`make adapters`: four legs of smoke tests that drive them against the running arcade with no
GPU and no model.

**They live in `interop/`, not under `arcade/`.** tools/check.sh rule 19d `cmp`s §0's banner
against every arcade source and its file set is `.c` and `.h`, so a `.py` here would be an
unmarked file inside the directory whose whole point is that it is marked. These are
consumers of the protocol, not environments, and §1's first rule is one file, one `oe_main`.

**`make adapters` skips when the arcade is absent, in writing.** §0's narrowed promise is
that deleting this directory changes no corpus case, oracle verdict or generated ledger, and
`make interop`'s eighth oracle keeps it by skipping without `build/rel/bin/bandit`. The new
target follows that pattern exactly: a missing binary is a SKIP and never a FAIL, and every
skip names the missing thing and the command that supplies it. Its first leg reads source
and needs nothing at all, so the target is never silent.

**It is not an oracle and does not wear the label.** tools/check.sh rule 22f derives the live
oracle count by grepping `oracle N:` in `tools/interop.sh` alone, and eleven documents
restate that number. These legs test adapters we wrote against environments we wrote, which
is a smoke test and not an independent judge. Calling it one to buy a number is the
salesmanship §5's refusals list exists to prevent. One leg is different in substance and not
in labelling: it puts upstream's own `MCPHarnessAdapter` in front of our session, over a
real WebSocket, and asserts the episode return the harness reads back.

**The target says in writing what it did not test**, on every run and not only on a skip: no
optimizer step is taken, every reply is scripted, no prime-rl run is executed, and no
tokenizer is exercised. A green run says the session halves work. It does not say a model
learned anything, and the gap between those two sentences is where a reader's trust goes if
nobody names it.

## 8. Wave 5 — eight text-first math environments

This section is the current specification for `measure`, `algebra`, `change`, `space`,
`discrete`, `chance`, `evidence` and `reason`. It adds eight servers and one client,
`mathlab`, on ports 8831-8838. The earlier fourteen-server recording remains the source for
the arcade page; the math wing has its own shorter, generated `math-recordings.txt`.

The design was reviewed before code existed. The first list was eight familiar school
subjects. Four isolated reviews found the same weakness: several names promised much more
symbolic mathematics than a small trusted grader could honestly check, while graphs,
recurrences and algorithms had no home. This is the corrected split:

- **measure** — quantities, units and practical models;
- **algebra** — expressions and complete solution sets;
- **change** — functions, rates, accumulation and extrema;
- **space** — coordinates and linear transformations;
- **discrete** — recurrences, paths and finite counting;
- **chance** — finite probability and conditioning;
- **evidence** — tables, aggregation and descriptive statistics;
- **reason** — proof or countermodel certificates in a small formal system.

Geometry and linear algebra share `space` because both ask what a transformation preserves
or changes. `discrete` gets its own server because a shortest path is neither a probability
question nor a proof exercise. Probability and statistics stay separate: `chance` begins
with a known random process; `evidence` begins with observed rows.

### 8a. The common episode

Every reset accepts `{"seed": N, "difficulty": 1|2|3}`. A missing or out-of-range
difficulty reads as 1. The task is complete in `input_text`; its last lines name a bounded
answer grammar. The action is one defaultable string field, `answer`. The first answer ends
the episode and pays integer 1 or 0. After done, another step returns the frozen terminal
observation, null reward and done true. The canonical answer is empty while live and
revealed only after done.

The prose and the compact `Data:` line say the same thing in two useful voices. The prose is
there for a person or model encountering the mathematics naturally. The Data line removes
any doubt about units, domains, ordering, replacement, missing values or matrix layout. It
is not hidden metadata: it is part of the text the learner sees.

Answers are deliberately small typed languages — integers, reduced fractions, coordinate
pairs, complete root sets, or certificates. No server executes an answer, accepts NaN, asks
a CAS to compare arbitrary expressions, or sends prose to another model for judgment. A
bounded string slice is checked before any parser reads it. ASCII whitespace at the two
ends is ignored where the answer is canonical; `reason` parses the whole certificate and
checks its meaning.

**The wave-5 size budget is 460 lines per math server and 1,100 for `mathlab`.**
Tables and a certificate checker need more room than a bandit; the reader needs eight
independent solvers precisely because sharing the environments' answer code would make its
green result circular. The longest server at landing is `reason.c` at 444 lines and the
reader is 1,053. Those ceilings leave a little room for repairs without inviting a general
computer algebra system into either side.

### 8b. What difficulty means in the first release

The first release is narrower than the long-term subject names, on purpose.

- `measure`: rate, proportional scaling, then time conversion with an optional pause.
- `algebra`: one linear equation; then unique two-variable systems; then monic quadratics
  with two distinct integer roots.
- `change`: a polynomial derivative at a point; then an exact definite integral; then a
  global maximum on a stated compact interval.
- `space`: squared distance; then a matrix-vector image; then area under a nonsingular
  linear transformation.
- `discrete`: recurrence evaluation; then a shortest path in a small directed acyclic
  graph; then constrained labeled selection without order.
- `chance`: one draw; then dependent draws without replacement; then conditioning.
- `evidence`: aggregate rates; then weighted means; then medians with an explicit missing
  value rule.
- `reason`: a Horn-rule chain grows from two through four inferences, with two rules whose
  unreachable premise makes them honest distractors.

Within a preset the family is sampled rather than fixed: level 2 includes levels 1 and 2,
and level 3 includes all three. This prevents the difficulty number from revealing the
operation. The knob is a curriculum control, not a claim about human difficulty; observed
success is what may eventually calibrate that.

Deferred work is named rather than implied: affine units, significant figures, parameter
partitions, arbitrary symbolic limits and integrals, synthetic diagram proof, general
eigenstructure, stochastic processes, inferential statistics and induction are not in this
release. Each needs a new exact representation and verifier before it earns a task family.

### 8c. The grader and its independent reader

The environment constructs a valid problem and computes its own canonical answer.
`mathlab.c` implements the other half from scratch. It copies only `input_text`, parses what
was printed, recomputes the answer and submits it over the WebSocket. It does not read the
live answer field, task kind or hidden state.

Before a sweep, `mathlab` sends an integer where the schema requires a string and requires a
recoverable `VALIDATION_ERROR`; it then sends a 511-byte string and requires an ordinary
zero reward. For every sampled task it performs six more checks:

1. the answer field is empty before the task is graded;
2. its independently computed answer receives reward 1;
3. the terminal reveal equals that computed answer;
4. a second reset with the same seed and difficulty is byte-identical;
5. the correct answer with a trailing suffix — a deliberately plausible near miss — receives
   0;
6. a step past done receives null reward with the same terminal observation.

`reason` is stronger than an exact-string comparison. A submitted proof names rules in
application order; the server replays each from facts already established and accepts any
sequence that reaches the claim. A submitted countermodel assigns every atom; the server
checks every fact and implication and requires the claim to be false. The revealed answer
is one valid certificate, not the only valid certificate.

`make math-<name>` runs 300 tasks through these checks and stops the server.
`make record-math` runs all eight and writes the hand transcripts and tables to
`math-recordings.txt`. `make math-up` leaves the eight running and writes
`build/rel/math.json`; its pidfile is separate from `arcade-up`, so either group can be
stopped without touching the other.

### 8d. Entropy, shortcuts and honest claims

Large random numbers are not mathematical diversity. The stable instructions and return
grammar are supposed to be predictable; the quantities, structures and certificates are
not. `mathlab` therefore reports repeated `input_text` hashes inside each preset and fails a
run when more than one prompt in ten repeats there. A few exact collisions are ordinary; a
dense cluster is a generator defect, not something an infinite faucet may explain away.

The first adversarial checks are built into every `mathlab` run: wrong JSON types are refused
without killing the session, long strings are bounded, a correct prefix with junk scores
zero, prompt replay is identical, and terminal reward cannot be harvested twice. The
`reason` observation says only `proof_or_countermodel`; an earlier draft exposed which
certificate was needed and was rejected as an answer-class leak. Release review also runs
the obvious family shortcuts by inspection: last-number and
unit-dropping for `measure`, planted-root and incomplete-set answers for `algebra`, local
instead of global extrema for `change`, row/column confusion for `space`, greedy-edge
choice for `discrete`, replacement and unconditional answers for `chance`, averaging
averages for `evidence`, and bare true/false labels for `reason`.

This wing does not yet call itself a benchmark and does not claim that a model learned
mathematics. The committed recording proves deterministic generation, independent textual
solvability, live rewards and terminal behavior. Learning and transfer require separate
experiments, held-out semantic structures and human-written tasks; those claims wait for
that evidence.
