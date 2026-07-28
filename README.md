# miniopenenv

**A cleanroom implementation of the [OpenEnv](https://github.com/huggingface/OpenEnv)
protocol, in C99, written to be read.**

The reference implementation is 752 Python files and 164,342 lines. The protocol
inside it is a JSON envelope with four keys, seven message types, and a sixteen-row
route table. If you have tried to learn OpenEnv and could not tell where *the
protocol* ended and *a Python library that speaks it* began — that confusion is why
this exists.

Here the boundary is not described, it is **enforced**. `src/wire/` may not contain a
single OpenEnv word. `src/proto/` may not contain a single system call, clock read or
global. `make check` fails the build if either stops being true.

It is written in C not because C is a good language for RL infrastructure, but because
you cannot accidentally paraphrase Python in it. Every line had to be re-derived from
observed bytes.

---

## Two curl calls, and the point of the whole protocol

`make demo-stateless`. The two blocks below are its real output on this machine, split
in half so there is room to talk in between. Nothing inside a block was altered; the
only lines removed are the script's own commentary, which says in prose what the
paragraphs here say.

```console
=== envs/counter.c over HTTP — POST /step, twice ===================

$ curl -s -X POST http://127.0.0.1:8990/reset -H 'content-type: application/json' -d '{}'
{"observation":{"metadata":{},"total":0,"last_note":"reset"},"reward":null,"done":false,"metadata":null}

$ curl -s -X POST http://127.0.0.1:8990/step -H 'content-type: application/json' -d '{"action":{"amount":2}}'
{"observation":{"metadata":{"steps":1},"total":2,"last_note":""},"reward":2.0,"done":false,"metadata":{"steps":1}}

$ curl -s -X POST http://127.0.0.1:8990/step -H 'content-type: application/json' -d '{"action":{"amount":2}}'
{"observation":{"metadata":{"steps":1},"total":2,"last_note":""},"reward":2.0,"done":false,"metadata":{"steps":1}}
```

**Two.** And then two again. Nothing is misconfigured and nothing is broken: each of
those calls constructed an environment, ran one step and destroyed it. There is
nowhere for the second step to accumulate.

```console
=== the same two steps over WS /ws =================================

$ build/rel/bin/oe_probe http://127.0.0.1:8990 --episode --steps 2 --action '{"amount":2}'
  >> {"type":"reset","data":{}}
  << {"type":"observation","data":{"observation":{"metadata":{},"total":0,"last_note":"reset"},"reward":null,"done":false}}
  >> {"type":"step","data":{"amount":2}}
  << {"type":"observation","data":{"observation":{"metadata":{"steps":1},"total":2,"last_note":""},"reward":2.0,"done":false,"metadata":{"steps":1}}}
  >> {"type":"step","data":{"amount":2}}
  << {"type":"observation","data":{"observation":{"metadata":{"steps":2},"total":4,"last_note":""},"reward":4.0,"done":true,"metadata":{"steps":2}}}
  >> {"type":"state"}
  << {"type":"state","data":{"episode_id":"ep-fixed","step_count":2,"total":4}}
  >> {"type":"close"}

ok    two POST /step calls returned identical bytes
ok    two WS step frames returned different bytes

demo: both halves behaved as documented.
```

**Two, then four.** One connection is one session is one environment instance, and
`WS /ws` is the only transport in OpenEnv on which an episode can exist. That is
`WART-01`, it is invisible from inside the Python API, and it is the first thing
anyone writing a non-Python client needs to know.

Look at the two transcripts side by side and you get a second lesson for free. The
HTTP body carries `"metadata":null`; the WebSocket frame simply omits the key. Same
environment, same value, two encodings — `WART-04`, one `if` apart in
[`src/proto/encode.c`](src/proto/encode.c).

The last three lines of that output are the reason the demo is a build target rather
than a paragraph: **it asserts its own punchline.** The two HTTP bodies must be
byte-identical and the two WebSocket observations must not be, or
[`tools/demo.sh`](tools/demo.sh) exits 1. A demo that cannot fail is a screenshot.

### Every byte, annotated

[`examples/oe_probe.c`](examples/oe_probe.c) drives *any* OpenEnv server — ours or the
reference — and prints the frame header in hex, the decoded JSON, and the rule each
field obeys. Real output below, abridged to two frames of a five-frame episode: whole
lines were removed, none was altered. Run it yourself for the rest — the nonce and the
mask bytes will differ, because they are fresh every time and that is the point of
them.

```console
$ build/rel/bin/counter --port 8931 &
$ build/rel/bin/oe_probe http://127.0.0.1:8931 --episode --steps 2 --action '{"amount":2}'

=== WS /ws — the opening handshake =========================================
>> GET /ws HTTP/1.1
>> Host: 127.0.0.1:8931
>> Upgrade: websocket
>> Connection: Upgrade
>> Sec-WebSocket-Key: Tmp64voZsEpjM4uWY+G03g==
>> Sec-WebSocket-Version: 13
>>
  ~ an HTTP request whose purpose is to stop speaking HTTP. Four headers do
  ~   all of it: Upgrade, Connection, Sec-WebSocket-Key, -Version: 13.
  ~ Sec-WebSocket-Key is 16 bytes from the kernel, base64-encoded. Not a
  ~   password, not a session id, and never reused.
<< HTTP/1.1 101 Switching Protocols
<< Upgrade: websocket
<< Connection: Upgrade
<< Sec-WebSocket-Accept: Jx66qCsV5EI+DAGKkaxPMX3SJUk=
<<
  ~ we computed base64(SHA1(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"))
  ~   = Jx66qCsV5EI+DAGKkaxPMX3SJUk=
  ~ they match. From the next byte on, this socket carries frames.
  ~ this proves the peer read the specification and nothing else. It
  ~   authenticates nobody: the key is a nonce, not a secret.

--- frame 1 -------------------------------------------------
>> 81 9a 64 22 56 23   (6 bytes: the frame header)
  ~ byte 0 = 0x81   FIN=1  RSV=000  opcode=0x1 (TEXT)
  ~ byte 1 = 0x9a   MASK=1  length field = 26
  ~ masking key = 64 22 56 23
  ~ a client MUST mask every frame it sends and a server MUST NOT mask any
  ~   (RFC 6455 §5.1). Same protocol, opposite obligations, decided entirely
  ~   by which end of the socket you are. The key is fresh for every frame.
>> {"type":"reset","data":{}}
  ~ `data` is optional on reset and its contents are NOT validated: the
  ~   reference forwards them as keyword arguments and silently drops whatever
  ~   does not fit reset()'s signature. Over HTTP the same object is a 422.
<< 81 76   (2 bytes: the frame header)
  ~ byte 1 = 0x76   MASK=0  length field = 118
  ~ MASK=0, as a server frame must be. A masked frame from a server is a
  ~   protocol error and closes the socket with 1002.
<< {"type":"observation","data":{"observation":{"metadata":{},"total":0,"last_note":"reset"},"reward":null,"done":false}}
  ~ two keys, always in this order: `type`, then `data`. There is no id, no
  ~   sequence number and no correlation field — the protocol is lock-step,
  ~   so the answer to your last frame is the next frame you read.
  ~ `done` is at the TOP level of `data`, beside `observation` and not inside
  ~   it — and it is the ONLY terminal signal this protocol has: no
  ~   terminated/truncated pair, no info dict. `reward` sits beside it for the
  ~   same reason. Run --schema to see the trap the schema sets around both.
  ~ no top-level `metadata` key: it was empty, and this transport omits an
  ~   empty one. HTTP sends `"metadata":null` instead — same value, two
  ~   encodings. WART-04.

--- frame 2 -------------------------------------------------
>> {"type":"step","data":{"amount":2}}
  ~ the action is the BARE value of `data`. POST /step wraps the identical
  ~   object under an "action" key; this transport does not. That asymmetry is
  ~   the single thing a hand-written client gets wrong first.
<< 81 7e 00 90   (4 bytes: the frame header)
  ~ byte 1 = 0x7e   MASK=0  length field = 126
  ~ payload = 144 bytes; 126 is the escape, so the real length is the next 2 bytes big-endian
  ~ 126 and 127 are escapes, not lengths: they say the real length follows in
  ~   two or eight big-endian bytes. RFC 6455 also requires the SHORTEST form
  ~   that fits, which is why wire/ws.c refuses a padded one with 1002.
<< {"type":"observation","data":{"observation":{"metadata":{"steps":1},"total":2,"last_note":""},"reward":2.0,"done":false,"metadata":{"steps":1}}}
  ~ reward is a float. On this transport that means the environment
  ~   produced a float; over HTTP it would mean nothing at all, because
  ~   HTTP coerces every reward to one.
```

`oe_probe` links no protocol code of ours — only sockets, HTTP, RFC 6455 and JSON —
so what scrolls past is the wire and not our model of it. It ends by watching the
closing handshake, including the Close frame it echoes back itself.

---

## The protocol, entire

A conforming OpenEnv server is an HTTP/1.1 server that answers sixteen routes. Every
status code below was produced by `envs/counter.c` while writing this table.

| # | Method | Path | Answers |
|---|---|---|---|
| 1 | `GET` | `/openapi.json` | `200` — `info.version` selects the conformance profile. Its `paths` object lists thirteen of these sixteen; it cannot describe itself, and OpenAPI cannot describe a WebSocket |
| 2 | `GET` | `/list_environments` | `200 ["counter_env"]` |
| 3 | `GET` | `/{env}/splits` | `501 {"detail":"list_splits is not supported for this environment"}` |
| 4 | `POST` | `/{env}/tasks` | `501 {"detail":"list_tasks is not supported…"}`, or `422` with a pydantic error array if `split` is missing |
| 5 | `POST` | `/{env}/num_tasks` | `501` / `422` on a missing `split` |
| 6 | `POST` | `/{env}/task` | `501` / `422` on a missing `split` **or** `index` |
| 7 | `POST` | `/{env}/task_range` | `501` / `422` on a missing `split` |
| 8 | `WS` | `/mcp` | bare JSON-RPC, no envelope, **spaced** separators (`WART-13`) |
| 9 | `POST` | `/reset` | `200` — stateless. Builds an environment, runs it, destroys it |
| 10 | `POST` | `/step` | `200` — stateless. Action **wrapped** under `"action"` |
| 11 | `GET` | `/state` | `200 {"episode_id":null,"step_count":0}` — truncated to the base `State` (`WART-05`) |
| 12 | `GET` | `/metadata` | `200` — six keys, fixed order, always present |
| 13 | `GET` | `/health` | `200 {"status":"healthy"}` — the container readiness contract |
| 14 | `GET` | `/schema` | `200` — the only machine-readable typing channel |
| 15 | `POST` | `/mcp` | `200` JSON-RPC. Four methods; a canned `-32603` for the two tool methods |
| 16 | `WS` | `/ws` | **the episode** |

Plus the four defaults a Starlette router emits before any application code runs, and
these are real responses from that same server: `GET /health/` → `307` with
`location: http://127.0.0.1:8931/health`; `POST /health` → `405` with `allow: GET`;
`GET /nope` → `404`; and `HEAD` and `OPTIONS` are `405` too, because no handler for
either was ever registered.

Over `/ws`, text frames, one JSON object each, strictly lock-step: one response frame
per request frame, no correlation ids, nothing server-initiated.

```jsonc
// CLIENT -> SERVER  (five)                 // SERVER -> CLIENT  (four)
{"type":"reset" [,"data":{…}]}              {"type":"observation","data":{…}}
{"type":"step"  , "data":{…}}               {"type":"state"      ,"data":{…}}
{"type":"state"}                            {"type":"error"      ,"data":{…}}
{"type":"close"}                            {"type":"mcp"        ,"data":{…}}
{"type":"mcp"   , "data":{…}}
```

Nine arrows, **seven distinct spellings** — `state` and `mcp` travel in both
directions. `close` is the one message answered with silence. `data` must be absent
on `state` and `close`, required on `step` and `mcp`, and optional on `reset`; the
envelope models are `extra="forbid"`, so an unrecognised key is a validation error
rather than something ignored.

Every observation is this envelope, and it is the whole data model:

```json
{"observation": {…env-specific…}, "reward": 3, "done": false, "metadata": {…}}
```

`reward` is `bool | int | float | null`. There is exactly one `done` — no Gymnasium
`terminated`/`truncated` pair. And there are seven error codes, a closed set:

```
INVALID_JSON  UNKNOWN_TYPE  VALIDATION_ERROR  EXECUTION_ERROR     <- socket stays open
CAPACITY_REACHED  FACTORY_ERROR  SESSION_ERROR                    <- socket closes
```

The route table lives in [`src/proto/routes.c`](src/proto/routes.c) and the message
and error vocabulary in [`src/proto/types.h`](src/proto/types.h) — 401 lines, 64 of
them code, because the comment *is* the specification and there is no other written
statement of what OpenEnv puts on a wire. Our prose statement of all of it, with
twenty-three numbered server requirements, is
[`docs/PROTOCOL.md`](docs/PROTOCOL.md).

---

## How big is it, really?

Don't take a paragraph's word for it. The measurement is a build target, and
this is a run of it **on a fresh clone**, before `sh interop/setup.sh` has put
the reference checkout in place — which is what a first-time reader gets, and is
why two rows carry a `*`. The two `<-` notes are added here; every other
character is the target's output, unaltered.

```console
$ make lines
GROUP / DIRECTORY              CODE   TOTAL
-----------------------------------------------
proto  (THE PROTOCOL)          3936    9143
-----------------------------------------------
wire   (RFC plumbing)          4771    9672     <- HTTP, WebSocket, JSON, UTF-8, SHA-1...
server (I/O)                   2517    4645
client (I/O)                    910    1587
-----------------------------------------------
envs   (YOURS)                  206     468
tour                            331     701
  of which: THE PROTOCOL         64     <- *** this number ***
  of which: the socket          177
  of which: neither half         13
  the Python: PROTOCOL          78*
  the Python: the socket         0*
  02_conformant: WHOLE FILE      77
examples                       1631    2243
tests                         13863   21205
include (public API)            230     930
```

**64 lines of C against 78 lines of Python.** That is the sharpest fact this project
has, and here is exactly how far it goes.
[`tour/01_minimal.c`](tour/01_minimal.c) is a standalone program that serves
`GET /health` and `WS /ws` with the JSON written as string literals and no protocol
library at all; the file is fenced into a protocol half and a socket half, and
`make lines` counts the fences rather than trusting a comment. The 78 is the
reference project's own
`tests/test_core/aca_integration_server.py`, whose docstring admits it "implements
exactly what `GenericEnvClient` (simulation mode) needs" — 109 lines of Python, and
enough for the real client to run an episode. **OpenEnv's own test suite contains the
proof that OpenEnv is small.** It is just hard to notice from inside 164,342 lines.

**Two caveats on that comparison, because a headline number with a footnote is worth
more than one without.** The `neither half` row is thirteen lines — twelve `#include`s
and one `#define` — that the fences put in neither region; the Python's counted range
includes its own imports, so counted symmetrically the two sides are much closer than
64 against 78, and what survives is that *the protocol is tiny in both languages*.
And a `*` on a Python row means **recorded, not measured**: those rows are computed
only when the reference checkout is present, which on a fresh clone it is not
(`sh interop/setup.sh` puts it there, after which `make lines` measures both). The
recipe behind the recorded value is in the Makefile beside the target.

The 4,771 lines beside it are RFC 6455, RFC 8259, HTTP/1.1 and UTF-8 — work that
`import fastapi` hides from you, and **none of it is OpenEnv**. That is the entire
argument of this repository expressed as two rows of a table.

**Read the last row of the `tour` block next.**
[`tour/02_conformant.c`](tour/02_conformant.c) is the same counter environment written
*with* the library: 77 statements against `01_minimal.c`'s 254, no socket half at all,
sixteen routes instead of two, eight concurrent sessions instead of one — and the same
five server frames, byte for byte. Note what it does **not** say. 77 is *more* than
the 64 statements of hand-written protocol. A library does not make the two-endpoint
case smaller; it makes the other fourteen routes free.

**Two columns, because there are two honest numbers.** CODE excludes comment and
blank lines; TOTAL does not. The protocol layer is ~3,900 lines of code and ~5,200
lines of explanation, and that ratio is deliberate — compare the two columns for
`wire/` and you are comparing comment density, which is why `make lines` prints both
and subtotals on the first. `make check` fails the build if the transcript above
drifts more than ten percent from what the target actually prints.

---

## What OpenEnv is *not*

Half the lesson, and the half that is hard to get from a Python API. Every row below
was established by reading captured traffic;
[`docs/NOT-THE-PROTOCOL.md`](docs/NOT-THE-PROTOCOL.md) carries the reference's actual
observed bytes for each.

The strongest single piece of evidence is a header census. Across all 55 captured HTTP
responses, **seven distinct header names appear, and that is the complete set**:
`allow`, `connection`, `content-length`, `content-type`, `date`, `location`, `server`.

- **No authentication, no CORS.** `www-authenticate` and `access-control-*` are not in
  that set. `OPTIONS /health` is answered `405`. Isolation is the container's job.
- **No protocol version on the wire.** Nothing in any header or payload names one.
- **No TLS anywhere in the reference's stack.** Its own Spaces provider answers this
  by running a local plaintext proxy and pointing the client at it.
- **No action or observation spaces.** No Gym-style space objects; `/schema` is it.
- **No legal-move or action-mask concept.** Connect4's `legal_actions` is an ordinary
  environment field with no protocol meaning. Nothing reads it.
- **No turn-taking or player identity.** No field, no message type, no header.
- **No episode state machine.** `step` before `reset` is accepted. `step` after
  `done:true` is accepted, indefinitely. Two `reset`s are fine. Sequencing is
  client-side convention.
- **No session id, no correlation id, no streaming, no server-initiated frames.**
  `POST /step` accepts a `request_id` and echoes it nowhere.
- **Rubrics, evals, harnesses, trainers, the CLI, `openenv.yaml`, the Hub integration,
  container providers, the Gradio UI** — zero wire footprint, all of it. That row is
  the largest thing on the page by volume and the least interesting on the wire, which
  is exactly the point.

### The warts — twenty-six of them

Some things genuinely *are* protocol but are accidents rather than design. Each is
marked `WART` in the source at the exact line that honours it, in a fixed four-line
form — `claim:` / `reference:` / `observed:` / `honoured-by:` — and
[`docs/WARTS.md`](docs/WARTS.md) is the index, **generated from those markers**, so it
cannot drift from the code. Three examples:

- HTTP and WebSocket **encode the same observation differently**. HTTP coerces
  `reward` to a float and always emits `"metadata"`; WebSocket passes `reward` through
  raw and omits an empty `metadata`. `WART-03`, `WART-04`.
- `GET /state` silently drops every field your `State` subclass declares, because the
  route is typed to the base class. The WebSocket `state` message does not. `WART-05`
  — the one place a non-Python client genuinely cannot see everything.
- HTTP `/reset` and `/step` are **stateless**. `WART-01`, demonstrated at the top of
  this file.

None of these is documented upstream. All were found by running the reference and
reading the bytes.

### The gaps — twenty numbers in the ledger, eighteen still open

And where the protocol turns out **not to exist at all** — nobody specified it, two
implementations can both be right and behave differently — that is
[`docs/GAPS.md`](docs/GAPS.md), also generated, and the most instructive category in
the repository. It is what a third implementer most needs and is least likely to be
told.

Two of the twenty are marked **RETIRED**: the question was answered and the gap
closed, and the number is kept as a hole rather than reused, so a citation written
against `GAP-14` never comes to mean something else. A hole in the numbering is an
answer, not an omission — which is why the headline counts the ledger and the open
set separately.

The third generated document is [`docs/BOUNDARY.md`](docs/BOUNDARY.md): every public
declaration tagged `[WIRE]`, `[SDK]` or `[POLICY]`, so the protocol/library boundary
is machine-checkable and not a matter of taste. `make docs` regenerates all three and
`make check` fails if they are stale.

---

## Does it actually interoperate?

**Oracle zero is a corpus**: 79 cases recorded off a real reference server and
checked in, replayed with no socket, no port, no clock and no Python — because the
protocol is two pure functions, they can be handed bytes directly.

```console
$ ./build/rel/tests/t_replay
  79 cases from tests/fixtures/reference-corpus.json
  captured from 60ecc7b7d6ecf830448aa9fbf330e3c7cecbc542
  not replayed, and why:
      EXPECTED-DIVERGENT [ 4] GET /openapi.json
                            reason: we emit the smallest well-formed OpenAPI 3.1 document that answers the two questions anything has ever been observed to ask of it; the reference emits 17 KB of FastAPI prose, summaries and internal models. Both are checked below
      ... (eight more, each with its reason) ...
  ------------------------------------------------------------
  REPLAYED             70 cases (82 exchanges), byte for byte
  EXPECTED-DIVERGENT    5 cases
  OUT-OF-SCOPE          4 cases
  ------------------------------------------------------------
ok   t_replay: 292 checks, 0 failed
```

Every non-replayed case is printed by name with the reason it is not, and the test
asserts all four counts — so a case the classifier ever quietly dropped is a failure
and not a shrinking number nobody watches.

But that proves only that we still agree with what the reference *said*. It cannot
prove we agree with what the reference *does* — **a corpus is a fossil, and a fossil
cannot be asked a new question.** So seven more oracles grade this implementation, and
**the judge in every one of them is somebody else's code**. `sh interop/setup.sh`
builds the peer they run against — one command, and without it every line below is a
SKIP, which is honest and is not evidence.

```console
$ make interop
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

**Oracle 2d is the guard on the sharpest claim in this README** — that the genuine
upstream client drives `tour/01_minimal.c`, sixty-four statements of C that link no
protocol library. It is the same script as 2a pointed at a different port, which is
the point: the client cannot tell which of the two it is talking to.

**Oracle 1** is `openenv validate --url`, the reference project's own conformance
suite — the only judge here we did not write a line of.

**Oracle 2** is `openenv.core.env_client.EnvClient` out of the reference tree, with its
own WebSocket library, its own pydantic models and its own opinions about the
envelope, driving our C server:

```console
$ build/rel/bin/counter --port 8931 &
$ cd reference/OpenEnv
$ PYTHONPATH=src .venv-oe/bin/python ../../interop/interop_client.py http://127.0.0.1:8931
reset  -> total=0 reward=None done=False
step0  -> total=2 reward=2.0 done=False meta={'steps': 1}
step1  -> total=4 reward=4.0 done=True meta={'steps': 2}
step2  -> total=6 reward=6.0 done=True meta={'steps': 3}
state  -> episode_id=ep-fixed step_count=3 total=6
INTEROP OK
```

**Oracle 3 is the direction that matters most**, because it is the only test in the
tree that puts *our* client in front of a server we did not write. A client tested
only against its own server is a mirror, not a measurement. Its second half runs the
same client against the real Python server and against ours and diffs every payload:

```console
$ build/rel/bin/counter --port 8931 &
$ (cd reference/OpenEnv && PYTHONPATH=src:../../interop .venv-oe/bin/python \
      -m uvicorn probe_env:app --host 127.0.0.1 --port 8944 &)
$ for p in python:8944 c:8931; do
>   build/rel/bin/oe_probe "http://127.0.0.1:${p##*:}" --episode --steps 4 \
>       --action '{"amount":1,"note":"hello"}' | grep -E '^(>>|<<) \{' > wire-${p%%:*}.txt
> done
$ diff wire-python.txt wire-c.txt
$ echo $?
0
$ cat wire-c.txt
>> {"type":"reset","data":{}}
<< {"type":"observation","data":{"observation":{"metadata":{},"total":0,"last_note":"reset"},"reward":null,"done":false}}
>> {"type":"step","data":{"amount":1,"note":"hello"}}
<< {"type":"observation","data":{"observation":{"metadata":{"steps":1},"total":1,"last_note":"hello"},"reward":1.0,"done":false,"metadata":{"steps":1}}}
>> {"type":"step","data":{"amount":1,"note":"hello"}}
<< {"type":"observation","data":{"observation":{"metadata":{"steps":2},"total":2,"last_note":"hello"},"reward":2.0,"done":false,"metadata":{"steps":2}}}
>> {"type":"step","data":{"amount":1,"note":"hello"}}
<< {"type":"observation","data":{"observation":{"metadata":{"steps":3},"total":3,"last_note":"hello"},"reward":3.0,"done":true,"metadata":{"steps":3}}}
>> {"type":"state"}
<< {"type":"state","data":{"episode_id":"ep-fixed","step_count":3,"total":3}}
>> {"type":"close"}
```

An empty diff. Two servers sharing no line of code, indistinguishable to a client that
reads bytes — which is the only definition of protocol compatibility that means
anything.

### And each oracle was made to fail on purpose

**A green suite proves nothing until you have watched it go red.** Three deliberate
mutations were compiled into a scratch copy of this tree, one at a time, and each was
caught by a different oracle. None of them is a subtle bug; each is the *obvious
simplification* a maintainer would reach for six months from now.

| The mutation | Which oracle noticed | What it reported |
|---|---|---|
| Unify the two reward writers — make `WS` coerce to float, as HTTP does | **2b**, the genuine Python client | `FAIL bool_true: got 1.0 (float), want True (bool)`, and three more like it |
| Unify the metadata rule — make `WS` always emit `"metadata"`, as HTTP does | **3b**, the byte-diff | one line differed: the reset reply gained `,"metadata":null` |
| Answer `GET /health` with `{"status":"ok"}` | **1**, the reference validator | `"required_passed_count": 5` of 6, with `health_endpoint` in `failed_criteria` |

The first is the one worth seeing, because it is somebody else's software reporting
our defect in its own vocabulary (trimmed to the rows that moved):

```console
step null          -> kind='null'          reward=None   type=NoneType  ok
step bool_true     -> kind='bool_true'     reward=1.0    type=float     MISMATCH
step bool_false    -> kind='bool_false'    reward=0.0    type=float     MISMATCH
step int           -> kind='int'           reward=3.0    type=float     MISMATCH
step int_zero      -> kind='int_zero'      reward=0.0    type=float     MISMATCH
step float         -> kind='float'         reward=1.5    type=float     ok
FAIL bool_true: got 1.0 (float), want True (bool)
FAIL int: got 3.0 (float), want 3 (int)
```

Unmodified, the same script reads every reward back as the type the environment wrote
— `True (bool)`, `3 (int)`, `1.5 (float)`, `None` — and prints `INTEROP REWARDS OK`.
`True == 1 == 1.0` in Python, so it pins the *type* and not the value; a value-only
assertion would have sailed straight through this mutation.

The second and third are the more instructive pair. **The metadata change broke
nothing a client could feel** — oracles 2a and 2b stayed green and the Python client
ran a full episode — and only the byte-diff saw it. **The `/health` change did the
opposite**: the validator failed while every real client kept working, because the
protocol never asks a client to read that body, and one dependency-free server in the
reference tree answers `{"status":"ok"}` anyway. Two oracles, two different kinds of
truth, and neither subsumes the other. That is why there is a corpus *and* seven live
oracles rather than one of each: no single one of them sees everything, and the three
mutations above are three different ones catching three different mistakes.

---

## Getting started

No dependencies. No autotools, no CMake, no package manager. C99, warning-clean under
`-Wall -Wextra -Wpedantic -Wconversion -Wshadow`, and `-pedantic-errors` for strict
conformance. Linux and macOS.

```console
$ make
built: rel  lib=build/rel/libopenenv.a  programs=29

$ ./build/rel/bin/echo --port 8010 &
openenv info   listening on: 0.0.0.0:8010  max_sessions=8 max_connections=64

$ curl -s localhost:8010/health
{"status":"healthy"}

$ curl -s -X POST localhost:8010/step -H 'content-type: application/json' \
      -d '{"action":{"message":"hello"}}'
{"observation":{"metadata":{},"echoed":"hello"},"reward":null,"done":false,"metadata":null}
```

That is a complete, conforming OpenEnv server. (The default port is 8000, because
every runtime provider maps the container side to 8000 and several refuse any other
value; 8010 is used above only because something else already had 8000 on this
machine.)

| | |
|---|---|
| `make` | `libopenenv.a`, three environments, two tour programs, two examples, 22 test binaries |
| `make test` | the suite, twice: as built, then under ASan + UBSan. 10,392 checks |
| `make check` | 34 structural rules — the layer boundaries, banned functions, doc staleness, and whether a citation resolves for a *cloner* — then `make test`. It prints its own tally, and a rule whose tool is absent skips out loud rather than passing |
| `make demo-stateless` | the transcript at the top of this file, asserted |
| `make interop` | the seven live oracles, both directions. `sh interop/setup.sh` builds the peer; skips cleanly without it |
| `make lines` | the size ledger |
| `make docs` | regenerate `WARTS.md`, `GAPS.md`, `BOUNDARY.md` from the markers in the source |
| `make fuzz-run` | 520 corpus inputs through five targets under ASan + UBSan; `SECONDS=n` then mutates |
| `make autobahn` | 517 RFC 6455 cases from the suite's own container: `258 OK / OK, 259 expected exceptions, 0 unexpected` |
| `make install` / `make check-embed` / `make docker` | see [`docs/PACKAGING.md`](docs/PACKAGING.md) |

### Writing an environment

This is [`envs/echo.c`](envs/echo.c) with its comments removed and a few line breaks
closed up; nothing else is changed. It is the whole of what an environment author
writes — 45 statements in a 113-line file, and the rest of that file is explanation.

```c
#include <openenv/openenv.h>

static const oe_field ECHO_ACTION[] = {
    { "message", OE_F_STR, NULL, "The message to echo back" },
    OE_FIELDS_END
};

static const oe_field ECHO_OBS[] = {
    { "echoed", OE_F_STR, "\"\"", NULL },
    OE_FIELDS_END
};

typedef struct { int64_t n; } echo;

static oe_err echo_reset(void *self, const oe_json *params, oe_obs *out)
{
    (void) params;
    ((echo *) self)->n = 0;
    oe_obj_set_str(out->fields, "echoed", "");
    return OE_OK;
}

static oe_err echo_step(void *self, const oe_json *action, oe_obs *out)
{
    ((echo *) self)->n++;
    oe_obj_set_str(out->fields, "echoed", oe_obj_get_str(action, "message", ""));
    return OE_OK;
}

static oe_err echo_state(void *self, oe_json *out)
{
    oe_obj_set_null(out, "episode_id");
    oe_obj_set_int(out, "step_count", ((echo *) self)->n);
    return OE_OK;
}

static const oe_env ECHO = {
    .name        = "EchoEnvironment",
    .description = "EchoEnvironment environment",
    .action_fields      = ECHO_ACTION,
    .observation_fields = ECHO_OBS,
    .state_size = sizeof(echo),
    .reset      = echo_reset,
    .step       = echo_step,
    .state      = echo_state
};

int main(int argc, char **argv) { return oe_main(argc, argv, &ECHO); }
```

**No allocator. No ownership question. No error branch. No null check.** The server
allocates and zeroes `state_size` bytes per session and hands them back as `self`, so
N concurrent sessions cost the author no thought; nothing there needs releasing
because nothing was taken. `oe_obj_set_*` cannot fail from your side — an exhausted
budget is latched by the library and becomes one error frame, once, at the encode
boundary. Every getter takes a fallback and tolerates a NULL.

That is not a style guideline. `make check` greps `envs/echo.c` for four spellings —
the arena type, the two C allocator functions and the error-name helper — and fails
the build if any appears. Add one and watch.

Two field tables, one state struct, three callbacks, one table, one `main` — and that
buys all sixteen routes, `/schema`, `/openapi.json`, eight concurrent sessions and
RFC 6455. Including the reference project's own conformance verdict, on that file,
running on port 8010 above:

```console
$ cd reference/OpenEnv
$ PYTHONPATH=src .venv-oe/bin/python -m openenv.cli validate \
      --url http://127.0.0.1:8010 | grep -E 'standard_profile|required_'
  "standard_profile": "openenv-http/1.x",
    "required_passed_count": 6,
    "required_total_count": 6
```

(It emits a JSON report; the grep keeps the verdict and drops the six per-criterion
blocks below it.)

[`envs/counter.c`](envs/counter.c) adds a reward and a `done` condition;
[`envs/rewards.c`](envs/rewards.c) is the one that makes the reward divergence visible
from outside. [`envs/README.md`](envs/README.md) is the guide.

---

## Embedding it, and shipping it

### The protocol is a pure function, and you can embed just that

```c
oe_err oe_session_frame(oe_session *s, const char *in_json, size_t in_len,
                        oe_buf *out, bool *should_close);
oe_err oe_http_handle(const oe_env *env, const char *req, size_t req_len,
                      oe_arena *msg_arena, oe_buf *out);
```

Those two contain every byte OpenEnv will ever put on a wire. They open no socket,
read no clock and own no global — and that is checkable rather than asserted. A
program that includes only [`include/openenv/embed.h`](include/openenv/embed.h),
linked against the **whole** archive — the one containing the accept loop, the client
and `src/wire/net.c` — comes out with the undefined-symbol list below and speaks the
protocol anyway:

```console
$ make check-embed
--- (c) embed.h alone: the protocol with no socket in the binary ---
ok    the control: build/rel/libopenenv.a does reference socket()
ok    no socket, no poll, no signal, no clock in the finished program
      nm -u build/embed/pure — everything it needs:
        abort     calloc    fflush    fprintf   free
        getenv    malloc    memcmp    memcpy    memset
        printf    puts      snprintf  strlen    strtod
      pure: no socket, no clock, no server — just frames
        ok    {"type":"reset","data":{}}
              -> {"type":"observation","data":{"observation":{"metadata":{},"ticks":0},"reward":null,"done":false}}
        ok    {"type":"step","data":{"n":7}}
              -> {"type":"observation","data":{"observation":{"metadata":{},"ticks":7},"reward":7,"done":true}}
        ok    {"type":"teleport"}
              -> {"type":"error","data":{"message":"Unknown message type: teleport","code":"UNKNOWN_TYPE"}}
ok    and it speaks the protocol: reset, step, and an error frame
```

(The libc symbols really are printed one per line; they are reflowed here to five
columns and nothing else was changed.) No socket, no poll, no clock, no signal.
`printf` and `puts` are the test program's own output; the ones around `malloc` are
`src/wire/arena.c`, the single translation unit allowed to own memory; `strtod` and
`snprintf` are JSON numbers. **That is the entire operating-system dependency of the
OpenEnv protocol** — and note the line above it: the test asserts a **positive
control** first, because a negative result about something that is not there proves
nothing.

That was route (c). `make check-embed` compiles three strangers, not one: route (a) is
`pkg-config` against a real `make install` into a throwaway `DESTDIR`, and route (b)
vendors the sources through `openenv.mk` and compiles them under a deliberately
hostile flag set —

```console
--- (b) vendored sources, compiled with a hostile flag set ---
      their flags:  cc -std=gnu17 -O2 -Wall -Wextra -Werror -D_GNU_SOURCE -D_FORTIFY_SOURCE=2 -DNDEBUG -funsigned-char -fvisibility=hidden -fno-common
ok    the sources compile AND RUN under a flag set that is not ours
```

— not one flag of which is ours, and then *runs* the result and diffs protocol bytes.
That is why this project's feature-test macros live at the top of the `.c` files that
need them and never in `CFLAGS`: in `CFLAGS` it works right up until somebody vendors
you.

That same I/O-free property is what makes the corpus replay above possible at all: no
socket, no port, no Python, and `time ./build/rel/tests/t_replay` reports `0m0.002s`.

### The container contract is two sentences

> Listen on port 8000, bound `0.0.0.0`. Answer `GET /health`.

`make docker` builds a two-stage image — alpine builder, `FROM scratch` final — and
then proves every word of that contract against a running container:

```console
$ make docker
--- the container contract ---
      595b79defd42 -> 127.0.0.1:32774
ok    GET /health answers from outside — so it bound 0.0.0.0, not loopback
      HTTP/1.1 200 OK
      content-length: 20
      content-type: application/json
      connection: close

      {"status":"healthy"}
ok    HEALTHCHECK reports healthy — the binary probed itself, with no curl in the image
ok    docker stop returned in 0s (the grace period is 10)

--- size ---
  miniopenenv:counter                              198344 bytes
  ghcr.io/huggingface/openenv-base:latest       467705200 bytes

  ratio: 2358x

docker: the container contract holds
```

Answering from outside *is* the `0.0.0.0` test, since a loopback bind is unreachable
through `-p`. The `HEALTHCHECK` is `CMD ["/openenv", "healthcheck"]` — the server
probing itself, because an image built `FROM scratch` has no curl and no shell to run
one in. Both sizes come from `docker image inspect --format '{{.Size}}'`, same
command, `linux/amd64`, uncompressed. And 198,344 bytes is also exactly the size of
the stripped static binary, because the image has no second file in it.

That comparison is narrower than it looks and the honest version is worth stating:
`openenv-base` is a *base* image carrying CPython and the dependency set every OpenEnv
environment inherits, while ours is a finished server with one environment compiled
in. Nobody did anything wrong. The claim is only this — **the smallest image that can
answer `GET /health` and run an episode is 194 kB, and 468 MB is where you start if
the answer is written in Python.** `tools/docker.sh` prints `UNMEASURED HERE` rather
than quoting that second number back at you when the base image is not on your
machine.

[`docs/PACKAGING.md`](docs/PACKAGING.md) is all of this in full — install, uninstall,
`pkg-config`, vendoring, embedding and the container — including the one honest
packaging limitation, which is that a consumer who pins `_POSIX_C_SOURCE` to a
*pre-2008* value on their own command line cannot vendor `src/wire/net.c`: our
`#ifndef` guard sees the macro already defined and can raise nothing. The error output
is pasted there.

---

## Limitations

Stated plainly, because a teaching repository that overstates itself teaches the wrong
lesson twice.

- **Single-threaded.** One `poll()` loop, no thread pool, no `fork`. An environment's
  `step()` runs inside the loop, so a slow step blocks every other session and
  `GET /health` with it. That matches the reference under a synchronous environment,
  but it makes this the wrong host for an environment whose step makes a network call
  of its own. The reasoning — `max_sessions` is a number the server *puts in a frame*,
  so workers would make it lie — is in [`src/server/README.md`](src/server/README.md).
- **No TLS**, in the server or the client. `https://` and `wss://` are refused at the
  call that names them — `OE_EUSAGE` from `oe_client_open`, a printed refusal from
  `oe_probe` — rather than silently downgraded or discovered as a connection that never
  completes. Put a reverse proxy in front, which is exactly what the reference's own
  Spaces provider does (`hf_sandbox_provider.py:286-292`).
- **MCP tool tables are refused.** `tools/list` and `tools/call` answer the canned
  `-32603 "Environment does not support MCP"` that the reference gives for every
  non-MCP environment. There is no OpenEnv-defined shape for a tool table — three
  incompatible ones ship upstream — so implementing one would be inventing protocol.
  Four corpus cases are out of scope for this reason.
  [`docs/NOT-THE-PROTOCOL.md`](docs/NOT-THE-PROTOCOL.md) has the argument.
- **Production mode is not implemented.** We serve simulation mode only. The route
  table carries a `simulation_only` column and exactly three rows set it — `/reset`,
  `/step`, `/state` — but nothing ever puts the server into production mode, so those
  three are always present where the reference would answer `404`. Four corpus cases
  are expected-divergent for this reason. `WS /ws` is unaffected.
- **`GET /openapi.json` is deliberately not byte-exact.** We emit the smallest
  well-formed OpenAPI 3.1 document that answers the two questions anything has been
  observed to ask of it; the reference emits 17 KB of FastAPI prose. Both are checked
  against the validator, and this is the fifth expected-divergent case.
- **Close-frame reason strings diverge** from the reference's. The close *code* is what
  a peer acts on, and those match everywhere but one: a 64-bit length with the sign bit
  set is `1002` here and `1009` upstream (`src/wire/ws.c` rule 5, divergence 5 in
  [`docs/NOT-THE-PROTOCOL.md`](docs/NOT-THE-PROTOCOL.md)). The reason is prose. So the
  byte-exactness claim is scoped to observation, state and error payloads, and is never
  blanket.
- **A client reads half a megabyte, and that is the only number — but the multiplier
  behind it was measured twice, and the first measurement was wrong.**
  `OE_WS_MAX_FRAME_CLIENT` is **512 KiB**, against the 16 MiB it used to advertise. A
  parse tree is not the size of its source text, so the cap is the message arena divided
  by the worst measured cost of parsing a byte:
  `OE_CLIENT_MSG_ARENA_MAX / OE_JSON_ARENA_PER_BYTE = 128 MiB / 256`. Three static
  assertions in [`src/client/client.c`](src/client/client.c) refuse to compile if any of
  the caps and the arena ever disagree again.

  That divisor was **128**, from a sweep that varied one shape family's inner length and
  never varied its **depth** — and 128 was *below* the true worst case rather than 27%
  above it. Re-swept across families, an array of `[` chains at depth 62 costs **128.23
  bytes of arena per byte of JSON**, against a dense integer array's 59.00 and the old
  candidate's 93.25. Bisected over a real socket, that is not academic: the old pair
  accepted 523,774 bytes of that shape and refused 523,775 with `OE_ENOMEM` — our
  constant, not the advertised one — while its static assertion passed, because
  64 MiB / 128 is exactly 524,288 with no slack at all.

  Re-bisected over a real socket at the corrected pair, one envelope per frame, all five
  shapes now stop in the same place and name the same constant:

  | payload shape | largest message accepted | first refused | error |
  |---|---|---|---|
  | one long JSON string | 524,288 B | 524,289 B | `OE_ETOOBIG` |
  | dense 1-digit array | 524,288 B | 524,289 B | `OE_ETOOBIG` |
  | dense 3-digit array | 524,288 B | 524,289 B | `OE_ETOOBIG` |
  | array of 1-element arrays | 524,288 B | 524,289 B | `OE_ETOOBIG` |
  | array of depth-59 `[` chains | 524,288 B | 524,289 B | `OE_ETOOBIG` |

  It is still a measurement and not a proof: those are the shapes that were tried, and
  the previous value of this constant is why that sentence is not a formality.
  `tests/t_client.c` now parses a maximal document of the *deep* shape through the same
  copy-then-parse sequence a real call makes, so the next person to find a worse one
  gets a failing test rather than a failing promise.
  **What it costs, twice over.** A string-shaped payload of up to 4 MB used to be
  delivered and is now refused — the price of a cap that holds for every shape. And the
  correction doubled the per-handle ceiling from 64 MiB to **128 MiB**; that is a
  ceiling and not a reservation, an ordinary exchange costs a few kilobytes, but it is
  the number to budget worst case against. `atari_env`'s 100,800 integers still arrives
  whole (**403,316 bytes**, re-verified over a real socket), with a 23% margin.
- **A message's arena budget is a flat ceiling, not a function of the message.**
  Every message on a server gets `OE_CONN_MSG_MAX`, 8.31 MiB, whether it is ten bytes
  or a megabyte. The obvious refinement — `8 × msg_len + 64 KiB` — was **built and
  measured, and it does not work**, because the same arena holds the environment's
  answer and nothing knows that length in advance: a 41-byte `step` frame answered with
  a 400,000-byte observation costs the arena 2,804,356 bytes, 68,399× the message that
  asked for it. The smallest factor that keeps that case working is 31,983, at which
  the formula has already saturated the flat ceiling for every frame over 271 bytes.
  A ceiling is not a reservation either — two arenas 133× apart in budget hold the same
  bytes for the same work — so a tighter budget saves no memory and can only refuse.
  Both facts are tests (`tests/t_arena.c`, `tests/t_conn.c`);
  [`docs/MEMORY.md`](docs/MEMORY.md#what-was-open-and-how-it-closed) has the numbers.
- **A document this library writes can be one this library refuses to read**, by eight
  levels. `OE_JSON_ECHO_HEADROOM` gives the writer `OE_JSON_MAX_DEPTH + 8` so that a
  `VALIDATION_ERROR` can echo a peer's deepest legal value back inside four levels of
  envelope. Not reachable through either transport's envelope; reachable by an
  embedder calling `oe_json_dup`. Accepted rather than fixed, because truncating the
  echo would break byte-exactness against pydantic.
  [`docs/FUZZING.md`](docs/FUZZING.md) §4 states it and
  `tests/fuzz/corpus/session/deep-action.txt` keeps the input.
- **216 Autobahn cases are permessage-deflate and we do not negotiate it** (RFC 7692,
  not RFC 6455), and 38 more are refused by the size caps with a clean close 1009. The
  result is `258 OK / OK, 259 expected exceptions, 0 unexpected` out of 517 — every
  exception is one line of `tests/autobahn/expected.txt` with its reason beside it, and
  an unexpected pass fails the run just as an unexpected failure does.

**The fuzzers found two real bugs, and both are fixed.** An `(int64_t)` conversion of
an out-of-range `double` — undefined behaviour reachable from
`POST /step {"action":{"amount":1e400}}` — and `oe_json_dup` refusing, by one level, a
document `oe_json_parse` accepts. Each has a unit test and a regression
input; [`docs/FUZZING.md`](docs/FUZZING.md) has both, plus the three places the
Autobahn oracle was wrong and the code was right.

---

## Reading order

Start at [`docs/TOUR.md`](docs/TOUR.md), which walks the code in a deliberate order —
sixteen numbered steps, twenty-one stops, about an hour, opening with *the dependency
graph is the compiler's order; this document is yours.* Its steps 1–7 are advertised
as the complete answer to "what *is* OpenEnv".

The short version below is a strict SUBSEQUENCE of the tour, and the step numbers are
printed so the two documents cannot quietly disagree. The ordering is load-bearing in
one place: `types.h` comes before `encode.c`, because `encode.c` uses `oe_reward`,
`oe_obs`, `OE_TX_HTTP`/`OE_TX_WS` and the four envelope-key macros inside its first
thirty lines, and a reader who meets them there is guessing.

1. **[`tour/01_minimal.c`](tour/01_minimal.c)** *(step 2)* — the protocol,
   hand-written, as string literals.
2. **[`include/openenv/openenv.h`](include/openenv/openenv.h)** *(step 3)* — the public
   API, every declaration tagged `[WIRE]`, `[SDK]` or `[POLICY]`.
3. **[`envs/echo.c`](envs/echo.c)** *(step 4)* — the whole of what an environment author
   writes.
4. **[`src/proto/types.h`](src/proto/types.h)** *(step 6)* — the message and error
   vocabulary. The comment **is** the specification; there is no other written
   statement of what OpenEnv puts on a wire.
5. **[`src/proto/encode.c`](src/proto/encode.c)** *(step 7)* — the two observation
   encoders, side by side, with the divergence table physically between them.
6. **[`tour/02_conformant.c`](tour/02_conformant.c)** *(step 8)* — the same environment
   as step 1, with the library, and the `diff` that proves the two agree.
7. **[`examples/oe_probe.c`](examples/oe_probe.c)** *(step 13b)* — run it.

[`src/wire/README.md`](src/wire/README.md) is worth reading beside any of these — what
the plumbing layer is, and why none of it is OpenEnv — but it is an aside rather than
a stop on the path.

`cat src/*/README.md` is a sixty-second architectural tour on its own; each opens with
a claim you can check.

### The four questions, answered with links

| Question | Answer |
|---|---|
| **What *is* the protocol?** | the section above, then [`docs/PROTOCOL.md`](docs/PROTOCOL.md) — our statement of it, with the twenty-three numbered server requirements |
| **What is *not*?** | [`docs/NOT-THE-PROTOCOL.md`](docs/NOT-THE-PROTOCOL.md) — every refusal, with the reference's observed bytes |
| **What must an environment author write?** | [`envs/README.md`](envs/README.md), and [`envs/echo.c`](envs/echo.c) in full |
| **Where is the protocol underspecified?** | [`docs/GAPS.md`](docs/GAPS.md) — generated from the markers at the lines that had to choose anyway |

Also: [`docs/WARTS.md`](docs/WARTS.md) and [`docs/BOUNDARY.md`](docs/BOUNDARY.md) (both
generated), [`docs/MEMORY.md`](docs/MEMORY.md) (one rule: nothing this library hands
you needs freeing, and everything it hands you dies at your next call on that handle),
[`docs/ERRORS.md`](docs/ERRORS.md), [`docs/SECURITY.md`](docs/SECURITY.md),
[`docs/PORTING.md`](docs/PORTING.md) (rewrite one file),
[`docs/FUZZING.md`](docs/FUZZING.md),
[`docs/PACKAGING.md`](docs/PACKAGING.md) (install, vendoring, embedding, the
container), [`CONVENTIONS.md`](CONVENTIONS.md).

---

## Provenance

This is a cleanroom implementation. **No upstream code is vendored here** — not a
line. The protocol was re-derived by booting the reference implementation and
recording what came out of the socket.

Two exceptions worth naming, because "no Python in the tree" is the sort of claim that
is easier to say than to keep. `git ls-files` does return six `.py` files: all six are
under [`interop/`](interop/recapture.py), all six are ours, and every one of them
*imports* the reference rather than copying it — they are the harnesses that put a
real Python client in front of our server and capture the corpus. And the string
`BSD-3-Clause` appears in exactly one file that is not prose about it: inside the
captured body of `GET /openapi.json` in the corpus, which is recorded evidence and
not source. (The qualifier is not a hedge. An earlier draft said the string appears
"once in the tree", which is a checkable claim, and
`git ls-files -z | xargs -0 grep -o BSD-3-Clause | wc -l` refutes it — every
paragraph that discusses the audit, this one included, adds hits of its own.
Writing a count down is what broke it. Scoped to source and fixtures, it survives.)

That corpus is checked in at
[`tests/fixtures/reference-corpus.json`](tests/fixtures/reference-corpus.json): 79
byte-exact cases — 55 HTTP exchanges with status lines and every header, 24 WebSocket
sessions with the RFC 6455 handshake and every frame in both directions — captured at
revision `60ecc7b7d6ecf830448aa9fbf330e3c7cecbc542` against `fastapi 0.140.0`,
`pydantic 2.13.4` and CPython 3.13.7. [`interop/recapture.py`](interop/recapture.py)
is what produced it — not in one command: it needs four reference servers already
listening, and this repository ships launchers for two of them, which the script's
docstring states rather than leaving to be found out. The revision is recorded
*inside* the corpus, under `captured_with`, so a fixture can never drift from the
claim about where it came from.

Every factual claim in this codebase is one of four kinds, and the source tells you
which: **captured** (`corpus case N`), **probed** (`[probed]`, recorded in
[`docs/evidence/`](docs/evidence/OBSERVED-WIRE.md)), **read** (a `file.py:line`
citation) and **ours** (a `GAP-nn` marker). A wart backed by captured bytes is a fact
about the protocol; a wart backed by a reading of Python is a fact about one
implementation of it, and the two deserve different confidence from anybody writing a
third. There is one row in the divergence table in `src/proto/encode.c` that says
outright **NOTHING pins this** — how a float is spelled — because every captured reward
falls in the range where the two formatters agree.

[`docs/PROVENANCE.md`](docs/PROVENANCE.md) is all of it.

---

## License

Apache-2.0. See [LICENSE](LICENSE).

OpenEnv is a trademark of its respective owners; this project is not affiliated with
or endorsed by Hugging Face. The reference implementation is BSD-3-Clause.
