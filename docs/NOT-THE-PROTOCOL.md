# Not the protocol

*Stub. This file will carry one row per refusal, each with the reference
implementation's exact observed bytes, generated from the `WART` / `GAP` markers
in the source.*

**Refusals are pedagogy.** The point of this project is to make visible where
the OpenEnv protocol ends, and the sharpest way to do that is to list what a
conforming implementation does *not* have to do — with the evidence that the
reference does it anyway.

Until the generated table exists, the divergences that are already decided are
recorded at the line that makes them, each labelled DIVERGENCE:

- `src/wire/ws.c`, rule 4 — the reference accepts non-minimal frame length
  encodings; we refuse them with 1002.
- `src/wire/ws.c`, above `validate_frame` — six of our seven close-frame reason
  strings differ from the reference's, tabulated beside them.
- `src/wire/ws.h`, `oe_ws_server_write_refusal` — we answer 426 with the version
  we speak where the reference answers 400 with a prose body.
- `src/wire/limits.h`, `OE_WS_MAX_FRAME` — 256 KiB against the reference's
  16 MiB, chosen against the product with `OE_MAX_CONNECTIONS`. **It costs
  something and the cost is measured**: the genuine upstream `EnvClient` does
  not fragment, so a single action over the cap loses the message *and* the
  connection with 1009. Observed against both servers — a 100 KB `note` is
  accepted by ours and by the reference, a 300 KB one is accepted by the
  reference and closes ours. `tools/interop.sh` oracle 2c pins exactly that, so
  the number cannot change quietly.
- `src/wire/limits.h`, `OE_WS_MAX_MESSAGE_SERVER` — 1 MiB against the
  reference's 16 MiB, applied to the REASSEMBLED message at a server only. A
  client still accepts 16 MiB, because a client does not choose what it is sent.
- `src/wire/arena.c` — the allocator boundary itself.
