/* t_str.c — the slice type, the ASCII fold that replaces <ctype.h>, and the two
 * integer parsers that stand between a peer's declared length and our
 * arithmetic.
 *
 * Two groups of cases here are worth more than the rest put together, and both
 * exist because the obvious implementation passes the obvious test:
 *
 *   - the case-insensitive comparison is checked against the six pairs of
 *     ASCII PUNCTUATION that are 0x20 apart, because `c | 0x20` folds those too
 *     and every string of letters in the world fails to notice;
 *   - the parsers are checked at SIZE_MAX and at UINT64_MAX exactly, and one
 *     digit past each, because a length check is only as good as the arithmetic
 *     underneath it. */

#include "t.h"

#include "wire/buf.h"
#include "wire/bytes.h"
#include "wire/str.h"

#include <stdint.h>

/* --- 1. slices carry their length, so bytes are just bytes ------------------- */

static void a_slice_is_a_pointer_and_a_length(void)
{
    oe_str a = OE_STR("hello");
    oe_str b = oe_str_of("hello, world", 5);
    oe_str z = oe_str_cstr("hello");

    T_EQ_INT(a.n, 5);
    T_TRUE(oe_str_eq(a, b));
    T_TRUE(oe_str_eq(a, z));

    /* The literal's length came from sizeof at compile time, so an empty
     * literal is length 0 and not length 1. */
    T_EQ_INT(OE_STR("").n, 0);
    T_TRUE(oe_str_is_empty(oe_str_empty()));
    T_TRUE(oe_str_empty().p == NULL);

    /* A NULL C string is an empty slice rather than a fault: this constructor
     * is the boundary where optional strings out of a caller's struct arrive. */
    T_TRUE(oe_str_is_empty(oe_str_cstr(NULL)));
}

static void an_interior_nul_is_just_another_byte(void)
{
    /* The bug this type deletes: a validator that sees the whole value and a
     * consumer that stops at the NUL. Both slices below are three bytes long
     * and they are not equal; strcmp would call both of them "a". */
    oe_str safe   = oe_str_of("a\0b", 3);
    oe_str nasty  = oe_str_of("a\0c", 3);
    oe_str prefix = oe_str_of("a", 1);

    T_EQ_INT(safe.n, 3);
    T_TRUE(!oe_str_eq(safe, nasty));
    T_TRUE(!oe_str_eq(safe, prefix));
    T_TRUE(oe_str_starts_with(safe, prefix));

    T_TRUE(oe_str_has_nul(safe));
    T_TRUE(!oe_str_has_nul(OE_STR("plain")));
    T_TRUE(!oe_str_has_nul(oe_str_empty()));
}

static void empty_slices_compare_without_being_dereferenced(void)
{
    /* memcmp(NULL, NULL, 0) is undefined behaviour, and the second pass runs
     * this file under UBSan. Two empty slices are equal, and no pointer is
     * read to decide it. */
    T_TRUE(oe_str_eq(oe_str_empty(), oe_str_empty()));
    T_TRUE(oe_str_eq(oe_str_empty(), OE_STR("")));
    T_TRUE(oe_str_starts_with(OE_STR("abc"), oe_str_empty()));
    T_TRUE(!oe_str_starts_with(oe_str_empty(), OE_STR("a")));
    T_TRUE(!oe_str_eq(oe_str_empty(), OE_STR("a")));
}

/* --- 2. the ASCII fold, at the edges that make <ctype.h> undefined ----------- */

static void case_folding_covers_letters_and_stops_there(void)
{
    T_TRUE(oe_str_ieq(OE_STR("Content-Length"), OE_STR("content-length")));
    T_TRUE(oe_str_ieq(OE_STR("WEBSOCKET"), OE_STR("websocket")));
    T_TRUE(oe_str_ieq(OE_STR(""), OE_STR("")));
    T_TRUE(!oe_str_ieq(OE_STR("abc"), OE_STR("abcd")));

    /* Case-sensitivity is still the default everywhere else. */
    T_TRUE(!oe_str_eq(OE_STR("K"), OE_STR("k")));

    /* Digits and punctuation are not letters and do not fold. */
    T_TRUE(oe_str_ieq(OE_STR("1.0"), OE_STR("1.0")));
    T_TRUE(!oe_str_ieq(OE_STR("1"), OE_STR("2")));
}

static void the_0x20_shortcut_is_wrong_for_six_punctuation_pairs(void)
{
    /* Each pair below differs by exactly 0x20 and neither member is a letter.
     * An implementation that folds with `c | 0x20` — the most common one there
     * is — reports every one of these as equal, which in a header parser makes
     * "Sec-WebSocket-Key" and "Sec-WebSocket-Key\x7b" the same field name. */
    T_TRUE(!oe_str_ieq(OE_STR("@"), OE_STR("`")));  /* 0x40 / 0x60 */
    T_TRUE(!oe_str_ieq(OE_STR("["), OE_STR("{")));  /* 0x5b / 0x7b */
    T_TRUE(!oe_str_ieq(OE_STR("\\"), OE_STR("|"))); /* 0x5c / 0x7c */
    T_TRUE(!oe_str_ieq(OE_STR("]"), OE_STR("}")));  /* 0x5d / 0x7d */
    T_TRUE(!oe_str_ieq(OE_STR("^"), OE_STR("~")));  /* 0x5e / 0x7e */
    T_TRUE(!oe_str_ieq(OE_STR("_"), OE_STR("\x7f"))); /* 0x5f / 0x7f */

    /* And the pair that must still fold, so the test above is not passing by
     * doing nothing at all. */
    T_TRUE(oe_str_ieq(OE_STR("Z"), OE_STR("z"))); /* 0x5a / 0x7a */
}

static void bytes_above_0x7f_fold_to_themselves(void)
{
    /* These are the arguments <ctype.h> does not define: passed to tolower()
     * through a signed char they are negative, and passed through a locale that
     * has an opinion about Latin-1 they change identity. Here they are bytes.
     *
     * U+00E4 and U+00C4 in UTF-8. A fold that reached past ASCII would call
     * these equal, and a header name would stop being a byte string. */
    T_TRUE(!oe_str_ieq(oe_str_of("\xc3\xa4", 2), oe_str_of("\xc3\x84", 2)));

    /* The same 0x20 trap, in the high half. */
    T_TRUE(!oe_str_ieq(oe_str_of("\xc0", 1), oe_str_of("\xe0", 1)));
    T_TRUE(!oe_str_ieq(oe_str_of("\x80", 1), oe_str_of("\xa0", 1)));

    /* Identical high bytes are still equal, signed char or not. */
    T_TRUE(oe_str_ieq(oe_str_of("\xff", 1), oe_str_of("\xff", 1)));
    T_TRUE(oe_str_ieq(oe_str_of("\x80\xfe", 2), oe_str_of("\x80\xfe", 2)));
}

static void the_classifiers_are_total_over_all_256_bytes(void)
{
    int  i;
    int  digits = 0;
    int  spaces = 0;
    int  moved  = 0;

    for (i = 0; i < 256; i++) {
        char c = (char) i;
        if (oe_is_digit(c)) {
            digits++;
        }
        if (oe_is_ascii_space(c)) {
            spaces++;
        }
        if (oe_ascii_lower(c) != c || oe_ascii_upper(c) != c) {
            moved++;
        }
    }
    T_EQ_INT(digits, 10);              /* '0'..'9' and nothing else */
    T_EQ_INT(spaces, 6);               /* SP HT LF VT FF CR         */
    T_EQ_INT(moved, 26 + 26);          /* only the letters move     */

    T_EQ_INT(oe_ascii_lower('A'), 'a');
    T_EQ_INT(oe_ascii_upper('z'), 'Z');
    T_EQ_INT(oe_ascii_lower('_'), '_');
    /* 0xC4 stays 0xC4: no locale is consulted, so none can change this. */
    T_EQ_INT((unsigned char) oe_ascii_lower((char) 0xc4), 0xc4);
}

/* --- 3. cutting ------------------------------------------------------------- */

static void chr_finds_the_first_occurrence_or_says_no(void)
{
    oe_str s  = OE_STR("a:b:c");
    size_t at = 999;

    T_TRUE(oe_str_chr(s, ':', &at));
    T_EQ_INT(at, 1);

    at = 999;
    T_TRUE(!oe_str_chr(s, '=', &at));
    T_EQ_INT(at, 999); /* untouched on failure */

    /* An empty slice has no bytes and is not a fault. */
    T_TRUE(!oe_str_chr(oe_str_empty(), 'x', &at));

    /* A NUL is an ordinary byte to search for, which is how the interior-NUL
     * check is built out of this one function. */
    T_TRUE(oe_str_chr(oe_str_of("ab\0c", 4), '\0', &at));
    T_EQ_INT(at, 2);
}

static void split_drains_a_list_including_its_empty_fields(void)
{
    oe_str rest = OE_STR("a,,bc,");
    oe_str item = oe_str_empty();
    int    n    = 0;

    /* The aliasing case the header promises: `rest` is both the input and the
     * tail. It works because the split is computed from a by-value copy. */
    T_TRUE(oe_str_split(rest, ',', &item, &rest));
    T_TRUE(oe_str_eq(item, OE_STR("a")));
    n++;
    T_TRUE(oe_str_split(rest, ',', &item, &rest));
    T_TRUE(oe_str_is_empty(item)); /* the empty field between the commas */
    n++;
    T_TRUE(oe_str_split(rest, ',', &item, &rest));
    T_TRUE(oe_str_eq(item, OE_STR("bc")));
    n++;
    T_EQ_INT(n, 3);
    T_TRUE(oe_str_is_empty(rest));

    /* No separator: the whole slice is the head, the tail is empty, and the
     * return value is what tells the two situations apart. */
    T_TRUE(!oe_str_split(OE_STR("nosep"), ',', &item, &rest));
    T_TRUE(oe_str_eq(item, OE_STR("nosep")));
    T_TRUE(oe_str_is_empty(rest));

    /* A leading separator yields an empty head, not a skipped one. */
    T_TRUE(oe_str_split(OE_STR(":x"), ':', &item, &rest));
    T_TRUE(oe_str_is_empty(item));
    T_TRUE(oe_str_eq(rest, OE_STR("x")));
}

static void trim_removes_http_optional_whitespace_only(void)
{
    T_TRUE(oe_str_eq(oe_str_trim_ows(OE_STR("  \t value \t ")), OE_STR("value")));
    T_TRUE(oe_str_eq(oe_str_trim_ows(OE_STR("value")), OE_STR("value")));
    T_TRUE(oe_str_is_empty(oe_str_trim_ows(OE_STR("   "))));
    T_TRUE(oe_str_is_empty(oe_str_trim_ows(oe_str_empty())));

    /* CR and LF are NOT optional whitespace: a header value that still carries
     * one has a framing problem, and silently trimming it would hide the
     * request-smuggling case that HTTP parser has to reject. */
    T_TRUE(oe_str_eq(oe_str_trim_ows(OE_STR(" a\r")), OE_STR("a\r")));
}

/* --- 4. the parsers, at the boundary ------------------------------------------ */

static void well_formed_decimal_parses(void)
{
    uint64_t v = 999;

    T_TRUE(oe_parse_u64(OE_STR("0"), &v));
    T_TRUE(v == 0);
    T_TRUE(oe_parse_u64(OE_STR("42"), &v));
    T_TRUE(v == 42);

    /* 1*DIGIT permits leading zeros, so a Content-Length of "007" is seven. */
    T_TRUE(oe_parse_u64(OE_STR("007"), &v));
    T_TRUE(v == 7);
    T_TRUE(oe_parse_u64(OE_STR("00000000000000000000000009"), &v));
    T_TRUE(v == 9);

    /* Exactly UINT64_MAX, the largest length a 64-bit field can declare. */
    T_TRUE(oe_parse_u64(OE_STR("18446744073709551615"), &v));
    T_TRUE(v == UINT64_MAX);
}

static void anything_that_is_not_digits_is_refused(void)
{
    uint64_t v = 999;

    /* atoi answers 0 to every one of these, which is why it is banned: an
     * absent length and a length of zero are different facts. */
    T_TRUE(!oe_parse_u64(oe_str_empty(), &v));
    T_TRUE(!oe_parse_u64(OE_STR(""), &v));
    T_TRUE(!oe_parse_u64(OE_STR("abc"), &v));
    T_TRUE(!oe_parse_u64(OE_STR("-1"), &v));
    T_TRUE(!oe_parse_u64(OE_STR("+1"), &v));
    T_TRUE(!oe_parse_u64(OE_STR(" 1"), &v));
    T_TRUE(!oe_parse_u64(OE_STR("1 "), &v));
    T_TRUE(!oe_parse_u64(OE_STR("1\r"), &v));
    T_TRUE(!oe_parse_u64(OE_STR("12a"), &v));
    T_TRUE(!oe_parse_u64(OE_STR("0x10"), &v));
    T_TRUE(!oe_parse_u64(OE_STR("1.0"), &v));
    T_TRUE(!oe_parse_u64(oe_str_of("1\0", 2), &v));
    /* A digit in another script is not an ASCII digit. */
    T_TRUE(!oe_parse_u64(oe_str_of("\xd9\xa1", 2), &v));

    /* Not one of the failures above touched the destination. */
    T_TRUE(v == 999);
}

static void overflow_is_detected_before_it_happens(void)
{
    uint64_t v = 999;

    /* One past UINT64_MAX. The wrapping implementation reports 0 here — a
     * declared body length of eighteen quintillion bytes accepted as an empty
     * body, with the rest of the request read as the next request. */
    T_TRUE(!oe_parse_u64(OE_STR("18446744073709551616"), &v));
    T_TRUE(!oe_parse_u64(OE_STR("18446744073709551620"), &v));
    T_TRUE(!oe_parse_u64(OE_STR("19446744073709551615"), &v));
    T_TRUE(!oe_parse_u64(OE_STR("99999999999999999999"), &v));
    T_TRUE(!oe_parse_u64(OE_STR("1844674407370955161500000000000000"), &v));
    T_TRUE(v == 999);

    /* Twenty digits, one significant. UINT64_MAX begins with 18, so exactly one
     * of these ten fits and the other eight must be refused — which is a
     * sharper test than it looks, and is the reason the check in str.c divides
     * the ceiling instead of multiplying and inspecting the result.
     *
     * The `if (v * 10 + d < v) return false;` form — the most popular overflow
     * check there is — passes every case above and fails two of these. A
     * product that wraps does not always land below the accumulator: at
     * 3 x 10^19 it wraps to 1.15 x 10^19, which is larger than the 3 x 10^18 it
     * came from, so the comparison sees nothing wrong and the caller receives a
     * length the peer never wrote. */
    T_TRUE(oe_parse_u64(OE_STR("10000000000000000000"), &v));
    T_TRUE(v == UINT64_C(10000000000000000000));
    T_TRUE(!oe_parse_u64(OE_STR("20000000000000000000"), &v));
    T_TRUE(!oe_parse_u64(OE_STR("30000000000000000000"), &v)); /* wraps upward */
    T_TRUE(!oe_parse_u64(OE_STR("40000000000000000000"), &v));
    T_TRUE(!oe_parse_u64(OE_STR("50000000000000000000"), &v)); /* wraps upward */
    T_TRUE(!oe_parse_u64(OE_STR("60000000000000000000"), &v));
    T_TRUE(!oe_parse_u64(OE_STR("70000000000000000000"), &v));
    T_TRUE(!oe_parse_u64(OE_STR("80000000000000000000"), &v));
    T_TRUE(!oe_parse_u64(OE_STR("90000000000000000000"), &v));
    T_TRUE(v == UINT64_C(10000000000000000000)); /* untouched by the eight */

    /* And the value one below the ceiling still parses, so the check is not
     * simply refusing everything long. */
    T_TRUE(oe_parse_u64(OE_STR("18446744073709551614"), &v));
    T_TRUE(v == UINT64_MAX - 1);
}

static void narrowing_to_size_t_is_checked_at_SIZE_MAX(void)
{
    oe_arena *a = oe_arena_new(0, (size_t) 64 * 1024);
    oe_buf    text;
    size_t    n = 12345;
    uint64_t  u = 0;

    /* Render SIZE_MAX with the buffer's own integer formatter and read it back
     * with the parser: the two halves of this task checked against each other
     * at the only value where either can go wrong, on a target of any width. */
    oe_buf_init(&text, a);
    oe_buf_put_u64(&text, (uint64_t) SIZE_MAX);
    T_TRUE(oe_buf_ok(&text));

    T_TRUE(oe_parse_size(oe_buf_str(&text), &n));
    T_TRUE(n == SIZE_MAX);
    T_TRUE(oe_parse_u64(oe_buf_str(&text), &u));
    T_TRUE(u == (uint64_t) SIZE_MAX);

    /* Ten times SIZE_MAX, spelled by appending a zero. On a 64-bit target the
     * parser refuses it; on a 32-bit one the parser accepts it and the
     * narrowing refuses it. Either way the answer is no, which is the property
     * that has to hold on a machine nobody here has ever seen. */
    n = 12345;
    oe_buf_put_char(&text, '0');
    T_TRUE(!oe_parse_size(oe_buf_str(&text), &n));
    T_TRUE(n == 12345);

    /* The narrowing on its own, since it is the one audited width change in the
     * program and this is the file that owns its test. */
    n = 12345;
    T_TRUE(oe_size_from_u64(0, &n));
    T_TRUE(n == 0);
    T_TRUE(oe_size_from_u64((uint64_t) SIZE_MAX, &n));
    T_TRUE(n == SIZE_MAX);
#if SIZE_MAX < UINT64_MAX
    n = 12345;
    T_TRUE(!oe_size_from_u64((uint64_t) SIZE_MAX + 1, &n));
    T_TRUE(!oe_size_from_u64(UINT64_MAX, &n));
    T_TRUE(n == 12345);
#endif

    oe_arena_free(a);
}

static void a_length_claim_meets_its_cap(void)
{
    /* The shape of every length check in the program, written out once here
     * against the two functions that produce the number: parse the text, then
     * compare it against the cap by subtraction. Neither step can wrap, so the
     * comparison means what it says. */
    uint64_t claimed_len = 0;

    T_TRUE(oe_parse_u64(OE_STR("1048577"), &claimed_len));
    T_TRUE(!oe_room_ok(0, claimed_len, (size_t) 1048576));

    T_TRUE(oe_parse_u64(OE_STR("1048576"), &claimed_len));
    T_TRUE(oe_room_ok(0, claimed_len, (size_t) 1048576));
    T_TRUE(!oe_room_ok(1, claimed_len, (size_t) 1048576));
}

int main(void)
{
    T_RUN(a_slice_is_a_pointer_and_a_length);
    T_RUN(an_interior_nul_is_just_another_byte);
    T_RUN(empty_slices_compare_without_being_dereferenced);
    T_RUN(case_folding_covers_letters_and_stops_there);
    T_RUN(the_0x20_shortcut_is_wrong_for_six_punctuation_pairs);
    T_RUN(bytes_above_0x7f_fold_to_themselves);
    T_RUN(the_classifiers_are_total_over_all_256_bytes);
    T_RUN(chr_finds_the_first_occurrence_or_says_no);
    T_RUN(split_drains_a_list_including_its_empty_fields);
    T_RUN(trim_removes_http_optional_whitespace_only);
    T_RUN(well_formed_decimal_parses);
    T_RUN(anything_that_is_not_digits_is_refused);
    T_RUN(overflow_is_detected_before_it_happens);
    T_RUN(narrowing_to_size_t_is_checked_at_SIZE_MAX);
    T_RUN(a_length_claim_meets_its_cap);
    return T_SUMMARY("t_str");
}
