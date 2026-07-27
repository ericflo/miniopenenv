# Reference notes

*Stub. This file will record, per constant, the measurement that produced it.*

Every number in `src/wire/limits.h` is either taken from an RFC (and cites it at
the line) or was measured against the reference implementation. Until this file
is written the reasoning is at the `#define` itself, which is the form a reader
editing the value will actually see.

Provenance for all measurements: `openenv` at
`60ecc7b7d6ecf830448aa9fbf330e3c7cecbc542`, with `fastapi 0.140.0`,
`pydantic 2.13.4`, `starlette 1.3.1`, `uvicorn`, CPython 3.13.7.

Two measurements worth recording here now, because a caller could otherwise
reasonably assume the opposite:

- **5.4 `ws_max_size`.** Uvicorn's default is 16 MiB and the reference closes
  above it. `OE_WS_MAX_FRAME` is deliberately *lower* — see the DIVERGENCE note
  at that `#define`.
- **The reference has three JSON encoders**, not one, and two of them differ in
  how a small real is spelled. See the table above `oe_json_style` in
  `src/wire/json.h`; it is the difference between `1e-05` and `0.00001` on the
  path that carries every episode.
