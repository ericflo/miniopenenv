# Memory

## The rule an author has to carry

> **Nothing this library hands you needs freeing. Everything this library hands
> you dies at your next call on that handle.**

That is the whole contract. It is *temporal*, not structural, which is what makes
it checkable by a human rather than by a tool: you can look at your own code and
see whether you kept a pointer across a call.

Exactly three types have a `_free`, and you can name them: `oe_arena`,
`oe_server`, `oe_client`. Need something to outlive the next call?
`oe_json_dup(v, your_arena)`.

The proof that the rule is small enough to be true is `envs/echo.c`: a complete
environment, 45 statements, with **zero arena tokens, zero `malloc`, zero `free`
and zero error branches**. `tools/check.sh` fails the build if that stops being
so.

There is exactly one exception to the rule and it is named rather than hidden:
`oe_client_pump(c, 0)` does **not** invalidate the previous result, because a
keepalive that invalidated the observation you were reasoning about would be
unusable in the loop it exists for. `src/client/README.md` argues it.

---

## Three claims about the implementation

1. **`src/wire/arena.c` is the only translation unit in the program that calls
   `malloc` or `free`.** `tools/check.sh` rule 3 enforces it.
   ```sh
   grep -rnE '(malloc|calloc|realloc|free)\(' src     # one file
   ```
2. **Every arena carries a mandatory hard byte budget, supplied at
   construction.** That budget is the single place an attacker-derived size is
   refused, which is why no individual call site needs a guard of its own — and
   why the call sites are short enough to read.
3. **Exhaustion returns NULL and latches; it never returns a short buffer.**

The third is a security property before it is an ergonomic one:

> An allocator that hands back a small scratch buffer when it cannot satisfy a
> large request is a remote heap-overflow primitive with attacker-chosen length
> and attacker-chosen contents.

Past the budget `oe_arena_alloc` returns NULL and sets `ok = false`, and it stays
false until the next reset — even for a later request that would have fit.
Builders test `oe_arena_ok()` first and **write nothing**. So fallible operations
return `oe_err`, builders return `void` and are always safe to call, and the seam
between the two is exactly one function called once at the encode boundary. Half
a message is never mistaken for a message.

---

## Three arenas, strictly nested

| Arena | Lifetime | Budget | Holds |
|---|---|---|---|
| `perm` | the process | `OE_PERM_ARENA_MAX`, 1 MiB | constant responses, built once at startup |
| `session` | one connection | `OE_SESSION_ARENA_MAX`, 1 MiB | the zeroed per-connection state block |
| `msg` | one request or one frame | **derived from the input** | the parse tree, the validated action, the reply |

The message budget is the interesting one. It is
`min(64 MiB, 8 × frame_len + 64 KiB)` rather than a constant, and the reason is
arithmetic: a legal 1 MiB array of small integers is about half a million JSON
nodes at 56 bytes each, so a fixed ceiling would have let one frame demand its
whole value be resident at once. Deriving the budget from the input turns node
amplification into one clean error frame instead of an OOM kill.
[`SECURITY.md`](SECURITY.md#the-caps-and-why-each-number) is the rest of that
argument; `src/wire/limits.h` carries it at the `#define`.

---

## Why an arena at all

**Not for speed.** An arena is here to *delete code* from the files where
readability matters most.

A codec that owns its allocations has to answer "who releases this?" at every
early return, and the answers are the cleanup labels, the ownership comments and
the double-release bugs that make C parsers hard to read. An arena answers the
question once, for everything, somewhere else: memory is reclaimed in a single
call at a boundary the caller picks, and nothing in between reclaims anything.

That is what makes `return err;` a complete cleanup, and it is why **this
codebase has no `goto`** — a ban that is enforceable rather than aspirational
precisely because the arena pays for it. See [`ERRORS.md`](ERRORS.md).

---

## Strings, and the class of bug that disappears

`oe_str { const char *p; size_t n; }` is the only internal string type:
borrowed, never NUL-terminated, never freed.

It deletes the truncation and off-by-one class outright, and it is why
`<ctype.h>` is unnecessary — `isspace((char) 0x80)` is undefined behaviour, and
every byte here came off a socket. Both are banned and both bans are checked.

It also decides one wire-visible question. A JSON string may contain an interior
NUL; `oe_str` carries it faithfully, and the `const char *` accessor
`oe_as_str` returns your fallback rather than a truncated prefix. The truncated
form is the dangerous one — the validator saw `safe ; rm -rf /` and your code
would act on `safe`. `oe_as_slice` is the faithful accessor. `GAP-11`.

### The zero-copy invariant

**A message buffer is fixed-capacity for the lifetime of one message. Nothing is
ever reallocated while a slice into it is live.**

That single discipline is what makes "unescaped JSON strings are slices of the
input" safe, and it is stated at the top of `src/server/conn.h` because that is
the file that could break it. An escaped string is the one that costs a copy,
into the arena the document was parsed in; `oe_json_is_borrowed` exists so that
the zero-copy claim is a test rather than a paragraph.

---

## The hazard this model creates, and its three antidotes

Stated plainly, because an arena design that does not ship its antidote is
teaching an unsafe habit:

> Everything an arena hands out dies at the same instant, and the language will
> not warn you. A pointer kept across `oe_arena_reset()` is a use-after-release
> that a bump allocator will cheerfully let you read, because the bytes are
> still mapped and now belong to somebody else.

Three mechanisms make that loud instead of silent, and all three run in CI:

| Antidote | What it turns the bug into |
|---|---|
| the reclaimed span is **poisoned for AddressSanitizer** on every reset | a diagnosed read of poisoned memory |
| `OE_ARENA_DEBUG_MALLOC=1` switches to **one real allocation per request**, released on reset | a genuine dangling pointer a sanitizer recognises, rather than a bump pointer moving backwards over live-looking bytes |
| every arena carries a **32-bit generation**, advanced on reset, which values stamp themselves with | an abort at the read site instead of a plausible lie |

`make test` runs the whole suite twice — as built, then under ASan + UBSan with
`OE_ARENA_DEBUG_MALLOC=1` — so the second and third of those are not optional.

A further consequence, visible in the API: **constructors keep a visible
`oe_arena *`.** The arena is never hidden inside a scalar value, so
`grep -rn 'oe_arena \*' src/` enumerates every allocation site in the program and
lifetime is legible at the call site. The container setters take none, because a
container remembers where it grew and an environment author must never have to.

---

## One name that breaks the naming rule, on purpose

`oe_*_new` is the only suffix that transfers ownership, and there are three of
them. `oe_buf_new` carries the suffix and transfers nothing: the buffer header
and its bytes both belong to the arena you passed, and there is no
`oe_buf_free`.

It is documented at the declaration rather than renamed, because the rename is
ninety call sites of churn against a paragraph, and the rule a reader has to
carry survives it: **three things you free**, and `oe_buf_new` is not one of
them. `CONVENTIONS.md` §4 is where that exception is named.

---

## What is still open

**One decision in this project's memory model is unresolved, and it is here so
that it is findable from the document about memory rather than only from the
header that implements it.** `src/wire/limits.h` states it at the `#define`:

> The budget a message SHOULD get is a function of the message:
>
>     min(OE_MSG_ARENA_MAX, OE_MSG_ARENA_FACTOR * msg_len + OE_MSG_ARENA_SLACK)
>
> and the honest status of that formula is: the server evaluates it ONCE, at the
> largest input it will accept, because an arena's budget is fixed at
> construction and a connection's arena is built before any message length is
> known. That is `OE_CONN_MSG_MAX`. A true per-message budget needs one more
> function on the arena, and it is named here as OPEN rather than described as
> though it shipped.

What would close it is one function — `oe_arena_set_budget`, called from
`begin_message` in `src/server/conn.c`, which is the one place a connection
learns how long its next message is. The length has to be the REASSEMBLED
message's and not the first frame's: sizing from the first fragment looks
equivalent and is not, because a legitimate 1 MiB message delivered as small
continuation frames would get a 64 KiB budget and be refused with 1011 — our
own budget, blamed on the peer.

Nothing is broken today. `OE_CONN_MSG_MAX` is the formula evaluated at the
worst case, which is conservative in the right direction: every message gets at
least what it would have been given, and the cost is that a small message on a
connection that once saw a large one is budgeted as though it were large.

---

## See also

- [`../src/wire/arena.h`](../src/wire/arena.h) — the model as a header, and the complete statement of it
- [`../src/wire/limits.h`](../src/wire/limits.h) — every budget, with its arithmetic
- [`ERRORS.md`](ERRORS.md) — the error model this one pays for
- [`SECURITY.md`](SECURITY.md) — why exhaustion returns NULL rather than a buffer
- [`PACKAGING.md`](PACKAGING.md) — `nm -u` on a program that includes only `<openenv/embed.h>`: seven of its fifteen undefined symbols are this one file
