# Observed wire traffic

*Stub. This file will hold the captured exchanges byte for byte.*

The machine-readable form already exists and is what the tests actually assert
against: **`tests/fixtures/reference-corpus.json`**, 71 byte-exact captured
exchanges with the reference server. Test files cite it by case number
(`corpus case 30`), and `tests/t_http.c`, `tests/t_ws.c` and
`tests/t_json_write.c` each name the cases they pin.

This document will be the human-readable rendering of the same capture, so that
a reader can follow an episode without a JSON viewer.

Provenance: `openenv` at `60ecc7b7d6ecf830448aa9fbf330e3c7cecbc542`, with
`fastapi 0.140.0`, `pydantic 2.13.4`, `starlette 1.3.1`, `uvicorn`, CPython
3.13.7, probed on `127.0.0.1:8901`.
