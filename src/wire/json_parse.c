/* json_parse.c — READ:13 — RFC 8259 by recursive descent, one function per production, in
 * the order the grammar in wire/json.h prints them. Not protocol; see that
 * header for why integers and reals are different tags.
 *
 * HOW TO READ THIS FILE. The first third is machinery — the diagnostic writer
 * and the two number converters — and skipping it costs nothing. The grammar
 * begins at the section headed "The grammar" and is six functions in the
 * grammar's own order:
 *
 *     ws()      value()     object()     array()     number()     string()
 *
 * That is NOT the order C wants, so the section opens with six forward
 * declarations and every helper is defined after all six. The file ends with
 * oe_json_parse; building a node and reading one back are next door in
 * wire/json.c. Each production is entered with the cursor on its first byte and
 * leaves it on the first byte after; every failure is `return err;`, which is
 * complete cleanup because the arena owns the half-built tree.
 *
 * THE HOSTILE-INPUT POSTURE, IN ONE PARAGRAPH. Every byte here came off a
 * socket, and the four things that kill JSON parsers are: unbounded recursion
 * (capped at OE_JSON_MAX_DEPTH, tested BEFORE the recursive call), unbounded
 * allocation (the arena's hard budget, plus OE_JSON_MAX_STRING), reading past
 * the end (every index is compared against the document length before use, and
 * nothing here is NUL-terminated), and integer overflow in a length or an
 * exponent (checked by division and by saturation, never after the fact). */

#include "wire/json.h"

#include "wire/bytes.h"
#include "wire/utf8.h"

#include <stdlib.h> /* strtod, and nothing else */
#include <string.h> /* memcpy, strlen           */

/* =============================================================================
 * The diagnostic writer
 *
 * A bounded writer over the caller's fixed buffer. It allocates nothing, so a
 * report of "the arena is exhausted" does not need the arena. `n` is the number
 * of bytes actually written and never reaches `cap`, so the NUL always fits —
 * this is not the snprintf convention, and nothing here returns a length it did
 * not write.
 * ========================================================================== */

/* C99 static assertion (a negative array bound is a constraint violation;
 * _Static_assert is C11): the longest text this file can produce is the
 * 48-byte property-name message plus a 3 x 20-digit position suffix, and it has
 * to fit with room for the terminator. */
typedef char oe_json_diag_buffer_is_big_enough[(OE_DIAG_MSG_MAX >= 192) ? 1 : -1];

typedef struct {
    char  *p;
    size_t cap;
    size_t n;
} oe_json_msgbuf;

static void oe_json_mb_put(oe_json_msgbuf *m, const char *s, size_t n)
{
    size_t i;

    for (i = 0; i < n && m->n + 1 < m->cap; i++) {
        m->p[m->n++] = s[i];
    }
}

static void oe_json_mb_cstr(oe_json_msgbuf *m, const char *z)
{
    oe_json_mb_put(m, z, strlen(z));
}

static void oe_json_mb_u(oe_json_msgbuf *m, size_t v)
{
    char   tmp[24]; /* 2^64 is twenty digits */
    size_t k = 0;

    do {
        tmp[k++] = (char) ('0' + (int) (v % 10u));
        v /= 10u;
    } while (v != 0);
    while (k > 0) {
        k--;
        oe_json_mb_put(m, &tmp[k], 1);
    }
}

/* WART-14: a parser's own diagnostics are on somebody else's wire.
 * claim:       an error message is a courtesy to a human, so its exact text is
 *              nobody's contract.
 * reference:   the upstream server puts the text of CPython's
 *              json.JSONDecodeError straight into the payload it sends a peer
 *              when a document does not parse, so CPython's wording, its
 *              1-based line and column, and its 0-based character offset all
 *              become observable bytes.
 * observed:    a peer sending `{not json` is answered with the text
 *              `Expecting property name enclosed in double quotes: line 1
 *              column 2 (char 1)` (corpus case 62); the same document over the
 *              request path yields `"ctx":{"error":"Expecting property name
 *              enclosed in double quotes"}` (corpus case 23), the same wording
 *              with the suffix stripped.
 * honoured-by: this table, whose first twelve rows are transcribed verbatim,
 *              and oe_json_position below, which is JSONDecodeError.__init__
 *              transcribed. The five rows after them are ours, and are marked
 *              as ours, because nothing upstream produces them. */

/* clang-format off */
static const char *oe_json_msg_text(oe_json_msg m)
{
    switch (m) {
    /* CPython 3.13.7, Lib/json/decoder.py and Modules/_json.c, verbatim. */
    case OE_JSONMSG_BOM:                 return "Unexpected UTF-8 BOM (decode using utf-8-sig)";
    case OE_JSONMSG_EXPECTING_VALUE:     return "Expecting value";
    case OE_JSONMSG_EXPECTING_PROPERTY:  return "Expecting property name enclosed in double quotes";
    case OE_JSONMSG_EXPECTING_COLON:     return "Expecting ':' delimiter";
    case OE_JSONMSG_EXPECTING_COMMA:     return "Expecting ',' delimiter";
    case OE_JSONMSG_TRAILING_COMMA_OBJ:  return "Illegal trailing comma before end of object";
    case OE_JSONMSG_TRAILING_COMMA_ARR:  return "Illegal trailing comma before end of array";
    case OE_JSONMSG_UNTERMINATED_STRING: return "Unterminated string starting at";
    case OE_JSONMSG_INVALID_CONTROL:     return "Invalid control character at";
    case OE_JSONMSG_INVALID_ESCAPE:      return "Invalid \\escape";
    case OE_JSONMSG_INVALID_UESCAPE:     return "Invalid \\uXXXX escape";
    case OE_JSONMSG_EXTRA_DATA:          return "Extra data";
    /* Ours. Nothing upstream produces these, so nothing upstream can be
     * matched byte for byte here; they are worded in CPython's register so a
     * client parsing the string sees one dialect and not two. */
    case OE_JSONMSG_NOT_UTF8:            return "Invalid UTF-8";
    case OE_JSONMSG_LONE_SURROGATE:      return "Unpaired surrogate escape";
    case OE_JSONMSG_TOO_DEEP:            return "Nesting too deep";
    case OE_JSONMSG_STRING_TOO_LONG:     return "String too long";
    case OE_JSONMSG_NO_MEMORY:           return "Out of memory";
    case OE_JSONMSG_NONE:                return "";
    }
    return "";
}
/* clang-format on */

/* CPython reports positions in CODE POINTS, because by the time `json` runs the
 * bytes have already been decoded to a str. In well-formed UTF-8 the number of
 * code points before a byte is the number of bytes that are not continuation
 * bytes, and the document was validated as UTF-8 before this could be called —
 * so this loop is exact, not an approximation.
 *
 * The line and column arithmetic is JSONDecodeError.__init__ transcribed:
 *   lineno = doc.count('\n', 0, pos) + 1
 *   colno  = pos - doc.rfind('\n', 0, pos)      (rfind is -1 when there is none) */
static void oe_json_position(const char *doc, size_t at, size_t *cpos,
                             size_t *line, size_t *column)
{
    size_t i;
    size_t cp        = 0; /* code points before `at`                    */
    size_t ln        = 1;
    size_t after_nl  = 0; /* code point index just past the last LF     */

    for (i = 0; i < at; i++) {
        unsigned char b = (unsigned char) doc[i];

        if ((b & 0xC0u) == 0x80u) {
            continue; /* 10xxxxxx: still inside the character already counted */
        }
        if (b == '\n') {
            ln++;
            after_nl = cp + 1;
        }
        cp++;
    }
    *cpos   = cp;
    *line   = ln;
    *column = cp - after_nl + 1;
}

void oe_json_diag_init(oe_json_diag *d)
{
    if (d == NULL) {
        return;
    }
    d->msg     = OE_JSONMSG_NONE;
    d->at      = 0;
    d->cpos    = 0;
    d->line    = 1;
    d->column  = 1;
    d->msg_len = 0;
    d->len     = 0;
    d->text[0] = '\0';
}

oe_str oe_json_diag_msg(const oe_json_diag *d)
{
    if (d == NULL || d->msg == OE_JSONMSG_NONE) {
        return oe_str_empty();
    }
    return oe_str_of(d->text, d->msg_len);
}

oe_str oe_json_diag_text(const oe_json_diag *d)
{
    if (d == NULL || d->msg == OE_JSONMSG_NONE) {
        return oe_str_empty();
    }
    return oe_str_of(d->text, d->len);
}

/* =============================================================================
 * Numbers
 *
 * Two converters, because the tag is two tags. Both are handed a token this file
 * has already proved matches the `number` production, so neither validates and
 * neither can be reached with anything else.
 * ========================================================================== */

/* `-? 1*DIGIT` exactly — no fraction, no exponent, that is what made it an
 * integer. False on overflow, and the caller then treats the token as a real.
 *
 * CPython would build an arbitrary-precision int here and we cannot; a
 * twenty-five digit integer becomes a double and loses its low digits. That is
 * the one place this file is less faithful than the rest of it, it is
 * unreachable from any message the protocol above defines, and it is a great
 * deal better than silently wrapping to a small negative number. */
static bool oe_json_to_int(const char *tok, size_t len, int64_t *out)
{
    uint64_t v   = 0;
    uint64_t lim;
    size_t   i   = 0;
    bool     neg = false;

    if (len > 0 && tok[0] == '-') {
        neg = true;
        i   = 1;
    }
    for (; i < len; i++) {
        uint64_t d = (uint64_t) (tok[i] - '0');

        /* SAFETY: divide the ceiling rather than multiply the accumulator, so
         * the overflow test cannot itself overflow. */
        if (v > (UINT64_MAX - d) / 10u) {
            return false;
        }
        v = v * 10u + d;
    }
    /* INT64_MIN has no positive counterpart, so the negative branch is allowed
     * one more than the positive one and is built by subtraction. */
    lim = neg ? (uint64_t) INT64_MAX + 1u : (uint64_t) INT64_MAX;
    if (v > lim) {
        return false;
    }
    if (!neg) {
        *out = (int64_t) v;
    } else if (v == (uint64_t) INT64_MAX + 1u) {
        *out = INT64_MIN;
    } else {
        *out = -(int64_t) v;
    }
    return true;
}

/* At most this many significant digits are kept; the rest are folded into the
 * exponent. Forty is more than double what a binary64 can distinguish, so the
 * only inputs it can move by one unit in the last place are exact ties beyond
 * the fortieth digit. Bounding the digits is what lets the scratch buffer be a
 * fixed 64 bytes, which is what lets this function allocate nothing. */
#define OE_JSON_SIGDIG 40

/* Past this the answer is certainly an infinity or a zero, so saturating here
 * changes no result and keeps every intermediate inside a long long. */
#define OE_JSON_EXP_CAP 1000000

/* The significand under construction: the digits that will be kept, and a count
 * of the ones that fell off the right-hand end and must be paid for in the
 * exponent instead. */
typedef struct {
    char   at[OE_JSON_SIGDIG];
    size_t len;
    size_t dropped;
} oe_json_sig;

/* A zero before the first non-zero digit is positional, not significant: it
 * moves the decimal point and is accounted for by `fraclen` below, never by a
 * slot in the significand. Getting that wrong turns 0.001 into 0.1. */
static void oe_json_take_digit(oe_json_sig *d, char c)
{
    if (d->len == 0 && c == '0') {
        return;
    }
    if (d->len < OE_JSON_SIGDIG) {
        d->at[d->len++] = c;
    } else {
        d->dropped++;
    }
}

/*
 * LOCALE SAFETY, WHICH IS THE WHOLE REASON THIS FUNCTION EXISTS.
 *
 *   strtod reads the decimal separator LC_NUMERIC names. Under de_DE that
 *   separator is a comma, so strtod("1.5") stops at the '.' and returns 1.0 —
 *   silently, with no error anywhere, in a program that has never mentioned
 *   locales. One `setlocale(LC_ALL, "")` in an embedder's main(), or one
 *   library that calls it on our behalf, and every fractional number on the
 *   wire is quietly truncated to its integer part.
 *
 *   The usual fix is to ask localeconv() what this locale's separator is and
 *   substitute it. This file does something simpler and stronger: it never
 *   hands strtod a decimal separator at all. The token is rewritten as an
 *   integer significand and a power of ten —
 *
 *       "0.00125"  ->  "125e-5"        "-1.5" -> "-15e-1"
 *
 *   — and a string with no separator in it cannot be misread by a locale that
 *   spells the separator differently. There is nothing left to configure.
 *   (LC_NUMERIC's other member, the grouping separator, plays no part in
 *   strtod's input at all.)
 *
 * Overflow and underflow are C's: strtod gives an infinity or a zero, and both
 * are what CPython's float() gives for the same text.
 */
static double oe_json_to_double(const char *tok, size_t len)
{
    oe_json_sig sig     = { { 0 }, 0, 0 };
    char        buf[64];
    size_t      fraclen = 0; /* digits after the '.' */
    size_t      i       = 0;
    size_t      bn      = 0;
    size_t      k;
    bool        neg    = false;
    bool        expneg = false;
    long long   expv   = 0;
    long long   exp10;

    if (i < len && tok[i] == '-') {
        neg = true;
        i++;
    }
    /* int-digits then frac-digits, one significand: the '.' only decides how
     * far the exponent has to move it back, not which digits matter. */
    while (i < len && oe_is_digit(tok[i])) {
        oe_json_take_digit(&sig, tok[i]);
        i++;
    }
    if (i < len && tok[i] == '.') {
        i++;
        while (i < len && oe_is_digit(tok[i])) {
            oe_json_take_digit(&sig, tok[i]);
            fraclen++;
            i++;
        }
    }
    if (i < len && (tok[i] == 'e' || tok[i] == 'E')) {
        i++;
        if (i < len && (tok[i] == '+' || tok[i] == '-')) {
            expneg = (tok[i] == '-');
            i++;
        }
        while (i < len && oe_is_digit(tok[i])) {
            if (expv < OE_JSON_EXP_CAP) {
                expv = expv * 10 + (tok[i] - '0');
            }
            i++;
        }
        if (expv > OE_JSON_EXP_CAP) {
            expv = OE_JSON_EXP_CAP;
        }
        if (expneg) {
            expv = -expv;
        }
    }

    if (sig.len == 0) {
        return neg ? -0.0 : 0.0; /* every digit was a zero; the sign survives */
    }

    /* value == sig * 10^(expv - fraclen + dropped). The two size_t terms are
     * differenced BEFORE either is widened, because each on its own can be as
     * large as the document and their difference is what actually matters: a
     * number with four million fraction digits also dropped about four million
     * of them, and clamping the two separately would lose that cancellation. */
    if (sig.dropped >= fraclen) {
        size_t d = sig.dropped - fraclen;
        exp10 = expv + (long long) oe_min_size(d, (size_t) OE_JSON_EXP_CAP);
    } else {
        size_t d = fraclen - sig.dropped;
        exp10 = expv - (long long) oe_min_size(d, (size_t) OE_JSON_EXP_CAP);
    }
    if (exp10 > OE_JSON_EXP_CAP) {
        exp10 = OE_JSON_EXP_CAP;
    }
    if (exp10 < -OE_JSON_EXP_CAP) {
        exp10 = -OE_JSON_EXP_CAP;
    }

    /* "-" + 40 digits + "e-" + 7 digits + NUL is 51 bytes into a 64-byte buffer,
     * and every term in that sum is a compile-time constant. */
    if (neg) {
        buf[bn++] = '-';
    }
    memcpy(buf + bn, sig.at, sig.len);
    bn += sig.len;
    buf[bn++] = 'e';
    if (exp10 < 0) {
        buf[bn++] = '-';
        exp10     = -exp10;
    }
    {
        char   tmp[8];
        size_t t = 0;
        do {
            tmp[t++] = (char) ('0' + (int) (exp10 % 10));
            exp10 /= 10;
        } while (exp10 != 0);
        for (k = t; k > 0; k--) {
            buf[bn++] = tmp[k - 1];
        }
    }
    buf[bn] = '\0';
    return strtod(buf, NULL);
}

/* =============================================================================
 * The scanner
 * ========================================================================== */

typedef struct {
    const char   *doc; /* the whole document; every offset below indexes it */
    size_t        n;
    size_t        i;
    oe_arena     *a;
    int           depth;
    oe_json_diag *diag; /* never NULL inside the parser */
} oe_json_scan;

/* Returns 0 at the end of the document. A real NUL byte in the document reads
 * the same, which is harmless: NUL is not a member of any production, so both
 * reach the same refusal with the same offset. Nothing in this file uses the
 * return value to decide how far it may read; the bounds are the explicit
 * comparisons against `n` and `end`. */
static char oe_json_peek(const oe_json_scan *s)
{
    return (s->i < s->n) ? s->doc[s->i] : '\0';
}

/* Fill in the report and hand back the error. Every failure in this file goes
 * through here, which is why there is exactly one place that knows CPython's
 * suffix format. */
static oe_err oe_json_fail(oe_json_scan *s, oe_json_msg m, size_t at, oe_err e)
{
    oe_json_diag  *d = s->diag;
    oe_json_msgbuf mb;

    d->msg = m;
    d->at  = oe_min_size(at, s->n);
    oe_json_position(s->doc, d->at, &d->cpos, &d->line, &d->column);

    mb.p   = d->text;
    mb.cap = sizeof d->text;
    mb.n   = 0;
    oe_json_mb_cstr(&mb, oe_json_msg_text(m));
    d->msg_len = mb.n;
    oe_json_mb_cstr(&mb, ": line ");
    oe_json_mb_u(&mb, d->line);
    oe_json_mb_cstr(&mb, " column ");
    oe_json_mb_u(&mb, d->column);
    oe_json_mb_cstr(&mb, " (char ");
    oe_json_mb_u(&mb, d->cpos);
    oe_json_mb_cstr(&mb, ")");
    mb.p[mb.n] = '\0';
    d->len     = mb.n;
    return e;
}

static oe_err oe_json_node(oe_json_scan *s, oe_kind kind, oe_json **out)
{
    *out = oe__json_new(s->a, kind);
    if (*out == NULL) {
        return oe_json_fail(s, OE_JSONMSG_NO_MEMORY, s->i, OE_ENOMEM);
    }
    return OE_OK;
}

/* =============================================================================
 * The grammar
 *
 * Six productions, printed in the order wire/json.h prints the grammar. C wants
 * a callee declared before its caller and a reader wants the production first,
 * so the two are reconciled here: everything is declared once, up front, and
 * then defined in the reader's order. The helpers follow all six, because a
 * helper is a detail of the production above it and never the other way round.
 * ========================================================================== */

static void   oe_json_ws(oe_json_scan *s);
static oe_err oe_json_value(oe_json_scan *s, oe_json **out);
static oe_err oe_json_object(oe_json_scan *s, oe_json **out);
static oe_err oe_json_array(oe_json_scan *s, oe_json **out);
static oe_err oe_json_number(oe_json_scan *s, oe_json **out);
static oe_err oe_json_string(oe_json_scan *s, oe_str *out);

/* The helpers, in the order the six above reach them. */
static oe_err oe_json_literal(oe_json_scan *s, oe_str lit, oe_kind kind,
                              oe_json **out);
static bool   oe_json_num_extent(const char *doc, size_t n, size_t i,
                                 size_t *end, bool *is_int);
static oe_err oe_json_escape(oe_json_scan *s, size_t begin, size_t *ip,
                             char *dst, size_t *wp);
static void   oe_json_emit(char *dst, size_t *wp, char c);
static int    oe_json_hexval(char c);
static bool   oe_json_hex4(const char *doc, size_t at, size_t n, uint32_t *out);

/* --- ws = *( %x20 / %x09 / %x0A / %x0D ) ------------------------------------- */

/* ws = *( %x20 / %x09 / %x0A / %x0D ). Written out rather than delegated to
 * oe_is_ascii_space, which also admits %x0B and %x0C — bytes JSON does not. */
static bool oe_json_is_ws(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

static void oe_json_ws(oe_json_scan *s)
{
    while (s->i < s->n && oe_json_is_ws(s->doc[s->i])) {
        s->i++;
    }
}

/* --- value = false / null / true / object / array / number / string --------- */

static oe_err oe_json_value(oe_json_scan *s, oe_json **out)
{
    if (s->i >= s->n) {
        return oe_json_fail(s, OE_JSONMSG_EXPECTING_VALUE, s->i, OE_EJSON);
    }
    switch (s->doc[s->i]) {
    case '{':
        return oe_json_object(s, out);
    case '[':
        return oe_json_array(s, out);
    case '"': {
        oe_str str;

        OE_TRY(oe_json_string(s, &str));
        OE_TRY(oe_json_node(s, OE_STR, out));
        (*out)->as.s = str;
        return OE_OK;
    }
    case 't':
        return oe_json_literal(s, OE_STR("true"), OE_BOOL, out);
    case 'f':
        return oe_json_literal(s, OE_STR("false"), OE_BOOL, out);
    case 'n':
        return oe_json_literal(s, OE_STR("null"), OE_NULL, out);
    default:
        /* Everything else is a number or it is nothing. In particular NaN,
         * Infinity and -Infinity land here and are refused: CPython accepts all
         * three as an extension, and accepting a value that no conforming
         * writer — including ours — can serialise would build a tree that
         * cannot be sent. The refusal is worded identically to any other
         * unrecognised token, so a client sees one dialect of error and not
         * two. */
        return oe_json_number(s, out);
    }
}

/* --- object = "{" ws [ member *( "," ws member ) ] "}" ---------------------- */

static oe_err oe_json_object(oe_json_scan *s, oe_json **out)
{
    oe_json *obj;

    /* SAFETY: tested BEFORE the recursion, so a megabyte of `{"a":` — the
     * largest document a server will read — costs OE_JSON_MAX_DEPTH stack
     * frames and not one more. A depth cap applied after the call is a cap on
     * the error message, not on the stack. (A megabyte of bare '{' is not the
     * interesting attack: it is a missing property name, refused at byte 1,
     * before any recursion.) */
    if (s->depth >= OE_JSON_MAX_DEPTH) {
        return oe_json_fail(s, OE_JSONMSG_TOO_DEEP, s->i, OE_EDEPTH);
    }
    OE_TRY(oe_json_node(s, OE_OBJ, &obj));
    s->depth++;
    s->i++; /* past '{' */
    oe_json_ws(s);

    if (oe_json_peek(s) == '}') {
        s->i++;
    } else {
        for (;;) {
            oe_str   key;
            oe_json *val;
            size_t   comma;

            if (oe_json_peek(s) != '"') {
                return oe_json_fail(s, OE_JSONMSG_EXPECTING_PROPERTY, s->i,
                                    OE_EJSON);
            }
            OE_TRY(oe_json_string(s, &key));
            oe_json_ws(s);
            if (oe_json_peek(s) != ':') {
                return oe_json_fail(s, OE_JSONMSG_EXPECTING_COLON, s->i,
                                    OE_EJSON);
            }
            s->i++;
            oe_json_ws(s);
            OE_TRY(oe_json_value(s, &val));
            if (!oe__json_push(obj, key, val)) {
                return oe_json_fail(s, OE_JSONMSG_NO_MEMORY, s->i, OE_ENOMEM);
            }
            oe_json_ws(s);
            if (oe_json_peek(s) == '}') {
                s->i++;
                break;
            }
            if (oe_json_peek(s) != ',') {
                return oe_json_fail(s, OE_JSONMSG_EXPECTING_COMMA, s->i,
                                    OE_EJSON);
            }
            comma = s->i;
            s->i++;
            oe_json_ws(s);
            if (oe_json_peek(s) == '}') {
                /* Reported at the COMMA, which is the byte to delete, and not
                 * at the brace, which is the byte that is correct. */
                return oe_json_fail(s, OE_JSONMSG_TRAILING_COMMA_OBJ, comma,
                                    OE_EJSON);
            }
        }
    }
    s->depth--;
    *out = obj;
    return OE_OK;
}

/* --- array = "[" ws [ value ws *( "," ws value ws ) ] "]" ------------------- */

static oe_err oe_json_array(oe_json_scan *s, oe_json **out)
{
    oe_json *arr;

    /* SAFETY: the same cap, tested the same way, for the same reason as in
     * oe_json_object above — and this is the shape an attacker actually sends,
     * because '[' needs no key to nest. */
    if (s->depth >= OE_JSON_MAX_DEPTH) {
        return oe_json_fail(s, OE_JSONMSG_TOO_DEEP, s->i, OE_EDEPTH);
    }
    OE_TRY(oe_json_node(s, OE_ARR, &arr));
    s->depth++;
    s->i++; /* past '[' */
    oe_json_ws(s);

    if (oe_json_peek(s) == ']') {
        s->i++;
    } else {
        for (;;) {
            oe_json *val;
            size_t   comma;

            OE_TRY(oe_json_value(s, &val));
            if (!oe__json_push(arr, oe_str_empty(), val)) {
                return oe_json_fail(s, OE_JSONMSG_NO_MEMORY, s->i, OE_ENOMEM);
            }
            oe_json_ws(s);
            if (oe_json_peek(s) == ']') {
                s->i++;
                break;
            }
            if (oe_json_peek(s) != ',') {
                return oe_json_fail(s, OE_JSONMSG_EXPECTING_COMMA, s->i,
                                    OE_EJSON);
            }
            comma = s->i;
            s->i++;
            oe_json_ws(s);
            if (oe_json_peek(s) == ']') {
                return oe_json_fail(s, OE_JSONMSG_TRAILING_COMMA_ARR, comma,
                                    OE_EJSON);
            }
        }
    }
    s->depth--;
    *out = arr;
    return OE_OK;
}

/* --- number = [ "-" ] int [ frac ] [ exp ] ----------------------------------- */

static oe_err oe_json_number(oe_json_scan *s, oe_json **out)
{
    size_t  start = s->i;
    size_t  end;
    bool    is_int;
    int64_t iv;

    if (!oe_json_num_extent(s->doc, s->n, start, &end, &is_int)) {
        /* Not a number and not anything else either. CPython reports the start
         * of the token, not the byte that ruled it out. */
        return oe_json_fail(s, OE_JSONMSG_EXPECTING_VALUE, start, OE_EJSON);
    }
    /* THE DISTINCTION. A fraction or an exponent makes it a real; nothing else
     * does, and no amount of the value being integral changes it. `1e2` is the
     * real 100.0 and `100` is the integer 100, and re-encoding must not confuse
     * them. See the top of wire/json.h. */
    if (is_int && oe_json_to_int(s->doc + start, end - start, &iv)) {
        OE_TRY(oe_json_node(s, OE_INT, out));
        (*out)->as.i = iv;
    } else {
        OE_TRY(oe_json_node(s, OE_REAL, out));
        (*out)->as.d = oe_json_to_double(s->doc + start, end - start);
    }
    s->i = end;
    return OE_OK;
}

/* --- string = %x22 *char %x22 ------------------------------------------------
 *
 * Two passes over the same bytes, running THE SAME escape routine both times:
 *
 *   pass 1  walks the string strictly left to right, validating everything and
 *           counting the decoded length. It writes nothing and allocates
 *           nothing, and it is where every refusal comes from.
 *   pass 2  runs again with somewhere to put the bytes.
 *
 * Strictly left to right is not an implementation detail; it is the behaviour.
 * The obvious shape — find the closing quote first, then check the escapes —
 * reports the LAST thing wrong with a string instead of the first, so
 * "\/\b\.f\r\n<CR>" comes back as a control character at byte 14 when the real
 * complaint is a bad escape at byte 5. CPython reports byte 5, a human debugging
 * their client cares about byte 5, and a single forward pass is the only way to
 * be sure of getting it.
 *
 * `oe_json_escape` takes a nullable destination, so validating and decoding are
 * one function called twice rather than two functions that can drift apart —
 * the same discipline wire/utf8.c applies to its table, and for the same reason:
 * a validator and a decoder that disagree about what is legal is a security bug
 * with a long history.
 *
 * A string with no escape is never copied: *out points into the document. One
 * with escapes gets exactly the bytes pass 1 counted. */
static oe_err oe_json_string(oe_json_scan *s, oe_str *out)
{
    size_t begin   = s->i; /* the opening quote — CPython's `begin` */
    size_t i       = begin + 1;
    size_t end     = 0;
    size_t decoded = 0;
    size_t w       = 0;
    bool   escaped = false;
    char  *dst;

    /* Pass 1: validate and measure, left to right, writing nothing. */
    for (;;) {
        unsigned char c;

        if (i >= s->n) {
            /* The document ended inside the string. CPython reports this at the
             * OPENING quote, not at the end, because that is the byte you have
             * to go and look at. */
            return oe_json_fail(s, OE_JSONMSG_UNTERMINATED_STRING, begin,
                                OE_EJSON);
        }
        c = (unsigned char) s->doc[i];
        if (c == '"') {
            end = i;
            break;
        }
        if (c == '\\') {
            escaped = true;
            OE_TRY(oe_json_escape(s, begin, &i, NULL, &decoded));
            continue;
        }
        if (c < 0x20u) {
            /* RFC 8259: a raw C0 control byte is not a `char`. It must be
             * escaped, and CPython reports it at its own offset. */
            return oe_json_fail(s, OE_JSONMSG_INVALID_CONTROL, i, OE_EJSON);
        }
        decoded++;
        i++;
    }

    /* The cap is on the DECODED length, which is the number of bytes that will
     * be handed upward, and never on the written length, which can only be
     * larger. */
    if (decoded > OE_JSON_MAX_STRING) {
        return oe_json_fail(s, OE_JSONMSG_STRING_TOO_LONG, begin, OE_ETOOBIG);
    }
    if (!escaped) {
        *out = oe_str_of(s->doc + begin + 1, decoded); /* zero copy: json.h */
        s->i = end + 1;
        return OE_OK;
    }

    /* Pass 2: exactly the bytes pass 1 counted. An escape always decodes to at
     * least one byte, so `escaped` implies `decoded > 0` and there is no
     * zero-length allocation to reason about. */
    dst = oe_arena_alloc(s->a, decoded);
    if (dst == NULL) {
        return oe_json_fail(s, OE_JSONMSG_NO_MEMORY, begin, OE_ENOMEM);
    }
    i = begin + 1;
    while (i < end) {
        if (s->doc[i] != '\\') {
            dst[w++] = s->doc[i];
            i++;
            continue;
        }
        /* Cannot fail: it is the same function over the same bytes that already
         * said yes. The OE_TRY is what makes that a fact rather than a promise. */
        OE_TRY(oe_json_escape(s, begin, &i, dst, &w));
    }
    *out = oe_str_of(dst, w);
    s->i = end + 1;
    return OE_OK;
}

/* =============================================================================
 * The helpers the six productions reach for
 * ========================================================================== */

/* --- true / false / null ---------------------------------------------------- */

static oe_err oe_json_literal(oe_json_scan *s, oe_str lit, oe_kind kind,
                              oe_json **out)
{
    size_t start = s->i;

    if (s->n - start < lit.n
        || !oe_str_eq(oe_str_of(s->doc + start, lit.n), lit)) {
        /* "tru" and "nul" are reported at their first byte, exactly as any
         * other thing that cannot begin a value would be. */
        return oe_json_fail(s, OE_JSONMSG_EXPECTING_VALUE, start, OE_EJSON);
    }
    OE_TRY(oe_json_node(s, kind, out));
    if (kind == OE_BOOL) {
        (*out)->as.b = (lit.p[0] == 't');
    }
    s->i = start + lit.n;
    return OE_OK;
}

/* The extent scan is longest-match with no backtracking past a two-byte
 * lookahead, which is what makes "01" two tokens and "1." a number followed by
 * a stray dot. That is not a liberty: it is what the grammar says, and it is
 * also what CPython's NUMBER_RE does, so the diagnostics agree about where the
 * number ended. False if no number begins here at all. */
static bool oe_json_num_extent(const char *doc, size_t n, size_t i, size_t *end,
                               bool *is_int)
{
    size_t k    = i;
    bool   frac = false;
    bool   exp  = false;

    if (k < n && doc[k] == '-') {
        k++;
    }
    if (k >= n || !oe_is_digit(doc[k])) {
        return false; /* "-" and "-x" are not numbers; neither is "+1" or ".5" */
    }
    if (doc[k] == '0') {
        k++; /* int = "0" — a second digit is a separate token */
    } else {
        while (k < n && oe_is_digit(doc[k])) {
            k++;
        }
    }
    /* frac needs its digit to be present before the '.' is consumed at all,
     * otherwise "1." would be an incomplete number rather than a complete one. */
    if (k + 1 < n && doc[k] == '.' && oe_is_digit(doc[k + 1])) {
        k += 2;
        while (k < n && oe_is_digit(doc[k])) {
            k++;
        }
        frac = true;
    }
    if (k < n && (doc[k] == 'e' || doc[k] == 'E')) {
        size_t j = k + 1;

        if (j < n && (doc[j] == '+' || doc[j] == '-')) {
            j++;
        }
        if (j < n && oe_is_digit(doc[j])) {
            while (j < n && oe_is_digit(doc[j])) {
                j++;
            }
            k   = j;
            exp = true;
        }
        /* An 'e' with no digits after it is not part of the number; the cursor
         * stays before it and it becomes trailing garbage. */
    }
    *end    = k;
    *is_int = !frac && !exp;
    return true;
}

/* One escape, starting at the backslash at *ip. Advances *ip past it and adds
 * the decoded length to *wp, writing the bytes at dst + *wp when dst is not
 * NULL. `begin` is the string's opening quote, which is where an escape running
 * off the end of the document has to be reported. */
static oe_err oe_json_escape(oe_json_scan *s, size_t begin, size_t *ip,
                             char *dst, size_t *wp)
{
    size_t   bs = *ip;    /* the backslash                   */
    size_t   i  = bs + 1; /* the character naming the escape */
    size_t   uat;
    uint32_t unit;
    uint32_t cp;

    if (i >= s->n) {
        /* A backslash as the document's last byte. The string never ended. */
        return oe_json_fail(s, OE_JSONMSG_UNTERMINATED_STRING, begin, OE_EJSON);
    }

    /* clang-format off */
    switch (s->doc[i]) {
    case '"':  oe_json_emit(dst, wp, '"');  *ip = i + 1; return OE_OK;
    case '\\': oe_json_emit(dst, wp, '\\'); *ip = i + 1; return OE_OK;
    case '/':  oe_json_emit(dst, wp, '/');  *ip = i + 1; return OE_OK;
    case 'b':  oe_json_emit(dst, wp, '\b'); *ip = i + 1; return OE_OK;
    case 'f':  oe_json_emit(dst, wp, '\f'); *ip = i + 1; return OE_OK;
    case 'n':  oe_json_emit(dst, wp, '\n'); *ip = i + 1; return OE_OK;
    case 'r':  oe_json_emit(dst, wp, '\r'); *ip = i + 1; return OE_OK;
    case 't':  oe_json_emit(dst, wp, '\t'); *ip = i + 1; return OE_OK;
    case 'u':  break;
    default:
        /* Eight named escapes and \u. Anything else — \x, \0, \', a newline —
         * is a refusal, and CPython points at the BACKSLASH. Note what is NOT
         * in the list: \' , \a, \v, \0 and \x41 are C's escapes, not JSON's,
         * and a hand-built client that assumes otherwise fails here. */
        return oe_json_fail(s, OE_JSONMSG_INVALID_ESCAPE, bs, OE_EJSON);
    }
    /* clang-format on */

    /* \uXXXX. Every failure from here is reported at the 'u'. */
    uat = i;
    if (!oe_json_hex4(s->doc, i + 1, s->n, &unit)) {
        return oe_json_fail(s, OE_JSONMSG_INVALID_UESCAPE, uat, OE_EJSON);
    }
    i += 5;
    cp = unit;

    /* \uXXXX carries a UTF-16 CODE UNIT, not a code point, so everything above
     * U+FFFF arrives as a PAIR of them: the two escapes D83D and DCA9 are one
     * character. Decoding the halves separately produces two lone surrogates,
     * which is WTF-8, which is not UTF-8, which the peer is obliged to reject —
     * one frame, one dead connection.
     *
     * A second \u is read as an escape BEFORE it is judged as a pair: if its
     * four hex digits are malformed that is what the peer is told, at the byte
     * where it is, which is both more useful and what CPython says.
     *
     * GAP-12: unpaired surrogates.
     * unspecified: nothing says what an implementation owes for "\ud800".
     * we chose:    refuse the document, at the escape that caused it.
     * a different implementer might: keep the lone surrogate, as CPython does,
     *              and fail later in the encoder — or substitute U+FFFD. */
    if (oe_utf16_is_high(unit)) {
        uint32_t low;

        if (i + 1 < s->n && s->doc[i] == '\\' && s->doc[i + 1] == 'u') {
            if (!oe_json_hex4(s->doc, i + 2, s->n, &low)) {
                return oe_json_fail(s, OE_JSONMSG_INVALID_UESCAPE, i + 1,
                                    OE_EJSON);
            }
            if (!oe_utf16_pair(unit, low, &cp)) {
                return oe_json_fail(s, OE_JSONMSG_LONE_SURROGATE, uat, OE_EJSON);
            }
            i += 6;
        } else {
            return oe_json_fail(s, OE_JSONMSG_LONE_SURROGATE, uat, OE_EJSON);
        }
    } else if (oe_utf16_is_low(unit)) {
        return oe_json_fail(s, OE_JSONMSG_LONE_SURROGATE, uat, OE_EJSON);
    }

    if (dst != NULL) {
        *wp += oe_utf8_encode(cp, dst + *wp);
    } else {
        *wp += oe_utf8_len(cp);
    }
    *ip = i;
    return OE_OK;
}

/* One decoded byte, or one counted byte when there is nowhere to put it. */
static void oe_json_emit(char *dst, size_t *wp, char c)
{
    if (dst != NULL) {
        dst[*wp] = c;
    }
    (*wp)++;
}

static int oe_json_hexval(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

/* Four hex digits at `at`, all four inside the document. Strict: no sign, no
 * underscore, no 0x, no short read. (CPython's pure-Python fallback reaches
 * these four bytes through int(), which does accept a sign and an underscore;
 * the C accelerator that actually runs does not, and neither does this.) */
static bool oe_json_hex4(const char *doc, size_t at, size_t n, uint32_t *out)
{
    uint32_t v = 0;
    size_t   k;

    if (at > n || n - at < 4) {
        return false;
    }
    for (k = 0; k < 4; k++) {
        int d = oe_json_hexval(doc[at + k]);

        if (d < 0) {
            return false;
        }
        v = (v << 4) | (uint32_t) d;
    }
    *out = v;
    return true;
}

/* --- JSON-text = ws value ws ------------------------------------------------ */

/* Only called once the document is known NOT to be valid UTF-8, so the byte it
 * finds always exists. Separate from the validation itself so that the happy
 * path stays a single bulk call. */
static size_t oe_json_utf8_bad_at(const char *doc, size_t n)
{
    oe_utf8 v;
    size_t  i;

    oe_utf8_init(&v);
    for (i = 0; i < n; i++) {
        if (oe_utf8_feed(&v, doc + i, 1) != OE_OK) {
            return i;
        }
    }
    return n; /* the bytes ran out in the middle of a character */
}

oe_err oe_json_parse_diag(oe_arena *a, const char *doc, size_t n, oe_json **out,
                          oe_json_diag *diag)
{
    oe_json_diag local;
    oe_json_scan s;
    oe_json     *v = NULL;

    if (diag == NULL) {
        diag = &local;
    }
    oe_json_diag_init(diag);
    if (a == NULL || out == NULL || (doc == NULL && n != 0)) {
        return OE_EUSAGE;
    }
    *out = NULL;

    s.doc   = doc;
    s.n     = n;
    s.i     = 0;
    s.a     = a;
    s.depth = 0;
    s.diag  = diag;

    /* Encoding before structure, which is also the reference's order: it
     * decodes the body to a str and only then hands it to `json`, so a bad byte
     * and a bad brace are two different failures with two different answers.
     * Doing it here, once, is what lets every oe_str in the finished tree be
     * guaranteed-valid UTF-8 without a second pass anywhere above. */
    if (!oe_utf8_valid(doc, n)) {
        return oe_json_fail(&s, OE_JSONMSG_NOT_UTF8,
                            oe_json_utf8_bad_at(doc, n), OE_EUTF8);
    }
    /* A byte-order mark is a legal character and an illegal start: the
     * reference decodes it to U+FEFF and rejects it by name. */
    if (n >= 3 && (unsigned char) doc[0] == 0xEFu
        && (unsigned char) doc[1] == 0xBBu && (unsigned char) doc[2] == 0xBFu) {
        return oe_json_fail(&s, OE_JSONMSG_BOM, 0, OE_EJSON);
    }

    oe_json_ws(&s);
    OE_TRY(oe_json_value(&s, &v));
    oe_json_ws(&s);
    if (s.i != s.n) {
        /* One document per call. Two values in one body is the framing bug that
         * HTTP request smuggling is made of, so it is an error and not a
         * "stopped early". */
        return oe_json_fail(&s, OE_JSONMSG_EXTRA_DATA, s.i, OE_EJSON);
    }
    *out = v;
    return OE_OK;
}

oe_json *oe_json_parse(oe_arena *a, const char *doc, size_t n, oe_err *st)
{
    oe_json *v = NULL;
    oe_err   e = oe_json_parse_diag(a, doc, n, &v, NULL);

    if (st != NULL) {
        *st = e;
    }
    return (e == OE_OK) ? v : NULL;
}
