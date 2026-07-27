# Porting

*Stub. The content this file will hold is in `src/wire/net.h` and in the top of
`src/wire/net.c`.*

**To move this project to another platform, rewrite one file: `src/wire/net.c`.**
It is the only translation unit in the tree with a platform conditional in it,
and the only one that makes a system call. Everything above it is a pure
function from bytes to bytes and can be tested with no socket at all.

`src/wire/net.h` deliberately contains no `ssize_t`, no `struct pollfd` and no
`sigaction`: a header here must compile standalone under a bare
`-std=c99 -pedantic-errors` with no feature-test macros defined, and every one
of those spellings fails that test. The header defines its own `oe_pollfd` and
its own three readiness flags, and `net.c` translates them.

Feature-test macros live at the top of `.c` files, before the first include,
never in a header — a macro in an installed header applies to the *consumer's*
translation unit and silently changes what their `<string.h>` declares.
`make check-portability` is the target that keeps that true: it compiles every
source and every header with exactly four flags and no `-D` of ours.
