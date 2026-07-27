# src/server/ — hosting the protocol

```sh
grep -rn 'socket\|poll(\|read(\|write(' src/server/*.c
make test    # tests/t_replay.c drives every file here with no network at all
```

Today the first command prints nothing, and that is the point of this phase.

`src/proto/` is a pure function from one frame to one frame. This directory is
what turns that into a program, and it does it in two layers that are worth
keeping apart in your head:

- **The seam** — `session.c`, `mcp.c`, `http_handle.c`, `http_stateless.c`,
  `http_const.c`. These hold state that outlives a message (a WebSocket session
  is an environment instance) and they route, which is why they are not in
  `src/proto/`. They still touch no socket, no clock and no allocator: they are
  the four functions `include/openenv/embed.h` exports, and
  `tests/t_replay.c` replays the entire captured reference corpus through them
  with no network, no port and no Python.
- **The loop** — the poll loop, the connection buffers, the signal handling and
  `main`. That is where the syscalls are, and it arrives with the next phase.

The split is not decoration. Everything in the first layer can be embedded in
somebody else's event loop, fuzzed without a socket, and diffed against captured
bytes; nothing in the second can.

## The files

| File | The question it answers |
|------|-------------------------|
| `session.c` | What happens to one WebSocket frame? Five message types, one environment instance, and the fact that a `close` is answered with silence. |
| `mcp.c` | `/mcp`, on all three of its wires: bare and compact over HTTP, bare and **spaced** over `WS /mcp`, enveloped and compact over `/ws`. |
| `http_handle.c` | Which route, which method, and the four defaults a Starlette router emits before any application code runs. |
| `http_stateless.c` | `/reset`, `/step`, `/state` — construct, run, destroy. The filename is the lesson: an episode cannot exist here. |
| `http_const.c` | `/health`, `/metadata`, `/schema`, `/openapi.json`, and the Task API's two refusals in the order the reference makes them. |
| `handlers.h` | The one handler shape those last three share, and why its return value is narrow. |

## Marker polarity

**Everything in this directory is our own hosting decision unless a marker says
it is not.** That is the opposite polarity from `src/proto/`, where everything
is protocol unless marked otherwise — so here, a `WART-##` or a `CONF-##` marks
the places where a decision was *not* free, because the reference's observable
behaviour had already made it.

| Marker | Means |
|---|---|
| `WART-##:` | the reference does this odd thing and we reproduce it — four lines: claim / reference / observed / honoured-by |
| `GAP-##:` | nobody specified this and we chose — three lines: unspecified / we chose / a different implementer might |
| `CONF-##:` | this line satisfies numbered server MUST *N* — one line |
| `SAFETY:` | this check exists because the input is hostile — one line |
| `POLICY:` | this is our free choice and yours to change |

## The two divergences you can see from here

`session.c` and `http_stateless.c` answer the same three questions — reset,
step, state — and produce different bytes for the same environment. Read
`write_observation` in each of them side by side; they are eight lines apart and
share no body, and the table explaining why is the comment in the middle of
`src/proto/encode.c`.
