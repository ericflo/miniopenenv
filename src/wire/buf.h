/* buf.h — oe_buf: an append-only byte buffer that grows out of an arena and
 * never out of the C allocator. Not protocol; see docs/TOUR.md.
 *
 * WHAT IT IS FOR.
 *   Everything this program sends. A response is built by appending to one of
 *   these and then handing the whole span to the socket layer once, so no
 *   serialiser anywhere needs to know how many bytes it is about to produce.
 *
 * WHY NOT THE snprintf CONVENTION.
 *   `size_t render(v, char *out, size_t cap)` returning the length it WOULD
 *   have needed is the most common serialiser signature in C, and it is a
 *   buffer overread waiting for a tired reader: `n = render(v, buf, sizeof buf);
 *   send(fd, buf, n);` transmits memory past the end of buf whenever the value
 *   did not fit. There is no such function in this codebase. A serialiser takes
 *   an oe_buf and the buffer owns its own growth.
 *
 * EXHAUSTION BEHAVES LIKE THE ARENA'S, BECAUSE IT IS THE ARENA'S.
 *   Every append returns void and is always safe to call. When the arena
 *   refuses, the buffer latches ok = false and writes NOTHING — not a truncated
 *   prefix, not into a scratch page — and stays that way until it is
 *   re-initialised. So a caller appends the whole message without a single
 *   error branch and asks oe_buf_ok() once, at the point where the bytes would
 *   otherwise go out. Half a message is never mistaken for a message.
 *
 * THE COST OF GROWING INSIDE AN ARENA.
 *   An arena cannot release or extend a block, so growth means allocating a
 *   larger one and abandoning the old. Capacity doubles, which bounds the total
 *   waste at under twice the final size and the number of copies at log2 of it;
 *   the arena's hard budget bounds it absolutely. Sizing a buffer once with
 *   oe_buf_reserve avoids the copies entirely and is worth doing where the
 *   final length is known.
 *
 * LIFETIME.
 *   The bytes belong to the arena. oe_arena_reset invalidates them, and the
 *   generation stamp taken at init is what turns "kept the pointer too long"
 *   into an abort at the read site in a debug build rather than a plausible
 *   lie. There is no oe_buf_free; there is nothing to free.
 */
#ifndef OE_WIRE_BUF_H
#define OE_WIRE_BUF_H

#include "wire/arena.h"
#include "wire/str.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The installed header spells this typedef out a second time so that an
 * embedder gets an opaque handle without seeing src/. C99 makes a repeated
 * typedef an error even when the two agree, so the two spellings are guarded
 * apart exactly as oe_err is in wire/err.h. */
#ifndef OE_BUF_DEFINED
#define OE_BUF_DEFINED
typedef struct oe_buf oe_buf;
#endif

/* The fields are visible because this is an internal header and a reader
 * following a serialiser should be able to see what it is writing into. They
 * are not an interface: touch them and the invariants below become yours.
 *   INVARIANT  n <= cap, and `p` addresses `cap` bytes owned by `a`.
 *   INVARIANT  ok is false from the first refusal until the next init. */
struct oe_buf {
    oe_arena *a;
    char     *p;
    size_t    n;
    size_t    cap;
    uint32_t  gen; /* a->gen at init; the retained-pointer guard */
    bool      ok;
};

/* --- lifecycle ---------------------------------------------------------------
 * Two ways in, because there are two shapes of caller. Most of this codebase
 * writes `oe_buf b; oe_buf_init(&b, arena);` and never allocates a header at
 * all; a caller holding an opaque handle across a public boundary needs the
 * header in the arena too.
 *
 * oe_buf_new carries the _new suffix that elsewhere in this project means "you
 * now own this". Here it does not, and the absence of an oe_buf_free is the
 * proof: the arena owns the header exactly as it owns the bytes. */
void    oe_buf_init(oe_buf *b, oe_arena *a);
oe_buf *oe_buf_new(oe_arena *a);

/* Length back to zero, capacity and arena kept, so the next message reuses the
 * same block. It does NOT clear the ok latch — a refusal means some caller's
 * output was dropped, and hiding that until the buffer is re-initialised for a
 * new round would be the one lie this type must not tell. It also does not make
 * a buffer valid across oe_arena_reset: after a reset, init it again. */
void oe_buf_clear(oe_buf *b);

/* Latch the buffer as failed WITHOUT the arena having refused anything: the
 * builder itself has decided this message must not exist. It is the only way a
 * serialiser can say "no" while still returning void, and it is what lets a
 * refusal be indistinguishable, at the call site, from running out of memory —
 * both end at the same single oe_buf_ok() check, so neither can be forgotten.
 *
 * Its one caller today is oe_http_res_write, refusing a response whose fields
 * would inject a header. NOTHING is truncated and nothing is escaped: the whole
 * response is dropped and the bytes never go out. */
void oe_buf_poison(oe_buf *b);

/* --- reading -----------------------------------------------------------------
 * All four tolerate a NULL buffer, because the code that reports a failure must
 * not be able to cause one. `*p` is never NULL, even for an empty buffer, so
 * the result can go straight to a write with no null check. */
bool   oe_buf_ok(const oe_buf *b);
size_t oe_buf_len(const oe_buf *b);
void   oe_buf_bytes(const oe_buf *b, const char **p, size_t *n);
oe_str oe_buf_str(const oe_buf *b);

/* --- appending ---------------------------------------------------------------
 * Every one of these returns void and is safe to call on a NULL, exhausted or
 * poisoned buffer. That is the whole ergonomic point: a serialiser is a
 * straight line of appends with no error branch, and the one check happens
 * afterwards.
 *
 * There is deliberately no printf-style entry point. The only formatting a byte
 * buffer here ever needs is an integer, which is done below without a format
 * string; floating point is formatted in the JSON writer, where the
 * shortest-round-trip rule that governs it lives. A variadic formatter would
 * also be the one place attacker-derived bytes could reach an output buffer as
 * a %s argument instead of as a properly escaped string node. */
void oe_buf_put(oe_buf *b, const char *p, size_t n);
void oe_buf_put_char(oe_buf *b, char c);
void oe_buf_put_cstr(oe_buf *b, const char *z); /* NUL-terminated, e.g. a literal */
void oe_buf_put_str(oe_buf *b, oe_str s);
void oe_buf_put_u64(oe_buf *b, uint64_t v);
void oe_buf_put_i64(oe_buf *b, int64_t v);

/* Make room for `n` more bytes now, so that a known-length message costs one
 * allocation and no copies. Returns false if the arena refused, and latches. */
bool oe_buf_reserve(oe_buf *b, size_t n);

/* Append `n` UNINITIALISED bytes and return where they start, or NULL if the
 * arena refused. For the two callers that must write bytes rather than append
 * them — a frame header patched after its payload is known, a base64 or
 * hexadecimal encoder writing a fixed number of bytes per input byte. The
 * length has already advanced when this returns, so every one of the `n` bytes
 * must be written. */
char *oe_buf_extend(oe_buf *b, size_t n);

#endif /* OE_WIRE_BUF_H */
