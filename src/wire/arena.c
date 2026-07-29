/* arena.c — THE ONLY TRANSLATION UNIT IN THIS PROGRAM THAT CALLS THE C
 * ALLOCATOR. tools/check.sh rule 3 fails the build the day a second one
 * appears. Not protocol; see wire/arena.h for why an arena at all.
 *
 * One allocator, three modes, and they are the same design seen from three
 * distances:
 *   normal   bump a pointer through malloc-ed chunks; reset rewinds it.
 *   +ASan    the same, with the reclaimed span poisoned on every reset, so a
 *            pointer that outlives its round is a report and not a value.
 *   debug    OE_ARENA_DEBUG_MALLOC=1: one real allocation per request, tracked
 *            and released on reset, so a sanitizer sees a genuine dangling
 *            pointer instead of a bump pointer moving backwards.
 * The budget, the latch and the alignment guarantee are identical in all three;
 * only the machinery underneath differs. A debug mode that changed the
 * behaviour under test would be testing a different program.
 *
 * There is a fourth thing the environment can ask for, and it is the opposite
 * kind of thing. OE_ARENA_FAIL_AFTER=<n> makes the allocator LIE to exactly one
 * caller: the nth allocation gets the NULL an out-of-memory system would have
 * handed it, the latch does the rest, and a test can then walk every OE_ENOMEM
 * site on the real path and prove the refusal composed afterwards is a whole 500
 * or a whole 1011 and never a truncated frame (tests/t_conn.c). It too changes
 * only the allocator's ANSWER, and by one allocation: disarmed — which is every
 * build that neither sets the variable nor arms it by hand — it is a single
 * comparison and not one byte of behaviour differs. */

#include "wire/arena.h"

#include "wire/bytes.h"
#include "wire/limits.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A C99 static assertion: a negative array bound is a constraint violation, so
 * this typedef stops compiling the day the flat 16-byte alignment in limits.h
 * stops covering the widest scalar this target has. (_Static_assert is C11.) */
typedef char oe_arena_align_covers_every_scalar
    [(OE_ARENA_ALIGN >= OE_ARENA_SCALAR_ALIGN) ? 1 : -1];

/* --- AddressSanitizer -------------------------------------------------------
 * Clang answers __has_feature; GCC answers __SANITIZE_ADDRESS__; a compiler
 * with neither gets the no-op. The two entry points are declared here rather
 * than through <sanitizer/asan_interface.h>, which not every toolchain that
 * supports the sanitizer actually installs.
 *
 * Poisoning is exact for us because every span we hand to it starts on a
 * 16-byte boundary and is a multiple of 16 bytes long, and the sanitizer's
 * shadow granularity is 8. */
#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define OE_ARENA_ASAN 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__)
#undef OE_ARENA_ASAN
#define OE_ARENA_ASAN 1
#endif
#ifndef OE_ARENA_ASAN
#define OE_ARENA_ASAN 0
#endif

#if OE_ARENA_ASAN
void __asan_poison_memory_region(void const volatile *addr, size_t size);
void __asan_unpoison_memory_region(void const volatile *addr, size_t size);
#define OE_POISON(p, n)   __asan_poison_memory_region((p), (n))
#define OE_UNPOISON(p, n) __asan_unpoison_memory_region((p), (n))
#else
#define OE_POISON(p, n)                                                        \
    do {                                                                       \
        (void) (p);                                                            \
        (void) (n);                                                            \
    } while (0)
#define OE_UNPOISON(p, n)                                                      \
    do {                                                                       \
        (void) (p);                                                            \
        (void) (n);                                                            \
    } while (0)
#endif

/* The debug mode is selected two ways on purpose. Defining the macro compiles
 * an arena that is ALWAYS in debug mode, for a vendoring consumer who wants it
 * that way; leaving it undefined reads the environment variable of the same
 * name once, which is how the Makefile turns it on for the sanitizer pass
 * without ever putting a -D flag in CFLAGS. Neither form relaxes a check; both
 * only add. */
#ifndef OE_ARENA_DEBUG_MALLOC
#define OE_ARENA_DEBUG_MALLOC 0
#endif

/* --- layout -----------------------------------------------------------------
 * A chunk is one call to the C allocator: the header sits at the block's base
 * (where the allocator's own alignment guarantee is enough for it) and the
 * payload starts at the next OE_ARENA_ALIGN boundary after it. Releasing the
 * header releases the payload, because they are one block. */
typedef struct oe_chunk oe_chunk;
struct oe_chunk {
    oe_chunk      *next;
    unsigned char *base; /* first aligned payload byte */
    size_t         cap;  /* payload bytes available at base */
    size_t         used; /* bump offset; 0 <= used <= cap */
};

/* Debug mode only: one node per live allocation, so reset can release them. */
typedef struct oe_dbg oe_dbg;
struct oe_dbg {
    oe_dbg *next;
    void   *p;
    size_t  charge; /* what this allocation cost the budget */
};

struct oe_arena {
    oe_chunk *chunks;     /* oldest first; kept across reset and reused */
    oe_chunk *tail;       /* where a new chunk is appended */
    oe_chunk *cur;        /* where the next bump starts looking */
    oe_dbg   *dbg;        /* debug mode: this round's live allocations */
    size_t    limit;      /* the budget. Set once at construction, never raised */
    size_t    reserved;   /* bytes currently held from the C allocator */
    size_t    used;       /* bytes handed out since the last reset */
    size_t    next_chunk; /* size hint for the next chunk */
    uint32_t  gen;
    bool      ok;
    bool      debug_malloc;
};

/* --- arithmetic that cannot wrap -------------------------------------------- */

/* SAFETY: rounding up is the classic place a size wraps — align_up(SIZE_MAX)
 * is a very small number, and a small buffer returned for a gigantic request
 * is a heap overflow with attacker-controlled length. The addition is checked
 * rather than masked, so an unroundable size is refused instead of shrunk. */
static bool oe_align_up(size_t n, size_t *out)
{
    size_t rem = n % OE_ARENA_ALIGN;
    size_t pad = (rem == 0) ? 0 : (OE_ARENA_ALIGN - rem);
    return oe_add_size(n, pad, out);
}

static unsigned char *oe_align_ptr(unsigned char *p)
{
    size_t off = (size_t) ((uintptr_t) p % (uintptr_t) OE_ARENA_ALIGN);
    return (off == 0) ? p : p + (OE_ARENA_ALIGN - off);
}

/* SAFETY: the budget test is a subtraction on the LIMIT, never
 * `reserved + n > limit`, because that addition is the one an attacker-supplied
 * n makes wrap — and a wrapped comparison passes. */
static bool oe_charge(oe_arena *a, size_t n)
{
    if (a->reserved > a->limit || n > a->limit - a->reserved) {
        return false;
    }
    a->reserved += n;
    return true;
}

/* --- mode selection ---------------------------------------------------------- */

static bool oe_debug_malloc_enabled(void)
{
#if OE_ARENA_DEBUG_MALLOC
    return true;
#else
    /* Read once: this is a whole-run mode, not a per-arena setting, and a
     * per-request arena would otherwise scan the environment on every frame.
     * The program is single-threaded by design (see the refusal of forking in
     * docs/NOT-THE-PROTOCOL.md), so a plain static latch is sound here. */
    static int cached = -1;
    if (cached < 0) {
        const char *v = getenv("OE_ARENA_DEBUG_MALLOC");
        cached = (v != NULL && v[0] != '\0' && v[0] != '0') ? 1 : 0;
    }
    return cached != 0;
#endif
}

/* --- fault injection (test and debug only) -----------------------------------
 * The state is process-global, not per-arena, for the same reason the debug
 * mode's latch is: the program is single-threaded by design (docs/NOT-THE-
 * PROTOCOL.md), and "the nth allocation of the whole round" is a claim about the
 * round, not about one arena. `g_fail_arena` optionally narrows the count to a
 * single arena so a sweep can target the message arena and step over the
 * connection arena's input buffer, which is grown before the answer is built. */
static const oe_arena *g_fail_arena;    /* NULL: count every arena             */
static long            g_fail_target;    /* 0: disarmed                         */
static long            g_fail_count;     /* live allocations seen since the arm */
static bool            g_fail_fired;     /* the one injected NULL has been served */
static bool            g_fail_env_read;  /* the variable has been consulted once */

void oe__arena_fail_after(const oe_arena *a, long n)
{
    /* An explicit arm wins over the environment and stops it being read later,
     * so a test that sweeps n by hand is never also perturbed by a variable a
     * caller happened to export. */
    g_fail_env_read = true;
    g_fail_arena    = a;
    g_fail_target   = (n > 0) ? n : 0;
    g_fail_count    = 0;
    g_fail_fired    = false;
}

bool oe__arena_fail_fired(void)
{
    return g_fail_fired;
}

/* True for exactly one allocation: the nth on the scoped arena since the arm.
 * The caller has already screened out a NULL or latched arena, so the count
 * advances only on allocations that WOULD have succeeded — which is the number
 * an OE_ENOMEM site downstream actually observes, and the reason a failure here
 * lands on a real request site rather than on a no-op the latch already refuses.
 * Being ==, not >=, it fires once and the monotonic count never matches again;
 * the reset the refusal path performs therefore composes on a live arena. */
static bool oe_fail_after_hit(oe_arena *a)
{
    if (!g_fail_env_read) {
        /* Read once, exactly as the debug mode reads its own: an unset variable
         * is the common case and must cost nothing after the first allocation. */
        const char *v = getenv("OE_ARENA_FAIL_AFTER");
        g_fail_env_read = true;
        if (v != NULL && v[0] >= '1' && v[0] <= '9') {
            /* A bounded decimal parse by hand: atol and its family are banned
             * here (tools/check.sh) for the silent overflow this cap forecloses.
             * A leading zero or non-digit is simply "off", which is all the mode
             * needs — the sweep drives it through the calls below, not this. */
            long   n = 0;
            size_t k;
            for (k = 0; v[k] >= '0' && v[k] <= '9' && n < 100000000L; k++) {
                n = n * 10 + (v[k] - '0');
            }
            g_fail_arena  = NULL;
            g_fail_target = n;
        }
    }
    if (g_fail_target == 0) {
        return false;
    }
    if (g_fail_arena != NULL && g_fail_arena != a) {
        return false;
    }
    g_fail_count++;
    if (g_fail_count == g_fail_target) {
        g_fail_fired = true;
        return true;
    }
    return false;
}

/* --- chunks ------------------------------------------------------------------ */

/* Obtain one more chunk with room for `need` bytes, or refuse. On refusal the
 * arena is unchanged; the caller is the one that latches ok = false, so there
 * is exactly one place in this file where the latch is set. */
static bool oe_grow(oe_arena *a, size_t need)
{
    /* Every block pays for its header and for up to ALIGN-1 bytes of slack:
     * the C allocator guarantees alignment suitable for every scalar type, and
     * on a 32-bit target that is 8, not 16. Aligning the payload ourselves is
     * what makes OE_ARENA_ALIGN OUR guarantee rather than the platform's. */
    const size_t   overhead = sizeof(oe_chunk) + (OE_ARENA_ALIGN - 1);
    size_t         room;
    size_t         want;
    size_t         total;
    unsigned char *raw;
    oe_chunk      *c;

    if (a->reserved > a->limit) {
        return false;
    }
    room = a->limit - a->reserved;
    if (room <= overhead) {
        return false;
    }
    room -= overhead; /* payload bytes the budget still allows */
    if (need > room) {
        return false;
    }

    /* Chunks double so that a long round costs a logarithmic number of calls
     * to the C allocator, and the budget caps the doubling, so a 4 KiB arena
     * cannot decide it wants a megabyte. */
    want = a->next_chunk;
    if (want < need) {
        want = need;
    }
    if (want > room) {
        want = room;
    }

    if (!oe_add_size(overhead, want, &total) || !oe_charge(a, total)) {
        return false;
    }
    raw = (unsigned char *) malloc(total);
    if (raw == NULL) {
        a->reserved -= total; /* the budget tracks what we hold, not what we tried */
        return false;
    }

    c        = (oe_chunk *) raw;
    c->next  = NULL;
    c->base  = oe_align_ptr(raw + sizeof(oe_chunk));
    c->cap   = want;
    c->used  = 0;
    OE_POISON(c->base, c->cap);

    if (a->tail == NULL) {
        a->chunks = c;
    } else {
        a->tail->next = c;
    }
    a->tail = c;
    a->cur  = c;

    if (!oe_mul_size(want, 2, &a->next_chunk)) {
        a->next_chunk = want;
    }
    return true;
}

/* --- debug mode -------------------------------------------------------------- */

static void *oe_dbg_alloc(oe_arena *a, size_t n, size_t need)
{
    oe_dbg *b;
    void   *p;
    size_t  total;

    /* Charge what the bump path would have charged, plus the tracking node, so
     * that the budget refuses at a comparable point in both modes. A debug
     * mode with a different budget would not be testing this program. */
    if (!oe_add_size(need, sizeof(oe_dbg), &total) || !oe_charge(a, total)) {
        return NULL;
    }
    b = (oe_dbg *) malloc(sizeof *b);
    if (b == NULL) {
        a->reserved -= total;
        return NULL;
    }
    /* EXACTLY n bytes, not the rounded-up size: the sanitizer's redzone then
     * begins at the byte after the last one the caller asked for, so a
     * one-byte overrun is caught here and is invisible in the bump build.
     * Alignment is the C allocator's, which is by definition suitable for
     * every scalar type — the guarantee this mode has to keep. */
    p = malloc(n);
    if (p == NULL) {
        free(b);
        a->reserved -= total;
        return NULL;
    }
    b->p      = p;
    b->charge = total;
    b->next   = a->dbg;
    a->dbg    = b;
    a->used += need;
    return p;
}

static void oe_dbg_release_all(oe_arena *a)
{
    while (a->dbg != NULL) {
        oe_dbg *b = a->dbg;
        a->dbg    = b->next;
        a->reserved -= b->charge;
        free(b->p);
        free(b);
    }
}

/* --- lifecycle --------------------------------------------------------------- */

oe_arena *oe_arena_new(size_t first_chunk, size_t hard_limit)
{
    oe_arena *a;

    /* The budget covers the arena's own header, so an arena that cannot pay
     * for itself is not constructible — and neither is one with no budget at
     * all, which is the whole point of the type. */
    if (hard_limit < sizeof(oe_arena)) {
        return NULL;
    }
    a = (oe_arena *) malloc(sizeof *a);
    if (a == NULL) {
        return NULL;
    }
    memset(a, 0, sizeof *a);
    a->limit        = hard_limit;
    a->reserved     = sizeof(oe_arena);
    a->next_chunk   = (first_chunk < OE_ARENA_CHUNK_MIN) ? OE_ARENA_CHUNK_MIN
                                                         : first_chunk;
    a->gen          = 1;
    a->ok           = true;
    a->debug_malloc = oe_debug_malloc_enabled();
    return a;
}

void oe_arena_reset(oe_arena *a)
{
    oe_chunk *c;

    if (a == NULL) {
        return;
    }
    oe_dbg_release_all(a);
    for (c = a->chunks; c != NULL; c = c->next) {
        /* The span goes back to the sanitizer BEFORE the bump pointer moves,
         * so a read through a pointer from the previous round is a diagnostic
         * with two stack traces rather than a plausible-looking value. */
        OE_POISON(c->base, c->cap);
        c->used = 0;
    }
    a->cur  = a->chunks;
    a->used = 0;
    a->ok   = true;

    /* The generation is what a retained pointer is caught by. Wrapping after
     * four billion rounds would alias one previous generation and no others;
     * skipping 0 keeps 0 meaning "stamped by no arena". */
    a->gen++;
    if (a->gen == 0) {
        a->gen = 1;
    }
}

void oe_arena_free(oe_arena *a)
{
    oe_chunk *c;

    if (a == NULL) {
        return;
    }
    oe_dbg_release_all(a);
    c = a->chunks;
    while (c != NULL) {
        oe_chunk *next = c->next;
        free(c); /* header and payload are one block */
        c = next;
    }
    free(a);
}

/* --- allocation --------------------------------------------------------------- */

void *oe_arena_alloc(oe_arena *a, size_t n)
{
    size_t         need;
    oe_chunk      *c;
    unsigned char *p;

    /* The latch: once refused, refused for the rest of the round, even for a
     * byte that would fit. Half a structure emitted as though it were whole is
     * worse than no structure at all, and this is the line that prevents it. */
    if (a == NULL || !a->ok) {
        return NULL;
    }
    /* Fault injection's one effect, placed here so it fires identically on the
     * bump path and the debug-malloc path below and counts a live request rather
     * than a latched no-op: the nth allocation is refused just as the C allocator
     * refusing would, and the latch on the next line carries it the rest of the
     * way. Disarmed, this returns on its first comparison. */
    if (oe_fail_after_hit(a)) {
        a->ok = false;
        return NULL;
    }
    /* Zero bytes still yields a real address, because NULL from this function
     * must mean exactly one thing. */
    if (n == 0) {
        n = 1;
    }
    if (!oe_align_up(n, &need)) {
        a->ok = false;
        return NULL;
    }

    if (a->debug_malloc) {
        p = (unsigned char *) oe_dbg_alloc(a, n, need);
        if (p == NULL) {
            a->ok = false;
        }
        return p;
    }

    /* Walk the current chunk and any successors a previous round left behind:
     * after a reset the whole list is empty again, and skipping the tail of a
     * chunk that cannot fit this request must not strand the ones after it. */
    for (c = a->cur; c != NULL; c = c->next) {
        if (need <= c->cap - c->used) { /* no addition, so nothing to wrap */
            a->cur = c;
            p      = c->base + c->used;
            c->used += need;
            a->used += need;
            OE_UNPOISON(p, need);
            return p;
        }
    }
    if (!oe_grow(a, need)) {
        a->ok = false;
        return NULL;
    }
    c = a->cur;
    p = c->base + c->used;
    c->used += need;
    a->used += need;
    OE_UNPOISON(p, need);
    return p;
}

void *oe_arena_alloc_zero(oe_arena *a, size_t n)
{
    void *p = oe_arena_alloc(a, n);
    if (p != NULL && n != 0) {
        /* Chunks are reused across resets, so these bytes are whatever the
         * previous round left in them. There is no "fresh from the system"
         * shortcut available to a bump allocator. */
        memset(p, 0, n);
    }
    return p;
}

/* --- inspection ----------------------------------------------------------------
 * NULL-tolerant, all four: the code that reports a failure must not be able to
 * cause one. */

bool oe_arena_ok(const oe_arena *a)
{
    return a != NULL && a->ok;
}

size_t oe_arena_used(const oe_arena *a)
{
    return (a == NULL) ? 0 : a->used;
}

size_t oe_arena_reserved(const oe_arena *a)
{
    return (a == NULL) ? 0 : a->reserved;
}

uint32_t oe_arena_gen(const oe_arena *a)
{
    return (a == NULL) ? 0 : a->gen;
}

/* --- the generation guard ------------------------------------------------------ */

void oe__arena_gen_fail(const oe_arena *a, uint32_t stamped, const char *file,
                        int line)
{
    /* An abort, not an error return. This is not a condition a caller can
     * handle: the pointer being read was reclaimed, and every value derived
     * from it is already wrong. Reporting both generations names the round the
     * value came from, which is usually enough to find the retention. */
    fprintf(stderr,
            "%s:%d: arena generation mismatch: this value was built in "
            "generation %lu and the arena is now at generation %lu. "
            "A pointer outlived the reset that reclaimed it.\n",
            file, line, (unsigned long) stamped,
            (unsigned long) oe_arena_gen(a));
    fflush(stderr);
    abort();
}
