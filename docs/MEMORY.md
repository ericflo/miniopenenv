# Memory

*Stub. The content this file will hold is in `src/wire/arena.h`, whose banner is
the complete statement of the model; this file will expand it with the three
arenas' lifetimes and the budget arithmetic in `src/wire/limits.h`.*

Three facts, so that a reader who arrives here first is not stuck:

1. **`src/wire/arena.c` is the only translation unit in the project that calls
   `malloc` or `free`.** `tools/check.sh` rule 3 enforces it.
2. **Every arena carries a mandatory hard budget, supplied at construction.**
   That budget is the single place an attacker-derived size is refused, which is
   why no individual call site needs a guard of its own.
3. **Exhaustion returns NULL and latches; it never returns a short buffer.** A
   builder tests the latch first and writes nothing. Half a message is never
   mistaken for a message.

The hazard the model creates, and its three antidotes — ASan poisoning on reset,
`OE_ARENA_DEBUG_MALLOC=1`, and the per-value generation stamp — are described in
`src/wire/arena.h` under "the retained-pointer guard".
