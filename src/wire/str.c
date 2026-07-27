/* str.c — the slice operations that are more than one line. Not protocol; see
 * wire/str.h for why this type exists at all.
 *
 * Nothing in this file allocates, and nothing in it can fail for want of
 * memory: a slice is a view, so every operation here produces another view of
 * the same bytes, or a bool, or an integer. The only functions that can say no
 * are the two parsers at the bottom, and they say it about arithmetic. */

#include "wire/str.h"

#include "wire/bytes.h"

#include <string.h>

oe_str oe_str_cstr(const char *z)
{
    return (z == NULL) ? oe_str_empty() : oe_str_of(z, strlen(z));
}

/* --- comparison ---------------------------------------------------------------- */

bool oe_str_eq(oe_str a, oe_str b)
{
    if (a.n != b.n) {
        return false;
    }
    /* Two empty slices are equal, and neither pointer is dereferenced to find
     * that out: memcmp(NULL, NULL, 0) is undefined behaviour, and an empty
     * slice with a NULL pointer is a value this program produces on purpose. */
    if (a.n == 0) {
        return true;
    }
    return memcmp(a.p, b.p, a.n) == 0;
}

bool oe_str_ieq(oe_str a, oe_str b)
{
    size_t i;

    if (a.n != b.n) {
        return false;
    }
    for (i = 0; i < a.n; i++) {
        /* Folding both sides, rather than testing a difference of 0x20, is what
         * keeps '[' distinct from '{' and 0xC4 distinct from 0xE4. See the
         * header for the six punctuation pairs the shortcut gets wrong. */
        if (oe_ascii_lower(a.p[i]) != oe_ascii_lower(b.p[i])) {
            return false;
        }
    }
    return true;
}

bool oe_str_starts_with(oe_str s, oe_str prefix)
{
    if (prefix.n > s.n) {
        return false;
    }
    return oe_str_eq(oe_str_of(s.p, prefix.n), prefix);
}

bool oe_str_has_nul(oe_str s)
{
    size_t at;
    return oe_str_chr(s, '\0', &at);
}

/* --- cutting ---------------------------------------------------------------- */

bool oe_str_chr(oe_str s, char c, size_t *at)
{
    size_t i;

    for (i = 0; i < s.n; i++) {
        if (s.p[i] == c) {
            *at = i;
            return true;
        }
    }
    return false;
}

bool oe_str_split(oe_str s, char sep, oe_str *head, oe_str *tail)
{
    size_t at;

    if (!oe_str_chr(s, sep, &at)) {
        *head = s;
        *tail = oe_str_empty();
        return false;
    }
    /* Both halves are read out of the by-value copy before either output is
     * written, which is what lets a caller pass the same variable as the input
     * and as the tail. */
    *head = oe_str_of(s.p, at);
    *tail = oe_str_of(s.p + at + 1, s.n - at - 1);
    return true;
}

oe_str oe_str_trim_ows(oe_str s)
{
    while (s.n > 0 && (s.p[0] == ' ' || s.p[0] == '\t')) {
        s.p++;
        s.n--;
    }
    while (s.n > 0 && (s.p[s.n - 1] == ' ' || s.p[s.n - 1] == '\t')) {
        s.n--;
    }
    return s;
}

/* --- integers off the wire ------------------------------------------------------ */

bool oe_parse_u64(oe_str s, uint64_t *out)
{
    uint64_t v = 0;
    size_t   i;

    /* An empty field is not a zero. Distinguishing the two is the whole reason
     * atoi is banned: it returns 0 for "", for "abc" and for "0" alike, and a
     * Content-Length that is absent is not a Content-Length of nothing. */
    if (s.n == 0) {
        return false;
    }
    for (i = 0; i < s.n; i++) {
        uint64_t d;
        if (!oe_is_digit(s.p[i])) {
            return false;
        }
        d = (uint64_t) (s.p[i] - '0');
        /* SAFETY: the overflow test divides the ceiling instead of multiplying
         * the accumulator, so the check itself never wraps. `v * 10 + d`
         * evaluated first and compared afterwards is the classic form that
         * lets a nineteen-digit length become a small one. */
        if (v > (UINT64_MAX - d) / 10u) {
            return false;
        }
        v = v * 10u + d;
    }
    *out = v;
    return true;
}

bool oe_parse_size(oe_str s, size_t *out)
{
    uint64_t v;

    if (!oe_parse_u64(s, &v)) {
        return false;
    }
    /* The narrowing lives in wire/bytes.h and happens nowhere else. On a
     * 64-bit target this cannot fail; on a 32-bit one it is the line that
     * stops a four-gigabyte claim from becoming a small buffer. */
    return oe_size_from_u64(v, out);
}
