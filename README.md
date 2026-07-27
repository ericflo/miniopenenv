# miniopenenv

**A cleanroom implementation of the [OpenEnv](https://github.com/huggingface/OpenEnv)
protocol, in C99, written to be read.**

> The reference implementation is 752 Python files and 164,000 lines. The protocol
> inside it is a JSON envelope with four keys, seven message types, and a route table
> you can hold in your head. This repository exists to make that difference visible.

If you have tried to learn OpenEnv and found it hard to tell where *the protocol* ends
and *a Python library that speaks it* begins — that confusion is the reason this exists.
Here the boundary is not described, it is **enforced**: `src/wire/` may not contain a
single OpenEnv word, `src/proto/` may not contain a single system call, and `make check`
fails the build if either stops being true.

It is written in C not because C is a good language for RL infrastructure, but because
it is impossible to accidentally paraphrase Python in it. Every line had to be
re-derived from observed bytes.

---

## Status

**All three milestones are done.**

**1.** The genuine upstream Python `EnvClient` completes a full episode against
`tour/01_minimal.c`, using an interop harness byte-identical to the one that drives the
real Python server.

**2.** Seventy of the seventy-nine captured reference cases — every one in scope — replay
**byte for byte** through two pure functions, with no socket, no network and no Python, in
under a millisecond. The other nine are printed by name with the reason they are not.

| | |
|---|---|
| ✅ `src/wire/` | arena, buffers, UTF-8, JSON, SHA-1, base64, sockets, HTTP/1.1, RFC 6455 |
| ✅ `tour/01_minimal.c` | the protocol as string literals; drives the real Python client |
| ✅ `src/proto/` | the pure protocol layer — encoders, validation, schema, JSON-RPC |
| ✅ `include/openenv/embed.h` | `oe_session_frame()` and `oe_http_handle()` — every byte, no I/O |
| ✅ `src/server/`, `src/client/` | the I/O hosts — one `poll()` loop, one lock-step client |
| ✅ `envs/`, `examples/` | three environments, a wire probe and a schema-driven agent |

### The protocol is a pure function

```c
oe_err oe_session_frame(oe_session *, const char *in, size_t n,
                        oe_buf *out, bool *should_close);
oe_err oe_http_handle  (const oe_env *, const char *req, size_t n,
                        oe_arena *, oe_buf *out);
```

Those two contain every byte OpenEnv will ever put on a wire. They open no socket, read
no clock and own no global — `make check` fails the build if `src/proto/` acquires any of
those. So the whole protocol is testable by replaying recorded traffic:

```console
$ ./build/rel/tests/t_replay
  79 cases from tests/fixtures/reference-corpus.json
  REPLAYED             70 cases (82 exchanges), byte for byte
  EXPECTED-DIVERGENT    5 cases
  OUT-OF-SCOPE          4 cases
```

Every non-replayed case is printed with its reason, and the test asserts all four counts,
so a case the classifier ever dropped fails the suite instead of vanishing.

---

## The claim, and how to check it yourself

```console
$ make
$ ./build/rel/bin/01_minimal --port 8910 &
$ curl -s http://127.0.0.1:8910/health
{"status":"healthy"}
```

That is a complete OpenEnv server. Now drive it with the *real* Python client — not a
mock, the actual `openenv.core.env_client.EnvClient` from HuggingFace. You need that
package importable; the harness imports it and nothing else:

```console
$ git clone https://github.com/huggingface/OpenEnv /tmp/OpenEnv
$ uv venv /tmp/oe && uv pip install --python /tmp/oe/bin/python \
      fastapi 'uvicorn[standard]' pydantic websockets requests fastmcp

$ PYTHONPATH=/tmp/OpenEnv/src /tmp/oe/bin/python \
      interop/interop_client.py http://127.0.0.1:8910
reset  -> total=0 reward=None done=False
step0  -> total=2 reward=2.0 done=False meta={'steps': 1}
step1  -> total=4 reward=4.0 done=True  meta={'steps': 2}
state  -> episode_id=ep-fixed step_count=3 total=6
INTEROP OK
```

Byte-for-byte the same output that harness produces against the Python reference.

### How big is the protocol, really?

Don't take a paragraph's word for it. The measurement is a build target:

```console
$ make lines
GROUP / DIRECTORY              CODE   TOTAL
-----------------------------------------------
proto  (THE PROTOCOL)          3921    8960
-----------------------------------------------
wire   (RFC plumbing)          4693    8999     <- HTTP, WebSocket, JSON, UTF-8, SHA-1...
server (I/O)                   2368    4078
client (I/O)                    807    1359
-----------------------------------------------
envs   (YOURS)                  206     455
tour                            254     440
  of which: THE PROTOCOL         64     <- *** this number ***
  of which: the socket          177
  the Python: PROTOCOL           78
  the Python: the socket          0
```

**64 lines of C against 78 lines of Python.** That is the honest comparison, and it is
the sharpest fact this project has. The 4,693 lines beside it are RFC 6455, RFC 8259
and HTTP/1.1 — work that `import fastapi` hides from you, and none of it is OpenEnv.

**Two columns, because there are two honest numbers.** CODE excludes comment and
blank lines; TOTAL does not. The protocol layer is ~3,700 lines of code and ~4,700 lines
of explanation, and that ratio is deliberate: `src/proto/types.h` is 80% comment
because the comment *is* the specification — there is no other written statement of
what OpenEnv puts on a wire. Compare the two columns for `wire/` (4,693 / 8,999) and
you are comparing comment density, which is why `make lines` prints both and subtotals
on the first.

The 78 comes from the reference project's own
`tests/test_core/aca_integration_server.py`, whose docstring admits it "implements
exactly what `GenericEnvClient` needs" — 109 lines of Python, and enough for the real
client to run an episode. **OpenEnv's own test suite contains the proof that OpenEnv is
small.** It is just hard to notice from inside 164,000 lines.

---

## The protocol, entire

A conforming server is an HTTP/1.1 server that answers:

| Method | Path | Purpose |
|---|---|---|
| `GET` | `/health` | `{"status":"healthy"}` — readiness. Providers never read the body. |
| `GET` | `/metadata` | name, description, version, author |
| `GET` | `/schema` | JSON Schema for action and observation |
| `GET` | `/openapi.json` | `info.version` selects the conformance profile |
| `POST` | `/mcp` | JSON-RPC 2.0; four methods |
| `WS` | `/ws` | **the episode** |

Over `/ws`, text frames, one JSON object each, strictly one response per request:

```jsonc
// client -> server                        // server -> client
{"type":"reset","data":{}}                 {"type":"observation","data":{…}}
{"type":"step","data":{<action fields>}}   {"type":"state","data":{…}}
{"type":"state"}                           {"type":"error","data":{…}}
{"type":"close"}                           {"type":"mcp","data":{…}}
```

And every observation is this envelope:

```json
{"observation": {…env-specific…}, "reward": 3, "done": false, "metadata": {…}}
```

`reward` is `bool | int | float | null`. There is exactly one `done` — no Gymnasium
`terminated`/`truncated` pair. That is the whole data model.

---

## What OpenEnv is *not*

Half the lesson. Each of these looks like protocol from inside the Python repo and
provably is not — see [`docs/NOT-THE-PROTOCOL.md`](docs/NOT-THE-PROTOCOL.md), where every
row carries the reference's actual observed bytes.

- **No authentication, no CORS.** None. Isolation is the container's job.
- **No protocol version on the wire.** Nothing in any header or payload.
- **No action or observation spaces.** No Gym-style space objects; `/schema` is it.
- **No legal-move or action-mask concept.** Connect4's `legal_actions` is an ordinary
  environment field with no protocol meaning.
- **No turn-taking or player identity.**
- **No episode state machine.** `step` before `reset` is accepted. `step` after
  `done:true` is accepted, indefinitely. Sequencing is client-side convention.
- **No session id, no correlation id, no streaming, no server-initiated frames.**
- **Rubrics, evals, harnesses, trainers, the CLI, `openenv.yaml`, the Hub integration,
  container providers, the Gradio UI** — zero wire footprint, all of it.

And some things genuinely *are* protocol but are accidents rather than design. Those get
marked `WART` in the source at the exact line that honours them — see
[`docs/evidence/OBSERVED-WIRE.md`](docs/evidence/OBSERVED-WIRE.md) for the recorded bytes.
Three examples:

- HTTP and WebSocket **encode the same observation differently** — HTTP coerces `reward`
  to a float and always emits `"metadata":null`; WebSocket passes `reward` through raw
  and omits empty metadata.
- `GET /state` silently drops every field your `State` subclass declares, because the
  route is typed to the base class. The WebSocket `state` message does not.
- HTTP `/reset` and `/step` are **stateless** — each builds a fresh environment and
  destroys it. Episodes are impossible over HTTP.

None of these is documented upstream. All were found by running the reference and
reading the bytes.

---

## Provenance

This is a cleanroom implementation. **No upstream code is vendored here** — not a line.
The protocol was re-derived by booting the reference implementation and recording what
came out of the socket. That corpus is checked in at
[`tests/fixtures/reference-corpus.json`](tests/fixtures/reference-corpus.json): 79
byte-exact cases including status lines, headers and the RFC 6455 handshake, captured
at revision `60ecc7b7`. [`interop/recapture.py`](interop/recapture.py) regenerates it.

A corpus is a fossil, though, and a fossil cannot be asked a new question. So four
oracles grade this implementation, in increasing order of meaning:

1. Byte-diff against the captured corpus — `make test`, no network, 70 of the 79 cases
   replayed exactly and the other nine printed with the reason they are not.
2. `openenv validate --url` — the reference project's own conformance suite, six
   required criteria, all six passing.
3. **The genuine upstream Python client completing an episode against our server.**
4. **Our client completing an episode against the genuine upstream Python server.**
   The reverse direction, and the only test in the tree that puts our client in front
   of a server we did not write. A client tested only against its own server is a
   mirror, not a measurement.

The last three are live — they need a second implementation running — so they are
`make interop` rather than part of `make check`, and they skip cleanly on a clone
that has no reference tree checked out.

---

## Building

No dependencies. No autotools, no CMake, no package manager.

```console
$ make          # build
$ make test     # unit tests, also under ASan + UBSan
$ make check    # the boundary rules, banned functions, portability
$ make interop  # the three live oracles, both directions (needs the reference tree)
```

C99, warning-clean under `-Wall -Wextra -Wpedantic -Wconversion -Wshadow`, and
`-pedantic-errors` for strict conformance. Linux and macOS.

---

## Reading order

Start at [`docs/TOUR.md`](docs/TOUR.md), which walks the code in a deliberate order.
The short version:

1. **`tour/01_minimal.c`** — the protocol, hand-written, as string literals.
2. **`src/wire/README.md`** — what the plumbing layer is, and why none of it is OpenEnv.
3. **`include/openenv/openenv.h`** — the public API, every declaration tagged `[WIRE]`, `[SDK]` or `[POLICY]`.
4. **`envs/echo.c`** — the whole of what an environment author writes: 45 statements, no allocator, no error branch. `make check` fails the build if that stops being true.
5. **`src/proto/encode.c`** — the two observation encoders, side by side, with the divergence table between them.
6. **`examples/oe_probe.c`** — run it. Every byte of a real session, with the rule behind each one printed beside it.

Also: [`docs/MEMORY.md`](docs/MEMORY.md) (one rule: nothing you are handed needs
freeing), [`docs/ERRORS.md`](docs/ERRORS.md), [`docs/SECURITY.md`](docs/SECURITY.md),
[`CONVENTIONS.md`](CONVENTIONS.md).

---

## License

Apache-2.0. See [LICENSE](LICENSE).

OpenEnv is a trademark of its respective owners; this project is not affiliated with or
endorsed by Hugging Face. The reference implementation is BSD-3-Clause.
