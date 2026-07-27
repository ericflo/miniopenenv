# The tour

**The dependency graph is the compiler's order. This document is yours.**

Fourteen steps, about forty-five minutes. Steps 1–7 are the complete answer to
"what *is* OpenEnv"; everything after them is how a server that has to survive
strangers is built underneath it. Each step is marked `READ:n` in the source
tree, so you can find where you are from inside any file.

Some steps do not exist yet. They are listed anyway, because a reading path
with holes in it is still a map and a map with the destinations removed is not.

| # | Read | What it answers |
|---|------|-----------------|
| 1 | `README.md` | What this is, and the two-column line count |
| 2 | `tour/01_minimal.c` (and its cited Python twin) | **The protocol, entire.** 64 statements of C beside 78 of Python. `make lines` prints the split |
| 3 | `include/openenv/openenv.h` | The public API, three tags, no ceremony |
| 4 | `envs/echo.c` *(not written yet)* | What an environment author actually writes |
| 5 | `tests/counter_env.h` (`envs/counter.c` when it lands) | ... with state, and a `done` condition. A literal port of `interop/probe_env.py`, which is the environment the corpus was captured against |
| 6 | `src/proto/types.h` | The message vocabulary, named once — five message types on one socket |
| 6b | `src/proto/routes.h` | ... and the other half of it: sixteen routes, as a table |
| 7 | `src/proto/encode.c` | The two encoders, and the diff between them |
| 7b | `src/proto/errors.c` | What a refusal looks like, and the `url` rule that is not what it looks like |
| 7c | `src/proto/validate.c` | Lax coercion, and why a strict validator fails the replay |
| 8 | `tour/02_conformant.c` *(not written yet)* | The same program, hardened |
| 9 | `include/openenv/embed.h` | Using the protocol without our main loop — and the seam the corpus replays through |
| 10 | `src/server/session.c` | One episode, one arena, five message types |
| 11 | `src/server/http_stateless.c` | The HTTP half, and why it validates differently |
| 12 | `src/wire/limits.h` | **Every hard cap, with its reason.** Read this one twice |
| 13 | `src/wire/json_parse.c` | RFC 8259 by recursive descent, and CPython's diagnostics |
| 14 | `src/wire/ws.c` | RFC 6455. Last, or never |

## Before you read anything

Run the suite in verbose mode:

```sh
V=1 make test
```

Every case name in `tests/` is a sentence, and read end to end they are the
specification of the wire layer:
`a_control_frame_may_sit_between_two_fragments`,
`nesting_is_capped_before_the_stack_is`,
`no_cut_changes_the_answer`,
`a_request_becomes_slices_of_the_caller_s_own_bytes`. About 150 lines, and it
is the cheapest orientation available.

Then:

```sh
make lines
```

which prints the claim step 2 exists to make, as a measurement rather than a
paragraph. And:

```sh
./build/rel/tests/t_replay
```

which replays all seventy-one captured reference exchanges through the four
pure functions in `include/openenv/embed.h` — no socket, no port, no Python,
under a millisecond — and prints, by name and with its reason, every case it did
**not** replay.

## The directory READMEs

`cat src/README.md src/*/README.md` is a sixty-second architectural tour. Each
one opens with a claim you can check with one command.

## Where the rest of this documentation lives

Until the files below are written, the content is in the headers, and each stub
says which header holds it.

- `docs/MEMORY.md` — the arena model
- `docs/ERRORS.md` — one flat enum, and why errors never reach a peer
- `docs/PORTING.md` — the one file with platform conditionals in it
- `docs/SECURITY.md` — the posture, cap by cap
- `docs/NOT-THE-PROTOCOL.md` — what we refuse to implement, and the reference's bytes for each
- `docs/evidence/OBSERVED-WIRE.md` — captured traffic, byte for byte
- `docs/evidence/REFERENCE-NOTES.md` — where each measured constant came from
