# arcade/ — five game servers you can train against

```sh
make arcade            # six binaries: the five games and one trainer
make train-cartpole    # start it, train against it over a WebSocket, print the curve
make record-arcade     # all five, end to end, into arcade/recordings.txt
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
  states `40 programs`, and the producer behind that number counts `arcade/*.c`.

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

## The five, and the port each one is recorded on

| File | Environment | Port | Action | The interesting part |
|------|-------------|------|--------|----------------------|
| [`bandit.c`](bandit.c) | `BanditEnvironment` | 8801 | `{"arm": 0..9}` | ten Bernoulli arms; the smallest complete learning loop there is |
| [`cartpole.c`](cartpole.c) | `CartPoleEnvironment` | 8802 | `{"push": 0/1}` | the Barto-Sutton-Anderson equations, Euler-integrated |
| [`snake.c`](snake.c) | `SnakeEnvironment` | 8803 | `{"turn": 0/1/2}` | a grid as text, a growing tail, and food |
| [`g2048.c`](g2048.c) | `Game2048Environment` | 8804 | `{"dir": 0..3}` | the real merge rules, one merge per tile per move |
| [`wordle.c`](wordle.c) | `WordleEnvironment` | 8805 | `{"guess": "crane"}` | the two-pass colouring, so duplicate letters behave |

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
   `push` or `dir` sets the session's error string and returns `OE_EENV`, which
   is the protocol's `EXECUTION_ERROR` frame, exercised honestly.

## `train.c` — one client, five learners

```console
$ build/rel/bin/train --help
```

One binary, five subcommands, one curve printer, one clock. It speaks
`<openenv/openenv.h>` and nothing else of ours: it links no environment and
includes no environment's header, so every feature it uses arrived as JSON over
the socket. That is the constraint that makes the whole thing a demonstration
rather than a diagram — the same binary would train a sixth game written in
Python.

Before it trains, it fetches `GET /metadata` and refuses a server whose
environment name is not the one it was asked for. A trainer that grades the
wrong game silently is worse than one that will not start.

The algorithms are deliberately small and are named on the first line of every
run: epsilon-greedy for the bandit, tabular Q-learning for cart-pole, snake and
2048, and for Wordle a programmed deduction with an epsilon-greedy choice of
opening word. Each run prints what it *learns* and what it *does not*, and no run
claims to solve its game. Wordle's finale does say `solved 99.0%`, and that is
the game's own verb for finding an answer, reported for the programmed deduction
— not a claim about the curve, which is only ever about the opening word.

The curve's header names what its bars span, because the bars are scaled between
the run's own smallest and largest bucket. Forty hashes means "the top of this
run", not "good": Wordle moves the return from 3.06 to 3.16 and snake from -0.76
to 8.05, and both draw the same last bar. The numbers beside them carry the size.

## The recording

`make record-arcade` starts each game on its pinned port, drives one episode by
hand with `oe_probe`, trains against it, stops the server, and writes the whole
session to [`recordings.txt`](recordings.txt). That file is the only source of
the numbers on the arcade page of the site: `make site` refuses to publish a
transcript line the recording does not contain, and refuses a figure in that
page's prose the recording never printed.

The games replay exactly — same seed, same actions, same observations — so
re-recording changes only the wall-clock figures, which are measured and
therefore move. The whole run takes well under a minute.

Two sections at the end are graded by somebody else's code. `openenv validate`,
the reference project's own conformance suite, is run against two of the games
over the network. And [`../interop/bandit_env.py`](../interop/bandit_env.py) is
`bandit.c` ported onto the reference's own server — their `create_app`, their
pydantic validation, under uvicorn — so the same trainer at the same seed can
be pointed at two implementations of one game. Both must print the same curve
before a throughput ratio is printed at all; the recorder diffs them and says
so either way. Both sections skip, in writing, when the reference virtualenv is
absent.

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
