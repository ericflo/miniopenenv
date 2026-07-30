# Observed wire traffic

This file holds the exchanges that are **probed** rather than captured:
questions put to a running reference server that the corpus does not answer.
The corpus is the machine-readable capture the tests actually assert against —
**[`../../tests/fixtures/reference-corpus.json`](../../tests/fixtures/reference-corpus.json)**,
103 byte-exact cases from the reference server. Test files cite it by case number
(`corpus case 30`), and `tests/t_http.c`, `tests/t_ws.c` and
`tests/t_json_write.c` each name the cases they pin.
[`../PROVENANCE.md`](../PROVENANCE.md) is how it was made and how it is used.

[`../PROVENANCE.md`](../PROVENANCE.md#where-each-kind-of-claim-comes-from)
explains why the probed/captured distinction matters. A wart
([`../WARTS.md`](../WARTS.md)) backed by captured bytes is a fact about the
protocol. A wart backed by a probe is a fact about one implementation of it.
And a third implementer deserves to know which they are reading.

**Provenance for everything below:** `openenv` at
`60ecc7b7d6ecf830448aa9fbf330e3c7cecbc542`, with `fastapi 0.140.0`,
`pydantic 2.13.4`, `starlette 1.3.1`, `uvicorn 0.51.0`, on CPython 3.13.7. The
server probed was `interop/probe_env.py` — the Python environment
`envs/counter.c` is a literal port of.

---

## There is no episode state machine

The probes behind `GAP-01` and `GAP-02`, on one WebSocket connection, in this
order: a `step` before any `reset`, two more `step`s to reach `done`, two more
`step`s **after** `done`, then two `reset`s in a row.

**The genuine reference server**, `uvicorn probe_env:app`:

```text
>> {"type":"step","data":{"amount":1,"note":"before-any-reset"}}
<< {"type":"observation","data":{"observation":{"metadata":{"steps":1},"total":1,"last_note":"before-any-reset"},"reward":1.0,"done":false,"metadata":{"steps":1}}}
>> {"type":"step","data":{"amount":1,"note":"b"}}
<< {"type":"observation","data":{"observation":{"metadata":{"steps":2},"total":2,"last_note":"b"},"reward":2.0,"done":false,"metadata":{"steps":2}}}
>> {"type":"step","data":{"amount":1,"note":"c"}}
<< {"type":"observation","data":{"observation":{"metadata":{"steps":3},"total":3,"last_note":"c"},"reward":3.0,"done":true,"metadata":{"steps":3}}}
>> {"type":"step","data":{"amount":1,"note":"after-done-1"}}
<< {"type":"observation","data":{"observation":{"metadata":{"steps":4},"total":4,"last_note":"after-done-1"},"reward":4.0,"done":true,"metadata":{"steps":4}}}
>> {"type":"step","data":{"amount":1,"note":"after-done-2"}}
<< {"type":"observation","data":{"observation":{"metadata":{"steps":5},"total":5,"last_note":"after-done-2"},"reward":5.0,"done":true,"metadata":{"steps":5}}}
>> {"type":"reset","data":{}}
<< {"type":"observation","data":{"observation":{"metadata":{},"total":0,"last_note":"reset"},"reward":null,"done":false}}
>> {"type":"reset","data":{}}
<< {"type":"observation","data":{"observation":{"metadata":{},"total":0,"last_note":"reset"},"reward":null,"done":false}}
```

**`./build/rel/bin/counter`**, the same seven messages:

```text
<< {"type":"observation","data":{"observation":{"metadata":{"steps":1},"total":1,"last_note":"before-any-reset"},"reward":1.0,"done":false,"metadata":{"steps":1}}}
<< {"type":"observation","data":{"observation":{"metadata":{"steps":2},"total":2,"last_note":"b"},"reward":2.0,"done":false,"metadata":{"steps":2}}}
<< {"type":"observation","data":{"observation":{"metadata":{"steps":3},"total":3,"last_note":"c"},"reward":3.0,"done":true,"metadata":{"steps":3}}}
<< {"type":"observation","data":{"observation":{"metadata":{"steps":4},"total":4,"last_note":"after-done-1"},"reward":4.0,"done":true,"metadata":{"steps":4}}}
<< {"type":"observation","data":{"observation":{"metadata":{"steps":5},"total":5,"last_note":"after-done-2"},"reward":5.0,"done":true,"metadata":{"steps":5}}}
<< {"type":"observation","data":{"observation":{"metadata":{},"total":0,"last_note":"reset"},"reward":null,"done":false}}
<< {"type":"observation","data":{"observation":{"metadata":{},"total":0,"last_note":"reset"},"reward":null,"done":false}}
```

Byte for byte identical. Four facts fall out of it:

| Probe | Result |
|---|---|
| `step` before any `reset` | **accepted.** An ordinary observation, `total` 1 |
| `step` after `done:true` | **accepted, repeatedly.** `done` stays true and the environment keeps mutating |
| a second `reset` | accepted; state re-initialised |
| `done` | is a **field on an observation**, and nothing in the protocol reads it |

**There is no episode state machine on the wire.** Any sequencing discipline
lives in the *client*, by convention. That is a protocol gap and not a subtlety,
and it is why `struct oe_session` in `src/server/session.c` has no phase field:
inventing one would reject traffic a conforming server accepts, including
traffic in the corpus.

The corpus pins the first of the four on its own — case 59, `ws: step before
reset (LEGAL - no episode state machine)`. The other three are why this section
exists.

---

## The other probed facts, and where each is argued

Each of these is a `[probed]` citation in the source rather than a corpus case,
and each is argued at the line it decides:

| Fact | Where |
|---|---|
| the two transports disagree about `reward`'s JSON type | `WART-03`; `envs/rewards.c` is that probe as a program |
| a non-minimal RFC 6455 length is **accepted** by the reference | `src/wire/ws.c` rule 4, with the exact header bytes |
| the reference's close-frame reason strings, all ten | the table above `validate_frame` in `src/wire/ws.c` |
| a WebSocket version mismatch is `400 text/plain`, not `426` | `src/wire/ws.h`, at `oe_ws_server_write_refusal` |
| integers wider than `int64_t`, in three bands | `src/proto/validate.c`, at the conversion |
| the reference pings at 20 s and drops at 40 s | `src/client/README.md`, and `OE_WS_IDLE_MS` in `src/wire/limits.h` |
| where our frame cap bites a real client — 100 KB accepted, 300 KB closes | `tools/interop.sh` oracle 2c, which re-measures it on every run |

## See also

- [`REFERENCE-NOTES.md`](REFERENCE-NOTES.md) — where each measured constant came from
- [`../PROVENANCE.md`](../PROVENANCE.md) — the corpus, the fourteen oracles, and the four kinds of claim
- [`../GAPS.md`](../GAPS.md) — `GAP-01` and `GAP-02` are the two this page is the evidence for
- [`../NOT-THE-PROTOCOL.md`](../NOT-THE-PROTOCOL.md) — the eight deliberate divergences, several of which are rows in the table above
