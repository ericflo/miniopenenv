/* json.c — the value type's own two operations: building a node and reading one
 * back. Not protocol; see wire/json.h for why 3 and 3.0 are different tags.
 *
 * WHAT THIS IS. Everything about an oe_json that is not parsing and not writing.
 * It is next door to json_parse.c rather than inside it so that json_parse.c can
 * end where the grammar ends — a file whose banner says "the parser is at the
 * bottom" has to be a file whose bottom is the parser.
 *
 * WHAT THIS IS NOT. A schema, a validator, or a mapping onto anybody's struct.
 * Every accessor here survives a NULL and a wrong tag and takes the answer to
 * give instead, because a missing key is a fact about a message and not an
 * exception. */

#include "wire/json.h"

#include "wire/bytes.h"

#include <string.h>


/* =============================================================================
 * Construction
 * ========================================================================== */

oe_json *oe__json_new(oe_arena *a, oe_kind kind)
{
    oe_json *v = oe_arena_alloc_zero(a, sizeof *v);

    if (v == NULL) {
        return NULL; /* refused, and nothing partial is handed back */
    }
    v->kind = kind;
    /* Stamped unconditionally, because the fields exist unconditionally — see
     * the note on struct oe_json in wire/json.h. Only the CHECK is conditional. */
    v->born_in  = a;
    v->born_gen = oe_arena_gen(a);
    if (kind == OE_ARR || kind == OE_OBJ) {
        v->as.coll.a = a; /* a container remembers where to grow */
    }
    return v;
}

oe_arena *oe__json_arena(const oe_json *v)
{
    return (v != NULL) ? v->born_in : NULL;
}

bool oe__json_push(oe_json *c, oe_str key, oe_json *val)
{
    oe_json_coll *k;

    /* Visible across translation units, so it checks its own preconditions
     * rather than trusting them: pushing into a scalar would write through the
     * wrong arm of the union. */
    if (c == NULL || val == NULL || (c->kind != OE_ARR && c->kind != OE_OBJ)) {
        return false;
    }
    k = &c->as.coll;

    if (k->len == k->cap) {
        /* An arena cannot extend or release a block, so growth means a bigger
         * block and an abandoned old one. Doubling bounds the waste at under
         * twice the final size and the copies at log2 of it; the arena's budget
         * bounds it absolutely. Same trade, same reasoning, as wire/buf.h. */
        size_t          want = (k->cap == 0) ? 8 : k->cap * 2;
        size_t          bytes;
        oe_json_member *grown;

        if (k->cap > SIZE_MAX / 2
            || !oe_mul_size(want, sizeof(oe_json_member), &bytes)) {
            return false;
        }
        grown = oe_arena_alloc(k->a, bytes);
        if (grown == NULL) {
            return false;
        }
        if (k->len > 0) {
            memcpy(grown, k->at, k->len * sizeof(oe_json_member));
        }
        k->at  = grown;
        k->cap = want;
    }
    k->at[k->len].key = key;
    k->at[k->len].val = val;
    k->len++;
    return true;
}

/* =============================================================================
 * Reading a tree
 *
 * The accessors sit beside the constructors above because together they are the
 * parser's contract: what the constructors are allowed to build is exactly what
 * these are able to report. Every one of them survives a NULL and a wrong tag,
 * and every one of them checks the arena generation first in a debug build, so
 * a value read after the arena that owned it was reset aborts here instead of
 * returning a plausible lie.
 * ========================================================================== */

oe_kind oe_json_kind_of(const oe_json *v)
{
    if (v == NULL) {
        return OE_NULL;
    }
    OE_JSON_GUARD(v);
    return v->kind;
}

bool oe_json_is_null(const oe_json *v)
{
    return oe_json_kind_of(v) == OE_NULL;
}

bool oe_json_is_bool(const oe_json *v)
{
    return oe_json_kind_of(v) == OE_BOOL;
}

bool oe_json_is_int(const oe_json *v)
{
    return oe_json_kind_of(v) == OE_INT;
}

bool oe_json_is_real(const oe_json *v)
{
    return oe_json_kind_of(v) == OE_REAL;
}

bool oe_json_is_num(const oe_json *v)
{
    oe_kind k = oe_json_kind_of(v);

    return k == OE_INT || k == OE_REAL;
}

bool oe_json_is_str(const oe_json *v)
{
    return oe_json_kind_of(v) == OE_STR;
}

bool oe_json_is_arr(const oe_json *v)
{
    return oe_json_kind_of(v) == OE_ARR;
}

bool oe_json_is_obj(const oe_json *v)
{
    return oe_json_kind_of(v) == OE_OBJ;
}

static bool oe_json_is_coll(const oe_json *v)
{
    oe_kind k = oe_json_kind_of(v);

    return k == OE_ARR || k == OE_OBJ;
}

size_t oe_json_len(const oe_json *v)
{
    if (!oe_json_is_coll(v)) {
        return 0;
    }
    return v->as.coll.len;
}

const oe_json *oe_json_at(const oe_json *v, size_t i)
{
    if (!oe_json_is_coll(v) || i >= v->as.coll.len) {
        return NULL;
    }
    return v->as.coll.at[i].val;
}

bool oe_json_key_at(const oe_json *obj, size_t i, oe_str *out)
{
    if (!oe_json_is_obj(obj) || i >= obj->as.coll.len) {
        return false;
    }
    *out = obj->as.coll.at[i].key;
    return true;
}

/* GAP-16: which member wins when a document names one key twice.
 * unspecified: RFC 8259 section 4 says the names in an object SHOULD be unique
 *              and that the behaviour of an implementation given a repeated
 *              name is unpredictable. Nothing upstream states a rule either,
 *              because nothing upstream had to: a dict comprehension has one.
 * we chose:    the last member wins for a lookup, and every member stays in the
 *              tree in the order it arrived — so a lookup agrees with the
 *              upstream reader and a document that is read and written back is
 *              unchanged. tests/t_json_parse.c pins both halves.
 * a different implementer might: refuse the document outright, which several
 *              hardened parsers do; or keep the FIRST member, which is what a
 *              streaming parser that ignores a key it already has would do.
 *              Both are conforming, and each turns a request one of the others
 *              accepts into a different value or a refusal. */
const oe_json *oe_json_get(const oe_json *obj, oe_str key)
{
    size_t i;

    if (!oe_json_is_obj(obj)) {
        return NULL;
    }
    /* Backwards, because a duplicate key is legal and CPython's dict keeps the
     * last one. Scanning from the end costs exactly what scanning from the
     * front costs and makes us agree with the reference for free. */
    for (i = obj->as.coll.len; i > 0; i--) {
        if (oe_str_eq(obj->as.coll.at[i - 1].key, key)) {
            return obj->as.coll.at[i - 1].val;
        }
    }
    return NULL;
}

bool oe_json_bool(const oe_json *v, bool fallback)
{
    return oe_json_is_bool(v) ? v->as.b : fallback;
}

int64_t oe_json_int(const oe_json *v, int64_t fallback)
{
    /* No silent truncation of a real. 3.7 is not 3, and a caller that wants
     * rounding can see the tag and do it where the reader can see it too. */
    return oe_json_is_int(v) ? v->as.i : fallback;
}

double oe_json_real(const oe_json *v, double fallback)
{
    if (oe_json_is_real(v)) {
        return v->as.d;
    }
    if (oe_json_is_int(v)) {
        return (double) v->as.i; /* exact below 2^53, rounded above it */
    }
    return fallback;
}

bool oe_json_str(const oe_json *v, oe_str *out)
{
    if (!oe_json_is_str(v)) {
        return false;
    }
    *out = v->as.s;
    return true;
}

bool oe_json_str_is_slice(const oe_json *v, const char *doc, size_t n)
{
    oe_str s;

    if (!oe_json_str(v, &s) || s.p == NULL) {
        return false;
    }
    /* Comparing pointers into two different objects is not something C defines
     * an answer for, which is precisely why no code in the library does it and
     * why this function exists only so a test can. */
    return s.p >= doc && s.p <= doc + n && s.n <= (size_t) (doc + n - s.p);
}
