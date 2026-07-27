/* sha1.c — RFC 3174 §6.1, written the way the RFC writes it. Not protocol; see
 * wire/sha1.h for the one header value this exists to compute.
 *
 * The RFC gives two equivalent methods for the message schedule. This is
 * method 1: expand the sixteen input words into eighty and walk them. Method 2
 * keeps a rolling window of sixteen and saves 256 bytes of stack, which is a
 * trade no caller of this file can measure — twenty bytes are hashed per
 * connection — and it costs the reader the direct correspondence with the
 * RFC's own pseudocode. Clarity wins by default; here it also wins on merit. */

#include "wire/sha1.h"

#include "wire/bytes.h"

#include <string.h>

#define OE_SHA1_BLOCK ((size_t) 64)

/* The circular left shift RFC 3174 §3.c calls S^n(X). The outer cast is not
 * decoration: on an implementation where int is wider than 32 bits the operands
 * promote to int and the result would need narrowing anyway, so it is written
 * down rather than left to -Wconversion to complain about. `n` is never 0 or
 * 32 at any call site below, which is what makes the two shifts well defined. */
static uint32_t rotl32(uint32_t x, unsigned n)
{
    return (uint32_t) ((x << n) | (x >> (32u - n)));
}

/* One 64-byte block, mixed into the chaining value in place. This is the whole
 * of SHA-1; everything else in this file is buffering and padding. */
static void sha1_block(uint32_t h[5], const unsigned char *blk)
{
    uint32_t w[80];
    uint32_t a, b, c, d, e;
    unsigned t;

    /* §6.1.a — the block is sixteen big-endian words. Read through the shared
     * accessor, so this file makes no alignment or byte-order assumption. */
    for (t = 0; t < 16; t++) {
        w[t] = oe_rd_be32(blk + t * 4u);
    }
    /* §6.1.b — and the other sixty-four are derived from those. */
    for (t = 16; t < 80; t++) {
        w[t] = rotl32(w[t - 3] ^ w[t - 8] ^ w[t - 14] ^ w[t - 16], 1u);
    }

    a = h[0];
    b = h[1];
    c = h[2];
    d = h[3];
    e = h[4];

    /* §6.1.d — eighty rounds in four flavours of twenty. The RFC states the
     * round function and the constant as two tables indexed by t, and that is
     * how they are written here: one loop, not four unrolled ones. */
    for (t = 0; t < 80; t++) {
        uint32_t f, k, temp;

        if (t < 20) {
            f = (b & c) | (~b & d);
            k = 0x5a827999u;
        } else if (t < 40) {
            f = b ^ c ^ d;
            k = 0x6ed9eba1u;
        } else if (t < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8f1bbcdcu;
        } else {
            f = b ^ c ^ d;
            k = 0xca62c1d6u;
        }

        /* Unsigned overflow wraps by definition in C, which is exactly the
         * "addition modulo 2^32" the RFC specifies. Signed types would make
         * the same line undefined behaviour. */
        temp = rotl32(a, 5u) + f + e + k + w[t];
        e = d;
        d = c;
        c = rotl32(b, 30u);
        b = a;
        a = temp;
    }

    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
}

void oe_sha1_init(oe_sha1_ctx *c)
{
    /* §6.1 — the fixed initial chaining value. */
    c->h[0] = 0x67452301u;
    c->h[1] = 0xefcdab89u;
    c->h[2] = 0x98badcfeu;
    c->h[3] = 0x10325476u;
    c->h[4] = 0xc3d2e1f0u;
    c->nbytes = 0;
    c->used = 0;
    memset(c->block, 0, sizeof c->block);
}

void oe_sha1_update(oe_sha1_ctx *c, const void *data, size_t n)
{
    const unsigned char *p = (const unsigned char *) data;

    /* SAFETY: memcpy with a null source is undefined even for zero bytes, and
     * "hash nothing" is a perfectly ordinary call. Leave before touching p. */
    if (n == 0) {
        return;
    }

    c->nbytes += n;

    /* Top up a partial block first, and only then take whole blocks straight
     * out of the caller's buffer. The three phases below are why the digest
     * cannot depend on how the input was chunked. */
    if (c->used > 0) {
        size_t want = OE_SHA1_BLOCK - c->used;
        size_t take = n < want ? n : want;

        memcpy(c->block + c->used, p, take);
        c->used += take;
        p += take;
        n -= take;

        if (c->used < OE_SHA1_BLOCK) {
            return; /* still short of a block; nothing to mix in yet */
        }
        sha1_block(c->h, c->block);
        c->used = 0;
    }

    while (n >= OE_SHA1_BLOCK) {
        sha1_block(c->h, p);
        p += OE_SHA1_BLOCK;
        n -= OE_SHA1_BLOCK;
    }

    /* The remainder is under a block by the loop condition, so this copy is
     * bounded by sizeof c->block and c->used stays below 64 as promised. */
    if (n > 0) {
        memcpy(c->block, p, n);
        c->used = n;
    }
}

void oe_sha1_final(oe_sha1_ctx *c, unsigned char *out)
{
    /* §4 — pad with a 1 bit, then 0 bits, until the length is 56 mod 64, then
     * append the message length in BITS as a 64-bit big-endian value. The bit
     * count is read before padding, because padding goes in through the same
     * update() that maintains the counter. */
    unsigned char tail[OE_SHA1_BLOCK + 8];
    uint64_t bits = c->nbytes * 8u;
    /* The 0x80 byte and the zeros after it, chosen so that used + pad is 56
     * modulo 64 and the eight length bytes finish the block exactly. Between 1
     * and 64, so tail is never overrun. */
    size_t pad = c->used < 56 ? 56 - c->used : 120 - c->used;
    size_t i;

    memset(tail, 0, sizeof tail);
    tail[0] = 0x80u; /* the 1 bit, byte-aligned: every input here is bytes */
    oe_wr_be64(tail + pad, bits);
    oe_sha1_update(c, tail, pad + 8);

    /* That last update ended on a block boundary by construction, so every
     * block has been mixed in and the chaining value IS the digest. */
    for (i = 0; i < 5; i++) {
        oe_wr_be32(out + i * 4u, c->h[i]);
    }

    /* No scrub of the context: the ritual memset belongs to code hashing a
     * secret, and everything this program hashes is a nonce the peer sent in
     * the clear. Saying so is more useful than performing the ritual. */
}

void oe_sha1(const void *data, size_t n, unsigned char *out)
{
    oe_sha1_ctx c;

    oe_sha1_init(&c);
    oe_sha1_update(&c, data, n);
    oe_sha1_final(&c, out);
}
