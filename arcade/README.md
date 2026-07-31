# arcade/ — fourteen environment servers you can train and verify against

```sh
make arcade            # sixteen binaries: ten games, four task servers, two clients
make train-cartpole    # start it, train against it over a WebSocket, print the curve
make task-dyna         # start one task server, mint tasks against it, print the sweep
make record-arcade     # all fourteen, end to end, into arcade/recordings.txt
```

The second command runs 2000 episodes over a real WebSocket in a few seconds and
prints a learning curve made of hashes. Nothing in this directory is mocked,
stubbed or replayed: the trainer opens a real socket to a real server and plays
until the numbers move. While it plays it says where it has got to, on stderr,
so a twelve-second run is not twelve seconds of silence.

**This directory is the ecosystem side of this repository's own boundary.**
[`../envs/`](../envs/README.md) teaches the protocol and is corpus-coupled — its
bytes are diffed against captured recordings, so those files may not change.
These are built *on* the protocol and are free. Delete the directory and no
corpus case, oracle verdict or generated ledger changes.

That is why every file here opens with the same seven-line banner, and why the
banner is the first thing a reader sees — `tools/check.sh` `cmp`s those seven
lines against [`CHARTER.md`](CHARTER.md)'s copy in every arcade source, so the
marking cannot drift file by file:

> ARCADE — built ON the OpenEnv protocol, not part of the teaching core. `envs/`
> is the other side of this boundary: corpus-coupled oracles that may not change,
> because tests diff their bytes against recordings. Delete this directory and no
> corpus case, oracle verdict or generated ledger in this repository changes: the
> one oracle that names a file here skips without it. These are ordinary
> downstream environments, written with the same public API any stranger gets:
> `<openenv/openenv.h>`, `oe_main`, and nothing else.

**What deleting it does cost, exactly.** The sentence above says *proof* and
means it, because the experiment has been run — `mv arcade /tmp && sh
tools/check.sh` — and it is not free. Two of `make check`'s **document** rules
point here, both named by the line they print:

- *every citation resolves, in the index and not only on disk* — the root
  README links here twice and [`../docs/TOUR.md`](../docs/TOUR.md) once, and a
  link to a directory that is gone is a dead link.
- *the check sum is stated only where make test asserts it* — the root README
  states `50 programs`, and the producer behind that number counts `arcade/*.c`.

`make site` stops too, because this file is a registered page and
[`recordings.txt`](recordings.txt) is the arcade page's quoted source. Remove
the directory and those lines move with it. What does not move: `make test`
prints the same 11,200 checks and `t_replay` the same 103 cases, because no
corpus case, no oracle verdict and no conformance figure touches this
directory. `make interop`'s eighth oracle is the one place the arcade appears
in a suite, and it *skips* when the binary is absent.

(Rules are cited by name and never by number. Their ordinals shift the moment
anybody adds a rule above them — which is what adding 19d and 19e did — and a
number that drifts silently is the whole defect this repository is built
against.)

## The ten games, and the port each one is recorded on

| File | Environment | Port | Action | The interesting part |
|------|-------------|------|--------|----------------------|
| [`bandit.c`](bandit.c) | `BanditEnvironment` | 8801 | `{"arm": 0..9}` | ten Bernoulli arms; the smallest complete learning loop there is |
| [`cartpole.c`](cartpole.c) | `CartPoleEnvironment` | 8802 | `{"push": 0/1}` | the Barto-Sutton-Anderson equations, Euler-integrated |
| [`snake.c`](snake.c) | `SnakeEnvironment` | 8803 | `{"turn": 0/1/2}` | a grid as text, a growing tail, and food |
| [`g2048.c`](g2048.c) | `Game2048Environment` | 8804 | `{"dir": 0..3}` | the real merge rules, one merge per tile per move |
| [`wordle.c`](wordle.c) | `WordleEnvironment` | 8805 | `{"guess": "crane"}` | the two-pass colouring, so duplicate letters behave |
| [`blackjack.c`](blackjack.c) | `BlackjackEnvironment` | 8806 | `{"hit": 0/1}` | a reward you can only sample, and a dealer with no choices |
| [`maze.c`](maze.c) | `MazeEnvironment` | 8807 | `{"move": 0..3}` | the world is the seed: a maze carved fresh at every reset |
| [`pong.c`](pong.c) | `PongEnvironment` | 8808 | `{"paddle": 0/1/2}` | where the ball meets the paddle changes where it goes |
| [`connect4.c`](connect4.c) | `Connect4Environment` | 8809 | `{"col": 0..6}` | the opponent lives *inside* the env and moves after you do |
| [`kuhn.c`](kuhn.c) | `KuhnPokerEnvironment` | 8810 | `{"bet": 0/1}` | private information on a public wire, and one session playing both seats |

[`words.h`](words.h) is the one header an arcade file may include: 1466 common
five-letter words typed into this repository — not downloaded, not scraped, not
lifted from another program's list — so the table ships under this repository's
own licence and building the arcade needs no network and no data file. The
environment and the trainer read the same list, because a player knows the
words — the secret is the answer. `make check` rule 19e reads the shape back:
lowercase, five letters, strictly ascending, at least eight hundred entries.
The order is load-bearing, because `reset {"seed": N}` answers with
`ARCADE_WORDS[mix(N) % N]` — insert one word and every seed picks a different
answer, which is how the committed recordings go stale.

The second five arrived as a wave, and none of them is another of the first
five. Blackjack's reward can only be *sampled*, so the method is Monte Carlo
rather than a bootstrap. Maze builds its world out of the reset seed — an
iterative depth-first carve over a 7x7 cell grid, which produces a spanning
tree and therefore a walkable path for *every* 64-bit seed, a guarantee the env
description states because a procedurally generated environment that cannot
promise a way out is a slot machine wearing a maze costume. Pong's metric *is*
the game: the return is the rally. Connect four holds an opponent, so the env
does something between your action and your observation. And Kuhn poker is not
Q-learning at all.

## The four of the synth lab, and the port each one is recorded on

| File | Environment | Port | Action | The interesting part |
|------|-------------|------|--------|----------------------|
| [`dyna.c`](dyna.c) | `DynaEnvironment` | 8821 | `{"answer": "B"}` | state tracking: the answer is in no part of the text, only in the replay |
| [`inducto.c`](inducto.c) | `InductoEnvironment` | 8822 | `{"answer": "A B C"}` | fifty-two hidden rules in lookalike pairs, and shots that may not pin one down |
| [`logic.c`](logic.c) | `LogicEnvironment` | 8823 | `{"answer": "1"}` | a boolean circuit, and a reward you can re-derive with a pencil |
| [`filtro.c`](filtro.c) | `FiltroEnvironment` | 8824 | `{"answer": "alpha"}` | two interleaved graphs over disjoint vocabularies; walk one, ignore the other |

**These four are not games, and they are the reason the directory stopped
saying "ten".** They are the environment versions of four synthetic-pretraining
datasets published by this repository's owner —
[dyna-50M](https://huggingface.co/datasets/ericflo/dyna-50M),
[inducto-50M](https://huggingface.co/datasets/ericflo/inducto-50M),
[logic-50M](https://huggingface.co/datasets/ericflo/logic-50M) and
[filtro-50M](https://huggingface.co/datasets/ericflo/filtro-50M), fifty million
rows apiece, generated by [synthlm](https://github.com/ericflo/synthlm) — and
the commission was one sentence: *I don't like the idea that it's a dataset
instead of an environment where we could generate infinite data.* A dataset is
a frozen sample; an environment is the distribution. So `reset {"seed": N,
"difficulty": 1|2|3}` mints a task no file has ever held, the env computes the
answer it will grade against in the same call, and the episode is one step
long — text in, answer out, `reward` 1 on exact match and 0 otherwise, `done`
true — for three of the four. `dyna` is the exception and takes three steps,
because its training rows ask three questions of one arrangement and an
environment can ask them one at a time instead of printing the answers inline.
The recorded run opens by measuring the faucet — a thousand seeds, a thousand
distinct `input_text` values, zero repeats, judged by a 64-bit FNV-1a hash —
and the same seed twice comes back byte-identical.

These are **original C implementations of the owner's own task specifications**,
written from the four `task_*.py` files and from a hundred published rows per
family. Nothing is vendored: `reference/` is gitignored, no Python is copied,
and the claim is grammar — the same keywords, separators, operation names, gate
names, rule names and query forms a dataset row uses, with the answer held back
the way that generator's own evaluation form holds it back. It is *not* claimed
that seed N reproduces row N. Nothing here replays Python's Mersenne Twister,
and a seed is not a row id.

**The difficulty knob is real here, and in the published files it was not.**
Each `task_*.py` defines three presets, and each of these four implements the
ones its own `generate_dataset` names — dyna 5-7/8-12/13-20 elements over
20-30/25-40/40-60 operations (the op column is raised, and the section below
says by how much and why), logic 3-4/4-5/5-6 inputs at cone depth 2-3/3-5/5-8
with XOR probability .10/.30/.50, filtro 5-8/8-12/10-15 nodes, inducto
4-6/2-4/1-3 shots over rule complexity {1}/{1,2}/{2,3}. The frozen
datasets carry a `difficulty` column, but their generator called
`generate_sample()` with no arguments, so every published row drew its knobs
from the default ranges whatever its label said. Here `{"difficulty": 3}`
actually moves them.

The warts of the *interface* are copied rather than improved, which is what
implementing somebody else's specification means: a difficulty that is not 1, 2
or 3 reads as 1, because the Python does
`difficulty_configs.get(level, configs[1])`; the shots inducto shows are not
deduplicated and may leave a rule ambiguous; and `POST /reset` still validates
only `seed >= 0`, so `difficulty` rides the same door `seed` does. What a reset
parameter *means* is the environment's business, which is `legal_actions`'
lesson pointed the other way.

That inducto wart has a number, and it is printed rather than left qualitative.
The shot range is `task_inducto.py`'s own, 1-3 at difficulty 3, so this is the
only population that ever shows a one-shot prompt — 33.6% of difficulty-3 tasks
— and on 3.1% of difficulty-3 tasks the rules still consistent with every
example disagree about the query. The answer is never in doubt (the environment
applies the rule it drew), and a solver that keeps every consistent rule and
bets among them caps at 98.3% there. That residue is deliberate: it is the tie mass
`arcade/synthlab.c` learns to price, eleven of every twelve of those ties come
from the one-shot draws, and `CHARTER.md` §2d records the pre-registered
alternative — a 2-3 floor — and why it was not shipped.

## Where these four deliberately leave the datasets, and what it bought

Parity says our text parses the way a published row does. It says nothing about
whether the text is worth parsing — and `interop/exploit_battery.py` went
looking, running named cheap solvers over 2,000 fresh tasks per family per
difficulty and over 100 published rows per family, with every real row first
stripped to its own `task_*.py` evaluation form. Where the original design paid
those solvers, the generator here was re-cut. One sentence each, and the
measurement that made the case; `make record-arcade` prints all four tables and
grades the charter's pre-registered bars, and a named reader more than four
points above the sharpest cheap baseline turns the run red.

- **filtro.** The -50M rows print stream A's cycle in walk order — the A-links
  chain end-to-start on 100.0% of published rows — so `hops=k` collapses into
  "read k edges further down the list" and a positional reader that never
  separates the streams scores 100.0% without doing the task. This env shuffles
  each stream's emission order and draws `hops` uniform on 1..n-1 instead of
  from a preset window, and the same reader scores 18.4% at difficulty 3
  against 19.4% for a guesser that reads nothing but the hop count.
- **logic.** Every gate's truth table is lopsided — AND answers 1 on one row in
  four, OR on three — so a circuit whose input bits are drawn before its answer
  hands the queried gate its operator's bias, and reading ONE token, the name of
  the last gate defined, pays 66.0% on the published rows against a coin. This
  env draws the answer bit first and the inputs last, uniformly among the
  assignments that produce it, and redraws a queried gate no input bit can move
  — 17.0% of published rows, 0.0% of ours: the same reader pays 51.4%, 49.9% and
  48.7% here. The same construction also draws the cone first and pads outward
  under a cap, so the printed circuit is at least 70% cone at every difficulty —
  73.8% at difficulty 3 against 55.7% for the published rows at difficulty 3,
  58.6% across all of them.
- **dyna.** The -50M training rows ask three queries of one arrangement and
  print every answer inline, which is a pretraining format an environment may
  not reproduce. This env asks the same three one step at a time with no answer
  in any prompt, no two of them naming the same place in the final arrangement,
  and grades each on its own step, so a task pays 0 to 3. The reader that inline
  format feeds — copy the previous answer — pays 7.5% on the published rows and
  0.0% here; distinct questions buy that zero and cost +0.9 points to the
  guesser that inverts it, which the battery prints as `uniform-minus-previous`.
  And the operation counts are raised — 20-30/25-40/40-60 against the spec's
  5-10/10-20/20-50 — because a short run of permutations does not mix: summing
  the rotations while ignoring SWAP and REVERSE outright is O(1) arithmetic on
  numbers already in the prompt, and it pays 16.0% against 12.1% chance on the
  published rows and 28.4% against 17.0% at the spec's own difficulty 1. At the
  counts shipped here it pays 16.4%, 9.8% and 6.3% against chance of 17.0%,
  10.2% and 6.2%. And the pair of queries that is one question read from both
  ends — a position and the element standing at it — is 40.0% of published
  episodes and 0.0% here.
- **inducto.** The -50M inventory's output lengths pin the rule outright on
  16.0% of published rows, because some length classes have a single member.
  This env declares fifty-two rules where the datasets have twenty-six — every
  published rule kept, and one more added for each, placed so that every output
  length in every pool has at least two producers, the tightest class holding
  exactly two — so identification by length alone falls to 0.0%, and the twins
  raise the tie rate the wing's one learner is trained on to 3.1% of tasks at
  difficulty 3.

The added names — ten, ten and six, one per published rule in each pool — are
this repository's own and are spelled the way the published ones are; no document here passes them off as the dataset's. And
one collision is inherited rather than introduced: `SWAP_PAIRS` and
`REVERSE_CHUNKS_2` are the same function under two of the dataset's own names,
which is why a constant guess of that shape is worth more than one rule's draw
mass. Dropping either name would have been dodging the task rather than
hardening it.

## Every one of them obeys the same five rules

1. **One file, one `oe_main`.** No arcade file includes another, except
   `words.h`. What each program gets from the library is what any stranger gets
   after `make install`: sixteen routes, `GET /schema`, WebSocket sessions,
   request validation, the production flag.
2. **`reset` reads `{"seed": N}`** and reseeds everything from it. Absent or
   wrong-typed means zero, so a run with no seed is still reproducible.
3. **The randomness is ours.** splitmix64, six lines, one copy per file. No
   `rand`, no clock, no `/dev/urandom` — an environment that reads a clock
   cannot be replayed, and replay is the whole point.
4. **After `done`, a step returns the terminal observation unchanged**, with
   `reward` null and `done` true. A trainer bug then shows up as a flat line
   rather than a haunted curve.
5. **A bad discrete action is an error, not a default.** An out-of-range `arm`,
   `push`, `dir` or `col` sets the session's error string and returns
   `OE_EENV`, which is the protocol's `EXECUTION_ERROR` frame, exercised
   honestly. `connect4.c` adds the one case none of the others had: a `col` in
   range but *full* is refused too, which is why that observation publishes the
   legal set. This rule binds nothing in the synth lab, and the reason is that
   none of those actions is an integer: `answer` is a string, a *missing* one
   reads as empty, and an empty answer scores zero. There is no illegal answer
   there, only a wrong one — so those four servers have no `OE_EENV` path at
   all. A *wrong-typed* one is the other case and never reaches them:
   `{"answer": 5}` is a `VALIDATION_ERROR` raised by the framework, because a
   string field takes no coercion — the number 5 is not the string `"5"` to
   this protocol — so it is refused at the door with an HTTP 422 and scores
   nothing rather than zero. The two are worth keeping apart, and the `seed`
   sentence above is why: `seed` is an *integer*, it does coerce, and a
   wrong-typed one really does read as zero.

**And `legal_actions` is not a protocol field.** It is an ordinary observation
member that [`connect4.c`](connect4.c) invented because its action space shrinks
as columns fill. The wire spec has never heard of it; the schema advertises it
like any other field; the trainer reads it out of the observation like any other
field and masks its choice with it. Upstream's own connect4 environment
publishes one because its author had the same problem, not because a standard
told either of us to. The protocol carries observations — what an observation
*means* is the environment's business, and this is the clearest example of that
line in the repository.

## `train.c` — one client, ten learners

```console
$ build/rel/bin/train --help
```

One binary, ten subcommands, one curve printer, one clock. It speaks
`<openenv/openenv.h>` and nothing else of ours: it links no environment and
includes no environment's header, so every feature it uses arrived as JSON over
the socket. That is the constraint that makes the whole thing a demonstration
rather than a diagram — the same binary would train an eleventh game written in
Python.

Before it trains, it fetches `GET /metadata` and refuses a server whose
environment name is not the one it was asked for. A trainer that grades the
wrong game silently is worse than one that will not start.

The algorithms are deliberately small and are named on the first line of every
run: epsilon-greedy for the bandit; tabular Q-learning for cart-pole, snake,
2048, the maze and pong; every-visit Monte Carlo control for blackjack;
afterstate values, masked by the observation's `legal_actions`, for connect
four; for Wordle a programmed deduction with an epsilon-greedy choice of opening
word; and for Kuhn poker outcome-sampling regret matching, which is the only
learner here that is not estimating a value at all. Each run prints what it
*learns* and what it *does not*, and no run claims to solve its game. Wordle's
finale does say `solved 99.0%`, and that is the game's own verb for finding an
answer, reported for the programmed deduction — not a claim about the curve,
which is only ever about the opening word.

The curve's header names what its bars span, because the bars are scaled between
the run's own smallest and largest bucket. Forty hashes means "the top of this
run", not "good": Wordle moves the return from 3.06 to 3.16 and snake from -0.76
to 8.05, and both draw the same last bar. The numbers beside them carry the size.

**One curve on that page wins downward.** Kuhn poker's value is
*exploitability* — how much a best response would take off the average strategy,
in chips per hand — so falling is the good direction, and a chart that let a
tall bar mean the worst bucket would be lying by layout on a page where nine
plates read tall as best. That game declares its value falls; its bars fill
toward the run's own best bucket and its header writes the span top-first,
`(bars span 0.13 down to 0.02)`. Forty hashes keeps one meaning everywhere —
the best this run reached — and the words `down to` name the direction.

## `synthlab.c` — the other client, and why it is not a subcommand of the first

```console
$ build/rel/bin/synthlab --help
```

`train.c` stands at its own ceiling and the wing is a different algorithm
family, so it got its own file rather than four more subcommands. No member of
it keeps a table of values, none of them discounts, and three of the four learn
nothing at all: the family's algorithm is *parse, compute, verify*. It shares
nothing with `train.c` but the idiom, and the few dozen lines of session and
printing it needs are duplicated, because duplication is this directory's price
for having no plumbing.

Every subcommand prints the generation demo first — a thousand resets, hashed
and counted, the same seed twice compared byte for byte, and the rate over the
socket — because that is the measurement the whole wing exists to make.

Then, per family, the honest artifact and nothing more:

- `dyna`, `logic` and `filtro` print a **sweep**, one row per preset, with the
  knob ranges beside the result: the programmed solver's exact-match count, a
  seeded guess of the right shape beside it, and the rate. The columns count
  ANSWERS and not episodes, which is why dyna's read 1500 where logic's and
  filtro's read 500 — three questions a task. The solver's bar is
  pre-registered at every answer of every preset — both it and the environment
  implement one specification, so any daylight between them is a defect to fix,
  never a result to publish. Their run header's second line reads
  `learns    nothing`, in those words, and no document here softens it.
- `inducto` prints a **curve**, and it is the wing's only one. The consistency
  filter is programmed — apply all fifty-two rules to every shown example,
  keep the ones that match — and what is learned is which survivor to bet on
  when they disagree, from reward alone. The x axis is those ties rather than
  the tasks, because a task with a single survivor carries no decision. Its
  first bucket is its own control: exploration starts at 1.00, so the first
  bucket *is* the uniform tie-break baseline, and no second run is invented to
  stand beside it.

The ceiling is Bayes' and the claim never exceeds it — **and uniform is not the
ceiling**, which is what this paragraph used to say. The generator does not draw
uniformly at difficulty 3: it picks a complexity from {2, 3} half and half and
only then a rule uniformly inside that pool, and the pools are twenty rules and
twelve — the published ten and six, each doubled by the lookalikes above — so a
complexity-3 rule arrives 5/3 as often as a complexity-2 one, which is the
published ratio kept. The Bayes tie-break is therefore the *draw-weighted*
argmax over the survivors' answers, not the uniform one. So the run measures the
ceiling on its own ties instead of asserting it: the finale's second line scores
three oracles over the same 1890 ties — a uniform draw among survivors pays
45.3%, a plurality of them 46.1%, and the draw-weighted argmax 68.0%. That last
is the ceiling; the curve's last bucket is 64.0%, below it, which is honest
headroom and not an embarrassment. Two things are learnable, and the prior finds
both from reward alone: the *pool* — the twenty simplest rules the hardest
preset never draws, which fit a short example list anyway and lose, priced at
0.19 — and the *ratio*, that a complexity-3 survivor is the better bet. The oracles never touch the learner;
they read the revealed answer only to score, which is the same licence the maze
trainer's shortest-path line has.

## The recording

`make record-arcade` starts each of the fourteen servers on its pinned port,
drives one episode by hand with `oe_probe`, runs a client against it (`train`
for the games, `synthlab` for the task servers), stops the server, and writes
the whole session to [`recordings.txt`](recordings.txt). That file is the only
source of the numbers on the arcade page of the site: `make site` refuses to
publish a transcript line the recording does not contain, refuses a block that
reorders one, and refuses a figure in that page's prose the recording never
printed.

The runs replay exactly — same seed, same actions, same observations — so
re-recording changes only the wall-clock figures, which are measured and
therefore move. The whole run takes well under a minute, and no single server
out-spends 2048's twelve seconds: a plate is a demonstration, not a vigil. The
four task servers cost under two seconds between them.

Four sections at the end have a judge that is not this file's. `openenv
validate`, the reference project's own conformance suite, is run against three
of the games over the network — connect four is one of them on purpose, because
a server whose observation carries a field the protocol never heard of is
exactly the one worth handing to upstream's judge. The synth lab's four are
parsed under the grammar of the datasets they replicate, over the hundred saved
rows per family and a thousand fresh resets, which needs the owner's generator
and therefore skips on a clone that does not have it — `reference/` is
gitignored, and `make check` has to pass on a stranger's clone. Those same four
are then run against
[`../interop/exploit_battery.py`](../interop/exploit_battery.py), the cheap
solvers of the section above, with the published rows scored beside them and the
charter's pre-registered bars graded at the end: a battery that cannot
re-derive its own answers stops the recording with nothing written, and a failed
bar is recorded and carried out in the exit status, because a transcript that
shows its own red rows is worth more than a missing one. And
[`../interop/bandit_env.py`](../interop/bandit_env.py) is `bandit.c` ported onto
the reference's own server — their `create_app`, their pydantic validation,
under uvicorn — so the same trainer at the same seed can be pointed at two
implementations of one game. Both must print the same curve before a throughput
ratio is printed at all; the recorder diffs them and says so either way. All
four sections skip, in writing, when what they need is absent.

## What this directory is not

It is not a benchmark suite. There is exactly one comparison in the recording
and it is between two implementations of one game, on one machine, with one
request in flight — a per-request latency figure and not a verdict on anybody's
project.

Its *runs* are not part of `make check`: a gate that binds ports and trains for
a minute is a gate contributors learn to route around. The *sources* are gated
like every other consumer — `arcade` joins ALL_SRC, NONWIRE_SRC and NOALLOC_SRC
in `tools/check.sh`, so banned functions, the `goto` rule, the OE_TRY dialect
and allocator confinement all cover this directory — plus the two rules that
are only about this directory: 19d `cmp`s the banner against the charter's copy
in every file here, and 19e reads back the shape of `words.h`.

The one place the arcade appears in a *suite* is `make interop`'s eighth oracle,
which trains `bandit.c` with upstream's own Python client — and that oracle
SKIPS when the binary is absent, which is why no verdict in this repository
depends on the arcade being present.

## See also

- [`../envs/README.md`](../envs/README.md) — the other side of the boundary: what an environment author writes when the corpus is watching
- [`../docs/TOUR.md`](../docs/TOUR.md) — how any of this works, in sixteen steps
- [`../examples/README.md`](../examples/README.md) — `oe_probe`, which drives the hand episode in the recording, and `oe_agent`, which plays any environment from its schema alone
- [`../include/openenv/openenv.h`](../include/openenv/openenv.h) — the whole author API, every declaration tagged
