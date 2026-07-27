# Security posture

*Stub. The content this file will hold is spread across `src/wire/limits.h`
(every cap, with its reason), the SMUGGLING RULES table in `src/wire/http.h`,
and the rule list in `src/wire/ws.c`.*

The one principle: **a length field is a claim, not a fact.** Every claimed
length is checked against a constant in `src/wire/limits.h` on the line after it
is parsed, by subtraction (`claimed > limit - have`) so the check cannot itself
overflow, and a wire-derived length is named `claimed_*` until it has been
checked — so `grep -rn claimed_ src/` enumerates every point at which attacker
arithmetic enters the program.

Four places to look:

- `src/wire/limits.h` — every hard cap, one `#define` per line, each with the
  reason it has that value. None is settable at runtime, because a limit you can
  raise from outside is a limit an attacker can raise from outside.
- `src/wire/http.h` — THE SMUGGLING RULES, the complete list of constructs the
  parser refuses and the status code each earns.
- `src/wire/ws.c` — `validate_frame`, one numbered block per RFC 6455 framing
  rule, each with the close code the peer has earned.
- `src/wire/arena.h` — why an exhausted allocator returns NULL rather than a
  scratch buffer.

**Reflection** is where an attacker writes into our output. Two mechanisms bound
it: `OE_REFLECT_MAX` caps how much is echoed, and every reflected span goes out
either as a JSON string node (escaped by the writer, never as a format argument
— there is no printf-style entry point in this codebase) or through
`oe_http_res_write`, which re-checks the alphabet at the reflection site and
refuses the whole response rather than sanitising a field.
