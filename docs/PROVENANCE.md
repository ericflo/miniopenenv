# Provenance — where this implementation's knowledge came from

**No upstream code is vendored in this repository. Not a line.**

That is the first thing to establish, because it is the thing that makes
everything else here worth reading. The protocol was re-derived by running the
reference implementation and recording what came out of the socket, and this
file is the record of how.

**And the claim is stated as an audit rather than a slogan, because the slogan
version was not quite true.** `git ls-files` returns six `.py` files, and the
string `BSD-3-Clause` in exactly one file that is not prose about it. Every one
of them is accounted for:

| What `git ls-files` finds | What it is |
|---|---|
| `interop/interop_client.py`, `interop_rewards.py`, `interop_bigframe.py` | ours. Harnesses that **import** `openenv.core.env_client` and drive our server with it |
| `interop/probe_env.py`, `reward_env.py` | ours. Environments defined against the reference's `Environment` base class, so the corpus is captured from a real reference server |
| `interop/recapture.py` | ours. The capture tool that produced `tests/fixtures/reference-corpus.json` |
| `BSD-3-Clause` in `reference-corpus.json` | not source. It is inside the captured body of `GET /openapi.json` — recorded evidence, byte for byte, the same as every other case |

The qualifier "that is not prose about it" is doing real work, and the reason is
the same lesson as everything else here: an earlier draft said the string appears
**once in the tree**, which is a checkable claim, and
`git ls-files -z | xargs -0 grep -o BSD-3-Clause | wc -l` refutes it — this
paragraph and the README's licence section each add hits of their own, and so
does any future paragraph about the audit. Writing a raw count down is what broke
it. Scoped to source and fixtures, the claim survives being written down, which
is the only kind of claim worth making.

No file in this tree was copied from, or derived from, an upstream file.

**The two licences, since a careful reader asks.** Upstream is BSD-3-Clause;
this project is Apache-2.0 (see [`../LICENSE`](../LICENSE)). Nothing transfers,
because nothing was taken: the audit above is the evidence, and a protocol —
route names, key order, status codes — is not copyrightable subject matter in
the first place. Apache-2.0 was chosen over BSD-3-Clause for its explicit patent
grant and its explicit statement about contributions, both of which matter more
for a library people are meant to embed than the three-clause form does.

The second thing: **C is not an accident of taste.** It is impossible to
accidentally paraphrase Python in C. There is no dataclass to copy, no decorator
to keep, no `model_dump()` whose behaviour you can adopt without understanding.
Every line had to be re-derived from bytes, and where the bytes did not answer
the question, [`GAPS.md`](GAPS.md) says so at the line that had to choose anyway.

---

## What the reference was, exactly

| | |
|---|---|
| project | [`huggingface/OpenEnv`](https://github.com/huggingface/OpenEnv) |
| revision | `60ecc7b7d6ecf830448aa9fbf330e3c7cecbc542` |
| CPython | 3.13.7 |
| `fastapi` | 0.140.0 |
| `starlette` | 1.3.1 |
| `pydantic` | 2.13.4 |
| `uvicorn` | 0.51.0 |
| `websockets` | 16.1.1 |
| `fastmcp` | 3.4.4 |

The revision and the Python version are recorded inside the corpus itself, under
`captured_with`, so a fixture file can never drift from the claim about where it
came from. The library versions matter more than they look: `pydantic` owns the
exact wording of eighteen validation messages this project reproduces, and
`fastmcp` owns the shape of a `tools/list` reply that this project refuses to
reproduce (see [`NOT-THE-PROTOCOL.md`](NOT-THE-PROTOCOL.md)).

The reference tree is **not** part of this repository — `.gitignore` has
`/reference/` in it. `tools/interop.sh` looks for it at `reference/OpenEnv` and
**skips cleanly** when it is not there, so a clone with no Python on it still
runs everything in `make check`.

---

## The corpus — 79 byte-exact cases

[`tests/fixtures/reference-corpus.json`](../tests/fixtures/reference-corpus.json)
is the fossil record: 55 HTTP exchanges and 24 WebSocket sessions, captured from
a running reference server, byte for byte. HTTP entries carry the status line
and every header. WebSocket entries carry the RFC 6455 handshake, the expected
`Sec-WebSocket-Accept` token, and every frame in both directions.

[`interop/recapture.py`](../interop/recapture.py) is what produced it, and
re-capturing is a deliberate act with a version bump attached rather than
something that happens by accident on somebody's laptop — which is why the file
is checked in rather than produced by the test.

**It is not a one-command regeneration, and the script's own docstring says so
rather than leaving it to be discovered.** Four servers must already be
listening: `interop/probe_env.py` on 8901 and `interop/reward_env.py` on 8905,
both ours and both with their exact `uvicorn` command written down; and the
reference's own `echo_env` on 8902 plus a production-mode registration on 8903,
for neither of which this repository ships a launcher. Those two hold ten of the
seventy-nine cases, and eight of the ten are already among the nine
`tests/t_replay.c` prints as not replayed.

**How the corpus is used**, and this is the part that makes it more than a
directory of `.json` files: `tests/t_replay.c` pushes every case through the two
pure functions in [`../include/openenv/embed.h`](../include/openenv/embed.h) —
no socket, no port, no Python, no clock — and diffs the bytes.

```console
$ ./build/rel/tests/t_replay
  79 cases from tests/fixtures/reference-corpus.json
  captured from 60ecc7b7d6ecf830448aa9fbf330e3c7cecbc542
  ...
  REPLAYED             70 cases (82 exchanges), byte for byte
  EXPECTED-DIVERGENT    5 cases
  OUT-OF-SCOPE          4 cases
```

The nine that do not replay are **printed by name with the reason**, and the
test asserts all four counts — so a case the classifier ever quietly dropped is
a test failure and not a shrinking number nobody watches. Five are deliberate
divergences (`/openapi.json`, and production mode's four rows); four are the MCP
tool-table cases this project refuses to implement.

---

## A fossil cannot be asked a new question

A corpus proves you still agree with what the reference *said*. It cannot prove
you agree with what the reference *does*. So seven more oracles grade this
implementation, and the judge in every one of them is somebody else's code:

Seven, in three families — the count is `1 + 4 + 2`, because family 2 drives
three different servers with four scripts:

| # | Oracle | What only it can prove |
|---|---|---|
| 1 | `openenv validate --url` | the reference project's own conformance suite, run against our server. Six required criteria |
| 2a–2d | the genuine upstream Python `EnvClient` completing an episode against our server — against `envs/counter.c`, against `envs/rewards.c`, at the frame cap, and against **`tour/01_minimal.c`**, which links no protocol library at all | that a real client, with none of our code in it, gets what it expects |
| 3a, 3b | **our client completing an episode against the genuine upstream Python server**, and the same client's bytes diffed across both servers | the reverse direction. A client tested only against its own server is a mirror, not a measurement |

They are `make interop` rather than part of `make check`, because each needs a
second implementation running. **`sh interop/setup.sh` is what builds that second
implementation** — it clones the reference at the pinned revision, makes the
venv, installs the reference package's own dependency set, and then installs
`interop/requirements.txt` over the top so the five recorded versions win — and
without it every oracle prints SKIP, which is honest and is not evidence.
`tools/interop.sh` refuses a venv whose pydantic differs from the pin rather than
grading against it, because a byte diff produced by a different pydantic is
upstream's change reported as our regression.

Real output, this machine, this tree:

```console
$ PORT_COUNTER=8970 PORT_REWARDS=8971 PORT_MINIMAL=8973 PORT_PYTHON=8972 sh tools/interop.sh
interop.sh — /home/ericflo/Development/miniopenenv

ok    oracle 1: reference validator — 6/6 required criteria
ok    oracle 2a: upstream EnvClient drove envs/counter.c to done
ok    oracle 2b: upstream EnvClient read bool/int/float rewards back as themselves
ok    oracle 2c: our frame cap costs the real client a 300 KB action, exactly as limits.h says
ok    oracle 2d: upstream EnvClient drove tour/01_minimal.c to done — the two-endpoint claim
ok    oracle 3a: examples/oe_agent drove the real Python server to done
ok    oracle 3b: same client, both servers — 5 replies identical byte for byte

interop.sh: every oracle passed
```

**Oracle 2d is the guard on milestone 1**, and it did not exist until Phase 4.
`tour/01_minimal.c` is sixty-four statements of C with the JSON written as string
literals and no protocol library; the claim that the genuine upstream client
drives it to `done` is the sharpest pedagogical claim in this repository, and for
three milestones nothing checked it. Every other oracle drives `envs/counter.c`,
which is the whole four-thousand-line library, so a regression in the
hand-written literal path would have survived all of them.

Two of those rows are worth a sentence each.

**Oracle 2c measures a cost rather than a success.** `OE_WS_MAX_FRAME` is
256 KiB where the reference accepts 16 MiB, and the genuine upstream client does
not fragment — so a single action over our cap loses the message *and* the
connection. That oracle sends a 300 KB action to both servers and asserts the
reference takes it and we refuse it. A limit that nothing measures is a limit
nobody can argue with; [`SECURITY.md`](SECURITY.md) is where the argument is.

**Oracle 3b runs one client against both servers and diffs.** Five replies,
identical byte for byte. That is the strongest statement in this repository that
does not involve the word "corpus".

---

## Where each kind of claim comes from

Every factual claim in this codebase is one of four kinds, and the source tells
you which:

| Kind | Where it appears | How to check it |
|---|---|---|
| **captured** | `corpus case N` in a comment | open the fixture; the bytes are there |
| **probed** | `[probed]` beside a citation | a question the corpus does not answer, put to a running reference server once. Recorded in `docs/evidence/` |
| **read** | a `file.py:line` citation | read that line in the reference tree |
| **ours** | a `GAP-nn` marker | nothing upstream answers it; the marker says what we chose and what somebody else might |

The distinction is not pedantry. A wart backed by captured bytes is a fact about
the protocol; a wart backed by a reading of Python is a fact about one
implementation of it; and the two deserve different confidence from anybody
writing a third implementation. [`WARTS.md`](WARTS.md) prints the `observed:`
line of every marker verbatim so the reader can tell which they are looking at.

There is one row in the divergence table in `src/proto/encode.c` — how a float
is spelled — that says outright: **NOTHING pins this.** Every captured reward is
in the range where the HTTP and WebSocket float formatters agree, so that row
rests on unit tests rather than on captured traffic, and saying so is more useful
than a citation that does not hold.

---

## The one thing the corpus made us do that a specification would not

The reference's `/step` validator accepts the JSON string `"42"` as an integer,
because pydantic's default mode is lax. `PROTOCOL.md`'s first draft suggested
skipping that — strict validation is simpler and more defensible.

It is also unimplementable, because two captured cases carry the error slug
`int_parsing` — case 20 (`POST /step bad type`) and case 66
(`ws err: VALIDATION_ERROR int_parsing`) — and `int_parsing` is the report of a
conversion that was **attempted**. A strict validator cannot emit it, because it
never attempts one. Skipping lax coercion would have made the primary acceptance
test unpassable and added two more cases to the exception list above. So it is
implemented, in about twenty-five lines, and the two `int_parsing` cases replay
rather than joining the nine.

That is the shape of the whole project: the bytes won every argument they were
in.

---

## Reading on

- [`PROTOCOL.md`](PROTOCOL.md) — what was derived: our statement of the protocol
- [`WARTS.md`](WARTS.md) — the reference behaviours a compatible server must reproduce
- [`GAPS.md`](GAPS.md) — the questions the derivation could not answer
- [`NOT-THE-PROTOCOL.md`](NOT-THE-PROTOCOL.md) — what we refuse to implement, and why each refusal is safe
- [`evidence/OBSERVED-WIRE.md`](evidence/OBSERVED-WIRE.md), [`evidence/REFERENCE-NOTES.md`](evidence/REFERENCE-NOTES.md) — the probe notes the source cites
