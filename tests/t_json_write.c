/* t_json_write.c — what the writer puts on a wire, byte for byte.
 *
 * Six properties, and every one of them is a place a JSON writer normally gets
 * to be approximately right and this one does not:
 *
 *   - the escaping table is exactly `"`, `\` and the C0 controls, and every
 *     other byte — including DEL and including every byte of every multi-byte
 *     character — goes out raw;
 *   - an integer prints as an integer and a double prints as a double, forever,
 *     which means 3 stays 3 and 2.0 stays 2.0;
 *   - every finite double survives write-then-read with its bits intact;
 *   - the spelling of every double is one of the reference stack's two float
 *     rules, and WHICH one is the style. The expected strings in the first
 *     table were produced by running `repr()` on the same values; those in the
 *     second by running the response serialiser on them, which is the encoder
 *     that produces every WebSocket frame and which spells 1e-5 as `0.00001`
 *     where the interpreter spells it `1e-05`;
 *   - all three styles exist, because the reference server emits all three
 *     (compare cases 65 and 68 of tests/fixtures/reference-corpus.json: /ws
 *     frames are compact and WS /mcp frames have a space after every `:` and
 *     every `,`);
 *   - and none of it depends on LC_NUMERIC, which is checked by re-running the
 *     number cases under a comma-decimal locale when the machine has one.
 */

#include "t.h"

#include "wire/json_write.h"

#include <float.h>
#include <locale.h>
#include <stdint.h>
#include <string.h>

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
#define KIB(n)   ((size_t) (n) * (size_t) 1024)

/* One arena per case, freed at the end of it, so no case can be reading bytes
 * another case wrote and the sanitizer pass sees a genuine lifetime. */
static oe_arena *arena_new(void)
{
    oe_arena *a = oe_arena_new(0, KIB(512));

    T_TRUE(a != NULL);
    return a;
}

#define T_SLICE_IS(sl, want)                                                   \
    do {                                                                       \
        oe_str oe_t_s_ = (sl);                                                 \
        T_EQ_MEM(oe_t_s_.p, oe_t_s_.n, "" want, sizeof(want) - 1);             \
    } while (0)

/* Parse a document and write it straight back out. The whole writer is on the
 * far side of this one helper, and so is half the parser, which is the point:
 * the two are only correct together. */
static oe_str reprint(oe_arena *a, const char *doc, oe_json_style style)
{
    oe_err   st = OE_OK;
    oe_json *v  = oe_json_parse(a, doc, strlen(doc), &st);
    oe_buf  *b  = oe_buf_new(a);

    if (v == NULL) {
        oe_t_fail_head(__FILE__, __LINE__, "the fixture document did not parse");
        printf("      input : %s  (%s)\n", doc, oe_err_name(st));
        return oe_str_empty();
    }
    st = oe_json_write_style(v, b, style);
    if (st != OE_OK) {
        oe_t_fail_head(__FILE__, __LINE__, "the writer refused a parsed tree");
        printf("      input : %s  (%s)\n", doc, oe_err_name(st));
        return oe_str_empty();
    }
    oe_t_checks++;
    return oe_buf_str(b);
}

/* One double through the builder, with nothing else in the buffer. */
static oe_str real_bytes_styled(oe_arena *a, double d, oe_json_style style)
{
    oe_buf *b = oe_buf_new(a);
    oe_jw   w;

    oe_jw_init(&w, b, style);
    oe_jw_real(&w, d);
    T_EQ_INT(oe_jw_finish(&w), OE_OK);
    return oe_buf_str(b);
}

static oe_str real_bytes(oe_arena *a, double d)
{
    return real_bytes_styled(a, d, OE_JSON_COMPACT);
}

/* =============================================================================
 * 1. Strings
 * ========================================================================== */

static void escapes_exactly_what_the_grammar_forbids(void)
{
    /* clang-format off */
    static const struct { const char *in; const char *out; } table[] = {
        /* the two structural characters, which have no other spelling */
        { "\"\\\"\"",            "\"\\\"\""            },
        { "\"\\\\\"",            "\"\\\\\""            },

        /* the five controls with a short form, and two without */
        { "\"\\b\\f\\n\\r\\t\"", "\"\\b\\f\\n\\r\\t\"" },
        { "\"\\u0000\"",         "\"\\u0000\""         },
        { "\"\\u000b\"",         "\"\\u000b\""         },
        { "\"\\u001f\"",         "\"\\u001f\""         },

        /* hex digits are lower case, as CPython writes them */
        { "\"\\u001A\"",         "\"\\u001a\""         },

        /* 0x20 is the first byte the grammar lets through, and DEL is not a C0
         * control: neither is escaped, and the reference escapes neither */
        { "\" \"",               "\" \""               },
        { "\"\\u007f\"",         "\"\x7f\""            },

        /* `\/` is permitted on the way in and never produced on the way out */
        { "\"a\\/b\"",           "\"a/b\""             },

        /* an empty string is a string */
        { "\"\"",                "\"\""                },

        /* and a key is escaped exactly as a value is */
        { "{\"a\\nb\":\"c\\td\"}", "{\"a\\nb\":\"c\\td\"}" }
    };
    /* clang-format on */
    oe_arena *a = arena_new();
    size_t    i;

    for (i = 0; i < COUNT(table); i++) {
        oe_str got = reprint(a, table[i].in, OE_JSON_COMPACT);

        T_EQ_MEM(got.p, got.n, table[i].out, strlen(table[i].out));
    }
    oe_arena_free(a);
}

static void non_ascii_goes_out_as_raw_utf8(void)
{
    oe_arena *a = arena_new();
    oe_str    got;
    size_t    i;

    /* The escaped form on the way in, the bytes on the way out. This is the
     * property fixture 23 pins: a client that sent \u-escapes gets UTF-8 back,
     * because the reference re-encodes rather than echoing. */
    got = reprint(a, "\"h\\u00e9llo\\ud83c\\udf89\"", OE_JSON_COMPACT);
    T_SLICE_IS(got, "\"h\xc3\xa9llo\xf0\x9f\x8e\x89\"");

    /* No backslash survives anywhere in that output — the assertion the table
     * above cannot make, because a table of expected strings only says what the
     * writer did emit and this says what it must never emit. */
    for (i = 0; i < got.n; i++) {
        T_TRUE(got.p[i] != '\\');
    }

    /* And the raw form in is the same bytes out, unchanged and uncopied. */
    got = reprint(a, "\"h\xc3\xa9llo\xf0\x9f\x8e\x89\"", OE_JSON_COMPACT);
    T_SLICE_IS(got, "\"h\xc3\xa9llo\xf0\x9f\x8e\x89\"");

    /* Two-, three- and four-byte characters, and the two boundary code points
     * of the whole encoding. */
    got = reprint(a, "\"\xc2\x80\xdf\xbf\xe0\xa0\x80\xef\xbf\xbf\xf0\x90\x80\x80"
                     "\xf4\x8f\xbf\xbf\"",
                  OE_JSON_COMPACT);
    T_SLICE_IS(got, "\"\xc2\x80\xdf\xbf\xe0\xa0\x80\xef\xbf\xbf\xf0\x90\x80\x80"
                    "\xf4\x8f\xbf\xbf\"");

    oe_arena_free(a);
}

static void an_interior_nul_is_a_character_and_not_an_end(void)
{
    oe_arena *a = arena_new();
    oe_buf   *b = oe_buf_new(a);
    oe_jw     w;

    /* oe_str carries a length, so this string is three bytes long and the
     * middle one is a NUL. A writer that reached for strlen would emit "a". */
    oe_jw_init(&w, b, OE_JSON_COMPACT);
    oe_jw_str(&w, oe_str_of("a\0b", 3));
    T_EQ_INT(oe_jw_finish(&w), OE_OK);
    T_SLICE_IS(oe_buf_str(b), "\"a\\u0000b\"");

    oe_arena_free(a);
}

static void a_string_that_is_not_utf8_is_refused(void)
{
    oe_arena *a = arena_new();
    oe_buf   *b = oe_buf_new(a);
    oe_jw     w;

    /* Nothing in a tree built by hand has been through the parser's UTF-8 pass,
     * and a text frame carrying these bytes would cost the whole connection. */
    oe_jw_init(&w, b, OE_JSON_COMPACT);
    oe_jw_arr_open(&w);
    oe_jw_str(&w, oe_str_of("\xff\xfe", 2));
    oe_jw_arr_close(&w);
    T_EQ_INT(oe_jw_finish(&w), OE_EUTF8);

    /* A truncated character counts, too: this is a lead byte with no
     * continuation, which is exactly what a naive length cap produces. */
    b = oe_buf_new(a);
    oe_jw_init(&w, b, OE_JSON_COMPACT);
    oe_jw_str(&w, oe_str_of("h\xc3", 2));
    T_EQ_INT(oe_jw_finish(&w), OE_EUTF8);

    /* And a key is checked on the same path as a value. */
    b = oe_buf_new(a);
    oe_jw_init(&w, b, OE_JSON_COMPACT);
    oe_jw_obj_open(&w);
    oe_jw_key(&w, oe_str_of("\x80", 1));
    oe_jw_int(&w, 1);
    oe_jw_obj_close(&w);
    T_EQ_INT(oe_jw_finish(&w), OE_EUTF8);

    oe_arena_free(a);
}

/* =============================================================================
 * 2. Numbers
 * ========================================================================== */

static void an_integer_is_never_written_as_a_double(void)
{
    /* clang-format off */
    static const struct { const char *in; const char *out; } table[] = {
        { "3",                     "3"                     },
        { "3.0",                   "3.0"                   },
        { "0",                     "0"                     },
        { "0.0",                   "0.0"                   },
        { "-0.0",                  "-0.0"                  },
        { "-7",                    "-7"                    },

        /* an exponent makes a number a real even when its value is whole, which
         * is CPython's rule and therefore the wire's */
        { "1e2",                   "100.0"                 },
        { "1E2",                   "100.0"                 },

        /* the extremes of the integer tag, which must not go through a double */
        { "9223372036854775807",   "9223372036854775807"   },
        { "-9223372036854775808",  "-9223372036854775808"  },

        /* CPython's json reads -0 as the integer 0 and writes it back as 0; the
         * sign of an integer zero is not a thing either side can represent */
        { "-0",                    "0"                     }
    };
    /* clang-format on */
    oe_arena *a = arena_new();
    size_t    i;

    for (i = 0; i < COUNT(table); i++) {
        oe_str got = reprint(a, table[i].in, OE_JSON_COMPACT);

        T_EQ_MEM(got.p, got.n, table[i].out, strlen(table[i].out));
    }

    /* The tags themselves, so that a table of matching bytes cannot pass by
     * accident with both numbers stored the same way. */
    T_TRUE(oe_json_is_int(oe_json_parse(a, "3", 1, NULL)));
    T_TRUE(oe_json_is_real(oe_json_parse(a, "3.0", 3, NULL)));

    oe_arena_free(a);
}

/* Every expected string here is `repr(v)` from CPython, pasted. */
static void a_double_is_spelled_the_way_python_spells_it(void)
{
    /* clang-format off */
    static const struct { double v; const char *out; } table[] = {
        /* the forced ".0": integral values that %g would print without one */
        { 0.0,                      "0.0"                      },
        { -0.0,                     "-0.0"                     },
        { 1.0,                      "1.0"                      },
        { 2.0,                      "2.0"                      },
        { 6.0,                      "6.0"                      },
        { -2.0,                     "-2.0"                     },
        { 100.0,                    "100.0"                    },
        { 123456789.0,              "123456789.0"              },

        /* ordinary fractions, at the shortest length that reads back exactly */
        { -1.5,                     "-1.5"                     },
        { 0.1,                      "0.1"                      },
        { 3.14159265358979,         "3.14159265358979"         },
        /* SAFETY (portability): the decimal literal, not `0.1 + 0.2`. A static
         * initialiser is constant-folded, and C99 6.3.1.8 lets that folding
         * happen at long double range wherever FLT_EVAL_METHOD is 2 (i386 x87,
         * which -std=c99 selects) — so the sum becomes exactly 0.3 there and
         * this row asks the writer to print 0.3 as "0.30000000000000004". A
         * decimal literal converts exactly on every conforming target. */
        { 0.30000000000000004,      "0.30000000000000004"      },

        /* the notation boundaries, which are the value's and not a precision's:
         * fixed while the point falls in [-3, 16], scientific outside it */
        { 1e-4,                     "0.0001"                   },
        { 1e-5,                     "1e-05"                    },
        { 1e15,                     "1000000000000000.0"       },
        { 1e16,                     "1e+16"                    },
        { 1234567890123456.0,       "1234567890123456.0"       },
        { 9007199254740993.0,       "9007199254740992.0"       },

        /* and the ends of the type */
        { 2.5e-10,                  "2.5e-10"                  },
        { 1e21,                     "1e+21"                    },
        { 1e100,                    "1e+100"                   },
        { DBL_MAX,                  "1.7976931348623157e+308"  },
        { DBL_MIN,                  "2.2250738585072014e-308"  },
        { 5e-324,                   "5e-324"                   },
        { 1e-323,                   "1e-323"                   }
    };
    /* clang-format on */
    oe_arena *a = arena_new();
    size_t    i;

    for (i = 0; i < COUNT(table); i++) {
        oe_str got = real_bytes(a, table[i].v);

        T_EQ_MEM(got.p, got.n, table[i].out, strlen(table[i].out));
    }
    oe_arena_free(a);
}

/* The other float rule on the wire. Every expected string here is
 * `Model(r=v).model_dump_json()` from the reference stack's response
 * serialiser, pasted — which is the encoder that produces every WebSocket
 * frame, and therefore the bytes of every episode. The left column is what the
 * interpreter's own repr produces for the same double, and the rows where the
 * two columns differ are the entire reason this style exists. */
static void the_other_encoder_spells_a_small_real_differently(void)
{
    /* clang-format off */
    static const struct { double v; const char *compact; const char *lean; } table[] = {
        /* identical: the whole fixed range they share, and every positive
         * exponent, because scientific starts at 1e16 and 16 has two digits */
        { 0.0,        "0.0",                     "0.0"                     },
        { -0.0,       "-0.0",                    "-0.0"                    },
        { 2.0,        "2.0",                     "2.0"                     },
        { 0.001,      "0.001",                   "0.001"                   },
        { 1e-4,       "0.0001",                  "0.0001"                  },
        { 1e15,       "1000000000000000.0",      "1000000000000000.0"      },
        { 1e16,       "1e+16",                   "1e+16"                   },
        { 1e100,      "1e+100",                  "1e+100"                  },
        { 1.5e300,    "1.5e+300",                "1.5e+300"                },
        { DBL_MAX,    "1.7976931348623157e+308", "1.7976931348623157e+308" },
        { 5e-324,     "5e-324",                  "5e-324"                  },
        { 0.30000000000000004,
                      "0.30000000000000004",     "0.30000000000000004"     },

        /* the threshold: one decade of fixed notation that only one of them has */
        { 1e-5,       "1e-05",                   "0.00001"                 },
        { 2.5e-5,     "2.5e-05",                 "0.000025"                },

        /* the padding: a one-digit exponent, with and without its leading zero */
        { 1e-6,       "1e-06",                   "1e-6"                    },
        { 2.5e-6,     "2.5e-06",                 "2.5e-6"                  },
        { 1e-7,       "1e-07",                   "1e-7"                    },
        { 1e-9,       "1e-09",                   "1e-9"                    },
        { 1e-10,      "1e-10",                   "1e-10"                   }
    };
    /* clang-format on */
    oe_arena *a = arena_new();
    size_t    i;

    for (i = 0; i < COUNT(table); i++) {
        oe_str c = real_bytes_styled(a, table[i].v, OE_JSON_COMPACT);
        oe_str l = real_bytes_styled(a, table[i].v, OE_JSON_COMPACT_LEAN_EXP);

        T_EQ_MEM(c.p, c.n, table[i].compact, strlen(table[i].compact));
        T_EQ_MEM(l.p, l.n, table[i].lean, strlen(table[i].lean));
    }

    /* The style changes ONLY the number. Spacing, escaping and key order are
     * the compact encoder's in both. */
    T_SLICE_IS(reprint(a, "{\"a\":1,\"b\":[2,3]}", OE_JSON_COMPACT_LEAN_EXP),
               "{\"a\":1,\"b\":[2,3]}");
    oe_arena_free(a);
}

/* A cheap deterministic bit source. Not random and not meant to be: `rand` is
 * banned here, a fixed sequence is reproducible, and what is wanted is coverage
 * of exponents and significands rather than statistical quality. */
static uint64_t next_bits(uint64_t *s)
{
    uint64_t x = *s;

    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    *s = x;
    return x;
}

static void every_finite_double_survives_the_round_trip(void)
{
    oe_arena *a     = arena_new();
    uint64_t  state = 0x243f6a8885a308d3u; /* the first digits of pi, in hex */
    int       i;
    int       tested = 0;

    for (i = 0; i < 4000; i++) {
        uint64_t bits = next_bits(&state);
        double   d;
        double   back;
        oe_str   text;
        oe_json *v;

        memcpy(&d, &bits, sizeof d);
        if (!(d == d) || d > DBL_MAX || d < -DBL_MAX) {
            continue; /* not a number the grammar can spell; see the null case */
        }
        text = real_bytes(a, d);
        v    = oe_json_parse(a, text.p, text.n, NULL);

        if (!oe_json_is_real(v)) {
            oe_t_fail_head(__FILE__, __LINE__, "a written double did not read"
                                               " back as a double");
            printf("      text: ");
            (void) oe_t_esc(text.p, text.n, 1);
            putchar('\n');
            oe_arena_free(a);
            return;
        }
        back = oe_json_real(v, 0.0);
        if (memcmp(&back, &d, sizeof d) != 0) {
            uint64_t got_bits;

            memcpy(&got_bits, &back, sizeof got_bits);
            oe_t_fail_head(__FILE__, __LINE__, "a double changed its bits");
            printf("      text: ");
            (void) oe_t_esc(text.p, text.n, 1);
            printf("\n      bits: %08lx%08lx -> %08lx%08lx\n",
                   (unsigned long) (bits >> 32),
                   (unsigned long) (bits & 0xffffffffu),
                   (unsigned long) (got_bits >> 32),
                   (unsigned long) (got_bits & 0xffffffffu));
            oe_arena_free(a);
            return;
        }
        tested++;
        oe_arena_reset(a);
    }
    oe_t_checks++;
    T_TRUE(tested > 3000); /* the bit patterns really did mostly land on numbers */
    oe_arena_free(a);
}

static void an_unspellable_number_is_written_as_null(void)
{
    oe_arena *a = arena_new();
    /* Computed rather than written, because there is no way to spell either of
     * these as a C constant and no reason to invite the constant folder. */
    volatile double big = DBL_MAX;
    double          inf = big * 2.0;
    double          nan = inf - inf;

    T_SLICE_IS(real_bytes(a, inf), "null");
    T_SLICE_IS(real_bytes(a, -inf), "null");
    T_SLICE_IS(real_bytes(a, nan), "null");

    oe_arena_free(a);
}

/* =============================================================================
 * 3. Shape: the two styles, and who decides key order
 * ========================================================================== */

static void one_value_has_two_encodings(void)
{
    oe_arena   *a = arena_new();
    const char *doc
        = "{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{\"code\":-32603,"
          "\"message\":\"Environment does not support MCP\",\"data\":null}}";

    /* Compact is what /ws frames are (corpus case 65). */
    T_SLICE_IS(reprint(a, doc, OE_JSON_COMPACT),
               "{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{\"code\":-32603,"
               "\"message\":\"Environment does not support MCP\",\"data\":null}}");

    /* Spaced is what WS /mcp frames are, byte for byte, from the same server in
     * the same process — corpus case 68, whose response field this is. */
    T_SLICE_IS(reprint(a, doc, OE_JSON_SPACED),
               "{\"jsonrpc\": \"2.0\", \"id\": 1, \"error\": {\"code\": -32603, "
               "\"message\": \"Environment does not support MCP\", "
               "\"data\": null}}");

    /* An empty container has no separator to space out, in either style. */
    T_SLICE_IS(reprint(a, "[{},[],{\"a\":{}}]", OE_JSON_COMPACT),
               "[{},[],{\"a\":{}}]");
    T_SLICE_IS(reprint(a, "[{},[],{\"a\":{}}]", OE_JSON_SPACED),
               "[{}, [], {\"a\": {}}]");

    /* And nothing else changes between them: no newline, no indent, no sort. */
    T_SLICE_IS(reprint(a, "[1,2,3]", OE_JSON_SPACED), "[1, 2, 3]");
    T_SLICE_IS(reprint(a, "\"x\"", OE_JSON_SPACED), "\"x\"");

    oe_arena_free(a);
}

static void key_order_belongs_to_the_caller(void)
{
    oe_arena *a = arena_new();
    oe_buf   *b = oe_buf_new(a);
    oe_jw     w;

    /* Deliberately not sorted, and deliberately not the order of the other
     * spelling below. The bytes are what the caller asked for. */
    oe_jw_init(&w, b, OE_JSON_COMPACT);
    oe_jw_obj_open(&w);
    oe_jw_key(&w, OE_STR("type"));
    oe_jw_str(&w, OE_STR("observation"));
    oe_jw_key(&w, OE_STR("data"));
    oe_jw_obj_open(&w);
    oe_jw_key(&w, OE_STR("reward"));
    oe_jw_real(&w, 0.0);
    oe_jw_key(&w, OE_STR("done"));
    oe_jw_bool(&w, false);
    oe_jw_key(&w, OE_STR("steps"));
    oe_jw_int(&w, 3);
    oe_jw_key(&w, OE_STR("note"));
    oe_jw_null(&w);
    oe_jw_obj_close(&w);
    oe_jw_obj_close(&w);
    T_EQ_INT(oe_jw_finish(&w), OE_OK);
    T_SLICE_IS(oe_buf_str(b), "{\"type\":\"observation\",\"data\":{\"reward\":0.0,"
                              "\"done\":false,\"steps\":3,\"note\":null}}");

    /* The same members, written in a different order, are different bytes.
     * There is no canonical form here and no sort waiting to impose one. */
    b = oe_buf_new(a);
    oe_jw_init(&w, b, OE_JSON_COMPACT);
    oe_jw_obj_open(&w);
    oe_jw_key(&w, OE_STR("done"));
    oe_jw_bool(&w, false);
    oe_jw_key(&w, OE_STR("reward"));
    oe_jw_real(&w, 0.0);
    oe_jw_obj_close(&w);
    T_EQ_INT(oe_jw_finish(&w), OE_OK);
    T_SLICE_IS(oe_buf_str(b), "{\"done\":false,\"reward\":0.0}");

    /* A tree keeps the order it was parsed in, duplicates included, so a
     * document read and written back is the document that arrived. */
    T_SLICE_IS(reprint(a, "{\"b\":1,\"a\":2,\"b\":3}", OE_JSON_COMPACT),
               "{\"b\":1,\"a\":2,\"b\":3}");

    oe_arena_free(a);
}

static void nesting_and_the_seven_kinds_survive_a_reprint(void)
{
    oe_arena   *a = arena_new();
    const char *doc
        = "{\"n\":null,\"t\":true,\"f\":false,\"i\":-3,\"r\":2.5,\"s\":\"x\","
          "\"a\":[1,[2,[3,{}]],{\"k\":[]}],\"o\":{\"deep\":{\"deeper\":[0.0]}}}";

    T_SLICE_IS(reprint(a, doc, OE_JSON_COMPACT),
               "{\"n\":null,\"t\":true,\"f\":false,\"i\":-3,\"r\":2.5,\"s\":\"x\","
               "\"a\":[1,[2,[3,{}]],{\"k\":[]}],\"o\":{\"deep\":{\"deeper\":[0.0]}}}");
    oe_arena_free(a);
}

/* =============================================================================
 * 4. The locale
 * ========================================================================== */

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
        printf("skip  t_json_write: no comma-decimal locale installed; the\n"
               "      locale-independence assertions could not be run. The\n"
               "      writer discards whatever separator snprintf produced and\n"
               "      emits its own '.', so there is nothing for a locale to\n"
               "      reach.\n");
        return;
    }
    /* Prove the locale took effect, so a machine that ignored setlocale cannot
     * pass this vacuously. */
    T_TRUE(localeconv()->decimal_point[0] == ',');

    a_double_is_spelled_the_way_python_spells_it();
    every_finite_double_survives_the_round_trip();
    an_integer_is_never_written_as_a_double();

    (void) setlocale(LC_NUMERIC, "C");
}

/* =============================================================================
 * 5. Refusing, rather than emitting something that is not JSON
 * ========================================================================== */

static void nesting_is_capped_on_the_way_out_too(void)
{
    oe_arena *a    = arena_new();
    oe_buf   *b    = oe_buf_new(a);
    oe_json  *root = oe__json_new(a, OE_ARR);
    oe_json  *cur  = root;
    oe_jw     w;
    int       i;

    /* Exactly at the cap: accepted, and the brackets balance. THE WRITER'S CAP
     * IS NOT THE PARSER'S — it is the parser's plus OE_JSON_ECHO_HEADROOM, so
     * that a document read at the parser's limit can still be written back
     * inside an error envelope. See OE_JW_MAX_DEPTH in wire/json_write.h. */
    T_EQ_INT(OE_JW_MAX_DEPTH, OE_JSON_MAX_DEPTH + OE_JSON_ECHO_HEADROOM);
    oe_jw_init(&w, b, OE_JSON_COMPACT);
    for (i = 0; i < OE_JW_MAX_DEPTH; i++) {
        oe_jw_arr_open(&w);
    }
    for (i = 0; i < OE_JW_MAX_DEPTH; i++) {
        oe_jw_arr_close(&w);
    }
    T_EQ_INT(oe_jw_finish(&w), OE_OK);
    T_EQ_INT(oe_buf_len(b), (size_t) OE_JW_MAX_DEPTH * 2);

    /* One over: refused, and nothing is emitted that would have to be closed
     * by a stack frame this program does not have. */
    b = oe_buf_new(a);
    oe_jw_init(&w, b, OE_JSON_COMPACT);
    for (i = 0; i <= OE_JW_MAX_DEPTH; i++) {
        oe_jw_arr_open(&w);
    }
    T_EQ_INT(oe_jw_finish(&w), OE_EDEPTH);

    /* The same cap on the tree path, which is the one that matters: a tree
     * assembled in memory was never checked by the parser, and the writer
     * recurses once per level. */
    for (i = 0; i < OE_JW_MAX_DEPTH; i++) {
        oe_json *inner = oe__json_new(a, OE_ARR);

        T_TRUE(oe__json_push(cur, oe_str_empty(), inner));
        cur = inner;
    }
    b = oe_buf_new(a);
    T_EQ_INT(oe_json_write(root, b), OE_EDEPTH);

    oe_arena_free(a);
}

static void an_exhausted_arena_is_an_error_and_not_a_crash(void)
{
    oe_arena *a = oe_arena_new(0, KIB(8));
    oe_buf   *b;
    oe_jw     w;
    int       i;

    T_TRUE(a != NULL);
    b = oe_buf_new(a);

    oe_jw_init(&w, b, OE_JSON_COMPACT);
    oe_jw_arr_open(&w);
    for (i = 0; i < 20000; i++) {
        oe_jw_str(&w, OE_STR("0123456789abcdef"));
        oe_jw_real(&w, 1.0 / 3.0);
    }
    oe_jw_arr_close(&w);

    /* The one check, at the end, exactly as a real encoder does it. Nothing
     * above this line branched on anything. */
    T_EQ_INT(oe_jw_finish(&w), OE_ENOMEM);
    T_TRUE(!oe_buf_ok(b));
    T_TRUE(!oe_jw_ok(&w));

    oe_arena_free(a);
}

static void misuse_is_reported_and_not_dereferenced(void)
{
    oe_arena *a = arena_new();
    oe_buf   *b;
    oe_jw     w;

    /* A NULL writer, a NULL buffer and a NULL tree are all a bug in the caller,
     * and none of them is a signal. */
    oe_jw_init(NULL, NULL, OE_JSON_COMPACT);
    oe_jw_obj_open(NULL);
    oe_jw_key(NULL, OE_STR("k"));
    oe_jw_int(NULL, 1);
    oe_jw_obj_close(NULL);
    T_EQ_INT(oe_jw_finish(NULL), OE_EUSAGE);
    T_TRUE(!oe_jw_ok(NULL));

    oe_jw_init(&w, NULL, OE_JSON_COMPACT);
    oe_jw_int(&w, 1);
    T_EQ_INT(oe_jw_finish(&w), OE_EUSAGE);

    b = oe_buf_new(a);
    T_EQ_INT(oe_json_write(NULL, b), OE_EUSAGE);
    T_EQ_INT(oe_json_write(oe_json_parse(a, "1", 1, NULL), NULL), OE_EUSAGE);

    /* A value inside an object with no member name in front of it. */
    b = oe_buf_new(a);
    oe_jw_init(&w, b, OE_JSON_COMPACT);
    oe_jw_obj_open(&w);
    oe_jw_int(&w, 1);
    oe_jw_obj_close(&w);
    T_EQ_INT(oe_jw_finish(&w), OE_EUSAGE);

    /* A member name inside an array, where there is nothing to name. */
    b = oe_buf_new(a);
    oe_jw_init(&w, b, OE_JSON_COMPACT);
    oe_jw_arr_open(&w);
    oe_jw_key(&w, OE_STR("k"));
    T_EQ_INT(oe_jw_finish(&w), OE_EUSAGE);

    /* Two member names in a row. */
    b = oe_buf_new(a);
    oe_jw_init(&w, b, OE_JSON_COMPACT);
    oe_jw_obj_open(&w);
    oe_jw_key(&w, OE_STR("k"));
    oe_jw_key(&w, OE_STR("j"));
    T_EQ_INT(oe_jw_finish(&w), OE_EUSAGE);

    /* A member name with no value after it. */
    b = oe_buf_new(a);
    oe_jw_init(&w, b, OE_JSON_COMPACT);
    oe_jw_obj_open(&w);
    oe_jw_key(&w, OE_STR("k"));
    oe_jw_obj_close(&w);
    T_EQ_INT(oe_jw_finish(&w), OE_EUSAGE);

    /* The wrong bracket. */
    b = oe_buf_new(a);
    oe_jw_init(&w, b, OE_JSON_COMPACT);
    oe_jw_arr_open(&w);
    oe_jw_obj_close(&w);
    T_EQ_INT(oe_jw_finish(&w), OE_EUSAGE);

    /* A container left open, which is the failure a streaming writer is most
     * likely to ship: the bytes look fine right up to the last one. */
    b = oe_buf_new(a);
    oe_jw_init(&w, b, OE_JSON_COMPACT);
    oe_jw_arr_open(&w);
    oe_jw_int(&w, 1);
    T_EQ_INT(oe_jw_finish(&w), OE_EUSAGE);

    /* Nothing at all is not an empty document; it is not a document. */
    b = oe_buf_new(a);
    oe_jw_init(&w, b, OE_JSON_COMPACT);
    T_EQ_INT(oe_jw_finish(&w), OE_EUSAGE);

    /* Two documents in one buffer. */
    b = oe_buf_new(a);
    oe_jw_init(&w, b, OE_JSON_COMPACT);
    oe_jw_int(&w, 1);
    oe_jw_int(&w, 2);
    T_EQ_INT(oe_jw_finish(&w), OE_EUSAGE);

    /* And the FIRST failure is the one reported: the depth error below happens
     * before the unbalanced bracket, and it is the one that comes back. */
    b = oe_buf_new(a);
    oe_jw_init(&w, b, OE_JSON_COMPACT);
    {
        int i;

        for (i = 0; i <= OE_JW_MAX_DEPTH; i++) {
            oe_jw_arr_open(&w);
        }
    }
    oe_jw_obj_close(&w);
    T_EQ_INT(oe_jw_finish(&w), OE_EDEPTH);

    oe_arena_free(a);
}

int main(void)
{
    T_RUN(escapes_exactly_what_the_grammar_forbids);
    T_RUN(non_ascii_goes_out_as_raw_utf8);
    T_RUN(an_interior_nul_is_a_character_and_not_an_end);
    T_RUN(a_string_that_is_not_utf8_is_refused);
    T_RUN(an_integer_is_never_written_as_a_double);
    T_RUN(a_double_is_spelled_the_way_python_spells_it);
    T_RUN(the_other_encoder_spells_a_small_real_differently);
    T_RUN(every_finite_double_survives_the_round_trip);
    T_RUN(an_unspellable_number_is_written_as_null);
    T_RUN(one_value_has_two_encodings);
    T_RUN(key_order_belongs_to_the_caller);
    T_RUN(nesting_and_the_seven_kinds_survive_a_reprint);
    T_RUN(locale_cannot_break_a_number);
    T_RUN(nesting_is_capped_on_the_way_out_too);
    T_RUN(an_exhausted_arena_is_an_error_and_not_a_crash);
    T_RUN(misuse_is_reported_and_not_dereferenced);
    return T_SUMMARY("t_json_write");
}
