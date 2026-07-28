# envs/ — what an environment author actually writes

```sh
grep -cE 'malloc|free|oe_arena|oe_err_name' envs/echo.c   # -> 0
make check                                                # rule 10 enforces it
wc -l envs/*.c                                            # 180, 113, 175 (counter, echo, rewards)
```

The first command prints `0`, and the second is why it will keep printing `0`.

**An environment is a const table and three callbacks.** No allocator, no
ownership question, no error branch, no null check, no socket, no HTTP, no JSON,
no framing, no schema code and no validator. If writing one requires more than
that, the library has failed, and `tools/check.sh` rule 10 is the version of
that sentence a machine can decide: it greps `echo.c` for four spellings — the
arena type, the two C allocator functions, and the error-name helper — and fails
the build if any of them appears.

That is a deliberately hostile rule to live under. It is also the only kind of
claim about ergonomics that is worth making.

## The three, in the order to read them

| | File | What it adds | Statements |
|-|------|--------------|-----------|
| 1 | `echo.c` | **the whole author contract.** Two field tables, one state struct, three callbacks, one `oe_env`, one `main` | 45 |
| 2 | `counter.c` | state that survives a step, a reward, a `done` condition, and a `state` callback with something in it | — |
| 3 | `rewards.c` | one `step`, and the same reward arriving as **two different JSON types** on the two transports | — |

`make lines` prints the measured version of that column; `envs/` totals 206
lines of code across all three.

## `counter.c` may not be improved, and that is not a style rule

The counter exchanges in `tests/fixtures/reference-corpus.json` were captured
from a Python server running `interop/probe_env.py`, of which `counter.c` is a
**literal port**. Change it and you have not changed an example — you have
changed what the corpus *means*, because `tests/t_replay.c` would then be
diffing our bytes against a recording of some other environment.

So `done` is `total >= 3` and not `> 3`. `reward` is `float(total)`, a REAL,
which is why every captured reward reads `1.0` and never `1`. `episode_id` is
`episode_id or "ep-fixed"`, so the empty string takes the default too. Each of
those is a byte in the fixtures.

`tests/counter_env.h` is the same table with no `main`, because the replay must
link no socket and a program must not include from `tests/`. **The two are a
pair: change one, change the other.**

## `rewards.c` exists to make one wart visible from a shell

`reward` is one wire field with four JSON types, and the two transports disagree
about it (`WART-03`). The counter environment always returns `float(total)`, so
nothing it produces can show the difference — an integral float is the one value
both encoders agree on.

This one returns a reward of each type on request, so the same `step` against
the same server answers `"reward":1.0` over `POST /step` and `"reward":true`
over `WS /ws`. The banner in the file is the shell recipe, about thirty seconds.

`interop/reward_env.py` is its Python twin, `tests/reward_env.h` is the
socket-free form, and `tools/interop.sh` oracle 2b drives it with the genuine
upstream client to prove the real client reads bool, int and float back as
themselves.

## The memory rule, in the one sentence an author needs

> **Nothing this library hands you needs freeing. Everything this library hands
> you dies at your next call on that handle.**

You declare `state_size`; the server allocates and **zeroes** that many bytes
per session and hands you the pointer as `self`. You never `malloc` and never
`free`, so N concurrent sessions cost you no thought at all. Every getter takes
a fallback and tolerates NULL. [`../docs/MEMORY.md`](../docs/MEMORY.md) is the
whole model; the sentence above is the whole of what writing an environment
requires.

Callbacks return `oe_err`. Returning non-`OE_OK` is how the protocol's
`EXECUTION_ERROR` frame is produced — a `void`-returning `step()` would make
that frame unreachable and a whole branch of the protocol untestable.

## What the field table is, and what it is not

C has no reflection, so the four-member `oe_field` table is this project's
**entire** substitute for Pydantic. It has exactly three consumers:
`GET /schema`, `GET /openapi.json`, and the request validator.

**The table is not on the wire and three of its four members are.** Rename the
type or reorder the struct and no Python client can tell; rename a *field* and
you have silently changed a published schema, because `name`, `json_default` and
`description` are copied out verbatim. That is why `oe_field` carries a tag per
member rather than one on the struct — the boundary runs *through* the type.
[`../docs/BOUNDARY.md`](../docs/BOUNDARY.md) is the generated index.

`required` is **derived** from `json_default == NULL`, exactly as pydantic
derives it. One fact, one encoding, and no way for the table to contradict
itself.

Three fields you never declare and always get: `metadata` on every action, and
`done` / `reward` / `metadata` on every observation. They belong to OpenEnv
rather than to you, and watching them materialise out of framework code is the
lesson.

## Not here

Anything about *how* those callbacks get called. That is
[`../src/server/`](../src/server/README.md), and the point of this directory is
that an author never has to go there.

## See also

- [`../docs/TOUR.md`](../docs/TOUR.md) — steps 4, 5 and 7 are these three files
- [`../include/openenv/openenv.h`](../include/openenv/openenv.h) — the author's whole API, every declaration tagged
- [`../tour/README.md`](../tour/README.md) — the same environment written twice: once with the library and once without
- [`../examples/README.md`](../examples/README.md) — the other end: programs that *drive* an environment
