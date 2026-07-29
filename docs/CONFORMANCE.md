# The conformance ledger

`build/conformance/expectations.json` is the machine-readable verdict for every
exchange in the captured reference corpus — one entry per HTTP message and per
WebSocket frame, each carrying the verdict `tests/t_replay.c` reached
(`REPLAYED`, `REFUSED`, `UNREPRODUCIBLE`, or `NOT-YET`), the sentence explaining
any divergence, and the normalisation to apply before comparing — closed by a
`totals` block of the same subtotals the test asserts.

Regenerate it from the repository root with `make conformance`, which sets
`OE_CONFORMANCE_LEDGER=build/conformance/expectations.json` and replays the
corpus through the pure functions; that variable gates the write, so an ordinary
`make test` produces no ledger, while `make check` regenerates it and fails if
its entry count ever drifts from the total the test asserts.

A second-language implementer — writing the server in Go, Rust, or anything else
— grades themselves from this file alone, never reading a line of C: replay each
corpus request through their own code, apply the entry's named normalisation,
and require the bytes to match the corpus response for every `REPLAYED` entry,
while each `REFUSED`, `UNREPRODUCIBLE`, or `NOT-YET` entry marks a response they
are free — or, for `UNREPRODUCIBLE`, unable — to answer differently, with the
reason given in full.

Their conformance score is then the fraction of `REPLAYED` entries their
implementation reproduces byte for byte, read straight off the ledger with no
interpreter, no corpus archaeology, and no C.
