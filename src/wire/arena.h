/* arena.h — a bump allocator with a mandatory hard budget. Not protocol; see
 * docs/MEMORY.md.
 *
 * WHY AN ARENA AT ALL.
 *   Not for speed. An arena is here to DELETE CODE from the files where
 *   readability matters most. A codec that owns its allocations has to answer
 *   "who releases this?" at every early return, and the answers are the cleanup
 *   labels, the ownership comments and the double-release bugs that make C
 *   parsers hard to read. An arena answers the question once, for everything,
 *   somewhere else: memory is reclaimed in a single call at a boundary the
 *   caller picks, and nothing in between reclaims anything. That is what makes
 *   `return err;` a complete cleanup, and it is why this codebase has no goto.
 *
 * THREE ARENAS, STRICTLY NESTED (budgets in wire/limits.h):
 *   perm      the process's lifetime     the constant responses, built at boot
 *   session   one connection             that connection's zeroed state block
 *   msg       one request or one frame   the parse tree and the reply
 *
 * THE BUDGET IS MANDATORY.
 *   Every arena is constructed with a hard ceiling on the number of bytes it
 *   will ever obtain from the C allocator. That ceiling is the single place
 *   where an attacker-derived size is refused, which is precisely why no
 *   individual call site needs a guard of its own — and why the call sites are
 *   short enough to read.
 *
 * EXHAUSTION IS A LATCH, NOT AN ERROR RETURN.
 *   Past the budget, oe_arena_alloc returns NULL and sets ok = false, and it
 *   stays false until the next reset: every later request fails too, including
 *   one that would have fit. Builders test oe_arena_ok() first and write
 *   NOTHING, so fallible operations return oe_err while builders return void
 *   and are always safe to call. The seam between the two is exactly one
 *   function, called once at the encode boundary.
 *
 *     An allocator that hands back a small scratch buffer when it cannot
 *     satisfy a large request is a remote heap-overflow primitive with
 *     attacker-chosen length and attacker-chosen contents. This one returns
 *     NULL. There is no scratch region anywhere in the design.
 *
 * THE DANGER, STATED PLAINLY.
 *   Everything an arena hands out dies at the same instant, and the language
 *   will not warn you: a pointer kept across oe_arena_reset() is a
 *   use-after-release that a bump allocator will cheerfully let you read,
 *   because the bytes are still mapped and now belong to somebody else. Three
 *   mechanisms exist to make that bug loud instead of silent, and `make test`
 *   runs all three:
 *     - the reclaimed span is poisoned for AddressSanitizer on every reset;
 *     - OE_ARENA_DEBUG_MALLOC=1 switches to one real allocation per request,
 *       released on reset, so a sanitizer sees a genuine dangling pointer
 *       rather than a bump pointer moving backwards over live-looking bytes;
 *     - every arena carries a 32-bit generation, advanced on reset, which
 *       values stamp themselves with so that a debug build aborts at the read
 *       site instead of returning a plausible lie.
 *   An arena design that does not ship its antidote is teaching an unsafe
 *   habit.
 */
#ifndef OE_WIRE_ARENA_H
#define OE_WIRE_ARENA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The installed header spells this typedef out a second time so that an
 * embedder gets an opaque handle without ever seeing src/. C99 makes a repeated
 * typedef an error even when the two agree (6.7p3), so the two spellings are
 * guarded apart, exactly as oe_err is in wire/err.h. Every type in this
 * directory that the public header re-spells carries this guard; tools/check.sh
 * rule 12 is what keeps that mechanical rather than remembered. */
#ifndef OE_ARENA_DEFINED
#define OE_ARENA_DEFINED
typedef struct oe_arena oe_arena;
#endif

/* --- alignment without C11 ---------------------------------------------------
 * C99 has no _Alignof, no max_align_t and no <stdalign.h>, so the alignment
 * every allocation must satisfy is derived the way C has always derived it:
 * place one char in front of the widest scalars the implementation has, and ask
 * the compiler where it was forced to put them. The offset IS the strictest
 * fundamental alignment on this target, computed by the target's own compiler,
 * correct on a machine nobody working here has ever seen.
 *
 * The union covers every scalar category C99 6.2.5 admits — object pointer,
 * function pointer, widest integer, widest float — so nothing can need more. */
typedef union {
    void       *p;
    void      (*fp)(void);
    long long   ll;
    intmax_t    im;
    double      d;
    long double ld;
} oe_scalar;

struct oe_align_probe {
    char      c;
    oe_scalar u;
};

/* The real requirement. wire/limits.h sets OE_ARENA_ALIGN to a flat 16, and
 * arena.c proves at compile time that 16 is at least this. */
#define OE_ARENA_SCALAR_ALIGN (offsetof(struct oe_align_probe, u))

/* --- lifecycle ---------------------------------------------------------------
 * `oe_arena_new` is one of exactly three functions in this library that
 * transfer ownership, and `oe_arena_free` is one of exactly three that take it
 * back. Everything else borrows.
 *
 * `first_chunk` is a hint: 0 means the default in wire/limits.h, and any value
 * is clamped up to a floor and down to whatever the budget still allows. No
 * memory is obtained until the first allocation, so an arena created for a
 * request that turns out to be empty costs one small header and nothing else.
 *
 * `hard_limit` is not a hint. This arena will never obtain more than that many
 * bytes from the C allocator in total, its own header and its per-chunk
 * overhead included. A budget of zero is refused: an arena without a ceiling is
 * the bug this type exists to prevent, so it is not constructible.
 *
 * Returns NULL if the budget is too small to hold the arena itself, or if the
 * underlying allocation fails. */
oe_arena *oe_arena_new(size_t first_chunk, size_t hard_limit);

/* Reclaim EVERYTHING at once and make the arena usable again: chunks are kept
 * and rewound (so the next round costs no new memory), the generation advances,
 * and ok returns to true. Every pointer previously handed out is dangling from
 * this line onward. NULL-tolerant. */
void oe_arena_reset(oe_arena *a);

/* Release the arena and everything in it. NULL-tolerant. */
void oe_arena_free(oe_arena *a);

/* --- allocation --------------------------------------------------------------
 * `n` bytes aligned for any scalar type. The contents are undefined; the _zero
 * form scrubs them, which is not optional after a reset because a reused chunk
 * still holds the previous round's bytes.
 *
 * NULL means one thing and one thing only: refused. A request for zero bytes
 * therefore still yields a distinct, usable, non-NULL address. */
void *oe_arena_alloc(oe_arena *a, size_t n);
void *oe_arena_alloc_zero(oe_arena *a, size_t n);

/* --- inspection ---------------------------------------------------------------
 * All four tolerate a NULL arena, because the code that reports a failure must
 * not be able to cause one. */

/* False from the first refusal until the next reset. This is the one memory
 * check the program makes, and it makes it at the encode boundary. */
bool oe_arena_ok(const oe_arena *a);

/* Bytes handed out since the last reset, alignment padding included. */
size_t oe_arena_used(const oe_arena *a);

/* Bytes currently held from the C allocator. `oe_arena_reserved(a) <=
 * hard_limit` is what the budget means, and t_arena.c asserts it. */
size_t oe_arena_reserved(const oe_arena *a);

/* The current generation. Never 0, so 0 is a usable "stamped by no arena". */
uint32_t oe_arena_gen(const oe_arena *a);

/* --- the generation guard ----------------------------------------------------
 * The hardest bug in an arena model is a pointer that outlives the reset which
 * reclaimed it: the read succeeds, the bytes are structurally plausible, and
 * the value is somebody else's. A value that stamps itself with
 * oe_arena_gen(a) at construction and checks the stamp on every read turns that
 * into an immediate abort at the read site — four bytes per value in a debug
 * build, and nothing at all in a build that defines NDEBUG.
 *
 * OE_ARENA_DEBUG is the single definition of "this is a debug build", so the
 * headers that carry a generation field and the accessors that check it cannot
 * disagree about whether the field exists. */
#if defined(NDEBUG)
#define OE_ARENA_DEBUG 0
#else
#define OE_ARENA_DEBUG 1
#endif

/* Prints both generations and aborts. Declared unconditionally so that a
 * release build and a debug build see the same declarations. */
void oe__arena_gen_fail(const oe_arena *a, uint32_t stamped, const char *file,
                        int line);

/* --- fault injection (test and debug only) -----------------------------------
 * A way to make one allocation fail on demand, so the OE_ENOMEM path a peer can
 * reach — a parse tree larger than the budget — is walked by a test rather than
 * by a person. OE_ARENA_FAIL_AFTER=<n> in the environment arms it for the whole
 * run, exactly as OE_ARENA_DEBUG_MALLOC arms the debug mode; the two calls below
 * arm it by hand, which is what lets tests/t_conn.c sweep n across a whole HTTP
 * round and a whole WebSocket frame in one process.
 *
 * The nth allocation then returns NULL precisely as an out-of-memory C allocator
 * would, and the arena latches. It changes ONLY the allocator's answer: disarmed
 * — the default, and every build that does not ask — it is a single comparison
 * and no behaviour differs, so a mode-off program is the program.
 *
 * `a` scopes the count to one arena, or NULL counts every arena; `n` is which
 * allocation to fail, counting only the ones that would have succeeded, and
 * n <= 0 disarms. Each arm resets the count and the fired flag. Not thread-safe,
 * and neither is anything else here (single-threaded by design). */
void oe__arena_fail_after(const oe_arena *a, long n);

/* Whether the arm above has served its one injected NULL since it was set. */
bool oe__arena_fail_fired(void);

#if OE_ARENA_DEBUG
#define OE_ARENA_ASSERT_GEN(arena, stamped)                                    \
    do {                                                                       \
        const oe_arena *oe_ag_a_ = (arena);                                    \
        uint32_t        oe_ag_g_ = (stamped);                                  \
        if (oe_arena_gen(oe_ag_a_) != oe_ag_g_) {                              \
            oe__arena_gen_fail(oe_ag_a_, oe_ag_g_, __FILE__, __LINE__);        \
        }                                                                      \
    } while (0)
#else
#define OE_ARENA_ASSERT_GEN(arena, stamped)                                    \
    do {                                                                       \
        (void) (arena);                                                        \
        (void) (stamped);                                                      \
    } while (0)
#endif

#endif /* OE_WIRE_ARENA_H */
