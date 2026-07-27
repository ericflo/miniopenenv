/* t_json_parse.c — what the parser must accept, what it must refuse, and the
 * exact words it must refuse in.
 *
 * The refusal table below is not written from memory. Every expected string was
 * produced by running the case through CPython 3.13.7 — the interpreter the
 * captured corpus was taken from — and pasting the result, because "compatible
 * with CPython's diagnostics" is a claim about bytes and the only honest way to
 * pin it is with bytes. Several of these messages and offsets are newer than the
 * ones an older CPython emits for the same input, which is why the version is
 * pinned in this comment rather than assumed.
 *
 * Beyond the table there are five properties a corpus cannot state:
 *   - 3 is not 3.0, and no amount of arithmetic may confuse them;
 *   - the LEFTMOST thing wrong is the thing reported, even when a later error
 *     is the easier one to notice;
 *   - an unescaped string is a POINTER INTO the document, and an escaped one is
 *     not, and there is an assertion for each;
 *   - the answer must not depend on LC_NUMERIC, which is checked by re-running
 *     every number under a comma-decimal locale when the machine has one;
 *   - a megabyte of '[' must produce an error and not a signal. */

#include "t.h"
#include "openenv/openenv.h"
#include "wire/buf.h"
#include "wire/json.h"
#include "wire/json_write.h"

#include <locale.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

/* SAFETY (portability): NEVER put a bare decimal literal on the right of `==`
 * against a computed double. C99 6.3.1.8 and 5.2.4.2.2p9 let a floating CONSTANT
 * be evaluated at long double range and precision wherever FLT_EVAL_METHOD is 2
 * — i386 x87, which `-std=c99` selects by implying -fexcess-precision=standard —
 * so `d == 3.7` is FALSE for the double that IS 3.7: the literal on the right
 * became the long double nearest 3.7 while the parser correctly produced the
 * double nearest 3.7. Nine assertions in this file used to fail that way on
 * i386, and every one of them blamed a converter that was right.
 *
 * Comparing the BITS fixes it, and also distinguishes -0.0 from 0.0, which `==`
 * cannot do at all. */
static bool same_double(double a, double b)
{
    return memcmp(&a, &b, sizeof a) == 0;
}

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
#define LIT(s)   (s), (sizeof(s) - 1)

/* One arena per case, freed at the end of it. No case can therefore be reading
 * a tree another case built, and the sanitizer pass sees a genuine lifetime
 * rather than one long-lived block that hides every mistake. */
static oe_arena *arena_new(void)
{
    oe_arena *a = oe_arena_new(0, (size_t) 8 * 1024 * 1024);

    T_TRUE(a != NULL);
    return a;
}

/* Parse and require success. Returns NULL (having already failed a check) if the
 * parser said no, so every caller can go straight on to reading the tree. */
static const oe_json *ok_parse(oe_arena *a, const char *doc, size_t n)
{
    oe_json_diag d;
    oe_json     *v  = NULL;
    oe_err       st = oe_json_parse_diag(a, doc, n, &v, &d);

    if (st != OE_OK) {
        oe_t_fail_head(__FILE__, __LINE__, "expected a parse");
        printf("      input : ");
        (void) oe_t_esc(doc, n, 1);
        printf("\n      got   : %s / %s\n", oe_err_name(st), d.text);
        return NULL;
    }
    oe_t_checks++;
    return v;
}

/* =============================================================================
 * 1. The grammar, accepted
 * ========================================================================== */

static void accepts_the_seven_kinds(void)
{
    oe_arena      *a = arena_new();
    const oe_json *v;
    oe_str         s;

    T_EQ_INT(oe_json_kind_of(ok_parse(a, LIT("null"))), OE_NULL);
    T_EQ_INT(oe_json_kind_of(ok_parse(a, LIT("true"))), OE_BOOL);
    T_EQ_INT(oe_json_kind_of(ok_parse(a, LIT("false"))), OE_BOOL);
    T_EQ_INT(oe_json_kind_of(ok_parse(a, LIT("7"))), OE_INT);
    T_EQ_INT(oe_json_kind_of(ok_parse(a, LIT("7.0"))), OE_REAL);
    T_EQ_INT(oe_json_kind_of(ok_parse(a, LIT("\"x\""))), OE_STR);
    T_EQ_INT(oe_json_kind_of(ok_parse(a, LIT("[]"))), OE_ARR);
    T_EQ_INT(oe_json_kind_of(ok_parse(a, LIT("{}"))), OE_OBJ);

    T_TRUE(oe_json_bool(ok_parse(a, LIT("true")), false) == true);
    T_TRUE(oe_json_bool(ok_parse(a, LIT("false")), true) == false);

    v = ok_parse(a, LIT("\"hello\""));
    T_TRUE(oe_json_str(v, &s));
    T_EQ_MEM(s.p, s.n, "hello", (size_t) 5);

    /* The four whitespace bytes, and only those four, may surround anything. */
    T_TRUE(oe_json_is_arr(ok_parse(a, LIT(" \t\r\n[ \t\r\n1 \t\r\n] \t\r\n"))));

    oe_arena_free(a);
}

static void accepts_nesting_and_keeps_order(void)
{
    oe_arena          *a = arena_new();
    static const char  doc[]
        = "{\"b\":1,\"a\":[10,20,{\"deep\":null}],\"c\":{}}";
    const oe_json     *v = ok_parse(a, doc, sizeof doc - 1);
    const oe_json     *arr;
    oe_str             k;

    T_EQ_INT(oe_json_len(v), 3);

    /* Insertion order, not sorted order: key order is visible on a wire, so the
     * tree is not allowed to tidy it up. */
    T_TRUE(oe_json_key_at(v, 0, &k) && oe_str_eq(k, OE_STR("b")));
    T_TRUE(oe_json_key_at(v, 1, &k) && oe_str_eq(k, OE_STR("a")));
    T_TRUE(oe_json_key_at(v, 2, &k) && oe_str_eq(k, OE_STR("c")));
    T_TRUE(!oe_json_key_at(v, 3, &k));

    arr = oe_json_get(v, OE_STR("a"));
    T_TRUE(oe_json_is_arr(arr));
    T_EQ_INT(oe_json_len(arr), 3);
    T_EQ_INT(oe_json_int(oe_json_at(arr, 0), -1), 10);
    T_EQ_INT(oe_json_int(oe_json_at(arr, 1), -1), 20);
    T_TRUE(oe_json_is_null(oe_json_get(oe_json_at(arr, 2), OE_STR("deep"))));
    T_TRUE(oe_json_at(arr, 3) == NULL);

    T_TRUE(oe_json_is_obj(oe_json_get(v, OE_STR("c"))));
    T_EQ_INT(oe_json_len(oe_json_get(v, OE_STR("c"))), 0);

    /* Absent, wrong tag and NULL all answer the same way, on purpose: reading a
     * message must not need an error path. */
    T_TRUE(oe_json_get(v, OE_STR("nope")) == NULL);
    T_TRUE(oe_json_get(arr, OE_STR("a")) == NULL);
    T_TRUE(oe_json_get(NULL, OE_STR("a")) == NULL);
    T_EQ_INT(oe_json_int(NULL, 42), 42);
    T_EQ_INT(oe_json_len(NULL), 0);
    T_EQ_INT(oe_json_kind_of(NULL), OE_NULL);

    oe_arena_free(a);
}

/* A duplicate key is legal JSON and nothing says which wins. CPython builds a
 * dict, so the last one does; both members stay in the tree so that reading and
 * writing the document back changes nothing. */
static void duplicate_keys_resolve_the_way_a_dict_does(void)
{
    oe_arena         *a = arena_new();
    static const char doc[] = "{\"k\":1,\"k\":2,\"k\":3}";
    const oe_json    *v     = ok_parse(a, doc, sizeof doc - 1);

    T_EQ_INT(oe_json_len(v), 3);
    T_EQ_INT(oe_json_int(oe_json_get(v, OE_STR("k")), -1), 3);
    T_EQ_INT(oe_json_int(oe_json_at(v, 0), -1), 1);
    T_EQ_INT(oe_json_int(oe_json_at(v, 2), -1), 3);

    oe_arena_free(a);
}

/* =============================================================================
 * 2. THE POINT OF THE FILE: 3 is not 3.0
 * ========================================================================== */

static void integers_and_reals_stay_apart(void)
{
    oe_arena *a = arena_new();

    /* No fraction and no exponent: an integer, whatever its magnitude. */
    T_TRUE(oe_json_is_int(ok_parse(a, LIT("3"))));
    T_TRUE(oe_json_is_int(ok_parse(a, LIT("0"))));
    T_TRUE(oe_json_is_int(ok_parse(a, LIT("-0"))));
    T_TRUE(oe_json_is_int(ok_parse(a, LIT("-17"))));
    T_TRUE(oe_json_is_int(ok_parse(a, LIT("9223372036854775807"))));
    T_TRUE(oe_json_is_int(ok_parse(a, LIT("-9223372036854775808"))));

    /* A fraction or an exponent: a real, even when the value is whole. This is
     * the row that a double-only parser gets wrong in both directions. */
    T_TRUE(oe_json_is_real(ok_parse(a, LIT("3.0"))));
    T_TRUE(oe_json_is_real(ok_parse(a, LIT("3.00000"))));
    T_TRUE(oe_json_is_real(ok_parse(a, LIT("1e2"))));
    T_TRUE(oe_json_is_real(ok_parse(a, LIT("1E2"))));
    T_TRUE(oe_json_is_real(ok_parse(a, LIT("1e+2"))));
    T_TRUE(oe_json_is_real(ok_parse(a, LIT("-0.0"))));

    /* Both are numbers, and neither is the other. */
    T_TRUE(oe_json_is_num(ok_parse(a, LIT("3"))));
    T_TRUE(oe_json_is_num(ok_parse(a, LIT("3.0"))));
    T_TRUE(!oe_json_is_real(ok_parse(a, LIT("3"))));
    T_TRUE(!oe_json_is_int(ok_parse(a, LIT("3.0"))));

    /* The accessors keep the distinction rather than papering over it: an
     * integer widens to a real exactly, and a real never truncates to an
     * integer behind the reader's back. */
    T_EQ_INT(oe_json_int(ok_parse(a, LIT("3")), -1), 3);
    T_TRUE(same_double(oe_json_real(ok_parse(a, LIT("3")), -1.0), 3.0));
    T_EQ_INT(oe_json_int(ok_parse(a, LIT("3.0")), -1), -1);
    T_EQ_INT(oe_json_int(ok_parse(a, LIT("3.7")), -1), -1);
    T_TRUE(same_double(oe_json_real(ok_parse(a, LIT("3.7")), -1.0), 3.7));

    /* The int64 boundary, both ends, exact. */
    T_TRUE(oe_json_int(ok_parse(a, LIT("9223372036854775807")), 0)
           == INT64_MAX);
    T_TRUE(oe_json_int(ok_parse(a, LIT("-9223372036854775808")), 0)
           == INT64_MIN);

    /* One past it there is no int64 to be had, so the value becomes a real
     * rather than a wrapped negative number. Documented in json_parse.c. */
    T_TRUE(oe_json_is_real(ok_parse(a, LIT("9223372036854775808"))));
    T_TRUE(same_double(oe_json_real(ok_parse(a, LIT("9223372036854775808")), 0.0),
                       9223372036854775808.0));

    oe_arena_free(a);
}

/* Every assertion here is a number whose double is exactly determined, so an
 * exact comparison is the right comparison: a rounding difference IS the bug
 * being looked for. Re-run verbatim under a comma-decimal locale below. */
static void number_values(void)
{
    oe_arena *a = arena_new();

    T_TRUE(same_double(oe_json_real(ok_parse(a, LIT("1.5")), 0.0), 1.5));
    T_TRUE(same_double(oe_json_real(ok_parse(a, LIT("-1.5")), 0.0), -1.5));
    T_TRUE(same_double(oe_json_real(ok_parse(a, LIT("0.5")), 0.0), 0.5));
    T_TRUE(same_double(oe_json_real(ok_parse(a, LIT("0.00125")), 0.0), 0.00125));
    T_TRUE(same_double(oe_json_real(ok_parse(a, LIT("1e2")), 0.0), 100.0));
    T_TRUE(same_double(oe_json_real(ok_parse(a, LIT("1e-2")), 0.0), 0.01));
    T_TRUE(same_double(oe_json_real(ok_parse(a, LIT("2.5e-3")), 0.0), 0.0025));
    T_TRUE(same_double(oe_json_real(ok_parse(a, LIT("1.7976931348623157e308")), 0.0),
                       1.7976931348623157e308));
    T_TRUE(same_double(oe_json_real(ok_parse(a, LIT("5e-324")), 0.0), 5e-324));
    T_TRUE(same_double(oe_json_real(ok_parse(a, LIT("0.30000000000000004")), 0.0),
                       0.30000000000000004));

    /* CPython's float() saturates the same way, and so must we: 1e999 is an
     * infinity and 1e-999 is a zero, in both implementations. */
    T_TRUE(oe_json_real(ok_parse(a, LIT("1e999")), 0.0) > 1e308);
    T_TRUE(oe_json_real(ok_parse(a, LIT("-1e999")), 0.0) < -1e308);
    T_TRUE(same_double(oe_json_real(ok_parse(a, LIT("1e-999")), 1.0), 0.0));

    /* A million zeros in the exponent is still an exponent of zero, and the
     * saturating accumulator must not turn it into an infinity. */
    T_TRUE(same_double(oe_json_real(ok_parse(a, LIT("1e00000000000000000000")), 0.0),
                       1.0));

    /* -0.0 keeps its sign. `1 / -0.0 < 0` is the folklore test and it is NOT
     * portable: C99 6.5.5p5 makes division by a zero operand undefined without
     * qualification, and it is defined only on an implementation that conforms
     * to Annex F (__STDC_IEC_559__), which is optional. -fsanitize=float-divide-
     * by-zero catches it. signbit() is C99 7.12.3.6, is a macro rather than an
     * operation, and is defined for every double including both zeros. */
    T_TRUE(signbit(oe_json_real(ok_parse(a, LIT("-0.0")), 1.0)) != 0);
    T_TRUE(signbit(oe_json_real(ok_parse(a, LIT("0.0")), -1.0)) == 0);
    T_TRUE(same_double(oe_json_real(ok_parse(a, LIT("-0.0")), 1.0), -0.0));

    /* More significant digits than a double has, correctly placed. */
    T_TRUE(same_double(
        oe_json_real(ok_parse(a, LIT("1234567890123456789012345678901234567890.5")),
                     0.0),
        1.2345678901234568e39));

    oe_arena_free(a);
}

static void locale_cannot_break_a_number(void)
{
    /* Spelled several ways because the name of a locale is not portable. */
    static const char *const names[]
        = { "de_DE.UTF-8", "de_DE.utf8", "de_DE", "fr_FR.UTF-8", "fr_FR.utf8" };
    size_t      i;
    const char *got = NULL;

    for (i = 0; i < COUNT(names) && got == NULL; i++) {
        got = setlocale(LC_NUMERIC, names[i]);
    }
    if (got == NULL) {
        printf("skip  t_json_parse: no comma-decimal locale installed; the\n"
               "      locale-independence assertions could not be run. The\n"
               "      parser hands strtod no decimal separator at all, so\n"
               "      there is nothing for a locale to reinterpret.\n");
        return;
    }
    /* Prove the locale actually took effect, so that a machine which silently
     * ignored setlocale cannot pass this vacuously. */
    T_TRUE(localeconv()->decimal_point[0] == ',');

    number_values();
    integers_and_reals_stay_apart();

    (void) setlocale(LC_NUMERIC, "C");
}

/* =============================================================================
 * 3. Strings: escapes, surrogate pairs, and the zero-copy claim
 * ========================================================================== */

static void decodes_escapes(void)
{
    oe_arena *a = arena_new();
    oe_str    s;

    T_TRUE(oe_json_str(ok_parse(a, LIT("\"\\\"\\\\\\/\\b\\f\\n\\r\\t\"")), &s));
    T_EQ_MEM(s.p, s.n, "\"\\/\b\f\n\r\t", (size_t) 8);

    T_TRUE(oe_json_str(ok_parse(a, LIT("\"\\u0041\\u00e9\\u65e5\"")), &s));
    T_EQ_MEM(s.p, s.n, "A\xc3\xa9\xe6\x97\xa5", (size_t) 6);

    /* A NUL is code point U+0000 like any other, and the slice keeps it. This
     * is why every string in this program carries a length (GAP-11). */
    T_TRUE(oe_json_str(ok_parse(a, LIT("\"a\\u0000b\"")), &s));
    T_EQ_MEM(s.p, s.n, "a\0b", (size_t) 3);

    oe_arena_free(a);
}

/* \uXXXX carries a UTF-16 code unit, so a character above U+FFFF arrives as two
 * escapes that are ONE character. A parser that decodes them separately emits
 * two lone surrogates — WTF-8, not UTF-8 — and the peer must reject the frame. */
static void surrogate_pairs_are_one_character(void)
{
    oe_arena *a = arena_new();
    oe_str    s;

    T_TRUE(oe_json_str(ok_parse(a, LIT("\"\\ud83d\\udca9\"")), &s));
    T_EQ_MEM(s.p, s.n, "\xf0\x9f\x92\xa9", (size_t) 4); /* U+1F4A9 */

    T_TRUE(oe_json_str(ok_parse(a, LIT("\"\\uD83D\\uDCA9\"")), &s)); /* case */
    T_EQ_MEM(s.p, s.n, "\xf0\x9f\x92\xa9", (size_t) 4);

    T_TRUE(oe_json_str(ok_parse(a, LIT("\"\\ud800\\udc00\"")), &s));
    T_EQ_MEM(s.p, s.n, "\xf0\x90\x80\x80", (size_t) 4); /* U+10000, the first */

    T_TRUE(oe_json_str(ok_parse(a, LIT("\"\\udbff\\udfff\"")), &s));
    T_EQ_MEM(s.p, s.n, "\xf4\x8f\xbf\xbf", (size_t) 4); /* U+10FFFF, the last */

    T_TRUE(oe_json_str(ok_parse(a, LIT("\"x\\ud83d\\udca9y\"")), &s));
    T_EQ_MEM(s.p, s.n, "x\xf0\x9f\x92\xa9y", (size_t) 6);

    oe_arena_free(a);
}

/* GAP-12. CPython keeps a lone surrogate and fails later, in the encoder; this
 * parser refuses the document at the escape that caused it. Six ways to be
 * unpaired, all refused.
 *
 * This is the one place the two implementations disagree about whether a
 * document is valid at all, so it is also the one place a message cannot be
 * compared: CPython carries on and reports whatever it meets next, or nothing.
 * The last case shows that plainly — CPython says "Invalid \escape" at byte 18,
 * having accepted the surrogate at byte 12. */
static void lone_surrogates_are_refused(void)
{
    static const char *const bad[] = {
        "\"\\ud800\"",                    /* high, then the string ends   */
        "\"\\ud800x\"",                   /* high, then an ordinary byte  */
        "\"\\ud800\\u0041\"",             /* high, then a non-surrogate   */
        "\"\\ud800\\ud800\"",             /* high, then another high      */
        "\"\\udc00\"",                    /* a low with nothing before it */
        "{\"k\":\"\\u00e9\\ud83d\\dca9I}" /* high, then a bad escape      */
    };
    oe_arena *a = arena_new();
    size_t    i;

    for (i = 0; i < COUNT(bad); i++) {
        oe_json_diag d;
        oe_json     *v = NULL;

        T_EQ_INT(oe_json_parse_diag(a, bad[i], strlen(bad[i]), &v, &d),
                 OE_EJSON);
        T_TRUE(v == NULL);
        T_EQ_INT(d.msg, OE_JSONMSG_LONE_SURROGATE);
    }
    oe_arena_free(a);
}

/* The claim from the top of wire/json.h, as an assertion rather than a
 * paragraph: no escapes means no copy. */
static void unescaped_strings_are_slices_of_the_input(void)
{
    oe_arena         *a = arena_new();
    static const char doc[] = "{\"plain\":\"no escapes here\",\"esc\":\"a\\nb\"}";
    const oe_json    *v     = ok_parse(a, doc, sizeof doc - 1);
    const oe_json    *plain = oe_json_get(v, OE_STR("plain"));
    const oe_json    *esc   = oe_json_get(v, OE_STR("esc"));
    oe_str            s;

    T_TRUE(oe_json_str_is_slice(plain, doc, sizeof doc - 1));
    T_TRUE(oe_json_str(plain, &s));
    T_EQ_MEM(s.p, s.n, "no escapes here", (size_t) 15);

    /* The escaped one had to be built, because "\n" is one byte that exists
     * nowhere in the two bytes of input that denote it. */
    T_TRUE(!oe_json_str_is_slice(esc, doc, sizeof doc - 1));
    T_TRUE(oe_json_str(esc, &s));
    T_EQ_MEM(s.p, s.n, "a\nb", (size_t) 3);

    /* Object KEYS are slices too, which is what makes a lookup a memcmp
     * against the request buffer and not against a copy of it. */
    T_TRUE(oe_json_key_at(v, 0, &s));
    T_TRUE(s.p >= doc && s.p < doc + sizeof doc);

    oe_arena_free(a);
}

/* =============================================================================
 * 4. Refusals — CPython 3.13.7, byte for byte
 * ========================================================================== */

/* clang-format off */
typedef struct {
    const char *doc;
    const char *want; /* str(json.JSONDecodeError), verbatim */
} oe_t_refusal;

static const oe_t_refusal refusals[] = {
    /* --- nothing, and nothing that could begin a value ------------------- */
    { "", "Expecting value: line 1 column 1 (char 0)" },
    { " ", "Expecting value: line 1 column 2 (char 1)" },
    { "notjson", "Expecting value: line 1 column 1 (char 0)" },
    { "tru", "Expecting value: line 1 column 1 (char 0)" },
    { "nul", "Expecting value: line 1 column 1 (char 0)" },
    { "fals", "Expecting value: line 1 column 1 (char 0)" },
    { "-", "Expecting value: line 1 column 1 (char 0)" },
    { "+1", "Expecting value: line 1 column 1 (char 0)" },
    { ".5", "Expecting value: line 1 column 1 (char 0)" },
    /* Vertical tab and form feed are C whitespace and are NOT JSON's. */
    { "\x0b[1]", "Expecting value: line 1 column 1 (char 0)" },

    /* --- objects ---------------------------------------------------------- */
    { "{", "Expecting property name enclosed in double quotes: line 1 column 2 (char 1)" },
    { "{not json", "Expecting property name enclosed in double quotes: line 1 column 2 (char 1)" },
    { "{,}", "Expecting property name enclosed in double quotes: line 1 column 2 (char 1)" },
    { "{1:2}", "Expecting property name enclosed in double quotes: line 1 column 2 (char 1)" },
    { "{'a':1}", "Expecting property name enclosed in double quotes: line 1 column 2 (char 1)" },
    { "{\"a\":1,", "Expecting property name enclosed in double quotes: line 1 column 8 (char 7)" },
    { "{\"a\":1,,}", "Expecting property name enclosed in double quotes: line 1 column 8 (char 7)" },
    { "{\"a\"", "Expecting ':' delimiter: line 1 column 5 (char 4)" },
    { "{\"a\" 1}", "Expecting ':' delimiter: line 1 column 6 (char 5)" },
    { "{\"a\":1,\"b\"}", "Expecting ':' delimiter: line 1 column 11 (char 10)" },
    { "{\"a\":", "Expecting value: line 1 column 6 (char 5)" },
    { "{\"a\"::1}", "Expecting value: line 1 column 6 (char 5)" },
    { "{\"a\":1,\"b\":}", "Expecting value: line 1 column 12 (char 11)" },
    { "{\"a\":1", "Expecting ',' delimiter: line 1 column 7 (char 6)" },
    { "{\"a\":1 \"b\":2}", "Expecting ',' delimiter: line 1 column 8 (char 7)" },
    { "{\"a\":1,}", "Illegal trailing comma before end of object: line 1 column 7 (char 6)" },
    { "{\"a\":1,\n}", "Illegal trailing comma before end of object: line 1 column 7 (char 6)" },

    /* --- arrays ----------------------------------------------------------- */
    { "[", "Expecting value: line 1 column 2 (char 1)" },
    { "[,", "Expecting value: line 1 column 2 (char 1)" },
    { "[,]", "Expecting value: line 1 column 2 (char 1)" },
    { "[1,", "Expecting value: line 1 column 4 (char 3)" },
    { "[1,,2]", "Expecting value: line 1 column 4 (char 3)" },
    { "[1", "Expecting ',' delimiter: line 1 column 3 (char 2)" },
    { "[1 2]", "Expecting ',' delimiter: line 1 column 4 (char 3)" },
    { "[1\x0b]", "Expecting ',' delimiter: line 1 column 3 (char 2)" },
    /* The trailing comma is reported at the COMMA — the byte to delete — and
     * not at the bracket, which is the byte that is correct. */
    { "[1,]", "Illegal trailing comma before end of array: line 1 column 3 (char 2)" },
    { "[1, ]", "Illegal trailing comma before end of array: line 1 column 3 (char 2)" },
    { "[1 , ]", "Illegal trailing comma before end of array: line 1 column 4 (char 3)" },
    { "[1,]extra", "Illegal trailing comma before end of array: line 1 column 3 (char 2)" },
    { "[1,2,3,]", "Illegal trailing comma before end of array: line 1 column 7 (char 6)" },
    { "[\n1,\n]", "Illegal trailing comma before end of array: line 2 column 2 (char 3)" },
    { "[[1,]]", "Illegal trailing comma before end of array: line 1 column 4 (char 3)" },
    { "{\"a\":[1,]}", "Illegal trailing comma before end of array: line 1 column 8 (char 7)" },

    /* --- strings ---------------------------------------------------------- */
    { "\"abc", "Unterminated string starting at: line 1 column 1 (char 0)" },
    { "\"abc\\", "Unterminated string starting at: line 1 column 1 (char 0)" },
    { "\"\\\"", "Unterminated string starting at: line 1 column 1 (char 0)" },
    { "\"a\x01" "b\"", "Invalid control character at: line 1 column 3 (char 2)" },
    { "\"a\nb\"", "Invalid control character at: line 1 column 3 (char 2)" },
    { "\"\t\"", "Invalid control character at: line 1 column 2 (char 1)" },
    { "{\"a\":\"x\x01y\"}", "Invalid control character at: line 1 column 8 (char 7)" },
    { "\"\\q\"", "Invalid \\escape: line 1 column 2 (char 1)" },
    { "\"\\U0041\"", "Invalid \\escape: line 1 column 2 (char 1)" },
    { "[\"\\q\"]", "Invalid \\escape: line 1 column 3 (char 2)" },
    { "{\"k\\q\":1}", "Invalid \\escape: line 1 column 4 (char 3)" },
    { "{\"a\":\"x\\qy\"}", "Invalid \\escape: line 1 column 8 (char 7)" },
    { "{\"a\":\n\"b\\q\"}", "Invalid \\escape: line 2 column 3 (char 8)" },
    { "\"\\u\"", "Invalid \\uXXXX escape: line 1 column 3 (char 2)" },
    { "\"\\u0\"", "Invalid \\uXXXX escape: line 1 column 3 (char 2)" },
    { "\"\\u12\"", "Invalid \\uXXXX escape: line 1 column 3 (char 2)" },
    { "\"\\u123\"", "Invalid \\uXXXX escape: line 1 column 3 (char 2)" },
    { "\"\\uZZZZ\"", "Invalid \\uXXXX escape: line 1 column 3 (char 2)" },
    { "{\"a\":\"x\\u00\"}", "Invalid \\uXXXX escape: line 1 column 9 (char 8)" },
    /* Half of a surrogate pair whose other half is a malformed escape: the
     * malformed ESCAPE is what the peer is told about, at the byte where it is,
     * because a pair cannot be judged until both halves are syntactically
     * escapes at all. */
    { "{\"k\":\"\\ud83d\\udca\"}", "Invalid \\uXXXX escape: line 1 column 14 (char 13)" },
    { "{\"k\":\"\\ud83d\\u{da9\"}", "Invalid \\uXXXX escape: line 1 column 14 (char 13)" },
    { "\"\\ud83d\\uZZZZ\"", "Invalid \\uXXXX escape: line 1 column 9 (char 8)" },

    /* --- the LEFTMOST thing wrong is the thing reported --------------------
     * Every one of these has two errors in it, and the parser must name the
     * first. The natural implementation — find the closing quote, then check
     * the escapes — names the second, or names "unterminated" for a string
     * whose real problem is a bad escape in the middle. These four are the
     * regression tests for that, and they came out of a differential run
     * against CPython rather than out of anyone's imagination. */
    { "\"\\/\\b\\.f\\n\\r\\\\\r\\\"\"", "Invalid \\escape: line 1 column 6 (char 5)" },
    { "\"\\/\\b\\f\\]t\\r\\t\t\\\\\"\"", "Invalid \\escape: line 1 column 8 (char 7)" },
    { "\"\\/\\b\\f\\e\\r\\t\\\\\\\"", "Invalid \\escape: line 1 column 8 (char 7)" },
    { "\"abc\\nd", "Unterminated string starting at: line 1 column 1 (char 0)" },

    /* --- one document per call -------------------------------------------- */
    { "{}extra", "Extra data: line 1 column 3 (char 2)" },
    { "{} {}", "Extra data: line 1 column 4 (char 3)" },
    { "1 2", "Extra data: line 1 column 3 (char 2)" },
    { "[1][2]", "Extra data: line 1 column 4 (char 3)" },
    { "truex", "Extra data: line 1 column 5 (char 4)" },
    { "\"a\"x", "Extra data: line 1 column 4 (char 3)" },
    { "{\"a\":1}{", "Extra data: line 1 column 8 (char 7)" },
    { "{\"a\":1} x", "Extra data: line 1 column 9 (char 8)" },
    /* Longest-match on the number production is what makes these three
     * "Extra data" and not "Expecting value": "01" is the number 0 followed by
     * the number 1, and "1." is the number 1 followed by a dot. */
    { "1.", "Extra data: line 1 column 2 (char 1)" },
    { "01", "Extra data: line 1 column 2 (char 1)" },
    { "1e", "Extra data: line 1 column 2 (char 1)" },
    { "1.5.5", "Extra data: line 1 column 4 (char 3)" },

    /* --- line and column, on more than one line ---------------------------- */
    { "  \n  {", "Expecting property name enclosed in double quotes: line 2 column 4 (char 6)" },
    { "[0,1,2,\n3,\nx]", "Expecting value: line 3 column 1 (char 11)" },
    { "{\"a\":{\"b\":{\"c\":[1,{\"d\":\n}]}}}", "Expecting value: line 2 column 1 (char 24)" },

    /* --- the position is in CODE POINTS, not bytes -------------------------
     * Every one of these has a multi-byte character before the error, so a
     * parser that counted bytes would be one, two or three columns out. This
     * is the block that catches it. */
    { "{\"\xc3\xa9\":1,}", "Illegal trailing comma before end of object: line 1 column 7 (char 6)" },
    { "[\"\xe6\x97\xa5\xe6\x9c\xac\",x]", "Expecting value: line 1 column 7 (char 6)" },
    { "{\"\xc3\xa9\":\xc3\xa9}", "Expecting value: line 1 column 6 (char 5)" },
    { "\"\xe6\x97\xa5\xe6\x9c\xac\" x", "Extra data: line 1 column 6 (char 5)" },
    { "[1,\n\"\xe6\x97\xa5\xe6\x9c\xac\",\nx]", "Expecting value: line 3 column 1 (char 10)" },
    { "{\"\xf0\x9f\x92\xa9\":}", "Expecting value: line 1 column 6 (char 5)" },

    /* --- the byte-order mark ----------------------------------------------- */
    { "\xef\xbb\xbf{}", "Unexpected UTF-8 BOM (decode using utf-8-sig): line 1 column 1 (char 0)" }
};
/* clang-format on */

static void refuses_with_cpythons_words(void)
{
    oe_arena *a = arena_new();
    size_t    i;

    for (i = 0; i < COUNT(refusals); i++) {
        oe_json_diag d;
        oe_json     *v = NULL;
        oe_err       st;

        oe_t_case = refusals[i].doc;
        st = oe_json_parse_diag(a, refusals[i].doc, strlen(refusals[i].doc), &v,
                                &d);
        T_EQ_INT(st, OE_EJSON);
        T_TRUE(v == NULL);
        T_EQ_STR(d.text, refusals[i].want);

        /* The bare message — what the HTTP validation body carries — is the
         * same string with the position suffix cut off, and the two views must
         * never be separately maintained. */
        T_TRUE(d.msg_len < d.len);
        T_EQ_MEM(d.text, d.msg_len, refusals[i].want,
                 (size_t) (strstr(refusals[i].want, ": line ")
                           - refusals[i].want));
    }
    oe_t_case = "refuses_with_cpythons_words";
    oe_arena_free(a);
}

/* Three tokens CPython accepts as an extension and RFC 8259 does not have.
 * Accepting a value no conforming writer can serialise would build a tree that
 * cannot be sent, so they are refused — in the same words as any other token
 * that cannot begin a value, so a client sees one dialect of error. */
static void refuses_the_non_numbers_cpython_allows(void)
{
    static const char *const bad[] = { "NaN", "Infinity", "-Infinity",
                                       "[NaN]", "{\"a\":Infinity}" };
    oe_arena *a = arena_new();
    size_t    i;

    for (i = 0; i < COUNT(bad); i++) {
        oe_json_diag d;
        oe_json     *v = NULL;

        T_EQ_INT(oe_json_parse_diag(a, bad[i], strlen(bad[i]), &v, &d),
                 OE_EJSON);
        T_EQ_INT(d.msg, OE_JSONMSG_EXPECTING_VALUE);
    }
    oe_arena_free(a);
}

/* =============================================================================
 * 5. The limits — where an attacker meets a constant
 * ========================================================================== */

/* Sixteen megabytes of '[' is roughly eight million levels of recursion: a
 * remote SIGSEGV from one unauthenticated frame. The cap is tested before the
 * recursive call, so the deepest document costs OE_JSON_MAX_DEPTH frames however
 * long it is. A megabyte here rather than sixteen keeps the suite fast; the
 * property under test is the same one. */
static char deep[1024 * 1024];

static void nesting_is_capped_before_the_stack_is(void)
{
    oe_arena    *a = arena_new();
    oe_json_diag d;
    oe_json     *v = NULL;
    char         edge[OE_JSON_MAX_DEPTH * 2 + 4];
    size_t       i;

    /* Exactly at the cap: accepted. */
    for (i = 0; i < OE_JSON_MAX_DEPTH; i++) {
        edge[i]                                 = '[';
        edge[(size_t) OE_JSON_MAX_DEPTH * 2 - 1 - i] = ']';
    }
    T_EQ_INT(oe_json_parse_diag(a, edge, (size_t) OE_JSON_MAX_DEPTH * 2, &v, &d),
             OE_OK);

    /* One over: refused, cleanly, with our own message rather than CPython's
     * (CPython has no cap here; it raises RecursionError). */
    edge[OE_JSON_MAX_DEPTH] = '[';
    v                       = NULL;
    T_EQ_INT(oe_json_parse_diag(a, edge, (size_t) OE_JSON_MAX_DEPTH + 1, &v, &d),
             OE_EDEPTH);
    T_EQ_INT(d.msg, OE_JSONMSG_TOO_DEEP);
    T_TRUE(v == NULL);

    /* And a megabyte of it is the same answer, arrived at just as quickly. */
    memset(deep, '[', sizeof deep);
    v = NULL;
    T_EQ_INT(oe_json_parse_diag(a, deep, sizeof deep, &v, &d), OE_EDEPTH);
    T_EQ_INT(d.msg, OE_JSONMSG_TOO_DEEP);
    T_TRUE(v == NULL);

    /* Objects too. Two hundred thousand levels of `{"a":`, which is the shape
     * an attacker would actually send, since a bare `{{{` is not nesting at
     * all — it is a missing property name, and the parser says so at byte 1
     * before any recursion has happened. */
    for (i = 0; i + 5 <= sizeof deep; i += 5) {
        memcpy(deep + i, "{\"a\":", (size_t) 5);
    }
    v = NULL;
    T_EQ_INT(oe_json_parse_diag(a, deep, i, &v, &d), OE_EDEPTH);
    T_EQ_INT(d.msg, OE_JSONMSG_TOO_DEEP);
    T_TRUE(v == NULL);

    oe_arena_free(a);
}

/* THREE CAPS, ONE BOUNDARY, AND THE ONE INPUT THAT PUT THEM IN DIFFERENT
 * PLACES.
 *
 * `[` × 64 + `1` + `]` × 64 is a document the parser accepts: the cap counts
 * CONTAINERS and is tested before one is opened, so a scalar inside the
 * sixty-fourth costs no level. oe_json_dup tested the cap for every node
 * instead, including that scalar, and answered NULL for a tree the parser had
 * just built — falsifying the sentence in src/proto/value.c that says anything
 * the parser accepted can be copied.
 *
 * It came out of `make fuzz-run SECONDS=420`: the mutator put a value inside
 * the depth-cap seed, which the hand-written corpus case had left empty. This
 * case exists so the three caps stay at the same boundary, and it is written as
 * a table because the failure was an off-by-one that only one of the four cells
 * could see. */
static void the_parser_the_writer_and_the_copy_cap_at_the_same_level(void)
{
    /* clang-format off */
    static const struct { int depth; const char *inner; bool ok; } row[] = {
        { OE_JSON_MAX_DEPTH - 1, "",   true  }, /* 63 containers, empty      */
        { OE_JSON_MAX_DEPTH - 1, "1",  true  }, /* 63 containers, a scalar   */
        { OE_JSON_MAX_DEPTH - 1, "[]", true  }, /* 64 containers exactly     */
        { OE_JSON_MAX_DEPTH,     "",   true  }, /* 64 containers, empty      */
        { OE_JSON_MAX_DEPTH,     "1",  true  }, /* 64 containers, a scalar   */
        { OE_JSON_MAX_DEPTH,     "[]", false }, /* would be the 65th         */
        { OE_JSON_MAX_DEPTH + 1, "",   false }  /* one over, plainly         */
    };
    /* clang-format on */
    oe_arena *a = arena_new();
    oe_arena *b = arena_new();
    size_t    r;

    for (r = 0; r < sizeof row / sizeof row[0]; r++) {
        char     doc[OE_JSON_MAX_DEPTH * 2 + 8];
        oe_buf  *out = oe_buf_new(a);
        oe_json *v   = NULL;
        oe_err   e   = OE_OK;
        size_t   n   = 0;
        size_t   len = strlen(row[r].inner);
        int      i;

        for (i = 0; i < row[r].depth; i++) {
            doc[n++] = '[';
        }
        memcpy(doc + n, row[r].inner, len);
        n += len;
        for (i = 0; i < row[r].depth; i++) {
            doc[n++] = ']';
        }

        v = oe_json_parse(a, doc, n, &e);
        T_EQ_INT(v != NULL, row[r].ok);
        if (!row[r].ok) {
            T_EQ_INT(e, OE_EDEPTH);
            continue;
        }
        /* Accepted. Then BOTH of the other two must also accept it. */
        T_TRUE(oe_json_dup(v, b) != NULL);
        T_EQ_INT(oe_json_write(v, out), OE_OK);
        T_TRUE(oe_buf_ok(out) && oe_buf_len(out) == n);
        oe_arena_reset(b);
    }
    oe_arena_free(a);
    oe_arena_free(b);
}

/* The arena's budget is where an attacker-derived size is refused. A parser that
 * returned a short buffer here instead of NULL would be a remote heap overflow;
 * this asserts the other behaviour, which is a clean error and no tree. */
static void an_exhausted_arena_is_an_error_and_not_a_crash(void)
{
    /* Small enough that a few dozen nodes will not fit. */
    oe_arena    *a = oe_arena_new(0, (size_t) 2048);
    oe_json_diag d;
    oe_json     *v = NULL;
    char         doc[4096];
    size_t       i;

    T_TRUE(a != NULL);
    doc[0] = '[';
    for (i = 1; i + 1 < sizeof doc; i += 2) {
        doc[i]     = '1';
        doc[i + 1] = ',';
    }
    doc[sizeof doc - 2] = '1';
    doc[sizeof doc - 1] = ']';

    T_EQ_INT(oe_json_parse_diag(a, doc, sizeof doc, &v, &d), OE_ENOMEM);
    T_EQ_INT(d.msg, OE_JSONMSG_NO_MEMORY);
    T_TRUE(v == NULL);
    T_TRUE(!oe_arena_ok(a));
    T_TRUE(oe_arena_reserved(a) <= (size_t) 2048);

    oe_arena_free(a);
}

/* Structure is only looked at once the bytes are known to be UTF-8, which is
 * also the order the reference works in: it decodes the body to text and only
 * then parses it, so a bad byte and a bad brace are two different failures. */
static void invalid_utf8_is_refused_before_any_structure(void)
{
    static const struct {
        const char *doc;
        size_t      len;
        size_t      at;
    } bad[] = {
        { LIT("\"\xc3\""), 2 },         /* truncated two-byte sequence      */
        { LIT("[\x80]"), 1 },           /* a continuation byte with no lead */
        { LIT("\"\xed\xa0\x80\""), 2 }, /* U+D800 spelled in UTF-8          */
        { LIT("\"\xc0\x80\""), 1 },     /* an overlong NUL                  */
        { LIT("{\"a\":\"\xf5\x80\x80\x80\"}"), 6 } /* above U+10FFFF        */
    };
    oe_arena *a = arena_new();
    size_t    i;

    for (i = 0; i < COUNT(bad); i++) {
        oe_json_diag d;
        oe_json     *v = NULL;

        T_EQ_INT(oe_json_parse_diag(a, bad[i].doc, bad[i].len, &v, &d),
                 OE_EUTF8);
        T_EQ_INT(d.msg, OE_JSONMSG_NOT_UTF8);
        T_EQ_INT(d.at, bad[i].at);
        T_TRUE(v == NULL);
    }
    /* A perfectly good multi-byte character is not a problem, of course. */
    T_TRUE(oe_json_is_str(ok_parse(a, LIT("\"\xe6\x97\xa5\xe6\x9c\xac\""))));

    oe_arena_free(a);
}

static void misuse_is_reported_and_not_dereferenced(void)
{
    oe_arena *a  = arena_new();
    oe_json  *v  = NULL;
    oe_err    st = OE_OK;

    T_EQ_INT(oe_json_parse_diag(NULL, "{}", 2, &v, NULL), OE_EUSAGE);
    T_EQ_INT(oe_json_parse_diag(a, NULL, 2, &v, NULL), OE_EUSAGE);
    T_EQ_INT(oe_json_parse_diag(a, "{}", 2, NULL, NULL), OE_EUSAGE);

    /* An empty document is not a usage error; it is a JSON error, and it has
     * the same message CPython gives for it. */
    T_TRUE(oe_json_parse(a, NULL, 0, &st) == NULL);
    T_EQ_INT(st, OE_EJSON);

    /* The short form and the long form must agree. */
    T_TRUE(oe_json_parse(a, "[1]", 3, &st) != NULL);
    T_EQ_INT(st, OE_OK);
    T_TRUE(oe_json_parse(a, "[1", 2, NULL) == NULL);

    oe_arena_free(a);
}

/* =============================================================================
 * 6. One real message, end to end
 * ========================================================================== */

/* The shape the layer above this one will actually be handed: one object, mixed
 * scalar types, a nested object, a number that is an integer and a number that
 * is not. Nothing here knows what any of it means, which is the point of the
 * directory. */
static void a_realistic_document(void)
{
    oe_arena         *a = arena_new();
    static const char doc[]
        = "{\"kind\":\"tick\",\"n\":3,\"ratio\":3.0,\"flag\":true,"
          "\"tags\":[\"a\",\"b\"],\"inner\":{\"empty\":null},\"blank\":\"\"}";
    const oe_json *v = ok_parse(a, doc, sizeof doc - 1);
    oe_str         s;

    T_TRUE(oe_json_str(oe_json_get(v, OE_STR("kind")), &s));
    T_EQ_MEM(s.p, s.n, "tick", (size_t) 4);
    T_TRUE(oe_json_is_int(oe_json_get(v, OE_STR("n"))));
    T_EQ_INT(oe_json_int(oe_json_get(v, OE_STR("n")), -1), 3);
    T_TRUE(oe_json_is_real(oe_json_get(v, OE_STR("ratio"))));
    T_TRUE(same_double(oe_json_real(oe_json_get(v, OE_STR("ratio")), -1.0), 3.0));
    T_TRUE(oe_json_bool(oe_json_get(v, OE_STR("flag")), false));
    T_EQ_INT(oe_json_len(oe_json_get(v, OE_STR("tags"))), 2);
    T_TRUE(oe_json_is_null(
        oe_json_get(oe_json_get(v, OE_STR("inner")), OE_STR("empty"))));
    T_TRUE(oe_json_str(oe_json_get(v, OE_STR("blank")), &s));
    T_EQ_INT(s.n, 0);

    oe_arena_free(a);
}

int main(void)
{
    T_RUN(accepts_the_seven_kinds);
    T_RUN(accepts_nesting_and_keeps_order);
    T_RUN(duplicate_keys_resolve_the_way_a_dict_does);
    T_RUN(integers_and_reals_stay_apart);
    T_RUN(number_values);
    T_RUN(locale_cannot_break_a_number);
    T_RUN(decodes_escapes);
    T_RUN(surrogate_pairs_are_one_character);
    T_RUN(lone_surrogates_are_refused);
    T_RUN(unescaped_strings_are_slices_of_the_input);
    T_RUN(refuses_with_cpythons_words);
    T_RUN(refuses_the_non_numbers_cpython_allows);
    T_RUN(nesting_is_capped_before_the_stack_is);
    T_RUN(the_parser_the_writer_and_the_copy_cap_at_the_same_level);
    T_RUN(an_exhausted_arena_is_an_error_and_not_a_crash);
    T_RUN(invalid_utf8_is_refused_before_any_structure);
    T_RUN(misuse_is_reported_and_not_dereferenced);
    T_RUN(a_realistic_document);
    return T_SUMMARY("t_json_parse");
}
