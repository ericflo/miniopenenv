/* bytes.h — integers to bytes and back, and the arithmetic that refuses to
 * overflow. Not protocol; see docs/TOUR.md.
 *
 * Big-endian conversion is done by explicit shift on `unsigned char`, never by
 * casting a buffer pointer to a wider type: that cast is an alignment fault on
 * some machines, an aliasing violation on all of them, and byte-order-dependent
 * everywhere. There is no <arpa/inet.h> here, so this file compiles on a
 * freestanding target that has no sockets at all.
 *
 * The three checked-arithmetic helpers are the second half of the length rule
 * in limits.h: a cap says how big a claim may be, these say that computing with
 * it cannot wrap. Every one returns false instead of a wrong answer. */
#ifndef OE_WIRE_BYTES_H
#define OE_WIRE_BYTES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* --- reading ---------------------------------------------------------------
 * `unsigned char` and not `char`: plain char may be signed, and a length byte
 * of 0x80 read through a signed char becomes -128 and then, promoted, a very
 * large unsigned number. That is not a hypothetical; it is the classic way a
 * frame parser hands an attacker a size. */

static inline uint16_t oe_rd_be16(const unsigned char *p)
{
    return (uint16_t) (((uint16_t) p[0] << 8) | (uint16_t) p[1]);
}

static inline uint32_t oe_rd_be32(const unsigned char *p)
{
    return ((uint32_t) p[0] << 24) | ((uint32_t) p[1] << 16)
         | ((uint32_t) p[2] <<  8) | ((uint32_t) p[3]);
}

static inline uint64_t oe_rd_be64(const unsigned char *p)
{
    return ((uint64_t) oe_rd_be32(p) << 32) | (uint64_t) oe_rd_be32(p + 4);
}

/* --- writing --------------------------------------------------------------- */

static inline void oe_wr_be16(unsigned char *p, uint16_t v)
{
    p[0] = (unsigned char) (v >> 8);
    p[1] = (unsigned char) (v & 0xffu);
}

static inline void oe_wr_be32(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char) (v >> 24);
    p[1] = (unsigned char) ((v >> 16) & 0xffu);
    p[2] = (unsigned char) ((v >>  8) & 0xffu);
    p[3] = (unsigned char) (v & 0xffu);
}

static inline void oe_wr_be64(unsigned char *p, uint64_t v)
{
    oe_wr_be32(p,     (uint32_t) (v >> 32));
    oe_wr_be32(p + 4, (uint32_t) (v & 0xffffffffu));
}

/* --- arithmetic that cannot wrap -------------------------------------------
 * These take the destination by pointer and return a bool rather than
 * returning the sum, so that ignoring the overflow is something you have to do
 * on purpose. `if (!oe_add_size(a, b, &n)) return OE_ETOOBIG;` is the whole
 * idiom, and it appears at every site where two attacker-influenced lengths
 * meet. On failure *out is left untouched. */

static inline bool oe_add_size(size_t a, size_t b, size_t *out)
{
    if (b > SIZE_MAX - a) {
        return false;
    }
    *out = a + b;
    return true;
}

static inline bool oe_mul_size(size_t a, size_t b, size_t *out)
{
    if (a != 0 && b > SIZE_MAX / a) {
        return false;
    }
    *out = a * b;
    return true;
}

/* The ONE audited narrowing in the program. A WebSocket length field is 64 bits
 * wide by specification; size_t is 32 bits on plenty of machines this is meant
 * to run on. Every 64-bit wire quantity becomes a size_t here and nowhere else,
 * so `grep -rn oe_size_from_u64 src/` is the complete list of places where a
 * peer's number changes width. */
static inline bool oe_size_from_u64(uint64_t v, size_t *out)
{
#if SIZE_MAX < UINT64_MAX
    if (v > (uint64_t) SIZE_MAX) {
        return false;
    }
#endif
    *out = (size_t) v;
    return true;
}

/* The bounds check from limits.h, written once. `have` bytes are already
 * committed and the peer claims `claimed` more; may we accept them under
 * `limit`? Phrased as a subtraction on the LIMIT — never as `have + claimed >
 * limit`, which is the addition that overflows and lets the check pass. */
static inline bool oe_room_ok(size_t have, uint64_t claimed, size_t limit)
{
    if (have > limit) {
        return false;
    }
    return claimed <= (uint64_t) (limit - have);
}

static inline size_t oe_min_size(size_t a, size_t b)
{
    return a < b ? a : b;
}

#endif /* OE_WIRE_BYTES_H */
