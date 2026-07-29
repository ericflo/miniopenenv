# Conventions

This file is the contract for contributors. Everything in it is derived from the
architecture, and roughly half of it is enforced by `tools/check.sh` rather than
by review — the enforced half is marked **[checked]**.

The quality bar, stated once: **this code is read more than it is run.** A reader
who knows Python and reinforcement learning but little C should be able to follow
any file here. That bar outranks cleverness, brevity, and performance, in that
order. It does not outrank correctness or safety.

---

## 1. The layer DAG

```
    wire/  ──►  proto/  ──►  server/
                       └──►  client/
```

Three claims, each of which is checkable and each of which is checked:

| Layer | The claim | How it is kept true |
|---|---|---|
| `src/wire/` | knows no application vocabulary | **[checked]** `check.sh` rule 5 |
| `src/proto/` | makes no syscall, reads no clock, allocates nothing itself, owns no writable file-scope memory | **[checked]** `check.sh` rule 14 |
| `src/server/`, `src/client/` | the only layers that touch a socket | by inspection; they are the only ones that include `wire/net.h` |

`wire/` is generic plumbing: arenas, buffers, UTF-8, JSON, SHA-1, base64,
sockets, HTTP, WebSocket. A project that has never heard of this protocol could
vendor the whole directory and it would still make sense. That is the test.

The vocabulary rule is enforced in two tiers, because some words are honestly
generic:

- **Tier A — banned outright in `src/wire/`, in code and in comments:**
  `openenv`, `observation`, `reward`, `episode`, `wserr`, `jsonrpc`, `pydantic`.
  These have no plumbing meaning at all.
- **Tier B — banned only in their wire form:** `reset`, `step`, `done`,
  `action`, `metadata`, `state`, and the route paths. `oe_arena_reset` is fine
  and "the next step" in a comment is fine; `"reset"` and `"/step"` are not,
  because a quoted JSON token or a quoted URL path is application vocabulary no
  matter which file it sits in.

Reading order is the reverse of dependency order, and `docs/TOUR.md` is the
reader's order rather than the compiler's.

---

## 2. The memory rule

*The model in full, with the hazard it creates and the three antidotes, is
`docs/MEMORY.md`. This section is the contributor's half: the rules you are held
to.*

> **Nothing this library hands you needs freeing. Everything this library hands
> you dies at your next call on that handle.**

Exactly three types have a `_free`: `oe_arena`, `oe_server`, `oe_client`. Need
something to outlive the next call? `oe_json_dup(v, your_arena)`.

The rule is *temporal*, not structural, which is what makes it checkable by a
human: you can look at your own code and see whether you kept a pointer across a
call.

**Three arenas, strictly nested.**

| Arena | Lifetime | Budget | Holds |
|---|---|---|---|
| `perm` | the process | `OE_PERM_ARENA_MAX` | constant responses, built once at startup |
| `session` | one connection | `OE_SESSION_ARENA_MAX` | the zeroed per-connection state block |
| `msg` | one request or one frame | `OE_CONN_MSG_MAX` at a server, `OE_CLIENT_MSG_ARENA_MAX` at a client | the parse tree, the reply |

**`src/wire/arena.c` is the only translation unit in the program that calls
`malloc` or `free`. [checked]** Every arena carries a mandatory hard byte budget
supplied at construction; that single choke point is where an attacker-derived
size is refused, so no individual call site needs its own guard.

**Out of memory.** `oe_arena_alloc` returns `NULL` and latches `ok = false`.
Every builder tests `!a->ok` as its first statement and **writes nothing**.

> A builder must never return a scratch buffer on exhaustion. Handing back a
> small buffer for a large request is a specification for a heap overflow with
> attacker-controlled length and attacker-controlled contents.

So: **fallible operations return `oe_err`; builders return `void` and are always
safe to call; the seam between them is exactly one function** — the arena is
tested once, at the encode boundary, in the library, and a poisoned arena becomes
one error frame.

**Strings.** `oe_str { const char *p; size_t n; }` is the only internal string
type: borrowed, never NUL-terminated, never freed. It deletes the
truncation/off-by-one class outright, and it is why `<ctype.h>` is unnecessary
(`isspace((char) 0x80)` is undefined behaviour, and every byte here came off a
socket).

**The zero-copy invariant.** A message buffer is fixed-capacity for the lifetime
of one message. Nothing is ever reallocated while a slice into it is live. This
is the single discipline that makes "unescaped JSON strings are slices of the
input" safe.

---

## 3. The error rule

> **Errors propagate by `return err;`. There is no `goto` in this codebase.
> [checked]**

The ban is enforceable rather than aspirational because the arena owns
everything, so `return err;` is always complete cleanup. That is the memory
model paying for itself.

- **One flat `oe_err`** (`src/wire/err.h`) for the whole program: no per-layer
  enums, no negative errnos, no error objects. An error travels from a byte in
  the frame parser to the code that owes the peer an answer by being returned.
- **The protocol's error vocabulary is a separate enum** in `src/proto/`. Merging
  the two would teach that our implementation details are on the wire.
- **Wire-visible detail travels in `oe_diag`**: caller-owned, stack-allocated,
  fixed-size, threaded only through the parser and the validator. It never
  allocates, so reporting an out-of-memory condition works.
- **`OE_TRY(expr)` is permitted in `wire/` and banned above it. [checked]** In
  the codecs the error checks outnumber the logic and explicit `if`s bury the
  grammar; in the protocol layer every branch *is* protocol semantics, and a
  branch hidden in a macro is a lesson hidden in a macro.
- **No global handlers behind an embedder's back.** `install_signals` defaults
  true for the shipped binaries and can be turned off; prior dispositions are
  restored; `SIGPIPE` is handled per-send with `MSG_NOSIGNAL` / `SO_NOSIGPIPE`,
  never with a process-wide `signal()`.

---

## 4. Naming, as a type system

| Form | Means |
|---|---|
| `oe_foo` | public: declared in an installed header **[checked: nothing else is exported]** |
| `oe__foo` | internal, but visible across translation units |
| anything else | `static`, and it stays that way |
| `oe_*_new` | **the only suffix that transfers ownership.** There are three, plus one exception named below. |
| `claimed_*` | a length that came off the wire and has **not yet been checked** |

**The exception, named rather than hidden.** `oe_buf_new` carries the suffix and
transfers nothing: the buffer header and its bytes both belong to the arena you
passed, and there is no `oe_buf_free`. In `src/wire/buf.h` the suffix means only
"the handle lives in the arena too" — the alternative, `oe_buf_init`, puts it on
your stack — and that is a genuine second meaning the wire layer was written
with. It is documented at the declaration in `include/openenv/embed.h` rather
than renamed, because the rename is ninety call sites of churn against a
paragraph, and the rule a reader must carry is unharmed: **three things you
FREE**, and `oe_buf_new` is not one of them.

`grep -rn claimed_ src/` is meant to enumerate every point where attacker
arithmetic enters the program, so the prefix is dropped the moment the value is
validated — a `claimed_len` that survives to the bottom of a function is a
review finding.

Macros are `OE_UPPER`. Test-harness macros are `T_UPPER`, because a test file is
not part of the library and pretending otherwise costs a reader a lookup.

---

## 5. Boundary tags — `[WIRE]` / `[SDK]` / `[POLICY]`

This project exists because its commissioner could not tell *built on the
protocol* from *built into the protocol*. So **every declaration in an installed
header carries exactly one tag**, and `make docs` turns them into
`docs/BOUNDARY.md` — a generated three-column index that `make check` refuses to
let go stale. The tags are only worth having if a machine keeps them honest:

- an aggregate is tagged **at the type level or at every member, never half**
  **[checked]**. `oe_field` was once tagged `[SDK]` under the sentence "None of
  it is on the wire" while three of its four members were copied onto the wire
  verbatim; a half-tagged struct is where that kind of averaging hides.
- every path an installed header cites must resolve **[checked]**.

| Tag | Means | Test |
|---|---|---|
| `[WIRE]` | bytes a non-C client sees, or a name that appears in them | if we changed it, a Python client would notice |
| `[SDK]` | our ergonomics; zero wire footprint | if we changed it, only C callers would notice |
| `[POLICY]` | our free choice, and yours to change | a different implementer could legitimately choose otherwise |

`docs/BOUNDARY.md` is **generated** from these tags, so the index cannot drift
from the code.

Files under `src/wire/` carry no tags, and that is not an oversight: the tags
classify the protocol surface, and by construction nothing in that directory is
on it. The exception is `oe_err`, which is `[SDK]` because it is also declared in
the installed header.

---

## 6. Markers

Four, deliberately sparse. Polarity is declared per-directory in
`src/*/README.md` ("everything here is protocol unless marked `POLICY:`") so a
marker annotates the *exception*, never the rule. That is what keeps `grep` an
index rather than a haystack.

| Marker | The question it answers | Form |
|---|---|---|
| `WART-##:` | The reference does this odd thing and we reproduce it. | 4 lines |
| `GAP-##:` | Nobody specified this and we chose. | 3 lines |
| `CONF-##:` | This line satisfies numbered server MUST *N*. | 1 line |
| `SAFETY:` | This check exists because the input is hostile. | 1 line |

**A marker is a DECLARATION when the id, followed by a colon, is the first thing
on a comment line** — `/* WART-04: …` or ` * GAP-11: …`. Written any other way it
is a cross-reference, and `tools/gendocs.sh` indexes it as a mention rather than
as a site that honours something. That distinction is what keeps a sentence
about `WART-03` in a string literal out of the ledger.

`make docs` turns the markers into three documents and `make check` fails if any
of them is stale or if a WART/GAP body has some of its fixed lines and not the
rest: `docs/WARTS.md` (the warts verbatim, plus the `CONF-` citations),
`docs/GAPS.md` (the gaps verbatim) and `docs/BOUNDARY.md` (the tags, then every
`SAFETY:` line). **A number that is missing is an ANSWER**: the ledgers print one
row per number up to the highest in use and label the empty ones RETIRED or
RESERVED, so "what happened to `GAP-15`" is a question the document answers.

```c
/* WART-04: metadata is null on one transport and absent on the other.
 * claim:      the two encodings of one value agree
 * reference:  http_server.py:412, ws_server.py:207
 * observed:   HTTP {"observation":{...},"metadata":null}
 *             WS   {"type":"observation","data":{"observation":{...}}}
 * honoured-by: the two encoders below, which share no body. */

/* GAP-03: JSON key order.
 * unspecified: nothing states that object key order is contractual.
 * we chose:    insertion order, which reproduces the observed bytes.
 * a different implementer might: sort keys, and no test would catch it. */

/* CONF-18: a close message is answered with silence, not a frame. */

/* SAFETY: the claimed length is compared against the cap by subtraction, so
 * the comparison itself cannot overflow. */
```

The `observed:` line supplies the justification implicitly — a real client sees
these bytes, therefore we emit them. **A wart states a fact and never a
judgement**; that is how thirty of them avoid reading as thirty apologies.

---

## 7. The tone rule

State the reference's behaviour in the **indicative**, our obligation in the
**imperative**, cite the evidence, show the observed bytes.

Banned words: *unfortunately, sadly, hack, ugly, broken, workaround, sigh.* The
word "wart" appears only inside the marker, as a taxonomy label.

Comments explain **why**, and they teach the protocol. They never narrate the
obvious:

```c
i++;                         /* increment i            <- delete this */
i++;                         /* the mask key is 4 bytes, not 1 */
```

---

## 8. File headers

Every file opens with a banner saying what it is, what it is not, and where it
sits.

**The five-tag essay** — `WHAT THIS IS` / `WHAT THIS IS NOT` / `READ THIS AFTER`
/ `KEY FACT` / `EVIDENCE` — is required **only** on the two installed headers and
on the files in `src/proto/`: the places where the *negative* statement is the
payload. Mandating it on forty files would produce twenty copies of "not the
protocol" and train the reader to skip banners in the one file where the
negative is the point.

**Everywhere else, the length depends on which kind of file it is**, and the
distinction is not cosmetic:

- **A `.c` file gets a short banner — target twelve lines, twenty-five is the
  ceiling** — saying what it is and *how to read it*. The header next to it has
  already taught the concept; this one says where in the file the interesting
  part is. `src/wire/json_parse.c` is the intended length.
- **A `.h` file gets as long a banner as the concept needs, and no cap.** The
  header is where the concept is *taught*; the `.c` file is where it is
  executed. `arena.h` spends fifty-five lines on the memory model and `http.h`
  spends sixty-one on the smuggling rules, and neither has a line to spare —
  those two banners are the best documentation in the repository, and a
  twelve-line rule would have deleted them. See `arena.h` and `http.h` for the
  intended length.

*(This section was amended after the fact: the original rule said "twelve lines
maximum" everywhere, and eleven of the fourteen headers in `src/wire/` broke it
from the day they were written. A rule that is universally ignored teaches a
reader to discount the rules that matter, so it is the rule that was wrong.)*

Both forms open the same way:

```c
/* <what this file is> — not protocol; see docs/TOUR.md. */
```

Note the phrasing: files under `src/wire/` may not name the protocol even to
disclaim it (tier A), which is the rule being enforced against its own rulebook.

**Every `docs/` path a banner cites must exist** — `tools/check.sh` rule 11.
A citation that cannot be followed is worse than no citation, and the
orientation line of nearly every header in `src/wire/` ends with one.

---

## 9. Banned constructs

All of these are **[checked]** unless noted.

| Banned | Because |
|---|---|
| `strcpy` `strcat` `sprintf` `vsprintf` `strncpy` `strncat` | silent truncation or unbounded write; `oe_buf` owns its growth |
| `strtok` `strtok_r` | hidden state, and it mutates the buffer you are still parsing |
| `atoi` `atol` `atoll` `atof` `sscanf` | cannot distinguish 0 from a parse failure; no overflow report |
| `strdup` `strndup` `alloca` | allocate outside the arena |
| `rand` `srand` `random` | a WebSocket mask key from a predictable source is not a mask |
| `gets` | it has been removed from the language |
| `<ctype.h>` | `is*()` on a plain `char` is UB for bytes ≥ 0x80, and every byte here is attacker-controlled |
| `goto` | `return err;` is always complete; see §3 |
| variable-length arrays | attacker-controlled stack growth (checked by `-Wvla`, not by grep) |
| `%s` in any function that writes to a wire buffer | attacker-controlled bytes must reach output only as a JSON string node passed to the writer (review, not grep) |
| C11 anything | `_Alignof`, `_Static_assert`, `max_align_t`, `aligned_alloc`, `<stdalign.h>` are not C99 |
| empty `__VA_ARGS__` | a C99 constraint violation; the `, ##__VA_ARGS__` fix is a GNU extension |

---

## 10. Portability

- **C99, and nothing else.** `make check-portability` compiles every translation
  unit with exactly `-std=c99 -pedantic-errors -Wall -Wextra` and **no `-D`
  flags from the Makefile**. That target is what makes the C99 claim true.
- **Feature-test macros live in the `.c` files, before any `#include`** —
  never in `CFLAGS` and never in a header:
  ```c
  #ifndef _POSIX_C_SOURCE
  #define _POSIX_C_SOURCE 200809L
  #endif
  #if defined(__APPLE__)
  #define _DARWIN_C_SOURCE 1
  #endif
  ```
  In `CFLAGS` it works only until someone vendors us and their flags apply
  instead. In an installed header it silently changes what the *consumer's*
  `<string.h>` declares. **[checked for installed headers]**
- **No POSIX or platform type in an installed header. [checked]** `struct
  pollfd *` in a prototype declares a *new* incomplete type at prototype scope
  and breaks every caller; hence `oe_server_fds(int *, short *, int)`.
- **Every `#ifdef` in the project lives in `src/wire/net.c`**, so
  `docs/PORTING.md` can honestly say: rewrite this one file.
- **Every header compiles standalone, twice, and the installed ones also as
  C++. [checked]**
- `tools/` is POSIX `sh`: no `grep -P`, no `sed -i`, no `readlink -f`, no
  GNU-only `find`/`xargs`. Running it unchanged on another machine — a macOS one
  — is what keeps that honest.

---

## 11. Formatting

`.clang-format` decides: 90 columns, four spaces, no tabs. Run `make fmt`.
**Formatting is never a review topic.**

Hand-aligned tables — the field tables, the error tables, a column of aligned
prototypes — are worth more than uniformity, so they are wrapped:

```c
/* clang-format off */
...
/* clang-format on */
```

`ReflowComments` is off, so the banners and the marker blocks are yours.

---

## 12. Running the checks

```sh
make check              # check.sh, then the tests
make check-portability  # C99, no -D flags, every TU
make test               # the suite twice: as built, then ASan + UBSan
make lines              # the size ledger
make check-embed        # three third-party consumers, each really built and run
sh tools/check.sh       # just the mechanical rules, ~3 s
```

`check-embed` is outside the gate deliberately — it writes files and shells out
to `pkg-config` — but it is where two rules in this document stop being rules
and start being results. §10's "feature-test macros live in the `.c` files" is
case (b), which compiles the whole tree with a flag set that has nothing in
common with ours and then runs it; §4's "nothing outside `oe_` is exported" is
case (a), whose consumer defines `sha1_update`, `base64_encode`, `json_parse`,
`http_parse` and `buf_new` at file scope and links anyway. See
`docs/PACKAGING.md`.

`check.sh` prints one line per rule, runs every rule whatever the earlier ones
said, and closes with a tally — `all 45 rules hold`, or how many of them were
violated. It does not stop at the first failure, because a run that reports one
problem costs the same as a run that reports all of them. A rule that is SKIPPED
names the reason and is counted apart from the ones that held: rules apply to
files that do not exist yet, and to tools a machine may not have, and saying so
is better than pretending to pass.

## 13. A derived number lives only where a rule can see it

**If a command in this repository produces a number, prose may state it only in
a file that `tools/check.sh` section 22 pairs with that command.** Adding the
sentence and adding the pin are one change, not two.

This is the newest convention here and it is the one written in blood. Four
times a count was typed in by hand and drifted from its producer; the fifth time
it drifted in nine places at once — the README's front page, the site, and
`docs/PROVENANCE.md`'s cleanroom audit — while the gate printed green, because
the one rule guarding any of it grepped `[0-9]+ cases` and the drift had written
`eleven`, `fourteen` and `ninety-one`. A rule that matches nothing does not
fail. It passes.

So each rule in section 22 runs the producer — the corpus file, `t_replay`,
`git ls-files`, `tools/interop.sh`, the script's own tally — and then reads the
prose back, in digits or in words. Every run ends by printing the whole set,
one `<producer>  <value>` row apiece, under the heading `derived numbers — every
one below is produced, not typed`. That block is not a gate: a rule tells you
that you are wrong, and the block tells you what right is, without your having
to know which command to go and run. It is deliberately not reproduced here,
because a copy of it in a document is the exact thing this section forbids.

Three consequences worth knowing before you write a sentence with a number in
it:

- **A file a rule names must state that rule's claim.** Deleting the sentence
  fails the build until you take the file out of the rule's list, which is a
  deliberate act with a diff. Rules going quietly blind is the failure being
  fixed, so silence is not allowed to be an option.
- **History is still tellable.** "Captured 87, grown to 91" has no live producer
  in its first half and nothing to drift from. It is the **present tense** that
  needs a pair.
- **Some numbers have no producer here, and those are named in the rule's
  comment rather than left to look like oversights** — Autobahn's 517 is
  produced by the specification's own suite, in Docker, outside this gate.
