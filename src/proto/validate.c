/* =============================================================================
 * validate.c — READ:7c — the seventeen refusals, and the one conversion that decides
 *              between two of them.
 *
 * WHAT THIS IS      Four parts: the two slug tables, the value constructors,
 *                   THE LAX COERCION, and the validator that drives all three.
 *                   Everything a peer is told about why its action was rejected
 *                   starts here; errors.c turns it into bytes.
 * WHAT THIS IS NOT  A place where a string may be "close enough". Every message
 *                   below was copied out of captured traffic or out of a probe
 *                   of pydantic 2.13.4 — the version the reference ran — and
 *                   none of it was written from memory.
 * READ THIS AFTER   src/proto/validate.h, then src/proto/errors.h section 3.
 *                   Then read PART 3 of this file; parts 1, 2 and 4 are tables,
 *                   constructors and a loop, and part 3 is the protocol.
 * KEY FACT          The interesting line in this file is the one that tries to
 *                   read an integer out of a string, and the interesting fact
 *                   about it is that a correct implementation cannot leave it
 *                   out. The corpus pins `int_parsing`, which is the report of a
 *                   conversion ATTEMPTED and failed; a validator that never
 *                   attempts one emits `int_type` there and fails the replay on
 *                   a case that looks like a rejection either way.
 * EVIDENCE          docs/evidence/REFERENCE-NOTES.md section 4.5 ("pydantic lax
 *                   mode — `\"42\"` is accepted for an int field; 5 is rejected
 *                   for a str field") and section 9.1, whose advice to skip the
 *                   coercion is superseded by corpus cases 20 and 25.
 * ========================================================================== */

#include "proto/validate.h"

#include "openenv/openenv.h"
#include "proto/errors.h"
#include "proto/types.h"
#include "wire/arena.h"
#include "wire/err.h"
#include "wire/json.h"
#include "wire/limits.h"
#include "wire/str.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* =============================================================================
 * PART 1 — the two tables
 *
 * One switch each, and switches rather than arrays indexed by the enum for one
 * reason: -Wswitch-enum means an eighteenth slug cannot be added without both
 * of these refusing to compile, where an array would compile happily with a
 * hole in it and emit an empty `type` on the wire.
 * ========================================================================== */

oe_str oe__verr_type(oe_verr_slug slug)
{
    /* clang-format off */
    switch (slug) {
    case OE_VERR_MISSING:               return OE_STR("missing");
    case OE_VERR_EXTRA_FORBIDDEN:       return OE_STR("extra_forbidden");
    case OE_VERR_STRING_TYPE:           return OE_STR("string_type");
    case OE_VERR_INT_TYPE:              return OE_STR("int_type");
    case OE_VERR_FLOAT_TYPE:            return OE_STR("float_type");
    case OE_VERR_BOOL_TYPE:             return OE_STR("bool_type");
    case OE_VERR_DICT_TYPE:             return OE_STR("dict_type");
    case OE_VERR_LIST_TYPE:             return OE_STR("list_type");
    case OE_VERR_INT_PARSING:           return OE_STR("int_parsing");
    case OE_VERR_INT_PARSING_SIZE:      return OE_STR("int_parsing_size");
    case OE_VERR_INT_FROM_FLOAT:        return OE_STR("int_from_float");
    case OE_VERR_FLOAT_PARSING:         return OE_STR("float_parsing");
    case OE_VERR_BOOL_PARSING:          return OE_STR("bool_parsing");
    case OE_VERR_GREATER_THAN:          return OE_STR("greater_than");
    case OE_VERR_GREATER_THAN_EQUAL:    return OE_STR("greater_than_equal");
    case OE_VERR_STRING_TOO_LONG:       return OE_STR("string_too_long");
    case OE_VERR_JSON_INVALID:          return OE_STR("json_invalid");
    case OE_VERR_MODEL_ATTRIBUTES_TYPE: return OE_STR("model_attributes_type");
    }
    /* clang-format on */
    return OE_STR("unknown"); /* unreachable through the enum; never on a wire */
}

/* The sentences. Three of the seventeen repay a second look.
 *
 *   int_parsing says "unable to parse string as an integer" and not "is not an
 *   integer". The reference is telling the peer that it TRIED, which is exactly
 *   what a strict validator never says — see PART 3.
 *
 *   greater_than says "greater than 0" while its `ctx` says `{"gt":0.0}`. The
 *   same bound, rendered one way into the sentence and another way into the
 *   context, on the same item. Corpus case 24 pins both.
 *
 *   model_attributes_type says "dictionary or object to extract fields from",
 *   which is FastAPI's request-body variant of the message. The same value put
 *   through a bare model gives `model_type` and a different sentence; that path
 *   is unreachable here, because a non-object body is rejected by the envelope
 *   before any model is reached. */
oe_str oe__verr_msg(oe_verr_slug slug)
{
    /* clang-format off */
    switch (slug) {
    case OE_VERR_MISSING:
        return OE_STR("Field required");
    case OE_VERR_EXTRA_FORBIDDEN:
        return OE_STR("Extra inputs are not permitted");
    case OE_VERR_STRING_TYPE:
        return OE_STR("Input should be a valid string");
    case OE_VERR_INT_TYPE:
        return OE_STR("Input should be a valid integer");
    case OE_VERR_FLOAT_TYPE:
        return OE_STR("Input should be a valid number");
    case OE_VERR_BOOL_TYPE:
        return OE_STR("Input should be a valid boolean");
    case OE_VERR_DICT_TYPE:
        return OE_STR("Input should be a valid dictionary");
    case OE_VERR_LIST_TYPE:
        return OE_STR("Input should be a valid list");
    case OE_VERR_INT_PARSING:
        return OE_STR("Input should be a valid integer, "
                      "unable to parse string as an integer");
    case OE_VERR_INT_PARSING_SIZE:
        /* CPython's own refusal, quoted by pydantic verbatim — including the
         * environment variable, which is a Python runtime knob a C server has
         * no equivalent of and reproduces as text because the text is what is
         * on the wire. */
        return OE_STR("Unable to parse input string as an integer, exceeded "
                      "maximum size");
    case OE_VERR_INT_FROM_FLOAT:
        return OE_STR("Input should be a valid integer, "
                      "got a number with a fractional part");
    case OE_VERR_FLOAT_PARSING:
        return OE_STR("Input should be a valid number, "
                      "unable to parse string as a number");
    case OE_VERR_BOOL_PARSING:
        return OE_STR("Input should be a valid boolean, "
                      "unable to interpret input");
    case OE_VERR_GREATER_THAN:
        return OE_STR("Input should be greater than 0");
    case OE_VERR_GREATER_THAN_EQUAL:
        return OE_STR("Input should be greater than or equal to 0");
    case OE_VERR_STRING_TOO_LONG:
        return OE_STR("String should have at most 255 characters");
    case OE_VERR_JSON_INVALID:
        return OE_STR("JSON decode error");
    case OE_VERR_MODEL_ATTRIBUTES_TYPE:
        return OE_STR("Input should be a valid dictionary "
                      "or object to extract fields from");
    }
    /* clang-format on */
    return OE_STR("Invalid input"); /* unreachable through the enum */
}

oe_diag_item *oe__verr_add(oe_diag *d, oe_verr_slug slug)
{
    oe_diag_item *item = oe__diag_add(d);

    if (item == NULL) {
        return NULL; /* the report is full; it latched the fact itself */
    }
    item->type = oe__verr_type(slug);
    item->msg  = oe__verr_msg(slug);
    return item;
}

/* =============================================================================
 * PART 2 — building the validated value
 *
 * Three constructors, and a copier this file does not own. `oe_json_dup` is
 * section 3 of the installed header, implemented in src/proto/value.c, and it
 * is what makes the result a VALUE rather than a view: a pydantic model does
 * not alias the dict it was validated from, and neither does this — a field
 * that needs no conversion is duplicated, bytes and all.
 *
 * There used to be a private deep-copier here, with a depth cap of its own,
 * written because oe_json_dup was declared in the installed header and defined
 * nowhere. Two spellings of one rule is exactly what the rest of this directory
 * refuses to have.
 *
 * None of them can hand back a half-built node. Each returns NULL the instant
 * the arena refuses, and the validator's single arena check at the end turns
 * that into one error rather than into a check at every call site. That is the
 * memory rule from CONVENTIONS.md section 2, applied.
 * ========================================================================== */

static oe_json *new_int(oe_arena *a, int64_t v)
{
    oe_json *n = oe__json_new(a, OE_INT);

    if (n != NULL) {
        n->as.i = v;
    }
    return n;
}

static oe_json *new_real(oe_arena *a, double v)
{
    oe_json *n = oe__json_new(a, OE_REAL);

    if (n != NULL) {
        n->as.d = v;
    }
    return n;
}

static oe_json *new_bool(oe_arena *a, bool v)
{
    oe_json *n = oe__json_new(a, OE_BOOL);

    if (n != NULL) {
        n->as.b = v;
    }
    return n;
}

/* =============================================================================
 * PART 3 — LAX COERCION
 *
 * This is the part of the file that matters, and it exists because of one line
 * of captured traffic. Corpus case 20 sends {"action":{"amount":"x"}} to an
 * integer field and gets back
 *
 *     {"type":"int_parsing",
 *      "msg":"Input should be a valid integer, unable to parse string as an
 *             integer","input":"x", ...}
 *
 * A strict validator cannot produce that slug or that sentence. A strict
 * validator sees a string where an integer belongs, says `int_type`, "Input
 * should be a valid integer", and stops. `int_parsing` is what a conversion
 * reports when it was attempted and failed, so its presence in the corpus is
 * proof that the reference attempts one — and corpus case 25 is the same
 * conversion succeeding: {"action":{"amount":"42"}} returns 200 and drives the
 * counter to 42.
 *
 * docs/evidence/REFERENCE-NOTES.md section 9.1 advises skipping this: "a
 * compatibility nicety, not a requirement, and getting it half-right is worse
 * than not doing it." Skipping it makes both of those cases unpassable and
 * therefore makes the project's primary acceptance test unpassable, so it is
 * implemented and the advice is recorded as superseded rather than followed.
 *
 * WART-20: a string is an acceptable integer, and so is a boolean.
 * claim:       a field declared `int` accepts the JSON integers.
 * reference:   pydantic's default validation mode is lax; the reference builds
 *              actions with model_validate and never asks for strict mode —
 *              `grep -rn strict` over its source returns four hits, none of
 *              them a validation mode (two are a CLI helper's parameter and two
 *              are a comment about network egress)
 *              (docs/evidence/REFERENCE-NOTES.md section 4.5).
 * observed:    "42" -> 42 and true -> 1 on an int field (corpus case 25 and a
 *              probe of pydantic 2.13.4); "x" -> int_parsing (corpus case 20);
 *              5 -> string_type on a str field, which coerces from NOTHING.
 * honoured-by: the six functions below, one per oe_fkind, each listing its
 *              accepted inputs in the order the reference tries them.
 *
 * THE TABLE, probed against pydantic 2.13.4.
 *
 *   from         -> int              -> real           -> str    -> bool
 *   ------------    ---------------     -------------     ------    ------------
 *   int            itself              widened           string_   0/1 only,
 *                                                        type      else
 *                                                                  bool_parsing
 *   real           integral only,      itself            string_   integral: the
 *                  else                                  type      int rule;
 *                  int_from_float                                  fractional:
 *                                                                  bool_type
 *   bool           1 / 0               1.0 / 0.0         string_   itself
 *                                                        type
 *   string         scanned, else       parsed, else      itself    a word list,
 *                  int_parsing         float_parsing               else
 *                                                                  bool_parsing
 *   null/arr/obj   int_type            float_type        string_   bool_type
 *                                                        type
 *
 * Two rows are worth stopping on. The `str` column coerces from NOTHING — the
 * reference really does reject the number 5 for a string field — so an SDK that
 * helpfully stringifies numbers is wrong on the wire in the direction that
 * silently succeeds. And the `bool` column disagrees with itself: the integer 2
 * is `bool_parsing` while the real 2.5 is `bool_type`, because an integral real
 * is routed through the integer rule and a fractional one never gets that far.
 * ========================================================================== */

/* Whitespace is stripped from both ends before anything else is looked at. The
 * reference's scanner is Rust's, whose trim() removes the same six ASCII bytes
 * this does, so " 42 " is forty-two there and here — while " true" is NOT a
 * boolean in either, because the boolean words are matched without trimming. */
static oe_str trim_ascii(oe_str s)
{
    size_t i   = 0;
    size_t end = s.n;

    while (i < end && oe_is_ascii_space(s.p[i])) {
        i++;
    }
    while (end > i && oe_is_ascii_space(s.p[end - 1])) {
        end--;
    }
    return oe_str_of(s.p + i, end - i);
}

/* An integer out of a string, scanned by hand.
 *
 * By hand, and not by handing the token to the JSON parser, for a reason that is
 * exactness and not speed: the grammar is not JSON's. A leading `+` is allowed,
 * leading zeros are allowed, `_` may separate digits, and a fraction is allowed
 * as long as every digit of it is a zero — so "42.00" is forty-two. But an
 * exponent is NOT allowed, so "1e2" is `int_parsing` even though it is a
 * perfectly good JSON number, and a parser-based implementation would accept it
 * as 100 and be wrong in the direction that returns a wrong answer.
 *
 * THE DIVERGENCE, IN THE THREE BANDS IT ACTUALLY HAS. The reference's integers
 * are arbitrary precision and these are int64, and the consequence is not one
 * thing. Probed against pydantic 2.13.4 — the version the reference ran — with
 * an `amount: int` field:
 *
 *   up to int64          identical.
 *
 *   int64 < n, up to      the reference ACCEPTS it. `{"amount":"9"*25}` is a
 *   4300 decimal digits   200 carrying 9999999999999999999999999, and we answer
 *                         422 `int_parsing`. That is a STATUS divergence and
 *                         not a slug one, it is the widest of the three, and an
 *                         earlier version of this comment hid it by describing
 *                         the band below as if it were the whole story. It is a
 *                         language boundary rather than a choice: an int64
 *                         cannot carry the value, and carrying a bignum for a
 *                         number no environment declares a field for is a worse
 *                         trade than naming the gap.
 *
 *   over 4300 digits      CPython does not fail to VALIDATE the number, it
 *                         refuses to PARSE it — `sys.int_info` caps a decimal
 *                         literal at `default_max_str_digits`, which is 4300 —
 *                         and pydantic reports `int_parsing_size`. We report
 *                         the same slug from the digit count below, so this
 *                         band is byte-identical.
 *
 * The middle band is therefore the whole of the divergence, and it is one
 * comparison away from the boundary the other two share. */

/* CPython's `sys.int_info.default_max_str_digits`. */
#define OE_PY_MAX_INT_DIGITS ((size_t) 4300)

static bool int_from_text(oe_str s, int64_t *out, oe_verr_slug *slug)
{
    oe_str   t      = trim_ascii(s);
    size_t   i      = 0;
    bool     neg    = false;
    uint64_t mag    = 0;
    size_t   digits = 0;
    uint64_t cap;

    *slug = OE_VERR_INT_PARSING;
    if (t.n == 0) {
        return false;
    }
    if (t.p[0] == '+' || t.p[0] == '-') {
        neg = (t.p[0] == '-');
        i   = 1;
    }
    /* SAFETY: the ceiling is fixed before the loop so the overflow test can be a
     * division, which cannot itself overflow, rather than a multiplication that
     * has already wrapped by the time it is examined. */
    cap = neg ? (uint64_t) INT64_MAX + 1u : (uint64_t) INT64_MAX;

    while (i < t.n && (oe_is_digit(t.p[i]) || t.p[i] == '_')) {
        uint64_t d;

        if (t.p[i] == '_') {
            /* A separator, and only between two digits: "_42", "42_" and "1__0"
             * are all refused, which is what Python's own int() does. */
            if (digits == 0 || i + 1 >= t.n || !oe_is_digit(t.p[i + 1])) {
                return false;
            }
            i++;
            continue;
        }
        d = (uint64_t) (t.p[i] - '0');
        if (mag > (cap - d) / 10u) {
            /* Past int64, so the VALUE is gone — but which of the two refusals
             * this is depends on how many digits there are altogether, so the
             * scan keeps counting them and abandons only the magnitude. */
            while (i < t.n && (oe_is_digit(t.p[i]) || t.p[i] == '_')) {
                if (oe_is_digit(t.p[i])) {
                    digits++;
                }
                i++;
            }
            if (digits > OE_PY_MAX_INT_DIGITS) {
                *slug = OE_VERR_INT_PARSING_SIZE;
            }
            return false;
        }
        mag = mag * 10u + d;
        digits++;
        i++;
    }
    if (digits == 0) {
        return false;
    }

    /* A fraction is tolerated only when it changes nothing. "42.00" is 42;
     * "42.5" is not an integer and "42." is not a number at all. */
    if (i < t.n && t.p[i] == '.') {
        size_t zeros = 0;

        i++;
        while (i < t.n && t.p[i] == '0') {
            i++;
            zeros++;
        }
        if (zeros == 0) {
            return false;
        }
    }
    if (i != t.n) {
        return false;
    }

    if (neg) {
        *out = (mag == (uint64_t) INT64_MAX + 1u) ? INT64_MIN : -(int64_t) mag;
    } else {
        *out = (int64_t) mag;
    }
    return true;
}

/* A real out of a string, handed to the JSON parser.
 *
 * The opposite decision from the integer above, and for the opposite reason:
 * turning decimal text into the nearest double is one of the two or three
 * hardest routines in a C library, this program already owns exactly one of
 * them in src/wire/json_parse.c — locale-scrubbed, round-trip tested — and a
 * second one written here would be a second set of rounding bugs. So the token
 * is trimmed, a leading `+` is dropped because JSON has no production for one,
 * and what remains is parsed as a one-value JSON document; anything that comes
 * back as neither an integer nor a real is a failure.
 *
 * Where this stops short of the reference, stated once: "042", ".5", "5.",
 * "1_0", "inf" and "nan" are numbers to pydantic and are not JSON, so they are
 * `float_parsing` here. Every one of them is still a 422 rather than a wrong
 * answer, and none is a value an RL environment is sent. */
static bool real_from_text(oe_arena *a, oe_str s, double *out)
{
    oe_str   t  = trim_ascii(s);
    oe_err   st = OE_OK;
    oe_json *v;

    if (t.n > 0 && t.p[0] == '+') {
        t = oe_str_of(t.p + 1, t.n - 1);
    }
    if (t.n == 0) {
        return false;
    }
    v = oe_json_parse(a, t.p, t.n, &st);
    if (st != OE_OK || !oe_json_is_num(v)) {
        return false;
    }
    *out = oe_json_real(v, 0.0);
    return true;
}

/* The twelve words that are booleans, ASCII-case-insensitively and with no
 * surrounding whitespace tolerated. " true" is `bool_parsing`, which is the one
 * place the reference's scanner does not trim first. */
/* clang-format off */
static const struct { const char *word; bool value; } BOOL_WORDS[] = {
    { "true",  true  }, { "t",   true  }, { "yes", true  },
    { "y",     true  }, { "on",  true  }, { "1",   true  },
    { "false", false }, { "f",   false }, { "no",  false },
    { "n",     false }, { "off", false }, { "0",   false }
};
/* clang-format on */

static bool bool_from_text(oe_str s, bool *out)
{
    size_t i;

    for (i = 0; i < sizeof BOOL_WORDS / sizeof BOOL_WORDS[0]; i++) {
        if (oe_str_ieq(s, oe_str_cstr(BOOL_WORDS[i].word))) {
            *out = BOOL_WORDS[i].value;
            return true;
        }
    }
    return false;
}

/* IS THIS DOUBLE AN INTEGER, AND IS IT ONE WE CAN HOLD?
 *
 * SAFETY: THE RANGE IS DECIDED ON THE DOUBLE SIDE, BEFORE A CAST EXISTS TO BE
 * UNDEFINED. C99 6.3.1.4 says a floating-to-integer conversion whose integral
 * part is outside the target type's range is UNDEFINED — not lossy, not
 * implementation-defined — and the idiom this replaces, `d != (double)(int64_t)
 * d`, is that undefined conversion written twice. It is reachable from one
 * unauthenticated request: the JSON grammar has no bound on a number's length,
 * so `{"action":{"amount":1e400}}` arrives as OE_REAL holding +inf, and a
 * ninety-five-digit integer arrives as OE_REAL holding 6.7e94, because a number
 * too large for int64_t is kept as a real (which is what CPython's arbitrary-
 * precision ints degrade to here). On a sanitized build the conversion aborts,
 * which makes one POST a remote kill.
 *
 * -(double) INT64_MIN IS EXACTLY 2^63 AND (double) INT64_MAX IS NOT: INT64_MAX
 * is 2^63 - 1, which no double can hold, so it rounds UP to 2^63 — comparing
 * `d <= (double) INT64_MAX` would admit precisely the one value that overflows.
 * The lower bound needs no such care because -2^63 is a power of two and exact.
 *
 * NaN and both infinities fail the range test, because every comparison against
 * a NaN is false and the negation catches it. They are refused, which is the
 * answer they need anyway: neither is an integer.
 *
 * Found by tests/fuzz/fuzz_http.c under clang, whose `-fsanitize=undefined`
 * includes float-cast-overflow; gcc's does not, which is why the Makefile and
 * tools/fuzz.sh now name that check explicitly. The input is kept as
 * tests/fuzz/corpus/http/regress-mcp-id-overflows-int64.raw. */
static bool integral_real(double d, int64_t *out)
{
    if (!(d >= (double) INT64_MIN && d < -(double) INT64_MIN)) {
        return false;
    }
    if (d != (double) (int64_t) d) {
        return false; /* it fits, but it has a fraction */
    }
    *out = (int64_t) d;
    return true;
}

/* --- one function per field kind, in the order oe_fkind declares them -------
 * Each returns true with *out set to the validated value, or false with *slug
 * set to the refusal. `true` with *out left NULL means the arena refused, which
 * the caller notices once at the end rather than after every call. */

static bool coerce_str(oe_arena *a, const oe_json *v, oe_json **out,
                       oe_verr_slug *slug)
{
    /* No coercion at all, and that is the reference's behaviour rather than a
     * simplification of it: the number 5 is not the string "5" to this
     * protocol. */
    if (!oe_json_is_str(v)) {
        *slug = OE_VERR_STRING_TYPE;
        return false;
    }
    *out = oe_json_dup(v, a);
    return true;
}

static bool coerce_int(oe_arena *a, const oe_json *v, oe_json **out,
                       oe_verr_slug *slug)
{
    oe_str  text;
    int64_t parsed;
    double  d;

    if (oe_json_is_int(v)) {
        *out = oe_json_dup(v, a);
        return true;
    }
    if (oe_json_is_bool(v)) {
        *out = new_int(a, oe_json_bool(v, false) ? 1 : 0);
        return true;
    }
    if (oe_json_is_real(v)) {
        /* An integral real is the integer it equals. A fractional one is the one
         * arm of this function that refuses a value it understood perfectly, and
         * it gets its own slug for saying so — as does one that is integral and
         * simply too large, which is the same refusal to a peer. */
        int64_t whole;

        d = oe_json_real(v, 0.0);
        if (!integral_real(d, &whole)) {
            *slug = OE_VERR_INT_FROM_FLOAT;
            return false;
        }
        *out = new_int(a, whole);
        return true;
    }
    if (oe_json_str(v, &text)) {
        /* THE LINE. Everything this file exists to demonstrate is that the
         * reference reaches this branch at all. */
        if (!int_from_text(text, &parsed, slug)) {
            return false; /* int_from_text chose between the two slugs */
        }
        *out = new_int(a, parsed);
        return true;
    }
    *slug = OE_VERR_INT_TYPE;
    return false;
}

static bool coerce_real(oe_arena *a, const oe_json *v, oe_json **out,
                        oe_verr_slug *slug)
{
    oe_str text;
    double parsed;

    if (oe_json_is_real(v)) {
        *out = oe_json_dup(v, a);
        return true;
    }
    if (oe_json_is_int(v)) {
        *out = new_real(a, (double) oe_json_int(v, 0));
        return true;
    }
    if (oe_json_is_bool(v)) {
        *out = new_real(a, oe_json_bool(v, false) ? 1.0 : 0.0);
        return true;
    }
    if (oe_json_str(v, &text)) {
        if (!real_from_text(a, text, &parsed)) {
            *slug = OE_VERR_FLOAT_PARSING;
            return false;
        }
        *out = new_real(a, parsed);
        return true;
    }
    *slug = OE_VERR_FLOAT_TYPE;
    return false;
}

static bool coerce_bool(oe_arena *a, const oe_json *v, oe_json **out,
                        oe_verr_slug *slug)
{
    oe_str  text;
    bool    parsed;
    int64_t i;
    double  d;

    if (oe_json_is_bool(v)) {
        *out = oe_json_dup(v, a);
        return true;
    }
    if (oe_json_is_int(v) || oe_json_is_real(v)) {
        /* Two slugs out of one branch, and the split is the number's SHAPE and
         * not its value: an integral number is offered to the 0/1 rule and
         * refused as `bool_parsing`, while a fractional one never reaches that
         * rule and is refused as `bool_type`. Probed: 2 is bool_parsing, 2.0 is
         * bool_parsing, 2.5 is bool_type. */
        if (oe_json_is_real(v)) {
            d = oe_json_real(v, 0.0);
            if (!integral_real(d, &i)) {
                *slug = OE_VERR_BOOL_TYPE;
                return false;
            }
        } else {
            i = oe_json_int(v, 0);
        }
        if (i != 0 && i != 1) {
            *slug = OE_VERR_BOOL_PARSING;
            return false;
        }
        *out = new_bool(a, i == 1);
        return true;
    }
    if (oe_json_str(v, &text)) {
        if (!bool_from_text(text, &parsed)) {
            *slug = OE_VERR_BOOL_PARSING;
            return false;
        }
        *out = new_bool(a, parsed);
        return true;
    }
    *slug = OE_VERR_BOOL_TYPE;
    return false;
}

static bool coerce_obj(oe_arena *a, const oe_json *v, oe_json **out,
                       oe_verr_slug *slug)
{
    if (!oe_json_is_obj(v)) {
        *slug = OE_VERR_DICT_TYPE;
        return false;
    }
    *out = oe_json_dup(v, a);
    return true;
}

static bool coerce_arr(oe_arena *a, const oe_json *v, oe_json **out,
                       oe_verr_slug *slug)
{
    if (!oe_json_is_arr(v)) {
        *slug = OE_VERR_LIST_TYPE;
        return false;
    }
    *out = oe_json_dup(v, a);
    return true;
}

/* The dispatcher, and the only one of these seven functions that is not static:
 * the envelope's own constrained fields go through it from src/proto/decode.c,
 * so that `seed` and `amount` are coerced by one table and not by two. */
bool oe__validate_coerce(oe_arena *a, oe_fkind kind, const oe_json *v,
                         oe_json **out, oe_verr_slug *slug)
{
    switch (kind) {
    case OE_F_STR:
        return coerce_str(a, v, out, slug);
    case OE_F_INT:
        return coerce_int(a, v, out, slug);
    case OE_F_REAL:
        return coerce_real(a, v, out, slug);
    case OE_F_BOOL:
        return coerce_bool(a, v, out, slug);
    case OE_F_OBJ:
        return coerce_obj(a, v, out, slug);
    case OE_F_ARR:
        return coerce_arr(a, v, out, slug);
    }
    *slug = OE_VERR_STRING_TYPE; /* unreachable through the enum */
    return false;
}

/* =============================================================================
 * PART 4 — the validator
 *
 * Three passes, in the order pydantic runs them, because the order is on the
 * wire: the declared fields in DECLARATION order, then the undeclared keys in
 * the order the peer sent them. Probed — a model with one missing required
 * field, one bad field and two extra keys reports the missing one first, the bad
 * one second, and the two extras last in input order — and the same ordering is
 * what ARCHITECTURE section 6.4 records from the fixtures.
 * ========================================================================== */

/* The base Action's field table, and the whole of it. `metadata` is declared on
 * the reference's Action base class with a default of {}, so it is legal on
 * every action, is never required, and precedes every field an environment
 * declares.
 *
 * This is the second spelling of that fact in this directory — schema.c writes
 * the same field as JSON-Schema keywords, and cannot share this table because a
 * `default_factory` produces no `default` keyword in the schema. Two spellings
 * of one fact is worth naming; there is no third. */
/* clang-format off */
static const oe_field ACTION_BASE_FIELDS[] = {
    { "metadata", OE_F_OBJ, "{}", "Additional metadata for the action" },
    OE_FIELDS_END
};
/* clang-format on */

/* The value a field takes when the peer did not send it: its json_default, run
 * through the same coercion a wire value gets. One path, so a default cannot be
 * a shape the very same field would have rejected. */
static bool default_value(oe_arena *a, const oe_field *f, oe_json **out)
{
    oe_err       st   = OE_OK;
    oe_verr_slug slug = OE_VERR_MISSING;
    oe_str       text;
    oe_json     *literal;

    if (f->json_default == NULL) {
        return false;
    }
    text    = oe_str_cstr(f->json_default);
    literal = oe_json_parse(a, text.p, text.n, &st);
    if (st != OE_OK) {
        return false;
    }
    return oe__validate_coerce(a, f->kind, literal, out, &slug);
}

static bool table_declares(const oe_field *fields, oe_str key)
{
    size_t i;

    if (fields == NULL) {
        return false;
    }
    for (i = 0; fields[i].name != NULL; i++) {
        if (oe_str_eq(key, oe_str_cstr(fields[i].name))) {
            return true;
        }
    }
    return false;
}

/* One table's worth of fields: an item in `d` for every one that fails, a member
 * in `validated` for every one that passes. */
static void validate_table(oe_arena *a, const oe_json *action,
                           const oe_field *fields, oe_diag *d,
                           oe_json *validated)
{
    size_t i;

    if (fields == NULL) {
        return;
    }
    for (i = 0; fields[i].name != NULL; i++) {
        const oe_field *f    = &fields[i];
        oe_str          name = oe_str_cstr(f->name);
        const oe_json  *v    = oe_json_get(action, name);
        oe_json        *made = NULL;
        oe_verr_slug    slug = OE_VERR_MISSING;
        oe_diag_item   *item;

        if (v == NULL) {
            /* Required is DERIVED from having no default, exactly as pydantic
             * derives it, so the table has no way to contradict itself. */
            if (f->json_default == NULL) {
                item = oe__verr_add(d, OE_VERR_MISSING);
                oe__diag_loc_key(item, name);
                /* `input` is the object that lacked the key, because a field
                 * that is missing has no value of its own to show. Corpus case
                 * 21 echoes the HTTP body `{}`; case 57 echoes the whole
                 * WebSocket envelope `{"type":"step"}`. Two different objects,
                 * and in both the one that was short of a key. */
                if (item != NULL) {
                    item->input.kind = OE_INPUT_JSON;
                    item->input.json = action;
                }
                continue;
            }
            if (!default_value(a, f, &made)) {
                continue; /* a malformed literal; the boot check names it */
            }
        } else if (!oe__validate_coerce(a, f->kind, v, &made, &slug)) {
            item = oe__verr_add(d, slug);
            oe__diag_loc_key(item, name);
            if (item != NULL) {
                item->input.kind = OE_INPUT_JSON;
                item->input.json = v;
            }
            continue;
        }
        (void) oe__json_push(validated, name, made);
    }
}

/* extra="forbid", which is the model config on the reference's Action base class
 * and therefore on every action any environment can declare. An unknown key is
 * an error and never something quietly ignored. */
static void validate_extras(const oe_json *action, const oe_field *fields,
                            oe_diag *d)
{
    size_t n = oe_json_len(action);
    size_t i;

    for (i = 0; i < n; i++) {
        oe_str        key;
        oe_diag_item *item;

        /* SAFETY: the duplicate-key test below is a backwards scan of this same
         * object, so without this the loop is O(n^2) in the number of keys the
         * peer sent — measured at 4.7 seconds of CPU for one 900 KB action.
         * Once the report has overflowed no later key can change a byte, so
         * stopping is byte-identical and bounds the work at 33 scans. The same
         * three lines guard the other two extra="forbid" loops, in
         * src/proto/decode.c and src/server/http_const.c. */
        if (d->overflowed) {
            break;
        }
        if (!oe_json_key_at(action, i, &key)) {
            continue;
        }
        if (table_declares(ACTION_BASE_FIELDS, key)
            || table_declares(fields, key)) {
            continue;
        }
        /* A duplicate key is legal JSON and the reference reads its document
         * into a dict, so only the last occurrence exists to be complained
         * about. oe_json_get already implements "the last one wins", so asking
         * it which node won is the whole of the rule. */
        if (oe_json_get(action, key) != oe_json_at(action, i)) {
            continue;
        }
        item = oe__verr_add(d, OE_VERR_EXTRA_FORBIDDEN);
        oe__diag_loc_key(item, key);
        if (item != NULL) {
            /* `input` is the offending VALUE here and the containing object for
             * `missing` above — two slugs, two scopes, both pinned: corpus case
             * 22 echoes `true` and case 63 echoes `{"amount":1}`. */
            item->input.kind = OE_INPUT_JSON;
            item->input.json = oe_json_at(action, i);
        }
    }
}

oe_err oe__validate_action(oe_arena *a, const oe_json *action,
                           const oe_field *fields, oe_diag *d,
                           const oe_json **out)
{
    oe_json      *validated;
    unsigned char before;

    if (a == NULL || d == NULL || out == NULL) {
        return OE_EUSAGE;
    }
    /* A non-object action is the envelope's business and not this function's:
     * `action` is typed Dict on HTTP and `data` is typed Dict on the WebSocket,
     * so both transports have already answered `dict_type` at their own `loc` by
     * the time anything reaches here. Arriving with a non-object means a bug in
     * the caller, not a fact about the peer. */
    if (!oe_json_is_obj(action)) {
        return OE_EUSAGE;
    }

    before    = d->count;
    validated = oe__json_new(a, OE_OBJ);

    validate_table(a, action, ACTION_BASE_FIELDS, d, validated);
    validate_table(a, action, fields, d, validated);
    validate_extras(action, fields, d);

    if (d->count != before || d->overflowed) {
        return OE_EVALID;
    }
    /* The single arena check the memory rule promises. Every builder above
     * writes nothing once the budget is gone, so one test here covers all of
     * them and no call site needed a guard of its own. */
    if (validated == NULL || !oe_arena_ok(a)) {
        return OE_ENOMEM;
    }
    *out = validated;
    return OE_OK;
}

oe_err oe__validate_check_defaults(oe_arena *a, const oe_field *fields,
                                   const oe_field **bad)
{
    size_t i;

    if (a == NULL || bad == NULL) {
        return OE_EUSAGE;
    }
    if (fields == NULL) {
        return OE_OK;
    }
    for (i = 0; fields[i].name != NULL; i++) {
        oe_json *made = NULL;

        if (fields[i].json_default == NULL) {
            continue; /* no default means required, and required is not a
                       * literal that could be malformed */
        }
        if (!default_value(a, &fields[i], &made)) {
            *bad = &fields[i];
            return OE_EVALID;
        }
        if (made == NULL) {
            return OE_ENOMEM;
        }
    }
    return OE_OK;
}
