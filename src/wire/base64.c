/* base64.c — RFC 4648 §4. Not protocol; see wire/base64.h for the two calls
 * this exists to serve.
 *
 * The shape of the algorithm, once, so the code below reads as arithmetic and
 * not as a trick: three bytes are twenty-four bits, and twenty-four bits are
 * four six-bit numbers, each of which names a character. A group of fewer than
 * three bytes is padded with zero bits up to the next six-bit boundary and the
 * missing characters are written as '='. That is the entire specification. */

#include "wire/base64.h"

#include "wire/bytes.h"

#include <stdint.h>

/* RFC 4648 Table 1. Written once and read in both directions: the decoder
 * searches this same string rather than carrying a 256-entry reverse table, so
 * there is no second copy of the alphabet to get out of step with this one.
 * The search costs at most 64 comparisons per character, on 24 characters, once
 * per connection — a cost that is not worth a table nobody can proofread. */
static const char oe_b64_alphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

/* The six-bit value a character stands for, or -1 if it stands for nothing.
 * '=' is not in the alphabet and so is rejected here; padding is recognised by
 * position, in the decoder, and nowhere else. */
static int b64_value(char ch)
{
    int i;

    for (i = 0; i < 64; i++) {
        if (oe_b64_alphabet[i] == ch) {
            return i;
        }
    }
    return -1;
}

bool oe_base64_encode(const void *src, size_t n, char *out, size_t cap, size_t *out_n)
{
    const unsigned char *p = (const unsigned char *) src;
    size_t groups = n / 3;
    size_t rest = n % 3;
    size_t need;
    size_t i;
    size_t j = 0;

    /* The output length, computed the way every length in this program is
     * computed: through the checked helpers, so a caller who hands us an
     * enormous n gets a refusal and not a wrapped multiplication.
     * SAFETY: the arithmetic happens before the first byte is written, so a
     * failure here leaves the destination untouched. */
    if (rest > 0 && !oe_add_size(groups, 1, &groups)) {
        return false;
    }
    if (!oe_mul_size(groups, 4, &need) || need > cap) {
        return false;
    }

    for (i = 0; i + 3 <= n; i += 3) {
        uint32_t v = ((uint32_t) p[i] << 16) | ((uint32_t) p[i + 1] << 8)
                   | (uint32_t) p[i + 2];
        out[j++] = oe_b64_alphabet[(v >> 18) & 63u];
        out[j++] = oe_b64_alphabet[(v >> 12) & 63u];
        out[j++] = oe_b64_alphabet[(v >> 6) & 63u];
        out[j++] = oe_b64_alphabet[v & 63u];
    }

    /* One or two bytes left over. They are placed at the TOP of the same
     * twenty-four-bit window, so the low bits are the zeros RFC 4648 §4 says to
     * pad with, and the characters they would have named become '='. */
    if (rest > 0) {
        uint32_t v = (uint32_t) p[i] << 16;
        if (rest == 2) {
            v |= (uint32_t) p[i + 1] << 8;
        }
        out[j++] = oe_b64_alphabet[(v >> 18) & 63u];
        out[j++] = oe_b64_alphabet[(v >> 12) & 63u];
        out[j++] = (rest == 2) ? oe_b64_alphabet[(v >> 6) & 63u] : '=';
        out[j++] = '=';
    }

    *out_n = j;
    return true;
}

/* The one decoder. `canonical` is the only difference between the two public
 * entry points, and it governs exactly the two lines marked below. */
static bool b64_decode(const char *src, size_t n, unsigned char *out, size_t cap,
                       size_t *out_n, bool canonical)
{
    size_t pad = 0;
    size_t need;
    size_t i;
    size_t g;
    size_t j = 0;

    /* Every question is answered in this first half, which writes nothing, so
     * that the second half can write without a single error branch. That order
     * is what makes "on failure it has written nothing" true rather than
     * approximately true. */

    /* Padded base64 has no other length. Rejecting on this one line is what
     * lets everything below assume complete four-character groups. */
    if (n % 4 != 0) {
        return false;
    }

    /* Padding is a property of the final group and is counted first, because it
     * decides both the output length and which characters are permitted to be
     * '='. Elsewhere '=' needs no special case: it is not in the alphabet, so
     * the scan below rejects it like any other stray byte. */
    if (n >= 4 && src[n - 1] == '=') {
        pad = (src[n - 2] == '=') ? 2 : 1;
    }

    for (i = 0; i + pad < n; i++) {
        if (b64_value(src[i]) < 0) {
            return false;
        }
    }

    /* The canonical-form rule, in its most direct form: a group padded with one
     * '=' carries two bits that belong to a byte nobody sent, and a group
     * padded with two carries four. A conforming encoder writes them as zero;
     * anything else is a spelling of nothing. */
    if (canonical && pad == 1 && (b64_value(src[n - 2]) & 0x03) != 0) {
        return false;
    }
    if (canonical && pad == 2 && (b64_value(src[n - 3]) & 0x0f) != 0) {
        return false;
    }

    if (!oe_mul_size(n / 4, 3, &need)) {
        return false;
    }
    need -= pad;
    if (need > cap) {
        return false;
    }

    /* Nothing below can fail. */
    for (g = 0; g < n; g += 4) {
        bool last = (g + 4 == n);
        uint32_t v = 0;
        size_t k;

        for (k = 0; k < 4; k++) {
            /* A padding character contributes six zero bits to the window; the
             * byte they would have completed is simply not emitted. */
            uint32_t d = (last && k >= 4 - pad) ? 0u : (uint32_t) b64_value(src[g + k]);
            v = (v << 6) | d;
        }

        out[j++] = (unsigned char) ((v >> 16) & 0xffu);
        if (!last || pad < 2) {
            out[j++] = (unsigned char) ((v >> 8) & 0xffu);
        }
        if (!last || pad < 1) {
            out[j++] = (unsigned char) (v & 0xffu);
        }
    }

    *out_n = j;
    return true;
}

bool oe_base64_decode(const char *src, size_t n, unsigned char *out, size_t cap,
                      size_t *out_n)
{
    return b64_decode(src, n, out, cap, out_n, true);
}

bool oe_base64_decode_lax(const char *src, size_t n, unsigned char *out, size_t cap,
                          size_t *out_n)
{
    return b64_decode(src, n, out, cap, out_n, false);
}
