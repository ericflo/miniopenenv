# Not the protocol

**Refusals are pedagogy.** This project exists to make visible where the OpenEnv
protocol ends, and the sharpest way to do that is to say what a conforming
implementation does *not* have to do — with the reference's own bytes beside
each claim, so that "not protocol" is a measurement rather than an opinion.

Three different things are on this page, and confusing them is the mistake this
document exists to prevent:

| Kind | Means |
|---|---|
| **[absent]** | it is not on the wire at all. There is nothing to implement, and the absence is the lesson |
| **[out of scope]** | it is on somebody's wire, and we refuse to reproduce it, because reproducing it would be inventing protocol |
| **[divergent]** | we produce different bytes from the reference on purpose. Each one costs something, and the cost is stated |

Related: [`WARTS.md`](WARTS.md) is the opposite list — reference behaviour we
*do* reproduce even though nobody would have designed it.
[`GAPS.md`](GAPS.md) is the third category, where nobody decided at all.

---

## [absent] — there is nothing there

Each row below was established by reading captured traffic, not by reading
documentation. Start with the strongest available evidence: **seven distinct
header names appear across all 55 captured HTTP responses, and that is the
complete set.**

```console
$ python3 -c '...print every header name in the corpus...'
http cases: 55
every header name seen: ['allow', 'connection', 'content-length',
                         'content-type', 'date', 'location', 'server']
```

Five of them are on every response; `allow` appears on a 405 and `location` on
a 307. A typical one, complete, from case 0:

```text
HTTP/1.1 200 OK
date: Mon, 27 Jul 2026 05:54:34 GMT
server: uvicorn
content-length: 20
content-type: application/json
connection: close
```

Everything in the table below is either absent from that list or absent from
every payload.

| What people expect | The evidence it is not there |
|---|---|
| **authentication** | `www-authenticate` is not in the header set, and no captured request carries or provokes an `authorization` exchange |
| **CORS** | no `access-control-*` header exists in the set, including on the preflight-shaped `OPTIONS /health` — which is answered `405` (case 11) |
| **a protocol version** | nothing in any header or payload names one. `openenv.yaml` has `spec_version: 1` and that file never reaches a socket. `GET /openapi.json`'s `info.version` describes the *document* |
| **TLS** | nothing in the reference's server or client stack terminates it. The reference's own Spaces provider answers this by running a local plaintext proxy and pointing the client at it |
| **a session id** | sessions are per-WebSocket-connection, keyed by a server-side UUID that is never transmitted. `/mcp`'s `openenv/session/create` returns one, and it names a *different* kind of session — see below |
| **a correlation id** | `POST /step` accepts a `request_id` and never echoes it anywhere. `GAP-07` |
| **action or observation spaces** | no Gym-style space objects exist. `GET /schema` is the entire machine-readable shape description |
| **legal moves / action masks** | Connect4's `legal_actions` is an ordinary environment field with no protocol meaning. Nothing reads it |
| **turn-taking or player identity** | no field, no message type, no header |
| **`terminated` / `truncated`** | one `done`, and that is the whole terminal vocabulary |
| **an episode state machine** | `step` before `reset` is accepted; `step` after `done` is accepted, repeatedly; two `reset`s are accepted. `GAP-01`, `GAP-02` |
| **streaming, or any server-initiated frame** | strictly one request, one response. There is no state machine to hold a partial answer in |
| **rubrics, evals, harnesses, trainers, the CLI, `openenv.yaml`, the Hub integration, container providers, the Gradio UI** | zero wire footprint, all of it. None of it changes a byte a non-Python client sees |

The last row is the largest thing on this page by volume and the least
interesting on the wire, which is exactly the point this repository was built to
make.

---

## [out of scope] — on somebody's wire, and refused

### MCP tool tables

`tools/list` and `tools/call` on this server answer
`-32603 "Environment does not support MCP"` — for **every** environment, always.

That is not a stub. It is the reference's own answer for any environment with no
tool surface, it is byte-identical to what the reference emits for
`envs/counter`'s Python twin, and the corpus pins it (case 33). Our environment
model has no tool concept, so it is also the complete and correct answer here.

**What we refuse is inventing a tool shape**, and the reason is visible in the
bytes. Here is a real `tools/list` reply from the reference's `echo_env`
(corpus case 40, truncated after the first tool):

```json
{"jsonrpc":"2.0","id":1,"result":{"tools":[{"name":"echo_message","title":null,
"description":"Echo back the provided message.","inputSchema":{"additionalProperties":false,
"properties":{"message":{"type":"string","description":"The message to echo back"}},
"required":["message"],"type":"object"},"outputSchema":{"properties":{"result":{"type":"string"}},
"required":["result"],"type":"object","x-fastmcp-wrap-result":true},"icons":null,
"annotations":null,"meta":{"fastmcp":{"tags":[]}},"execution":null}]}}
```

and the matching `tools/call` reply (case 41):

```json
{"jsonrpc":"2.0","id":2,"result":{"content":[{"type":"text","text":"Hello!",
"annotations":null,"meta":null}],"structured_content":{"result":"Hello!"},
"meta":{"fastmcp":{"wrap_result":true}},"data":"Hello!","is_error":false}}
```

Read those two together. `inputSchema` and `outputSchema` are camelCase;
`structured_content` and `is_error` are snake_case — **in the same server, in
adjacent replies.** There is an `x-fastmcp-wrap-result` keyword inside a
published schema and a `meta.fastmcp` object in both. Those are one library's
artefacts leaking through a JSON-RPC method name; they are not a shape OpenEnv
defines, and the reference's own client contract says a client must accept
*both* `inputSchema` and `input_schema`, which is what a specification looks like
when it has no single answer.

Reproducing that in C would mean choosing one of the spellings and publishing it
as though OpenEnv had blessed it. **Refusing is the honest answer, and it is also
the conformant one.** `src/proto/jsonrpc.h` carries the same argument at the
declaration.

Corpus cases 40, 41 and 42 are the three the replay reports as OUT-OF-SCOPE, by
name, every run.

### MCP sessions

`openenv/session/create` returns a UUID, and in the reference that UUID names an
environment instance stored in **the same table the `WS /ws` capacity check
reads** — with no timeout, no socket to hang up, and no reaper. So an HTTP caller
can silently consume the WebSocket transport's capacity budget, and the reply
says nothing about it:

```json
{"jsonrpc":"2.0","id":1,"result":{"session_id":"7f919318-7327-42b3-8578-0d0e73c83380"}}
```

`WART-17` names that hazard at the line in `src/proto/jsonrpc.c` that would hand
it to a session table, and `GAP-19` in `src/server/mcp.c` is our host declining:
we answer `-32000` with `data:null`, because this seam owns no table, no random
source and no clock. The wart is named and reproduced nowhere.

### Production mode

The route table carries a `simulation_only` column, and nothing in this project
ever sets the server to production mode. In production the reference removes
`/reset`, `/step` and `/state` and answers **404** for them (corpus cases 43, 44,
45) while leaving `WS /ws` working (case 78) — so "production" removes the
stateless HTTP mirror and keeps the transport episodes actually run on.

`grep -rn "ServerMode.PRODUCTION"` over the reference's `src/` and `envs/`
returns nothing: the mode is observable and unreachable from any shipped entry
point. We serve simulation mode, the column is in the table so that a reader who
meets a 404 for `POST /reset` against somebody else's server finds the
explanation, and the four production cases are the ones the replay reports as
EXPECTED-DIVERGENT.

### The `date` and `server` headers

We emit neither. `date` needs a clock, and `src/proto/` may not read one —
`tools/check.sh` rule 14 fails the build if it acquires the ability. `server:
uvicorn` would be false. Every other header in the captured responses we
reproduce exactly.

---

## [divergent] — different bytes, on purpose, at a cost

Six, and each is annotated at the line that makes it.

### 1. Non-minimal WebSocket frame lengths — we refuse, the reference accepts

RFC 6455 §5.2 says a length under 126 must use the 7-bit form and a length under
65536 must not use the 64-bit form. Two spellings of one number is an ambiguity,
and an ambiguity on a wire is somebody's parser differential.

**Verified live:** a text frame sent with the header `81 FE 00 02`, and again
with the 127 form, is answered normally by the reference. We answer close 1002
`non-minimal 16-bit length` and hang up.

This is the one framing rule where we refuse traffic the implementation being
reproduced serves. The RFC is on our side and we keep the refusal.
`src/wire/ws.c`, rule 4.

### 2. A WebSocket version mismatch — 426 against the reference's 400

The reference answers:

```text
400 Bad Request
content-type: text/plain; charset=utf-8

Failed to open a WebSocket connection: invalid Sec-WebSocket-Version header: 7.
```

We answer `426 Upgrade Required` carrying `Sec-WebSocket-Version: 13`, which is
the entire point of 426 (RFC 6455 §4.4): it tells a client with a different
version what to retry with. The bytes are ours and not a reproduction, and
`src/wire/ws.h` says so at the declaration.

### 3. `OE_WS_MAX_FRAME` — 256 KiB against the reference's 16 MiB

Inbound at a **server** only. The number is chosen against its product with
`OE_MAX_CONNECTIONS`: 64 × 16 MiB is a gigabyte of attacker-directed residency
on a single-threaded process.

**It costs something and the cost is measured.** The genuine upstream client
does not fragment, so a single action over the cap loses the message *and* the
connection with close 1009. Observed against both servers: a 100 KB `note` is
accepted by ours and by the reference; a 300 KB one is accepted by the reference
and closes ours. `tools/interop.sh` oracle 2c pins exactly that against a live
upstream client, so the day somebody raises the number the test says what
changed.

A **client** gets 512 KiB (`OE_WS_MAX_FRAME_CLIENT`) — twice the server's, and
no more than twice. A client does not choose what it is sent, and one shipped
upstream environment ships 100,800 integers in a single unfragmented message
(403,316 bytes, measured), so the server's number would break it on the first
frame. But it kept 16 MiB until this was measured, and 16 MiB was a promise
about **residency** where a caller needs one about **parsing**: a parse tree
costs up to **128.23 bytes of arena per byte of source** — an array of `[` chains
at depth 62, the worst of the shape families swept — so the document a caller
actually got ran from 1.05 MB to 4.19 MB depending on its shape, and the error
named a constant the caller had never been shown. The cap is now that arena
divided by the measured multiplier: `128 MiB / 256`.

That multiplier was 128 first, from a sweep that varied one family's inner length
and never its depth, and 128 is *below* 128.23 — so for a while the division was
exact, the static assertion passed, and the deep shape was still refused with
`OE_ENOMEM` at 523,775 bytes over a real socket. Re-bisected over the same socket
at the corrected pair, all five families tried — long string, dense 1-digit,
dense 3-digit, `[[1],…]` and depth-59 chains — stop at 524,288 bytes and answer
the advertised `OE_ETOOBIG`. **What it costs:** a string-shaped payload of up to
4 MB used to be delivered and is now refused, and the per-handle arena ceiling
doubled to 128 MiB — the price of a number that holds for every shape that has
been tried rather than only the cheap ones.

### 4. `OE_WS_MAX_MESSAGE_SERVER` — 1 MiB against the reference's 16 MiB

The **reassembled** total, at a server only, and the value is
`OE_HTTP_MAX_BODY` deliberately: the same action document meets the same ceiling
whichever transport carries it. Before this constant existed, a server read the
CLIENT's number, and one silent socket could park it — 16 MiB at the time —
indefinitely by opening a fragmented message and never sending FIN; measured on
`envs/echo`, 40 sockets holding 8 MB each held 620 MB, with no bound but the
sockets' lifetime. The client's number is 512 KiB today (divergence 3), which
would have made that attack smaller and not absent: the defect was reading the
wrong side's budget, not the size of it.

### 5. Close code 1002 where the reference sends 1009

A 64-bit frame length with the sign bit set is answered `1002` here and `1009`
`frame with N bytes exceeds limit of M bytes` by the reference. We keep 1002
because a length with its sign bit set is a **malformed header**, and telling a
peer to retry with a smaller number implies the number could have been legal.
`src/wire/ws.c`, rule 5, where both columns are tabulated.

### 6. Integers wider than `int64_t`

Three bands, probed against pydantic 2.13.4:

| input | reference | ours |
|---|---|---|
| up to `int64` | accepts | identical |
| wider than `int64`, up to 4300 decimal digits | **accepts** — `{"amount":"9"×25}` is a 200 carrying `9999999999999999999999999` | 422 `int_parsing` |
| over 4300 digits | 422 `int_parsing_size` — CPython refuses to *parse* the literal | byte-identical |

The middle band is the whole divergence and it is a language boundary rather
than a choice: an `int64_t` cannot carry the value, and carrying a bignum for a
number no environment declares a field for is a worse trade than naming the gap.
`src/proto/validate.c` carries the table at the conversion.

---

## Also ours rather than the protocol's

Two more places where the bytes are ours, both named at the line:

- **Our close-frame reason strings are not the reference's, except one.** The
  ten-row table above `validate_frame` in `src/wire/ws.c` prints both columns
  side by side, measured against the live server; only `incorrect masking`
  matches. A close *reason* is prose and RFC 6455 attaches no meaning to it —
  the close *code* is the diagnosis, and the codes match everywhere except
  divergence 5 above.
- **The message of a session-fatal `SESSION_ERROR`** is ours (`GAP-10`), because
  the reference's is a Python `AttributeError` string. Clients branch on `code`,
  which we reproduce exactly.

And one that is not a divergence at all, only a boundary:
**`src/wire/arena.c` is the only translation unit in the program that calls
`malloc`.** Nothing about that is OpenEnv; see [`MEMORY.md`](MEMORY.md).
