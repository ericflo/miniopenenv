/* json_write.c — a value tree, or a stream of builder calls, appended to an
 * oe_buf as RFC 8259 text. The other half of json_parse.c. Not protocol; see
 * wire/json_write.h for the API and the three output styles, and wire/json.h
 * for why the two number tags must survive the round trip.
 *
 * HOW TO READ THIS FILE. Three parts, bottom-up in dependency order:
 *
 *   1. the string escaper   — twenty lines, and all of the raw-UTF-8 rule
 *   2. the double formatter — the hard part, and the only code here that calls
 *                             the C library rather than walking bytes
 *   3. the builder          — bracket, comma and colon bookkeeping, plus the
 *                             tree walk that is written in terms of it
 *
 * NOTHING HERE ALLOCATES AND NOTHING HERE RECURSES WITHOUT A BOUND. Every
 * scratch buffer is a fixed-size local whose size is a compile-time constant,
 * the only memory that grows is the caller's oe_buf, and a depth cap is applied
 * again on the way out — a tree can be built by hand deeper than any tree that
 * ever arrived. That cap is OE_JW_MAX_DEPTH, which is the parser's plus the
 * echo headroom; wire/json_write.h argues why the two numbers differ. */

#include "wire/json_write.h"

#include "wire/utf8.h"

#include <float.h>  /* DBL_MAX, for the finite test          */
#include <stdio.h>  /* snprintf, and nothing else            */
#include <stdlib.h> /* strtod, to read our own digits back   */
#include <string.h> /* memcmp, to compare doubles as bits    */

/* =============================================================================
 * 1. Strings
 *
 * THE ESCAPING RULE, WHOLE: escape `"` and `\` because the grammar has no other
 * way to write them, escape the C0 controls because the grammar forbids them
 * raw, and pass every other byte through untouched.
 *
 * "Every other byte" is the load-bearing half. A great many JSON writers escape
 * every non-ASCII character as \u sequences, which is legal and which is not
 * what the server this project reproduces does: it emits the UTF-8 bytes. A
 * captured frame carrying `héllo` is nine bytes of text between the quotes, not
 * seventeen, and a writer that produces the seventeen-byte form is producing a
 * document that MEANS the same thing and IS a different document. Byte-exact
 * comparison against captured traffic does not care about the distinction
 * between those two sentences.
 *
 * DEL (0x7f) is not escaped either. It is above 0x1f, so it is not a C0
 * control, and the grammar lets it through unescaped — as does the reference.
 * `/` is not escaped: the grammar permits `\/` and does not require it, and
 * nothing on the wire uses it.
 * ========================================================================== */

/* The five controls with a two-byte spelling, indexed by the byte itself. A
 * table rather than a switch because the claim being made is "these five and no
 * others", and a table shows the whole claim at once. Every other index is a
 * null pointer, which is the \u00XX case. */
/* clang-format off */
static const char *const OE_JW_SHORT[0x20] = {
    ['\b'] = "\\b", ['\t'] = "\\t", ['\n'] = "\\n",
    ['\f'] = "\\f", ['\r'] = "\\r"
};
/* clang-format on */

static void jw_escaped(oe_buf *out, oe_str s)
{
    static const char HEX[] = "0123456789abcdef";
    size_t            i;
    size_t            run = 0; /* start of the current pass-through run */

    oe_buf_put_char(out, '"');
    for (i = 0; i < s.n; i++) {
        unsigned char c = (unsigned char) s.p[i];
        char          u6[6];
        const char   *esc;
        size_t        esc_len = 2;

        if (c >= 0x20u && c != '"' && c != '\\') {
            /* RAW. Every byte of every multi-byte character takes this branch,
             * and that is the entire no-\u-escaping rule. */
            continue;
        }
        if (c == '"') {
            esc = "\\\"";
        } else if (c == '\\') {
            esc = "\\\\";
        } else if (OE_JW_SHORT[c] != NULL) {
            esc = OE_JW_SHORT[c];
        } else {
            /* Lower-case hex, and always four digits: this is the form CPython
             * writes, and the C0 range is what makes `\u00` a constant prefix
             * rather than a computation. */
            u6[0]   = '\\';
            u6[1]   = 'u';
            u6[2]   = '0';
            u6[3]   = '0';
            u6[4]   = HEX[c >> 4];
            u6[5]   = HEX[c & 0x0fu];
            esc     = u6;
            esc_len = 6;
        }
        if (i > run) {
            oe_buf_put(out, s.p + run, i - run);
        }
        oe_buf_put(out, esc, esc_len);
        run = i + 1;
    }
    if (s.n > run) {
        oe_buf_put(out, s.p + run, s.n - run);
    }
    oe_buf_put_char(out, '"');
}

/* =============================================================================
 * 2. Doubles — the shortest string that reads back as the same double
 *
 * WHY NOT %g, WHICH IS WHAT MOST C JSON WRITERS USE. Four reasons, and each one
 * alone is fatal here.
 *
 *   1. Its default precision is six significant digits, so 0.30000000000000004
 *      prints as 0.3 and the two are not the same number. A writer that drops
 *      digits produces output that does not mean what its input meant.
 *
 *   2. It strips the trailing zero: 2.0 prints as `2`, which the grammar calls
 *      an INTEGER. wire/json.h exists because 3 and 3.0 are two different
 *      documents; a writer that collapses them undoes the parser's whole
 *      purpose, and the server being reproduced really does put 2.0 on one of
 *      its paths and 3 on another.
 *
 *   3. Its choice between fixed and scientific notation is `exponent < -4 ||
 *      exponent >= precision` — it depends on the precision you ASKED FOR, not
 *      on the value. Raising the precision to fix (1) therefore silently moves
 *      the notation boundary: 1e15 is `1e+15` under %.15g and
 *      `1000000000000000` under %.16g. A format whose shape changes with a knob
 *      turned for an unrelated reason cannot be pinned to a captured fixture.
 *
 *   4. It writes the decimal separator LC_NUMERIC names. One setlocale in an
 *      embedder's main() and every real on the wire is spelled `1,5`, which is
 *      not a malformed number — it is a well-formed number, a comma, and a
 *      second well-formed number. The document parses and means something else.
 *
 * WHAT THIS DOES INSTEAD. Three steps, none of them clever:
 *
 *   a. Find the SHORTEST digit count that reads back as the same bits, by
 *      asking snprintf for 1, 2, ... 17 significant digits and handing each one
 *      to strtod until the bits match. This is the DEFINITION of a shortest
 *      round-trip representation rather than an algorithm for computing one,
 *      and at one real per message that is the right trade: the fast algorithms
 *      (Grisu, Ryu) are several hundred lines of correctness a reader cannot
 *      check by eye, and this is nine lines a reader can.
 *
 *   b. Take the digits and the decimal exponent back out of that rendering,
 *      ignoring whatever byte or bytes the locale used as a separator.
 *
 *   c. Re-emit them with our own '.', choosing fixed or scientific notation
 *      from the VALUE's exponent — never from a precision. WHICH threshold, and
 *      whether a one-digit exponent is padded, comes from the style: the
 *      reference stack has two different float rules on two different paths and
 *      neither is negotiable, so the rule is a parameter here rather than a
 *      constant. See the table above oe_json_style in wire/json_write.h.
 *
 * THE LOCALE, WHICH IS THE SUBTLE PART. snprintf writes the locale's separator
 * and strtod reads the locale's separator, so step (a) is self-consistent under
 * any locale whatsoever: whatever it wrote, it can read back. It is step (b)
 * that makes the OUTPUT locale-independent, and it does so by never copying the
 * separator at all — the digits are collected and everything between them is
 * discarded, so a separator that is a comma, or a byte we have never seen, or
 * two bytes long, all produce identical output. There is nothing to configure
 * and no reason to ask localeconv anything. (json_parse.c reaches the same
 * immunity from the other side: it never hands strtod a separator at all.)
 * ========================================================================== */

/* Seventeen significant digits round-trip every finite binary64 value, so the
 * search below always terminates with an answer that is at least correct. */
#define OE_JW_MAX_SIGDIG 17

/* The longest thing snprintf can write here is "-d.<16 digits>e-308", which is
 * 25 bytes and a NUL. */
#define OE_JW_NUMBUF 48

/* WHERE FIXED NOTATION ENDS, which is the whole difference between the two
 * float rules the reference stack puts on the wire. `decpt` counts digits to
 * the left of the point (see oe_jw_num below), so it is the value's exponent
 * plus one.
 *
 *   OE_JSON_COMPACT / OE_JSON_SPACED   fixed while decpt is in [-3, 16].
 *      The interpreter's own repr: 0.0001 stays fixed, 0.00001 becomes 1e-05,
 *      1e15 stays fixed at 1000000000000000.0, and 1e16 becomes 1e+16.
 *
 *   OE_JSON_COMPACT_LEAN_EXP           fixed while decpt is in [-4, 16].
 *      One decade further down, so 0.00001 stays fixed and 1e-06 is the first
 *      scientific value — and its exponent is written bare, as `1e-6`.
 *
 * The upper end is 16 in both, which is why every positive exponent this file
 * emits is at least two digits and the padding rule below can only ever change
 * a negative one. */
#define OE_JW_DECPT_MIN      (-3)
#define OE_JW_DECPT_MIN_LEAN (-4)
#define OE_JW_DECPT_MAX      16

/* A decimal number taken apart: significant digits, where the point sits among
 * them, and the sign. `decpt` counts digits to the LEFT of the point, so the
 * value is 0.<dig> x 10^decpt and 1.5 is dig="15", decpt=1. */
typedef struct {
    char dig[OE_JW_MAX_SIGDIG];
    int  ndig;
    int  decpt;
    bool neg;
} oe_jw_num;

/* Pull a "%e" rendering apart. `z` is NUL-terminated because snprintf wrote it
 * into a local; this is the one place in the program where that is true, and it
 * is true because the string never came from a peer. */
static bool jw_split(const char *z, oe_jw_num *r)
{
    size_t i     = 0;
    int    esign = 1;
    long   e     = 0;

    r->ndig  = 0;
    r->decpt = 0;
    r->neg   = false;

    if (z[i] == '-') {
        r->neg = true;
        i++;
    }
    /* Digits only. Whatever sits between them is this locale's decimal
     * separator; it is dropped rather than translated, which is why its
     * spelling and its length do not matter. */
    for (; z[i] != '\0' && z[i] != 'e' && z[i] != 'E'; i++) {
        if (oe_is_digit(z[i]) && r->ndig < OE_JW_MAX_SIGDIG) {
            r->dig[r->ndig++] = z[i];
        }
    }
    if (z[i] != 'e' && z[i] != 'E') {
        return false;
    }
    i++;
    if (z[i] == '-') {
        esign = -1;
        i++;
    } else if (z[i] == '+') {
        i++;
    }
    if (!oe_is_digit(z[i])) {
        return false;
    }
    for (; oe_is_digit(z[i]); i++) {
        if (e < 100000L) { /* binary64 tops out at 3 digits; this is slack */
            e = e * 10 + (z[i] - '0');
        }
    }
    if (z[i] != '\0' || r->ndig == 0) {
        return false;
    }
    /* A trailing zero in the significand changes no value and no round trip.
     * The search below cannot produce one — a form ending in zero would have
     * round-tripped one digit earlier — but the seventeen-digit fallback can. */
    while (r->ndig > 1 && r->dig[r->ndig - 1] == '0') {
        r->ndig--;
    }
    r->decpt = (int) (esign * e) + 1;
    return true;
}

static bool jw_shortest(double d, oe_jw_num *r)
{
    char buf[OE_JW_NUMBUF];
    int  prec;

    for (prec = 0; prec < OE_JW_MAX_SIGDIG; prec++) {
        double back;
        int    n = snprintf(buf, sizeof buf, "%.*e", prec, d);

        if (n < 0 || (size_t) n >= sizeof buf) {
            return false;
        }
        back = strtod(buf, NULL);
        /* The BITS, not the value. `-0.0 == 0.0` is true in C and false on the
         * wire, where one is spelled -0.0 and the other 0.0. */
        if (memcmp(&back, &d, sizeof d) == 0) {
            break;
        }
    }
    /* Leaving the loop without a match leaves `buf` holding the seventeen-digit
     * form, which is the right thing to emit anyway: seventeen digits round-trip
     * every finite binary64 on a correctly rounded implementation, so arriving
     * here means this platform's printf or strtod is not one, and the longest
     * candidate is the conservative answer. */
    return jw_split(buf, r);
}

/* `min_digits` of 2 pads a one-digit exponent with a leading zero, which is
 * what both C's %e and the interpreter's repr do (`1e-06`). Of 1 it writes the
 * exponent as it is (`1e-6`), which is what the other encoder does. */
static void jw_put_exp(oe_buf *out, int e, int min_digits)
{
    char t[8];
    int  k = 0;

    do {
        t[k++] = (char) ('0' + e % 10);
        e /= 10;
    } while (e != 0);
    while (k < min_digits) {
        t[k++] = '0';
    }
    while (k > 0) {
        k--;
        oe_buf_put_char(out, t[k]);
    }
}

/* Returns false only when the C library did something it is not allowed to do;
 * the caller turns that into a latched error rather than into silence. */
static bool jw_put_real(oe_buf *out, double d, oe_json_style style)
{
    bool      lean = (style == OE_JSON_COMPACT_LEAN_EXP);
    int       decpt_min  = lean ? OE_JW_DECPT_MIN_LEAN : OE_JW_DECPT_MIN;
    int       exp_digits = lean ? 1 : 2;
    oe_jw_num r;
    int       i;

    /* RFC 8259 section 6 has no production for an infinity and none for a NaN.
     * CPython's json emits the bare tokens `Infinity` and `NaN`, which are not
     * JSON: a reader written to the grammar rejects the token and loses the
     * whole document with it. `null` is the one spelling every reader accepts,
     * and "no number here" is what an unrepresentable number means. */
    if (!(d == d) || d > DBL_MAX || d < -DBL_MAX) {
        oe_buf_put_cstr(out, "null");
        return true;
    }
    if (!jw_shortest(d, &r)) {
        return false;
    }

    if (r.neg) {
        oe_buf_put_char(out, '-');
    }
    if (r.decpt < decpt_min || r.decpt > OE_JW_DECPT_MAX) {
        int e = r.decpt - 1; /* d.ddd x 10^e */

        oe_buf_put_char(out, r.dig[0]);
        if (r.ndig > 1) {
            oe_buf_put_char(out, '.');
            oe_buf_put(out, r.dig + 1, (size_t) (r.ndig - 1));
        }
        oe_buf_put_char(out, 'e');
        oe_buf_put_char(out, e < 0 ? '-' : '+');
        jw_put_exp(out, e < 0 ? -e : e, exp_digits);
    } else if (r.decpt <= 0) {
        oe_buf_put_cstr(out, "0.");
        for (i = 0; i < -r.decpt; i++) {
            oe_buf_put_char(out, '0');
        }
        oe_buf_put(out, r.dig, (size_t) r.ndig);
    } else if (r.decpt >= r.ndig) {
        oe_buf_put(out, r.dig, (size_t) r.ndig);
        for (i = r.ndig; i < r.decpt; i++) {
            oe_buf_put_char(out, '0');
        }
        /* THE FORCED ".0". Every branch above this one has already written a
         * point; this is the branch where the value is integral, and it is the
         * branch that keeps 2.0 from going out as 2. */
        oe_buf_put_cstr(out, ".0");
    } else {
        oe_buf_put(out, r.dig, (size_t) r.decpt);
        oe_buf_put_char(out, '.');
        oe_buf_put(out, r.dig + r.decpt, (size_t) (r.ndig - r.decpt));
    }
    return true;
}

/* =============================================================================
 * 3. The builder
 *
 * One level of state per open container and nothing else. `started` is whether
 * a comma is owed before the next item, `keyed` is whether an object is
 * presently sitting between a key and its value, and `kind` is what a closing
 * bracket has to match. Those three answer every question the writer has.
 *
 * Every entry point begins by testing the latch and returns having written
 * nothing if it is set. That is what lets a caller write forty appends in a row
 * with no error branch and ask once, at the end, whether any of them happened —
 * the same bargain oe_buf makes, for the same reason.
 * ========================================================================== */

enum { OE_JW_TOP = 0, OE_JW_OBJ = 1, OE_JW_ARR = 2 };

static bool jw_live(const oe_jw *w)
{
    return w != NULL && w->err == OE_OK;
}

/* Latch the FIRST failure. A later one is a consequence, and reporting the
 * consequence instead of the cause is how a diagnostic becomes useless. */
static void jw_fail(oe_jw *w, oe_err e)
{
    if (w != NULL && w->err == OE_OK) {
        w->err = e;
    }
}

static void jw_comma(oe_jw *w)
{
    if (w->lv[w->depth].started) {
        oe_buf_put_char(w->out, ',');
        if (w->style == OE_JSON_SPACED) {
            oe_buf_put_char(w->out, ' ');
        }
    }
}

/* Called by every value writer, and by nothing else. False means "do not write
 * the value": either the writer has already failed, or writing here would
 * produce something that is not JSON. */
static bool jw_begin_value(oe_jw *w)
{
    oe_jw_level *l;

    if (!jw_live(w)) {
        return false;
    }
    l = &w->lv[w->depth];
    if (l->kind == OE_JW_OBJ) {
        if (!l->keyed) {
            jw_fail(w, OE_EUSAGE); /* a value with no member name */
            return false;
        }
        l->keyed = false; /* oe_jw_key already wrote this member's comma */
    } else {
        if (l->kind == OE_JW_TOP && l->started) {
            jw_fail(w, OE_EUSAGE); /* two documents, one buffer */
            return false;
        }
        jw_comma(w);
    }
    l->started = true;
    return true;
}

/* Shared by oe_jw_str and oe_jw_key, so a key is validated exactly as a value
 * is. A key is a string; nothing about it is safer. */
static bool jw_put_checked_string(oe_jw *w, oe_str s)
{
    /* SAFETY: a text frame carrying malformed UTF-8 obliges the peer to drop
     * the connection (RFC 6455 section 8.1), so one bad byte from a caller
     * costs the whole session. Refusing here turns that into an error the
     * caller can answer with a well-formed frame. Strings that came from
     * json_parse.c are already known good; this catches the ones that did not.
     */
    if (!oe_utf8_valid(s.p, s.n)) {
        jw_fail(w, OE_EUTF8);
        return false;
    }
    jw_escaped(w->out, s);
    return true;
}

void oe_jw_init(oe_jw *w, oe_buf *out, oe_json_style style)
{
    if (w == NULL) {
        return;
    }
    w->out           = out;
    w->style         = style;
    w->err           = (out == NULL) ? OE_EUSAGE : OE_OK;
    w->depth         = 0;
    w->lv[0].kind    = OE_JW_TOP;
    w->lv[0].started = false;
    w->lv[0].keyed   = false;
}

bool oe_jw_ok(const oe_jw *w)
{
    return jw_live(w) && oe_buf_ok(w->out);
}

oe_err oe_jw_finish(oe_jw *w)
{
    if (w == NULL) {
        return OE_EUSAGE;
    }
    if (w->err == OE_OK && w->depth != 0) {
        w->err = OE_EUSAGE; /* a container was never closed */
    }
    if (w->err == OE_OK && !w->lv[0].started) {
        w->err = OE_EUSAGE; /* an empty document is not a document */
    }
    /* Last, because it is the only one that is not the caller's fault and the
     * caller's fault is the more useful thing to report. */
    if (w->err == OE_OK && !oe_buf_ok(w->out)) {
        w->err = OE_ENOMEM;
    }
    return w->err;
}

static void jw_open(oe_jw *w, unsigned char kind, char bracket)
{
    if (!jw_live(w)) {
        return;
    }
    /* SAFETY: the cap json_parse.c applies on the way in, PLUS the echo
     * headroom argued at OE_JW_MAX_DEPTH, applied again on the way out. A tree
     * assembled in memory is not bounded by anything a parser checked, and
     * oe_jw_json below recurses once per level. The headroom is what lets a
     * value read at the parser's limit be written back inside an envelope. */
    if (w->depth >= OE_JW_MAX_DEPTH) {
        jw_fail(w, OE_EDEPTH);
        return;
    }
    if (!jw_begin_value(w)) {
        return;
    }
    oe_buf_put_char(w->out, bracket);
    w->depth++;
    w->lv[w->depth].kind    = kind;
    w->lv[w->depth].started = false;
    w->lv[w->depth].keyed   = false;
}

static void jw_close(oe_jw *w, unsigned char kind, char bracket)
{
    if (!jw_live(w)) {
        return;
    }
    if (w->depth <= 0 || w->lv[w->depth].kind != kind || w->lv[w->depth].keyed) {
        jw_fail(w, OE_EUSAGE);
        return;
    }
    oe_buf_put_char(w->out, bracket);
    w->depth--;
}

void oe_jw_obj_open(oe_jw *w)
{
    jw_open(w, OE_JW_OBJ, '{');
}

void oe_jw_obj_close(oe_jw *w)
{
    jw_close(w, OE_JW_OBJ, '}');
}

void oe_jw_arr_open(oe_jw *w)
{
    jw_open(w, OE_JW_ARR, '[');
}

void oe_jw_arr_close(oe_jw *w)
{
    jw_close(w, OE_JW_ARR, ']');
}

void oe_jw_key(oe_jw *w, oe_str key)
{
    oe_jw_level *l;

    if (!jw_live(w)) {
        return;
    }
    l = &w->lv[w->depth];
    if (l->kind != OE_JW_OBJ || l->keyed) {
        jw_fail(w, OE_EUSAGE);
        return;
    }
    jw_comma(w);
    if (!jw_put_checked_string(w, key)) {
        return;
    }
    oe_buf_put_char(w->out, ':');
    if (w->style == OE_JSON_SPACED) {
        oe_buf_put_char(w->out, ' ');
    }
    l->keyed = true;
}

void oe_jw_null(oe_jw *w)
{
    if (jw_begin_value(w)) {
        oe_buf_put_cstr(w->out, "null");
    }
}

void oe_jw_bool(oe_jw *w, bool v)
{
    if (jw_begin_value(w)) {
        oe_buf_put_cstr(w->out, v ? "true" : "false");
    }
}

void oe_jw_int(oe_jw *w, int64_t v)
{
    if (jw_begin_value(w)) {
        oe_buf_put_i64(w->out, v);
    }
}

void oe_jw_real(oe_jw *w, double v)
{
    if (!jw_begin_value(w)) {
        return;
    }
    if (!jw_put_real(w->out, v, w->style)) {
        /* Unreachable on a hosted C99 implementation: it means snprintf refused
         * a fifteen-byte format into a forty-eight-byte buffer. Latched rather
         * than assumed away, because a serialiser that quietly writes nothing
         * is worse than one that says it could not. */
        jw_fail(w, OE_EUSAGE);
    }
}

void oe_jw_str(oe_jw *w, oe_str s)
{
    if (jw_begin_value(w)) {
        (void) jw_put_checked_string(w, s);
    }
}

void oe_jw_json(oe_jw *w, const oe_json *v)
{
    size_t i;

    if (!jw_live(w)) {
        return; /* also what stops the recursion once the depth cap latches */
    }
    if (v == NULL) {
        jw_fail(w, OE_EUSAGE);
        return;
    }
    OE_JSON_GUARD(v);

    switch (v->kind) {
    case OE_NULL:
        oe_jw_null(w);
        break;
    case OE_BOOL:
        oe_jw_bool(w, v->as.b);
        break;
    case OE_INT:
        oe_jw_int(w, v->as.i);
        break;
    case OE_REAL:
        oe_jw_real(w, v->as.d);
        break;
    case OE_STR:
        oe_jw_str(w, v->as.s);
        break;
    case OE_ARR:
        oe_jw_arr_open(w);
        for (i = 0; i < v->as.coll.len; i++) {
            oe_jw_json(w, v->as.coll.at[i].val);
        }
        oe_jw_arr_close(w);
        break;
    case OE_OBJ:
        /* Insertion order, member by member, with no sort and no lookup. A
         * document that is read and written back comes out as it went in,
         * duplicate keys and all, which is what makes a byte diff against
         * captured traffic mean something. */
        oe_jw_obj_open(w);
        for (i = 0; i < v->as.coll.len; i++) {
            oe_jw_key(w, v->as.coll.at[i].key);
            oe_jw_json(w, v->as.coll.at[i].val);
        }
        oe_jw_obj_close(w);
        break;
    }
}

oe_err oe_json_write_style(const oe_json *v, oe_buf *out, oe_json_style style)
{
    oe_jw w;

    oe_jw_init(&w, out, style);
    oe_jw_json(&w, v);
    return oe_jw_finish(&w);
}

oe_err oe_json_write(const oe_json *v, oe_buf *out)
{
    return oe_json_write_style(v, out, OE_JSON_COMPACT);
}
