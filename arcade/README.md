# arcade/ — ten game servers you can train against

```sh
make arcade            # eleven binaries: the ten games and one trainer
make train-cartpole    # start it, train against it over a WebSocket, print the curve
make record-arcade     # all ten, end to end, into arcade/recordings.txt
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
  states `45 programs`, and the producer behind that number counts `arcade/*.c`.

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

## The ten, and the port each one is recorded on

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
   legal set.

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

## The recording

`make record-arcade` starts each game on its pinned port, drives one episode by
hand with `oe_probe`, trains against it, stops the server, and writes the whole
session to [`recordings.txt`](recordings.txt). That file is the only source of
the numbers on the arcade page of the site: `make site` refuses to publish a
transcript line the recording does not contain, refuses a block that reorders
one, and refuses a figure in that page's prose the recording never printed.

The games replay exactly — same seed, same actions, same observations — so
re-recording changes only the wall-clock figures, which are measured and
therefore move. The whole run takes well under a minute, and no single game
out-spends 2048's twelve seconds: a plate is a demonstration, not a vigil.

Two sections at the end are graded by somebody else's code. `openenv validate`,
the reference project's own conformance suite, is run against three of the games
over the network — connect four is one of them on purpose, because a server
whose observation carries a field the protocol never heard of is exactly the one
worth handing to upstream's judge. And
[`../interop/bandit_env.py`](../interop/bandit_env.py) is `bandit.c` ported onto
the reference's own server — their `create_app`, their pydantic validation,
under uvicorn — so the same trainer at the same seed can be pointed at two
implementations of one game. Both must print the same curve before a throughput
ratio is printed at all; the recorder diffs them and says so either way. Both
sections skip, in writing, when the reference virtualenv is absent.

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
