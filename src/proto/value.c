/* =============================================================================
 * value.c — the value API an environment author writes, over the value type the
 * codec reads.
 *
 * WHAT THIS IS      The implementation of section 3 of <openenv/openenv.h>,
 *                   ALL of it: twenty-odd one-line functions that put an
 *                   ergonomic face on
 *                   src/wire/json.h. `oe_obj_set_int(out->fields, "total", 6)`
 *                   is this file; `oe__json_push(fields, OE_STR("total"),
 *                   node)` is what it becomes.
 * WHAT THIS IS NOT  Protocol. Not one byte here is a byte a peer sees — only
 *                   what an environment BUILDS with it is, and that goes out
 *                   through src/proto/encode.c like everything else. Every
 *                   declaration this file implements is tagged [SDK] in the
 *                   installed header, and this is the file where that tag pays
 *                   for itself: change any of it and only C callers notice.
 * READ THIS AFTER   <openenv/openenv.h> section 3, and src/wire/json.h, which
 *                   is the same tree with the lifetimes visible.
 * KEY FACT          IT LIVES IN THIS DIRECTORY FOR A MECHANICAL REASON, and the
 *                   reason is worth a sentence because the file is otherwise
 *                   misfiled. src/wire/ may not name this project — not in a
 *                   comment and not in an #include line, which is
 *                   tools/check.sh rule 5 — and these functions are declared in
 *                   a header called <openenv/openenv.h>. So the ergonomics
 *                   cannot sit beside the tree they wrap, and they sit in the
 *                   first directory allowed to know both. Rule 14 still holds
 *                   here: no syscall, no clock, no writable file-scope memory.
 * EVIDENCE          None, and that is the point: nothing in this file is
 *                   observable from Python. The evidence for section 3 is
 *                   src/wire/json.h's number-tagging note and GAP-11 on
 *                   interior NULs.
 *
 * THE ONE THING WORTH KNOWING: THREE FUNCTIONS HERE ALLOCATE ON A READ.
 *   `oe_as_str`, `oe_obj_get_str` and `oe_key_at` hand back a `const char *`,
 *   and there is no `const char *` inside a parse tree to hand back: a string in
 *   a tree is a slice of the document and the byte after it is a quotation
 *   mark. So they copy, into the arena the VALUE was born in, which is the arena
 *   that already governs how long the value lives. The copy therefore obeys the
 *   same rule as everything else — it dies at your next call on that handle —
 *   and an author needs no new sentence to reason about it.
 *
 *   The alternative was to make the author write `oe_as_slice` and carry a
 *   length. That is the right primitive and it is exported beside these, but as
 *   the DEFAULT it would put a two-line idiom in every environment ever written
 *   to spare one small copy per field read.
 * ========================================================================== */

#include "openenv/openenv.h"
#include "wire/arena.h"
#include "wire/json.h"
#include "wire/limits.h"
#include "wire/str.h"

#include <string.h>

/* [SDK] OUR version, and not the protocol's — there is no protocol version
 * anywhere in OpenEnv. The note at the top of the installed header explains why
 * this project exports no oe_protocol_version(). */
const char *oe_version(void)
{
    return "0.1.0";
}

/* =============================================================================
 * PART 1 — CONSTRUCTION
 *
 * Two nodes and four scalars. The arena-taking forms are spelled with a visible
 * `oe_arena *` so that `grep -rn 'oe_arena \*' src/` enumerates every allocation
 * site in the program; the setters below take none, because a container
 * remembers where it grew and an environment author must never have to.
 * ========================================================================== */

oe_json *oe_json_obj(oe_arena *a)
{
    return oe__json_new(a, OE_OBJ);
}

oe_json *oe_json_arr(oe_arena *a)
{
    return oe__json_new(a, OE_ARR);
}

/* A copy of `n` bytes in `a`, as an oe_str. Keys and string values are both
 * copied — the header says a value is copied and says nothing about a key, and
 * copying both is the answer that cannot surprise anybody: an author who builds
 * a key in a stack buffer gets a working object rather than a dangling slice
 * that reads correctly until the frame returns. */
static oe_str dup_bytes(oe_arena *a, const char *p, size_t n)
{
    char *z;

    /* `p == NULL` and not just `n == 0`, because memcpy from a null pointer is
     * undefined however small `n` is — and a NULL/length pair is the ordinary
     * way an absent string comes out of a parse tree, so oe_obj_set_strn is
     * handed one by perfectly reasonable calling code. Guarding here fixes
     * every caller at once; oe_obj_set_str already passed 0 for a NULL and was
     * the only one of the pair that did. */
    if (p == NULL || n == 0) {
        return oe_str_empty();
    }
    z = oe_arena_alloc(a, n);
    if (z == NULL) {
        return oe_str_empty();
    }
    memcpy(z, p, n);
    return oe_str_of(z, n);
}

static oe_str dup_cstr(oe_arena *a, const char *z)
{
    return (z != NULL) ? dup_bytes(a, z, strlen(z)) : oe_str_empty();
}

/* Every setter below is this function with one line in front of it. It returns
 * the new node so the two container setters can hand it back, and NULL when the
 * arena refused — at which point NOTHING has been written, which is the whole
 * of why these can return void to the caller. */
static oe_json *put(oe_json *obj, const char *key, oe_kind kind)
{
    oe_arena *a;
    oe_json  *v;

    /* The guard comes FIRST. oe__json_arena is NULL-safe by construction, so
     * the other order was defined behaviour — and it read as a dereference
     * before a null check, which in a file whose whole job is to be the surface
     * an author imitates is a worse defect than a bug would be. append() below
     * has always been in this order; now the two siblings read alike. */
    if (obj == NULL || oe_json_kind_of(obj) != OE_OBJ || key == NULL) {
        return NULL;
    }
    a = oe__json_arena(obj);
    v = oe__json_new(a, kind);
    if (v == NULL || !oe__json_push(obj, dup_cstr(a, key), v)) {
        return NULL;
    }
    return v;
}

static oe_json *append(oe_json *arr, oe_kind kind)
{
    oe_json *v;

    if (arr == NULL || oe_json_kind_of(arr) != OE_ARR) {
        return NULL;
    }
    v = oe__json_new(oe__json_arena(arr), kind);
    if (v == NULL || !oe__json_push(arr, oe_str_empty(), v)) {
        return NULL;
    }
    return v;
}

void oe_obj_set_null(oe_json *obj, const char *key)
{
    (void) put(obj, key, OE_NULL);
}

void oe_obj_set_bool(oe_json *obj, const char *key, bool v)
{
    oe_json *n = put(obj, key, OE_BOOL);

    if (n != NULL) {
        n->as.b = v;
    }
}

void oe_obj_set_int(oe_json *obj, const char *key, int64_t v)
{
    oe_json *n = put(obj, key, OE_INT);

    if (n != NULL) {
        n->as.i = v;
    }
}

/* OE_INT and OE_REAL are separate tags because the difference is on the wire:
 * a `reward` of 3 and a `reward` of 3.0 are two different documents, and the
 * reference emits both. */
void oe_obj_set_real(oe_json *obj, const char *key, double v)
{
    oe_json *n = put(obj, key, OE_REAL);

    if (n != NULL) {
        n->as.d = v;
    }
}

void oe_obj_set_strn(oe_json *obj, const char *key, const char *v, size_t n)
{
    oe_json *node = put(obj, key, OE_STR);

    if (node != NULL) {
        node->as.s = dup_bytes(oe__json_arena(obj), v, n);
    }
}

void oe_obj_set_str(oe_json *obj, const char *key, const char *v)
{
    oe_obj_set_strn(obj, key, v, (v != NULL) ? strlen(v) : 0);
}

/* =============================================================================
 * THE ESCAPE HATCH FROM THE MEMORY RULE, AND THE ONLY ONE THERE IS
 *
 * <openenv/openenv.h> says it in one line — "Need something to outlive the next
 * call?  oe_json_dup(v, your_arena)" — and this is that line's implementation.
 * Everything else in this library hands you a borrowed view that dies at your
 * next call on the same handle; this makes a value that does not.
 *
 * SO IT COPIES THE BYTES, NOT JUST THE NODES. A tree's strings are slices of
 * the document it was parsed from, and a "copy" that shared them would be a
 * value whose lifetime is still the source arena's — which is exactly the thing
 * the caller was trying to escape, silently. Keys are copied for the same
 * reason.
 *
 * THE DEPTH CAP COUNTS CONTAINERS, EXACTLY AS json_parse.c DOES, and getting
 * that wrong by one level is what this paragraph used to do. `depth` is how
 * many containers are already open above this node; the parser tests it before
 * OPENING one and lets a scalar inside the deepest legal container cost
 * nothing, so `[` × 64 + `1` + `]` × 64 is a document it accepts. Testing the
 * cap for every node instead — the shape this function had — refused exactly
 * that document, which made the sentence "anything the parser accepted can be
 * copied" false for the one input at the boundary. It is checked now, in
 * t_json_parse.c, at all three of the parser, the writer and this copy.
 *
 * A caller assembling a tree by hand still cannot recurse further: the 65th
 * CONTAINER is refused wherever it came from.
 *
 * NULL comes back for a refusal of either kind, and nothing partial is ever
 * reachable: a subtree that could not be finished is dropped whole, because
 * the only pointer to it was the one being returned.
 * ========================================================================== */

static oe_json *dup_into(oe_arena *a, const oe_json *v, int depth)
{
    oe_kind  kind;
    oe_json *n;
    oe_str   s;
    size_t   len;
    size_t   i;

    if (v == NULL) {
        return NULL;
    }
    kind = oe_json_kind_of(v);
    if ((kind == OE_ARR || kind == OE_OBJ) && depth >= OE_JSON_MAX_DEPTH) {
        return NULL;
    }
    n = oe__json_new(a, kind);
    if (n == NULL) {
        return NULL;
    }
    switch (oe_json_kind_of(v)) {
    case OE_NULL:
        break;
    case OE_BOOL:
        n->as.b = oe_json_bool(v, false);
        break;
    case OE_INT:
        n->as.i = oe_json_int(v, 0);
        break;
    case OE_REAL:
        n->as.d = oe_json_real(v, 0.0);
        break;
    case OE_STR:
        if (oe_json_str(v, &s)) {
            n->as.s = dup_bytes(a, s.p, s.n);
        }
        break;
    case OE_ARR:
    case OE_OBJ:
        len = oe_json_len(v);
        for (i = 0; i < len; i++) {
            oe_str   key   = oe_str_empty();
            oe_json *child = dup_into(a, oe_json_at(v, i), depth + 1);

            (void) oe_json_key_at(v, i, &key); /* false, and empty, for an array */
            if (child == NULL
                || !oe__json_push(n, dup_bytes(a, key.p, key.n), child)) {
                return NULL;
            }
        }
        break;
    }
    return n;
}

oe_json *oe_json_dup(const oe_json *v, oe_arena *dst)
{
    return (dst != NULL) ? dup_into(dst, v, 0) : NULL;
}

/* Dup, then push. It is a separate function rather than
 * `oe_obj_set_json(o, k, oe_json_dup(v, ...))` because the arena an author
 * would have to name is the one `obj` already remembers, and making them type
 * it would put the one token this API exists to hide back into every call. */
void oe_obj_set_json(oe_json *obj, const char *key, const oe_json *v)
{
    oe_arena *a;
    oe_json  *copy;

    if (obj == NULL || oe_json_kind_of(obj) != OE_OBJ || key == NULL) {
        return;
    }
    a    = oe__json_arena(obj);
    copy = dup_into(a, v, 0);
    if (copy == NULL) {
        return; /* nothing written; the encode boundary reports the arena */
    }
    (void) oe__json_push(obj, dup_cstr(a, key), copy);
}

oe_json *oe_obj_set_obj(oe_json *obj, const char *key)
{
    return put(obj, key, OE_OBJ);
}

oe_json *oe_obj_set_arr(oe_json *obj, const char *key)
{
    return put(obj, key, OE_ARR);
}

void oe_arr_add_bool(oe_json *arr, bool v)
{
    oe_json *n = append(arr, OE_BOOL);

    if (n != NULL) {
        n->as.b = v;
    }
}

void oe_arr_add_int(oe_json *arr, int64_t v)
{
    oe_json *n = append(arr, OE_INT);

    if (n != NULL) {
        n->as.i = v;
    }
}

void oe_arr_add_real(oe_json *arr, double v)
{
    oe_json *n = append(arr, OE_REAL);

    if (n != NULL) {
        n->as.d = v;
    }
}

void oe_arr_add_str(oe_json *arr, const char *v)
{
    oe_json *n = append(arr, OE_STR);

    if (n != NULL) {
        n->as.s = dup_cstr(oe__json_arena(arr), v);
    }
}

oe_json *oe_arr_add_obj(oe_json *arr)
{
    return append(arr, OE_OBJ);
}

oe_json *oe_arr_add_arr(oe_json *arr)
{
    return append(arr, OE_ARR);
}

/* =============================================================================
 * PART 2 — READING
 *
 * Every getter tolerates a NULL, tolerates a wrong tag, and takes the answer to
 * give instead. There is deliberately no error path: a missing key is a fact
 * about a message, not an exception, and code that reads a message should read
 * like the message. That is why envs/echo.c contains no null check.
 * ========================================================================== */

oe_kind oe_kind_of(const oe_json *v)
{
    return oe_json_kind_of(v);
}

const oe_json *oe_obj_get(const oe_json *obj, const char *key)
{
    return (key != NULL) ? oe_json_get(obj, oe_str_cstr(key)) : NULL;
}

size_t oe_len(const oe_json *v)
{
    return oe_json_len(v);
}

const oe_json *oe_at(const oe_json *arr, size_t i)
{
    return oe_json_at(arr, i);
}

const oe_json *oe_val_at(const oe_json *obj, size_t i)
{
    return oe_json_at(obj, i);
}

/* The copy-on-read described in the banner: a string containing an interior NUL
 * comes back as the fallback and never as a truncated prefix. The truncated
 * form is the dangerous one — the validator saw `safe ; rm -rf /` and the
 * caller would act on `safe`.
 *
 * GAP-11: what a NUL inside a JSON string means to a program written in C.
 * unspecified: a string holding one NUL byte is well-formed JSON (RFC 8259
 *              section 7) and a perfectly ordinary Python `str`, so the
 *              reference has no rule about it and no reason to want one. Every
 *              C API that returns a `const char *` needs one.
 * we chose:    length-carrying `oe_str` end to end, and this accessor REFUSES:
 *              a value with an interior NUL yields the caller's fallback, so
 *              the C string an author reads is never a shortened version of the
 *              string the validator checked. `oe_as_slice` is the faithful form
 *              and is exported beside it.
 * a different implementer might: truncate at the NUL, which is what a
 *              `strdup`-shaped API does by construction; or reject the document
 *              at parse time. The first is the one that turns a validated value
 *              into a different value between two lines of the same function. */
static const char *cstr_in(oe_arena *a, oe_str s, const char *fallback)
{
    char *z;

    if (oe_str_has_nul(s)) {
        return fallback;
    }
    z = oe_arena_alloc(a, s.n + 1);
    if (z == NULL) {
        return fallback;
    }
    if (s.n > 0) {
        memcpy(z, s.p, s.n);
    }
    z[s.n] = '\0';
    return z;
}

const char *oe_key_at(const oe_json *obj, size_t i)
{
    oe_str key;

    if (!oe_json_key_at(obj, i, &key)) {
        return NULL;
    }
    return cstr_in(oe__json_arena(obj), key, NULL);
}

const char *oe_as_str(const oe_json *v, const char *fallback)
{
    oe_str s;

    if (!oe_json_str(v, &s)) {
        return fallback;
    }
    return cstr_in(oe__json_arena(v), s, fallback);
}

/* The faithful form: bytes and a length, no copy, no refusal. Use it when the
 * value may contain anything at all. */
bool oe_as_slice(const oe_json *v, const char **p, size_t *n)
{
    oe_str s;

    if (p == NULL || n == NULL || !oe_json_str(v, &s)) {
        return false;
    }
    *p = s.p;
    *n = s.n;
    return true;
}

int64_t oe_as_int(const oe_json *v, int64_t fallback)
{
    return oe_json_int(v, fallback);
}

double oe_as_real(const oe_json *v, double fallback)
{
    return oe_json_real(v, fallback);
}

bool oe_as_bool(const oe_json *v, bool fallback)
{
    return oe_json_bool(v, fallback);
}

const char *oe_obj_get_str(const oe_json *o, const char *k, const char *fb)
{
    return oe_as_str(oe_obj_get(o, k), fb);
}

int64_t oe_obj_get_int(const oe_json *o, const char *k, int64_t fb)
{
    return oe_as_int(oe_obj_get(o, k), fb);
}

double oe_obj_get_real(const oe_json *o, const char *k, double fb)
{
    return oe_as_real(oe_obj_get(o, k), fb);
}

bool oe_obj_get_bool(const oe_json *o, const char *k, bool fb)
{
    return oe_as_bool(oe_obj_get(o, k), fb);
}
