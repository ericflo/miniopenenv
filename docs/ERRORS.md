# Errors

*Stub. The content this file will hold is in `src/wire/err.h`, which is
sixty-six lines and fits on one screen.*

Fourteen values in one flat enum, for the whole program. A failure that begins
as a byte in the frame parser reaches the code that owes the peer an answer by
being **returned, unchanged**, through every frame in between: no per-layer
error types, no negative errnos, no error objects, no out-parameter chains.

**Not one of these names ever reaches a socket.** The vocabulary a peer sees is
a separate enum one layer up, and keeping them apart is the point: merging them
would teach that our implementation details are on the wire, which is precisely
the confusion this project exists to end. Detail a peer *is* owed travels in a
caller-owned diagnostic struct, which needs no memory and therefore still works
when memory is what failed.

`OE_TRY(expr)` is permitted under `src/wire/` and nowhere else. Above the wire
layer every branch is protocol semantics and must be visible; `tools/check.sh`
rule 4 enforces that.
