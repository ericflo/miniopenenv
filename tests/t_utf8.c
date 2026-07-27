/* t_utf8.c — Markus Kuhn's UTF-8 decoder stress corpus, written out inline, and
 * the one property no corpus can state: the answer must not depend on where the
 * byte stream was cut.
 *
 * The vectors are the numbered cases from Kuhn's "UTF-8 decoder capability and
 * stress test", sections 1 through 5, transcribed as byte literals rather than
 * downloaded — a test that fetches its own inputs is a test that fails on an
 * aeroplane. Each vector keeps its Kuhn number so that a failure can be looked
 * up; a number suffixed `+` is not his, it is one this file adds where his
 * vector proves less than it looks (see 3.3). Everything after the corpus tests
 * what a corpus cannot: the incremental behaviour, the decoder/encoder pair,
 * and surrogate pairs. */

#include "t.h"
#include "wire/utf8.h"

#include <stdint.h>

typedef struct {
    const char *name;  /* the Kuhn case number, and what it is */
    const char *bytes;
    size_t      len;   /* explicit: two of the vectors contain a NUL */
    bool        ok;
} oe_t_vec;

#define VEC(nm, lit, valid) { nm, lit, sizeof(lit) - 1, valid }
#define COUNT(a)            (sizeof(a) / sizeof((a)[0]))

/* Assigning the harness's case name per vector costs nothing and turns "a
 * vector failed" into "case 4.2.3 failed". */
static void check(const oe_t_vec *v, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        oe_t_case = v[i].name;
        T_TRUE(oe_utf8_valid(v[i].bytes, v[i].len) == v[i].ok);
    }
}

/* --- Kuhn 1: something that must survive ---------------------------------- */

static const oe_t_vec correct[] = {
    VEC("1     the empty message", "", true),
    VEC("1     ASCII", "The quick brown fox.", true),
    VEC("1     Greek kosme", "\xce\xba\xe1\xbd\xb9\xcf\x83\xce\xbc\xce\xb5", true),
    /* A UTF-8 string may contain a NUL; it is code point U+0000 like any other.
     * This is why every string in this program carries a length. */
    VEC("1     interior NUL", "a\x00" "b", true),
};

static void kuhn_1_correct_text(void)
{
    check(correct, COUNT(correct));
}

/* --- Kuhn 2: boundary conditions ------------------------------------------ */

static const oe_t_vec boundary[] = {
    /* 2.1 first possible sequence of each length */
    VEC("2.1.1 U+0000", "\x00", true),
    VEC("2.1.2 U+0080", "\xc2\x80", true),
    VEC("2.1.3 U+0800", "\xe0\xa0\x80", true),
    VEC("2.1.4 U+10000", "\xf0\x90\x80\x80", true),
    VEC("2.1.5 5-byte form", "\xf8\x88\x80\x80\x80", false),
    VEC("2.1.6 6-byte form", "\xfc\x84\x80\x80\x80\x80", false),

    /* 2.2 last possible sequence of each length */
    VEC("2.2.1 U+007F", "\x7f", true),
    VEC("2.2.2 U+07FF", "\xdf\xbf", true),
    VEC("2.2.3 U+FFFF", "\xef\xbf\xbf", true),
    VEC("2.2.4 U+1FFFFF (5-byte)", "\xf7\xbf\xbf\xbf", false),
    VEC("2.2.5 U+3FFFFFF (5-byte)", "\xfb\xbf\xbf\xbf\xbf", false),
    VEC("2.2.6 U+7FFFFFFF (6-byte)", "\xfd\xbf\xbf\xbf\xbf\xbf", false),

    /* 2.3 the two edges that matter: either side of the surrogate block, and
     * either side of the top of Unicode. One byte apart, opposite answers. */
    VEC("2.3.1 U+D7FF just below surrogates", "\xed\x9f\xbf", true),
    VEC("2.3.2 U+E000 just above surrogates", "\xee\x80\x80", true),
    VEC("2.3.3 U+FFFD replacement character", "\xef\xbf\xbd", true),
    VEC("2.3.4 U+10FFFF the last one", "\xf4\x8f\xbf\xbf", true),
    VEC("2.3.5 U+110000 one past the end", "\xf4\x90\x80\x80", false),
};

static void kuhn_2_boundary_conditions(void)
{
    check(boundary, COUNT(boundary));
}

/* --- Kuhn 3: malformed sequences ------------------------------------------ */

static const oe_t_vec malformed[] = {
    /* 3.1 continuation bytes with nothing to continue */
    VEC("3.1.1 lone 0x80", "\x80", false),
    VEC("3.1.2 lone 0xBF", "\xbf", false),
    VEC("3.1.3 two continuations", "\x80\xbf", false),
    VEC("3.1.4 three continuations", "\x80\xbf\x80", false),
    VEC("3.1.5 four continuations", "\x80\xbf\x80\xbf", false),

    /* 3.2 a lead byte followed by something that is not a continuation */
    VEC("3.2.1 2-byte lead + space", "\xc2 ", false),
    VEC("3.2.2 3-byte lead + space", "\xe1 ", false),
    VEC("3.2.3 4-byte lead + space", "\xf1 ", false),

    /* 3.3 the last continuation byte missing, as Kuhn wrote them */
    VEC("3.3.1 C0", "\xc0", false),
    VEC("3.3.2 E0 80", "\xe0\x80", false),
    VEC("3.3.3 F0 80 80", "\xf0\x80\x80", false),
    VEC("3.3.4 F8 80 80 80", "\xf8\x80\x80\x80", false),
    VEC("3.3.5 FC 80 80 80 80", "\xfc\x80\x80\x80\x80", false),
    VEC("3.3.6 DF", "\xdf", false),
    VEC("3.3.7 EF BF", "\xef\xbf", false),
    VEC("3.3.8 F7 BF BF", "\xf7\xbf\xbf", false),
    VEC("3.3.9 FB BF BF BF", "\xfb\xbf\xbf\xbf", false),
    VEC("3.3.10 FD BF BF BF BF", "\xfd\xbf\xbf\xbf\xbf", false),

    /* 3.3+ Half of Kuhn's 3.3 vectors are overlong or out of range as WELL as
     * truncated, so rejecting them proves nothing about truncation — the first
     * byte already decides. These are the same sequences in shortest form, and
     * they are what makes oe_utf8_pending load-bearing: every feed returns
     * OE_OK, and the character is still unfinished when the message ends. */
    VEC("3.3+  U+0080 truncated", "\xc2", false),
    VEC("3.3+  U+0800 truncated", "\xe0\xa0", false),
    VEC("3.3+  U+10000 truncated", "\xf0\x90\x80", false),
    VEC("3.3+  U+10FFFF truncated", "\xf4\x8f\xbf", false),

    /* 3.4 all ten of the 3.3 sequences, concatenated */
    VEC("3.4   concatenated truncations",
        "\xc0\xe0\x80\xf0\x80\x80\xf8\x80\x80\x80\xfc\x80\x80\x80\x80"
        "\xdf\xef\xbf\xf7\xbf\xbf\xfb\xbf\xbf\xbf\xfd\xbf\xbf\xbf\xbf", false),
    VEC("3.4+  the shortest-form truncations, concatenated",
        "\xc2\xe0\xa0\xf0\x90\x80\xf4\x8f\xbf", false),

    /* 3.5 bytes that cannot appear in UTF-8 at all */
    VEC("3.5.1 0xFE", "\xfe", false),
    VEC("3.5.2 0xFF", "\xff", false),
    VEC("3.5.3 0xFE 0xFE 0xFF 0xFF", "\xfe\xfe\xff\xff", false),
};

static void kuhn_3_malformed_sequences(void)
{
    check(malformed, COUNT(malformed));
}

/* --- Kuhn 4: overlong encodings -------------------------------------------
 * The security section of the corpus. An overlong form spells an ASCII
 * character in two, three or four bytes, so a filter that looks for the literal
 * byte 0x2F ('/') or 0x00 does not see it, while a decoder downstream produces
 * it. Rejecting these is not pedantry; it is the entire reason RFC 3629 says
 * "shortest form". */

static const oe_t_vec overlong[] = {
    /* 4.1 overlong '/' */
    VEC("4.1.1 C0 AF", "\xc0\xaf", false),
    VEC("4.1.2 E0 80 AF", "\xe0\x80\xaf", false),
    VEC("4.1.3 F0 80 80 AF", "\xf0\x80\x80\xaf", false),
    VEC("4.1.4 F8 80 80 80 AF", "\xf8\x80\x80\x80\xaf", false),
    VEC("4.1.5 FC 80 80 80 80 AF", "\xfc\x80\x80\x80\x80\xaf", false),
    VEC("4.1.x the shortest form of '/' is fine", "/", true),

    /* 4.2 the largest overlong form of each length */
    VEC("4.2.1 C1 BF", "\xc1\xbf", false),
    VEC("4.2.2 E0 9F BF", "\xe0\x9f\xbf", false),
    VEC("4.2.3 F0 8F BF BF", "\xf0\x8f\xbf\xbf", false),
    VEC("4.2.4 F8 87 BF BF BF", "\xf8\x87\xbf\xbf\xbf", false),
    VEC("4.2.5 FC 83 BF BF BF BF", "\xfc\x83\xbf\xbf\xbf\xbf", false),

    /* 4.3 overlong NUL — the one that walks past a C string terminator check */
    VEC("4.3.1 C0 80", "\xc0\x80", false),
    VEC("4.3.2 E0 80 80", "\xe0\x80\x80", false),
    VEC("4.3.3 F0 80 80 80", "\xf0\x80\x80\x80", false),
    VEC("4.3.4 F8 80 80 80 80", "\xf8\x80\x80\x80\x80", false),
    VEC("4.3.5 FC 80 80 80 80 80", "\xfc\x80\x80\x80\x80\x80", false),
};

static void kuhn_4_overlong_encodings(void)
{
    check(overlong, COUNT(overlong));
}

/* --- Kuhn 5: illegal code positions --------------------------------------- */

static const oe_t_vec illegal[] = {
    /* 5.1 single UTF-16 surrogates. UTF-8 has no encoding for these: they exist
     * only as an artefact of UTF-16's escape mechanism. Bytes that spell one
     * are WTF-8, and a text frame carrying them must be refused. */
    VEC("5.1.1 U+D800", "\xed\xa0\x80", false),
    VEC("5.1.2 U+DB7F", "\xed\xad\xbf", false),
    VEC("5.1.3 U+DB80", "\xed\xae\x80", false),
    VEC("5.1.4 U+DBFF", "\xed\xaf\xbf", false),
    VEC("5.1.5 U+DC00", "\xed\xb0\x80", false),
    VEC("5.1.6 U+DF80", "\xed\xbe\x80", false),
    VEC("5.1.7 U+DFFF", "\xed\xbf\xbf", false),

    /* 5.2 paired surrogates, i.e. CESU-8: the pair is a legal UTF-16 pair, and
     * encoding each half separately is still not UTF-8. */
    VEC("5.2.1 U+D800 U+DC00", "\xed\xa0\x80\xed\xb0\x80", false),
    VEC("5.2.2 U+D800 U+DFFF", "\xed\xa0\x80\xed\xbf\xbf", false),
    VEC("5.2.3 U+DB7F U+DC00", "\xed\xad\xbf\xed\xb0\x80", false),
    VEC("5.2.4 U+DBFF U+DFFF", "\xed\xaf\xbf\xed\xbf\xbf", false),

    /* 5.3 noncharacters. Kuhn lists them for completeness; they are WELL-FORMED
     * UTF-8 and this file accepts them. Filtering code points a peer is allowed
     * to send is an application's decision, and a transport that makes it is a
     * transport that silently corrupts somebody's test data. */
    VEC("5.3.1 U+FFFE", "\xef\xbf\xbe", true),
    VEC("5.3.2 U+FFFF", "\xef\xbf\xbf", true),
    VEC("5.3.3 U+FDD0", "\xef\xb7\x90", true),
};

static void kuhn_5_illegal_code_positions(void)
{
    check(illegal, COUNT(illegal));
}

/* --- exhaustive sweeps -----------------------------------------------------
 * Cheap, and they settle the 3.1 and 3.2 families completely rather than by
 * sample: Kuhn lists representatives, a loop can list all of them. */

static void every_byte_alone(void)
{
    unsigned b;
    char     run[64];

    for (b = 0; b < 256u; b++) {
        char c = (char) (unsigned char) b;
        /* Only the 128 ASCII bytes are a whole message on their own. */
        T_TRUE(oe_utf8_valid(&c, 1) == (b < 0x80u));
    }

    /* 3.1.9: all 64 continuation bytes in a row, none of them continuing
     * anything. The first one already decides it. */
    for (b = 0; b < 64u; b++) {
        run[b] = (char) (unsigned char) (0x80u + b);
    }
    T_TRUE(!oe_utf8_valid(run, sizeof run));
}

static void every_lead_byte_needs_a_real_continuation(void)
{
    /* 3.2.1 through 3.2.5, exhaustively: every byte that could open a multi-
     * byte sequence, followed by a space, which never continues one. */
    unsigned b;
    for (b = 0xC0u; b < 256u; b++) {
        char pair[2];
        pair[0] = (char) (unsigned char) b;
        pair[1] = ' '; /* 0x20 */
        T_TRUE(!oe_utf8_valid(pair, 2));
    }
}

/* --- the reason this file exists ------------------------------------------ */

static void a_character_cut_in_half_by_a_frame_boundary(void)
{
    /* U+1F4A9 is four bytes. A sender may put the first two in one text frame
     * and the last two in the next, and the message is valid UTF-8. A validator
     * that runs per frame calls the first half invalid (it ends mid-character)
     * and the second half invalid too (it opens with a continuation byte), and
     * closes a healthy connection with 1007. This is that case, spelled out. */
    static const char cp[] = "\xf0\x9f\x92\xa9";
    size_t            cut;

    for (cut = 0; cut <= 4; cut++) {
        oe_utf8 v;
        oe_utf8_init(&v);

        T_EQ_INT(oe_utf8_feed(&v, cp, cut), OE_OK);
        /* Mid-character between the frames — and knowing that is the point. */
        T_TRUE(oe_utf8_pending(&v) == (cut != 0 && cut != 4));

        T_EQ_INT(oe_utf8_feed(&v, cp + cut, 4 - cut), OE_OK);
        T_TRUE(!oe_utf8_pending(&v));
    }
}

static void one_byte_at_a_time_is_the_same_as_all_at_once(void)
{
    static const char greek[] = "\xce\xba\xe1\xbd\xb9\xcf\x83\xce\xbc\xce\xb5";
    oe_utf8           v;
    size_t            i;

    oe_utf8_init(&v);
    for (i = 0; i < sizeof(greek) - 1; i++) {
        T_EQ_INT(oe_utf8_feed(&v, greek + i, 1), OE_OK);
    }
    T_TRUE(!oe_utf8_pending(&v));
}

static void no_cut_changes_the_answer(void)
{
    /* The corpus again, but split at every offset. A stateless validator passes
     * every test above and fails this one, which is the whole argument for the
     * three bytes of state in oe_utf8. */
    static const struct {
        const oe_t_vec *v;
        size_t          n;
    } sections[] = {
        { correct, COUNT(correct) },     { boundary, COUNT(boundary) },
        { malformed, COUNT(malformed) }, { overlong, COUNT(overlong) },
        { illegal, COUNT(illegal) },
    };
    size_t s;

    for (s = 0; s < COUNT(sections); s++) {
        size_t i;
        for (i = 0; i < sections[s].n; i++) {
            const oe_t_vec *t = &sections[s].v[i];
            size_t          cut;
            oe_t_case = t->name;
            for (cut = 0; cut <= t->len; cut++) {
                oe_utf8 v;
                bool    ok;
                oe_utf8_init(&v);
                ok = oe_utf8_feed(&v, t->bytes, cut) == OE_OK
                     && oe_utf8_feed(&v, t->bytes + cut, t->len - cut) == OE_OK
                     && !oe_utf8_pending(&v);
                T_TRUE(ok == t->ok);
            }
        }
    }
}

static void an_incomplete_character_is_only_an_error_at_the_end(void)
{
    /* The distinction the caller owns: three bytes of a four-byte character are
     * a legal PREFIX (OE_OK, pending) and an illegal MESSAGE. Only the caller
     * knows which one it is holding, which is why oe_utf8_feed does not guess. */
    oe_utf8 v;

    oe_utf8_init(&v);
    T_EQ_INT(oe_utf8_feed(&v, "\xf0\x9f\x92", 3), OE_OK);
    T_TRUE(oe_utf8_pending(&v));
    T_TRUE(!oe_utf8_valid("\xf0\x9f\x92", 3));

    /* And a failure is a failure immediately, not at the end: the second byte
     * of this one is already impossible. */
    oe_utf8_init(&v);
    T_EQ_INT(oe_utf8_feed(&v, "\xf0\x80", 2), OE_EUTF8);
}

/* --- the decoder and the encoder ------------------------------------------ */

static void decode_and_encode_agree_about_every_edge(void)
{
    static const struct {
        uint32_t cp;
        size_t   len;
    } cases[] = {
        { 0x000000u, 1 }, { 0x00007Fu, 1 }, { 0x000080u, 2 }, { 0x0007FFu, 2 },
        { 0x000800u, 3 }, { 0x00D7FFu, 3 }, { 0x00E000u, 3 }, { 0x00FFFFu, 3 },
        { 0x010000u, 4 }, { 0x01F4A9u, 4 }, { 0x10FFFFu, 4 },
    };
    size_t i;

    for (i = 0; i < COUNT(cases); i++) {
        char     buf[OE_UTF8_MAX_BYTES];
        uint32_t back = 0xFFFFFFFFu;

        T_EQ_INT(oe_utf8_len(cases[i].cp), cases[i].len);
        T_EQ_INT(oe_utf8_encode(cases[i].cp, buf), cases[i].len);
        /* What the encoder writes, the validator must accept: the two are one
         * table read in opposite directions, and this is where that is checked. */
        T_TRUE(oe_utf8_valid(buf, cases[i].len));
        T_EQ_INT(oe_utf8_decode(buf, cases[i].len, &back), cases[i].len);
        T_TRUE(back == cases[i].cp);
    }
}

static void the_encoder_refuses_what_the_validator_refuses(void)
{
    char buf[OE_UTF8_MAX_BYTES];

    T_TRUE(!oe_utf8_cp_is_scalar(0xD800u));
    T_TRUE(!oe_utf8_cp_is_scalar(0xDFFFu));
    T_TRUE(!oe_utf8_cp_is_scalar(0x110000u));
    T_TRUE(oe_utf8_cp_is_scalar(0xFFFEu)); /* a noncharacter is still a scalar */

    /* Zero bytes written, and nothing written into buf. WTF-8 does not get onto
     * a wire through this function. */
    T_EQ_INT(oe_utf8_encode(0xD800u, buf), 0);
    T_EQ_INT(oe_utf8_encode(0xDC00u, buf), 0);
    T_EQ_INT(oe_utf8_encode(0x110000u, buf), 0);
    T_EQ_INT(oe_utf8_encode(0xFFFFFFFFu, buf), 0);
    T_EQ_INT(oe_utf8_len(0xD800u), 0);
}

static void the_decoder_reports_bytes_used_and_zero_for_everything_else(void)
{
    uint32_t cp = 0;

    T_EQ_INT(oe_utf8_decode("A", 1, &cp), 1);
    T_TRUE(cp == 0x41u);
    T_EQ_INT(oe_utf8_decode("\xc3\xa9", 2, &cp), 2);
    T_TRUE(cp == 0xE9u);
    /* Decoding stops at the character; trailing bytes are the caller's loop. */
    T_EQ_INT(oe_utf8_decode("\xc3\xa9z", 3, &cp), 2);

    T_EQ_INT(oe_utf8_decode("", 0, &cp), 0);
    T_EQ_INT(oe_utf8_decode("\xf0\x9f\x92", 3, &cp), 0);  /* a prefix, not one */
    T_EQ_INT(oe_utf8_decode("\xed\xa0\x80", 3, &cp), 0);  /* surrogate         */
    T_EQ_INT(oe_utf8_decode("\xc0\xaf", 2, &cp), 0);      /* overlong          */
    T_EQ_INT(oe_utf8_decode("\x80", 1, &cp), 0);          /* continuation      */
}

/* --- the JSON escape ------------------------------------------------------- */

static void a_surrogate_pair_is_one_character(void)
{
    /* What a JSON reader does with the six-byte escape \\uD83D followed by the
     * six-byte escape \\uDCA9: two UTF-16 code units in, four UTF-8 bytes out.
     * Note the ratio — twelve bytes of input, four of output. An escaped string
     * always shrinks, which is why the string cap can be applied to the raw
     * input length without a second check after unescaping. */
    uint32_t cp  = 0;
    char     buf[OE_UTF8_MAX_BYTES];

    T_TRUE(oe_utf16_is_high(0xD83Du));
    T_TRUE(oe_utf16_is_low(0xDCA9u));
    T_TRUE(oe_utf16_pair(0xD83Du, 0xDCA9u, &cp));
    T_TRUE(cp == 0x1F4A9u);
    T_EQ_INT(oe_utf8_encode(cp, buf), 4);
    T_EQ_MEM(buf, 4, "\xf0\x9f\x92\xa9", 4);

    /* The two ends of the pair range, which is where an off-by-one lives. */
    T_TRUE(oe_utf16_pair(0xD800u, 0xDC00u, &cp) && cp == 0x10000u);
    T_TRUE(oe_utf16_pair(0xDBFFu, 0xDFFFu, &cp) && cp == 0x10FFFFu);
}

static void a_lone_surrogate_is_not_a_character(void)
{
    /* GAP-12: a lone escape in the D800..DFFF range has no UTF-8 encoding. It
     * cannot be passed through, because echoing it would produce a text frame
     * the peer must reject. These predicates are how the JSON reader knows to
     * refuse the document instead. */
    uint32_t cp = 0xAAAAu;

    T_TRUE(!oe_utf16_is_high(0xDC00u)); /* a low unit cannot open a pair  */
    T_TRUE(!oe_utf16_is_low(0xD800u));  /* a high unit cannot close one   */
    T_TRUE(!oe_utf16_is_high(0xE000u));
    T_TRUE(!oe_utf16_is_low(0xDBFFu));

    T_TRUE(!oe_utf16_pair(0xD83Du, 0x0041u, &cp)); /* high, then a letter */
    T_TRUE(!oe_utf16_pair(0x0041u, 0xDCA9u, &cp)); /* letter, then low    */
    T_TRUE(!oe_utf16_pair(0xDCA9u, 0xD83Du, &cp)); /* the pair, backwards */
    T_TRUE(cp == 0xAAAAu);                         /* and nothing written */
}

/* --- truncation on a boundary ---------------------------------------------- */

static void truncation_never_cuts_a_character_in_half(void)
{
    static const char cp[]  = "\xf0\x9f\x92\xa9"; /* four bytes */
    static const char mix[] = "ab\xc3\xa9";       /* two ASCII, then two */

    /* Every prefix of a four-byte character truncates back to nothing. */
    T_EQ_INT(oe_utf8_truncate(cp, 0), 0);
    T_EQ_INT(oe_utf8_truncate(cp, 1), 0);
    T_EQ_INT(oe_utf8_truncate(cp, 2), 0);
    T_EQ_INT(oe_utf8_truncate(cp, 3), 0);
    T_EQ_INT(oe_utf8_truncate(cp, 4), 4);

    T_EQ_INT(oe_utf8_truncate(mix, 1), 1);
    T_EQ_INT(oe_utf8_truncate(mix, 2), 2);
    T_EQ_INT(oe_utf8_truncate(mix, 3), 2); /* cutting inside the two-byte one */
    T_EQ_INT(oe_utf8_truncate(mix, 4), 4);

    /* Whatever it returns is valid UTF-8 if the input was — the property that
     * makes it safe to send. */
    {
        size_t n;
        for (n = 0; n <= 4; n++) {
            T_TRUE(oe_utf8_valid(cp, oe_utf8_truncate(cp, n)));
            T_TRUE(oe_utf8_valid(mix, oe_utf8_truncate(mix, n)));
        }
    }
}

int main(void)
{
    T_RUN(kuhn_1_correct_text);
    T_RUN(kuhn_2_boundary_conditions);
    T_RUN(kuhn_3_malformed_sequences);
    T_RUN(kuhn_4_overlong_encodings);
    T_RUN(kuhn_5_illegal_code_positions);
    T_RUN(every_byte_alone);
    T_RUN(every_lead_byte_needs_a_real_continuation);
    T_RUN(a_character_cut_in_half_by_a_frame_boundary);
    T_RUN(one_byte_at_a_time_is_the_same_as_all_at_once);
    T_RUN(no_cut_changes_the_answer);
    T_RUN(an_incomplete_character_is_only_an_error_at_the_end);
    T_RUN(decode_and_encode_agree_about_every_edge);
    T_RUN(the_encoder_refuses_what_the_validator_refuses);
    T_RUN(the_decoder_reports_bytes_used_and_zero_for_everything_else);
    T_RUN(a_surrogate_pair_is_one_character);
    T_RUN(a_lone_surrogate_is_not_a_character);
    T_RUN(truncation_never_cuts_a_character_in_half);
    return T_SUMMARY("t_utf8");
}
