# arcade/CHARTER.md — the arcade charter

Binding on every agent that builds under `arcade/`. Where this file is silent, CONVENTIONS.md
and site/BRIEF.md decide; where it conflicts with either, fix it here first. The commission in
one sentence: five environments people compile and train against for real, one trainer that
visibly learns over the real WebSocket, and a site page whose every number is recorded output.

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
where make test asserts it*, because the counter behind README.md's `40 programs` counts
`arcade/*.c`. `make site` fails too, on the missing README and recording. Those are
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
  builds all six, and depends on `oe_probe` too, because every plate on the page pokes a
  server with it before training. `make check`, `make test` and `make site` stay green after
  every merge. Size, soft: envs <= 300 lines (snake, g2048 and
  wordle may reach 360), train.c <= 1700; words.h is excluded from counts. The two ceilings
  were 350 and 1200 and are raised here rather than quietly exceeded — the closer's
  amendments, and then the review's, spend most of their lines on comments that name what an
  earlier version got wrong (the tick, the baseline's own best tile, the bar scale), which is
  the one kind of length this charter's fun allowance is for.

## 2. The five, exactly (ports 8801-8805 are the recording pins)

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

## 3. The trainer — one binary, five subcommands

One file, `arcade/train.c`, binary `train`: five algorithms side by side, one curve printer,
one clock. It speaks `<openenv/openenv.h>` and nothing else of ours (plus `words.h`, §2);
features come from observations alone, and training happens over the real WebSocket — the
whole point. `train <env> [URL] [--episodes N] [--seed N]`: URL defaults to
`http://127.0.0.1:8000`; episodes and seed default to §2's recording values, so quoted
commands stay short. Before training it GETs `/metadata` and refuses a mismatched name (exit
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
(closer's amendment): four of the five learn across episodes and print exactly the header
above, while bandit's player is new every episode, so its learning is inside one and its
rows are `pulls` / `avg payout`. The range column is twenty characters wide whatever the
episode count, so a five-digit run does not shift the number column. Bars are
`round(40 * (avg - min) / (max - min))` hashes over bucket averages; if max == min, one `#`
each and the header says `curve` with no span. THE HEADER NAMES THE SPAN (review's
amendment) because a min-max scale that does not say so flatters the smallest improvement on
the page: wordle's 3.06->3.16 and snake's -0.76->8.05 otherwise draw the same forty hashes.
The finale counts step calls only, timed by CLOCK_MONOTONIC around the whole loop,
resets included. One extra per-env finale line is allowed and must be computed facts (§2).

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
beside it disproves is worse than a scoped one that holds.

## 4. Recording — where every published number is born

`make record-arcade`: per env, start the binary on its pinned port, wait healthy, run
`train <env> http://127.0.0.1:880N`, kill the server. It writes `arcade/recordings.txt`: the
two `$ ` command lines, then the trainer's stdout verbatim, a blank line between envs.
Then two sections whose judge is not ours (closer's addition, both skipping in writing when
the reference virtualenv is absent): `openenv validate` run against bandit and snake, and
the same trainer at the same seed pointed at `interop/bandit_env.py` — arcade/bandit.c
ported onto the reference's own create_app under uvicorn — which prints a steps/s ratio
only after diffing the two curves and finding them identical. Committed, regenerated only
by this target, and the sole source of every number and transcript line on the arcade page
— site-check already refuses a quoted line the file does not contain, and now refuses a
block that reorders one (§5). Budget: the whole run finishes in about a minute.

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
In order: (1) h1 `The arcade`; standfirst, plain-first: "Five small game servers built on
the OpenEnv protocol, and one trainer that learns to play them over a real WebSocket. Every
transcript and number on this page is the recorded output of programs in `arcade/`." Mono
byline `built on the protocol · not part of the teaching core · Apache-2.0`. (2) The
boundary in three sentences, the banner quoted, links to `envs/` and the README door —
`arcade/README.md`, rendered at `arcade/index.html` like every sub-README. (3) Five plates
in §2's order, each: kicker `PLATE N · SNAKE`; two sentences (what it is, what learning it
shows); a three-command `console` pre quoted from recordings.txt (`$ make arcade`,
`$ build/rel/bin/snake --port 8803 &`, `$ build/rel/bin/train snake http://127.0.0.1:8803`);
the recorded header, curve and finale verbatim; a small mono table of action / observation /
reward / done (page content, not transcript); a caption naming the assertion and its failure
mode, ending `— make record-arcade; site-check refuses any line arcade/recordings.txt does
not contain.` (4) Closer, aspirational and checkable: these are the fast twins of upstream's
snake_env, RL-training-2048 and wordle-GRPO material — twins, never the things themselves,
because the action names here are ours (§6); `max_sessions` (default 8) parallel
rollouts; bring a real learner and the server will not be the bottleneck. Links: upstream,
docs/TOUR.html, arcade/index.html. BRIEF.md's tokens and COPY-RULES.md bind the page whole —
fun is the material itself, a snake learning in a terminal, never the adjectives.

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
- the pair, added by the closer: "upstream's own client trains arcade/bandit.c (make
  interop, oracle 8), and our trainer trains the same game on upstream's own server
  (make record-arcade) — ___ steps/s against ___, one game, two implementations."

Refused, everywhere under arcade/ and on the page: "solves" or "solved" said of a LEARNER (§3
— the game's own verb for finding a Wordle answer is the one exemption), "superhuman",
"blazing", any capability word the curve does not show, any steps/s not in recordings.txt,
HTML/SVG charts, screenshots of terminals, emoji, ANSI color. Also refused: naming an
upstream environment as though this were it. Upstream's `snake_env` is a marlenv wrapper whose
action is `action` with 0=noop/1=left/2=right over a numpy grid; ours is `turn` with
0=left/1=straight/2=right over a text grid, and pointing an upstream-shaped action at our
server earns a VALIDATION_ERROR. "The same game, written for this protocol" is true and is the
more interesting sentence; "their snake_env, in C" is not true and "drop-in" is not either.
The transcripts are the medium; if a claim is exciting, it is because the recorded number is.
