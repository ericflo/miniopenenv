/* buf.c — the append-only byte buffer. Not protocol; see wire/buf.h for why the
 * snprintf convention is absent from this codebase.
 *
 * Three ideas and no more: grow by doubling out of the arena, latch on refusal,
 * and format integers by hand so that no format string is ever evaluated
 * against bytes that are on their way to a peer. */

#include "wire/buf.h"

#include "wire/arena.h"
#include "wire/bytes.h"

#include <string.h>

/* The first allocation. Small enough that an arena serving many short buffers
 * is not mostly padding, large enough that a status line and a header or two
 * cost one allocation. Not in wire/limits.h: that file is the caps an attacker
 * runs into, and this is a growth hint that changes no behaviour. */
#define OE_BUF_MIN_CAP ((size_t) 64)

/* Never NULL, so oe_buf_bytes can promise a pointer a caller may pass to a
 * write() with a length of zero without a null check first. */
static const char oe_buf_nothing[] = "";

/* --- lifecycle ---------------------------------------------------------------- */

void oe_buf_init(oe_buf *b, oe_arena *a)
{
    if (b == NULL) {
        return;
    }
    b->a   = a;
    b->p   = NULL;
    b->n   = 0;
    b->cap = 0;
    b->gen = oe_arena_gen(a);
    /* A buffer with no arena can never accept a byte, so it starts refused
     * rather than starting empty and pretending. */
    b->ok = (a != NULL);
}

oe_buf *oe_buf_new(oe_arena *a)
{
    oe_buf *b = (oe_buf *) oe_arena_alloc(a, sizeof *b);

    if (b == NULL) {
        return NULL; /* the arena has already latched; nothing to add */
    }
    oe_buf_init(b, a);
    return b;
}

void oe_buf_clear(oe_buf *b)
{
    if (b != NULL) {
        b->n = 0;
    }
}

void oe_buf_poison(oe_buf *b)
{
    if (b != NULL) {
        /* The length is left alone deliberately. A poisoned buffer is not
         * "empty", it is "do not use"; zeroing `n` would let a caller that
         * checks oe_buf_len() and not oe_buf_ok() conclude there was simply
         * nothing to send, which is a different and much quieter bug. */
        b->ok = false;
    }
}

/* --- reading -------------------------------------------------------------------- */

bool oe_buf_ok(const oe_buf *b)
{
    return b != NULL && b->ok;
}

size_t oe_buf_len(const oe_buf *b)
{
    return (b == NULL) ? 0 : b->n;
}

void oe_buf_bytes(const oe_buf *b, const char **p, size_t *n)
{
    if (b == NULL || b->p == NULL || b->n == 0) {
        *p = oe_buf_nothing;
        *n = 0;
        return;
    }
    OE_ARENA_ASSERT_GEN(b->a, b->gen);
    *p = b->p;
    *n = b->n;
}

oe_str oe_buf_str(const oe_buf *b)
{
    const char *p;
    size_t      n;

    oe_buf_bytes(b, &p, &n);
    return oe_str_of(p, n);
}

/* --- growth ------------------------------------------------------------------------
 * Ensure `need` more bytes fit. On refusal the buffer is left exactly as it
 * was, minus the latch: no partial capacity, no partial write, no scratch
 * region anywhere. */
static bool oe_buf_grow(oe_buf *b, size_t need)
{
    size_t min_cap;
    size_t want;
    char  *fresh;

    if (need <= b->cap - b->n) { /* subtraction, so nothing to wrap */
        return true;
    }

    /* SAFETY: the required capacity is the sum of two sizes, one of which came
     * off the wire. It is added with a check, not with a +, because a wrapped
     * total is a small allocation followed by a large memcpy. */
    if (!oe_add_size(b->n, need, &min_cap)) {
        b->ok = false;
        return false;
    }

    want = (b->cap < OE_BUF_MIN_CAP) ? OE_BUF_MIN_CAP : b->cap;
    while (want < min_cap) {
        size_t bigger;
        if (!oe_mul_size(want, 2, &bigger)) {
            want = min_cap; /* doubling would wrap: ask for exactly enough */
            break;
        }
        want = bigger;
    }

    fresh = (char *) oe_arena_alloc(b->a, want);
    if (fresh == NULL) {
        b->ok = false;
        return false;
    }
    if (b->n != 0) {
        /* The old block stays where it is until the arena is reset. That is the
         * price of an allocator that cannot free, and doubling is what keeps
         * the total paid below twice the final size. */
        memcpy(fresh, b->p, b->n);
    }
    b->p   = fresh;
    b->cap = want;
    return true;
}

bool oe_buf_reserve(oe_buf *b, size_t n)
{
    if (b == NULL || !b->ok) {
        return false;
    }
    OE_ARENA_ASSERT_GEN(b->a, b->gen);
    return oe_buf_grow(b, n);
}

char *oe_buf_extend(oe_buf *b, size_t n)
{
    char *at;

    /* The latch, tested first, exactly as every builder in this program tests
     * the arena's. Past a refusal nothing is written and nothing is measured. */
    if (b == NULL || !b->ok) {
        return NULL;
    }
    OE_ARENA_ASSERT_GEN(b->a, b->gen);

    /* Zero bytes still yields a usable address, for the same reason the arena's
     * allocator does: NULL from this function must mean refused and nothing
     * else. */
    if (!oe_buf_grow(b, (n == 0) ? 1 : n)) {
        return NULL;
    }
    at = b->p + b->n;
    b->n += n;
    return at;
}

/* --- appending --------------------------------------------------------------------- */

void oe_buf_put(oe_buf *b, const char *p, size_t n)
{
    char *at;

    if (n == 0) {
        return; /* an empty append is not a failure and costs no capacity */
    }
    at = oe_buf_extend(b, n);
    if (at != NULL) {
        memcpy(at, p, n);
    }
}

void oe_buf_put_char(oe_buf *b, char c)
{
    char *at = oe_buf_extend(b, 1);

    if (at != NULL) {
        *at = c;
    }
}

void oe_buf_put_cstr(oe_buf *b, const char *z)
{
    if (z != NULL) {
        oe_buf_put(b, z, strlen(z));
    }
}

void oe_buf_put_str(oe_buf *b, oe_str s)
{
    oe_buf_put(b, s.p, s.n);
}

void oe_buf_put_u64(oe_buf *b, uint64_t v)
{
    /* 18446744073709551615 is twenty digits, and that is the whole bound: the
     * digits are generated least-significant first into a fixed local and
     * appended as one span, so there is no growth check per digit and no
     * reversal pass. A do-while, because zero prints as "0". */
    char   tmp[20];
    size_t i = sizeof tmp;

    do {
        tmp[--i] = (char) ('0' + (int) (v % 10u));
        v /= 10u;
    } while (v != 0);

    oe_buf_put(b, tmp + i, sizeof tmp - i);
}

void oe_buf_put_i64(oe_buf *b, int64_t v)
{
    uint64_t magnitude;

    if (v < 0) {
        oe_buf_put_char(b, '-');
        /* Negating INT64_MIN is undefined behaviour; converting it to uint64_t
         * is defined as reduction modulo 2^64, and subtracting that from zero
         * gives the magnitude. The one place in this file where the obvious
         * spelling, -v, is wrong for exactly one input. */
        magnitude = (uint64_t) 0 - (uint64_t) v;
    } else {
        magnitude = (uint64_t) v;
    }
    oe_buf_put_u64(b, magnitude);
}
