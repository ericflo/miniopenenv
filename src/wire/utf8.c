/* utf8.c — RFC 3629 by hand, in the one shape that survives a message arriving
 * in pieces. Not protocol; see wire/utf8.h for why incremental.
 *
 * The whole file is one table read four ways: the validator walks it a byte at
 * a time, the decoder walks it once and keeps the number, the encoder walks it
 * backwards, and the truncator walks it from the end. There is deliberately no
 * second copy of the well-formedness rules — a validator and a decoder that
 * disagree about what is valid is a security bug with a long history, because
 * the check runs on one interpretation of the bytes and the use runs on
 * another. Everything here goes through oe_utf8_lead(). */

#include "wire/utf8.h"

/* --- Unicode 15.0, Table 3-7: Well-Formed UTF-8 Byte Sequences --------------
 *
 *   code points        1st        2nd        3rd     4th
 *   U+0000..U+007F     00..7F
 *   U+0080..U+07FF     C2..DF     80..BF
 *   U+0800..U+0FFF     E0         A0..BF     80..BF
 *   U+1000..U+CFFF     E1..EC     80..BF     80..BF
 *   U+D000..U+D7FF     ED         80..9F     80..BF
 *   U+E000..U+FFFF     EE..EF     80..BF     80..BF
 *   U+10000..U+3FFFF   F0         90..BF     80..BF  80..BF
 *   U+40000..U+FFFFF   F1..F3     80..BF     80..BF  80..BF
 *   U+100000..U+10FFFF F4         80..8F     80..BF  80..BF
 *
 * Read the second column. C0 and C1 are missing, E0 starts at A0 rather than
 * 80, F0 starts at 90, ED stops at 9F, F4 stops at 8F, and F5..FF are absent
 * altogether. Those five irregularities are the whole of the file's paranoia,
 * expressed as ranges rather than as after-the-fact checks:
 *
 *   overlong forms      unreachable: the short form's bit patterns are excluded
 *                       from the second byte, so C0 80 (an overlong NUL, the
 *                       classic way past a filter looking for a literal 00) is
 *                       rejected at the FIRST byte, not after decoding to zero.
 *   U+D800..U+DFFF      unreachable: ED 80..9F stops at U+D7FF.
 *   above U+10FFFF      unreachable: F4 80..8F stops at U+10FFFF and F5..FF
 *                       lead nothing.
 *
 * Which is why this file never decodes a code point and then asks whether it
 * was allowed. A rejected sequence is one that could not be spelled, and the
 * validator therefore needs no accumulator at all — three bytes of state and no
 * arithmetic on attacker input. */

/* The lead byte's promise: how many continuation bytes follow, and the range
 * the FIRST of them must fall in. False if this byte cannot begin a character.
 * The comparisons are in ascending order so the table above can be read down
 * the page against them. */
static bool oe_utf8_lead(unsigned char b, oe_utf8 *v)
{
    if (b < 0x80u) { /* 00..7F: ASCII is itself, and this is the fast path */
        v->need = 0;
        return true;
    }
    if (b < 0xC2u) { /* 80..BF continuation with no lead; C0..C1 overlong */
        return false;
    }
    if (b < 0xE0u) { v->need = 1; v->lo = 0x80u; v->hi = 0xBFu; return true; }
    if (b == 0xE0u) { v->need = 2; v->lo = 0xA0u; v->hi = 0xBFu; return true; }
    if (b < 0xEDu) { v->need = 2; v->lo = 0x80u; v->hi = 0xBFu; return true; }
    if (b == 0xEDu) { v->need = 2; v->lo = 0x80u; v->hi = 0x9Fu; return true; }
    if (b < 0xF0u) { v->need = 2; v->lo = 0x80u; v->hi = 0xBFu; return true; }
    if (b == 0xF0u) { v->need = 3; v->lo = 0x90u; v->hi = 0xBFu; return true; }
    if (b < 0xF4u) { v->need = 3; v->lo = 0x80u; v->hi = 0xBFu; return true; }
    if (b == 0xF4u) { v->need = 3; v->lo = 0x80u; v->hi = 0x8Fu; return true; }
    return false; /* F5..FF: nothing above U+10FFFF, and no 5- or 6-byte forms */
}

/* Having taken one continuation byte, the constraint on the next one is always
 * the unrestricted range: the irregular columns are all the SECOND byte. */
static void oe_utf8_took_continuation(oe_utf8 *v)
{
    v->need = (unsigned char) (v->need - 1u);
    v->lo   = 0x80u;
    v->hi   = 0xBFu;
}

void oe_utf8_init(oe_utf8 *v)
{
    v->need = 0;
    v->lo   = 0;
    v->hi   = 0;
}

oe_err oe_utf8_feed(oe_utf8 *v, const char *p, size_t n)
{
    /* SAFETY: classified through unsigned char, never plain char. On a signed-
     * char target `b[i] >= v->lo` on a byte of 0x80 compares -128 against 128
     * and every multi-byte character in the stream would be rejected — or, with
     * the comparison written the other way round, accepted. */
    const unsigned char *b = (const unsigned char *) p;
    size_t i;

    for (i = 0; i < n; i++) {
        if (v->need == 0) {
            if (!oe_utf8_lead(b[i], v)) {
                return OE_EUTF8;
            }
        } else if (b[i] < v->lo || b[i] > v->hi) {
            return OE_EUTF8;
        } else {
            oe_utf8_took_continuation(v);
        }
    }
    return OE_OK;
}

bool oe_utf8_pending(const oe_utf8 *v)
{
    return v->need != 0;
}

bool oe_utf8_valid(const char *p, size_t n)
{
    oe_utf8 v;

    oe_utf8_init(&v);
    return oe_utf8_feed(&v, p, n) == OE_OK && !oe_utf8_pending(&v);
}

size_t oe_utf8_truncate(const char *p, size_t n)
{
    const unsigned char *b = (const unsigned char *) p;
    size_t back;

    /* A character is at most four bytes, so the last lead byte is at most three
     * bytes from the end. Walk back over continuation bytes to find it. */
    for (back = 0; back < OE_UTF8_MAX_BYTES && back < n; back++) {
        size_t        i = n - 1 - back;
        unsigned char c = b[i];
        oe_utf8       v;

        if ((c & 0xC0u) == 0x80u) {
            continue; /* 10xxxxxx: still inside a character */
        }
        oe_utf8_init(&v);
        if (!oe_utf8_lead(c, &v)) {
            return n; /* not UTF-8 at all; see the header — not a validator */
        }
        /* `back` continuation bytes are present after the lead. Keep the whole
         * buffer if the character is complete, drop it entirely if it is not. */
        return ((size_t) v.need <= back) ? n : i;
    }
    return n;
}

size_t oe_utf8_decode(const char *p, size_t n, uint32_t *out_cp)
{
    const unsigned char *b = (const unsigned char *) p;
    oe_utf8              v;
    uint32_t             cp;
    size_t               len;
    size_t               i;

    if (n == 0) {
        return 0;
    }
    oe_utf8_init(&v);
    if (!oe_utf8_lead(b[0], &v)) {
        return 0;
    }
    len = (size_t) v.need + 1;
    if (n < len) {
        return 0; /* a legal prefix is still not a character */
    }
    if (v.need == 0) {
        *out_cp = b[0];
        return 1;
    }
    /* The lead byte's payload bits are whatever is left under its 110/1110/
     * 11110 tag: five, four and three bits, which is exactly 0xFF >> (len+1). */
    cp = (uint32_t) (b[0] & (0xFFu >> (len + 1u)));
    for (i = 1; i < len; i++) {
        if (b[i] < v.lo || b[i] > v.hi) {
            return 0;
        }
        cp = (cp << 6) | (uint32_t) (b[i] & 0x3Fu);
        oe_utf8_took_continuation(&v);
    }
    *out_cp = cp;
    return len;
}

bool oe_utf8_cp_is_scalar(uint32_t cp)
{
    return cp <= OE_UTF8_CP_MAX && !(cp >= 0xD800u && cp <= 0xDFFFu);
}

size_t oe_utf8_len(uint32_t cp)
{
    if (!oe_utf8_cp_is_scalar(cp)) {
        return 0;
    }
    if (cp < 0x80u) {
        return 1;
    }
    if (cp < 0x800u) {
        return 2;
    }
    return cp < 0x10000u ? 3 : 4;
}

size_t oe_utf8_encode(uint32_t cp, char *dst)
{
    unsigned char *d   = (unsigned char *) dst;
    size_t         len = oe_utf8_len(cp);

    /* Nothing is written for a non-scalar. An encoder with a fallback is how a
     * lone surrogate becomes three bytes on a wire that forbids them. */
    switch (len) {
    case 1:
        d[0] = (unsigned char) cp;
        break;
    case 2:
        d[0] = (unsigned char) (0xC0u | (cp >> 6));
        d[1] = (unsigned char) (0x80u | (cp & 0x3Fu));
        break;
    case 3:
        d[0] = (unsigned char) (0xE0u | (cp >> 12));
        d[1] = (unsigned char) (0x80u | ((cp >> 6) & 0x3Fu));
        d[2] = (unsigned char) (0x80u | (cp & 0x3Fu));
        break;
    case 4:
        d[0] = (unsigned char) (0xF0u | (cp >> 18));
        d[1] = (unsigned char) (0x80u | ((cp >> 12) & 0x3Fu));
        d[2] = (unsigned char) (0x80u | ((cp >> 6) & 0x3Fu));
        d[3] = (unsigned char) (0x80u | (cp & 0x3Fu));
        break;
    default:
        break;
    }
    return len;
}

bool oe_utf16_is_high(uint32_t unit)
{
    return unit >= 0xD800u && unit <= 0xDBFFu;
}

bool oe_utf16_is_low(uint32_t unit)
{
    return unit >= 0xDC00u && unit <= 0xDFFFu;
}

bool oe_utf16_pair(uint32_t high, uint32_t low, uint32_t *out_cp)
{
    if (!oe_utf16_is_high(high) || !oe_utf16_is_low(low)) {
        return false;
    }
    /* UTF-16 splits the 20 bits above U+FFFF into ten and ten, biased by
     * 0x10000 so that the pair range and the BMP cannot both mean one value. */
    *out_cp = 0x10000u + ((high - 0xD800u) << 10) + (low - 0xDC00u);
    return true;
}
