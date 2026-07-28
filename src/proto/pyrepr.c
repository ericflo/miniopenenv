/* =============================================================================
 * pyrepr.c — one walk, two finishers, and a Python string literal in C.
 *
 * WHAT THIS IS      Three parts: the bounded sink, the walk that fills it, and
 *                   the two finishers that cut it the two ways the reference
 *                   cuts it.
 * WHAT THIS IS NOT  Reachable from an environment author. Nothing here is
 *                   declared in an installed header; this is protocol prose,
 *                   and the only reason a C program contains it is that the
 *                   reference leaks Python onto the wire.
 * READ THIS AFTER   src/proto/pyrepr.h, and then PART 3 of src/proto/jsonrpc.c,
 *                   which is where the bytes go.
 * KEY FACT          THE TRUNCATION IS PART OF THE PROTOCOL, not part of our
 *                   safety story. pydantic cuts an over-long `input_value` in
 *                   the MIDDLE, keeping both ends, and a server that emits the
 *                   whole repr is not merely more generous — it emits a
 *                   different sentence, and past our own message cap it emits a
 *                   mangled prefix of one, losing the documentation URL that
 *                   every captured `-32600` ends with.
 * EVIDENCE          pydantic 2.13.4, probed:
 *                     'A'*48        -> 'AAAA...AAAA'          (50 bytes, whole)
 *                     'A'*49        -> 24 A's + "..." + 23 A's
 *                     list(range(30)) -> [0, 1, 2, 3, 4, 5, 6, 7, ... 24, 25,
 *                                         26, 27, 28, 29]
 *                     'e'*60 in UTF-8 -> 12 chars + "..." + 11 chars, the cut
 *                                        moved BACK to a character boundary.
 * ========================================================================== */

#include "proto/pyrepr.h"

#include "wire/buf.h"
#include "wire/err.h"
#include "wire/json_write.h"
#include "wire/utf8.h"

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

/* =============================================================================
 * PART 1 — THE SINK
 *
 * The walk below produces as many bytes as the peer's document dictates, and
 * the answer is never longer than 52. So nothing accumulates: the sink keeps
 * the first OE_PYREPR_MAX bytes, a RING of the last OE_PYREPR_TAIL, and how
 * many there were altogether. Both finishers can be computed from those three,
 * and neither the memory nor the arena grows with the input.
 * ========================================================================== */

/* The one arithmetic relation the two finishers depend on, checked by the
 * compiler rather than by a comment: a cut result is HEAD + "..." + TAIL, and it
 * has to fit the buffer both of them write into. C99 has no _Static_assert, so
 * this is the negative-array-size idiom — edit any of the four constants in
 * wire/limits.h so that they disagree and this line stops compiling. */
typedef char oe__pyrepr_fits[
    (OE_PYREPR_HEAD + 3u + OE_PYREPR_TAIL <= OE_PYREPR_MAX) ? 1 : -1];

typedef struct {
    char      head[OE_PYREPR_MAX];
    char      tail[OE_PYREPR_TAIL]; /* a ring; byte i lives at i % TAIL */
    size_t    total;
    oe_arena *a;

    /* ONE scratch buffer for every number in the walk, cleared between them.
     * The alternative — a fresh oe_buf per number — costs an arena allocation
     * per numeric node in a tree the peer chose the size of, which is a
     * hundredfold amplification for a response that cannot exceed 52 bytes. */
    oe_buf num;
    bool   num_ready;
} sink;

static void sink_init(sink *s, oe_arena *a)
{
    s->total     = 0;
    s->a         = a;
    s->num_ready = false;
}

static void put(sink *s, oe_str piece)
{
    size_t i;

    for (i = 0; i < piece.n; i++) {
        if (s->total < OE_PYREPR_MAX) {
            s->head[s->total] = piece.p[i];
        }
        s->tail[s->total % OE_PYREPR_TAIL] = piece.p[i];
        s->total++;
    }
}

static void put_cstr(sink *s, const char *z)
{
    put(s, oe_str_cstr(z));
}

/* True for a UTF-8 continuation byte — the ones a cut must never land on. */
static bool is_cont(char c)
{
    return ((unsigned char) c & 0xC0u) == 0x80u;
}

/* =============================================================================
 * PART 2 — THE WALK
 *
 * JSON has seven kinds and Python prints six of them the way a C programmer
 * would guess. The seventh is a string, and it has rules.
 * ========================================================================== */

/* A number, spelled the way CPython's repr spells it.
 *
 * The number arm of a repr IS the JSON writer, and that is a fact rather than a
 * shortcut: `json.dumps` calls `float.__repr__` for a float and `int.__repr__`
 * for an int, so `repr(1e-05)` and `json.dumps(1e-05)` are the same five
 * characters. OE_JSON_COMPACT is the style that reproduces CPython's repr — see
 * the three-encoder table in src/wire/json_write.h.
 *
 * With no arena, or with one that has nothing left, the spelling is simply
 * absent from the sentence: a message that is missing a number beats no message
 * at all when the failure being reported may itself be exhaustion. */
static void put_number(sink *s, const oe_json *v)
{
    oe_jw w;

    if (s->a == NULL) {
        return;
    }
    if (!s->num_ready) {
        oe_buf_init(&s->num, s->a);
        s->num_ready = true;
    } else {
        oe_buf_clear(&s->num); /* length to zero, capacity kept: no new bytes */
    }
    oe_jw_init(&w, &s->num, OE_JSON_COMPACT);
    oe_jw_json(&w, v);
    if (oe_jw_finish(&w) == OE_OK) {
        put(s, oe_buf_str(&s->num));
    }
}

/* A string, the way Python prints one.
 *
 * Two rules and one honest limit:
 *   - the quote is `'`, unless the string contains a `'` and no `"`, in which
 *     case Python switches to `"` rather than escaping. That is why
 *     `repr("it's")` is `"it's"` and not `'it\'s'`.
 *   - backslash, the chosen quote, and the three named C0 escapes are escaped;
 *     every other byte below 0x20, and 0x7f, becomes `\xHH`.
 *
 * GAP-18: a non-ASCII byte is passed through untouched.
 * unspecified: nothing in the protocol says how a peer's string is spelled
 *              inside a validation message; this whole sentence is a Python
 *              exception that leaked onto the wire.
 * we chose:    ASCII exactly as CPython prints it, and bytes >= 0x80 verbatim.
 *              That is right for every PRINTABLE character, which is what a
 *              field name or a method name is, and differs from CPython for the
 *              unprintable ones, where it consults a Unicode category table
 *              this program does not carry and does not want.
 * a different implementer might: carry the table, or escape everything above
 *              ASCII, and no conformance criterion would notice either. */
static void put_str_repr(sink *s, oe_str v)
{
    static const char hex[] = "0123456789abcdef";
    char              quote = '\'';
    bool              has_single = false;
    bool              has_double = false;
    size_t            i;

    for (i = 0; i < v.n; i++) {
        if (v.p[i] == '\'') {
            has_single = true;
        } else if (v.p[i] == '"') {
            has_double = true;
        }
    }
    if (has_single && !has_double) {
        quote = '"';
    }

    put(s, oe_str_of(&quote, 1));
    for (i = 0; i < v.n; i++) {
        char          ch = v.p[i];
        unsigned char b  = (unsigned char) ch;

        if (ch == '\\') {
            put_cstr(s, "\\\\");
        } else if (ch == quote) {
            put_cstr(s, "\\");
            put(s, oe_str_of(&quote, 1));
        } else if (ch == '\n') {
            put_cstr(s, "\\n");
        } else if (ch == '\r') {
            put_cstr(s, "\\r");
        } else if (ch == '\t') {
            put_cstr(s, "\\t");
        } else if (b < 0x20u || b == 0x7fu) {
            char esc[4];
            esc[0] = '\\';
            esc[1] = 'x';
            esc[2] = hex[b >> 4];
            esc[3] = hex[b & 0x0fu];
            put(s, oe_str_of(esc, sizeof esc));
        } else {
            put(s, oe_str_of(&ch, 1));
        }
    }
    put(s, oe_str_of(&quote, 1));
}

static void walk(sink *s, const oe_json *v);

/* `[1, 2]` and `{'a': 1, 'b': 2}` — a comma AND a space between items, and a
 * colon AND a space inside a dict, because Python's repr is not JSON and does
 * not have json.dumps' compact separators. An empty one is `[]` / `{}`, which is
 * the two-character spelling corpus case 32 pins. */
static void walk_list(sink *s, const oe_json *v)
{
    size_t n = oe_json_len(v);
    size_t i;

    put_cstr(s, "[");
    for (i = 0; i < n; i++) {
        if (i > 0) {
            put_cstr(s, ", ");
        }
        walk(s, oe_json_at(v, i));
    }
    put_cstr(s, "]");
}

static void walk_dict(sink *s, const oe_json *v)
{
    size_t n = oe_json_len(v);
    size_t i;

    put_cstr(s, "{");
    for (i = 0; i < n; i++) {
        oe_str key;

        if (i > 0) {
            put_cstr(s, ", ");
        }
        if (oe_json_key_at(v, i, &key)) {
            put_str_repr(s, key); /* a dict key is a string, and reprs as one */
        }
        put_cstr(s, ": ");
        walk(s, oe_json_at(v, i));
    }
    put_cstr(s, "}");
}

static void walk(sink *s, const oe_json *v)
{
    oe_str text;

    switch (oe_json_kind_of(v)) {
    case OE_NULL:
        put_cstr(s, "None");
        break;
    case OE_BOOL:
        /* Capitalised, because Python capitalises them and JSON does not. This
         * one byte is the whole difference between a repr and a dump. */
        put_cstr(s, oe_json_bool(v, false) ? "True" : "False");
        break;
    case OE_INT:
    case OE_REAL:
        put_number(s, v);
        break;
    case OE_STR:
        if (oe_json_str(v, &text)) {
            put_str_repr(s, text);
        }
        break;
    case OE_ARR:
        walk_list(s, v);
        break;
    case OE_OBJ:
        walk_dict(s, v);
        break;
    }
}

/* =============================================================================
 * PART 3 — THE TWO FINISHERS
 * ========================================================================== */

/* The byte at absolute offset `i` of the full repr, for `i` inside the last
 * OE_PYREPR_TAIL bytes. That is the whole of what the ring is for. */
static char tail_byte(const sink *s, size_t i)
{
    return s->tail[i % OE_PYREPR_TAIL];
}

static oe_str emit(oe_pyrepr *out, const char *p, size_t n)
{
    if (n > 0) {
        memcpy(out->b + out->n, p, n);
        out->n += n;
    }
    return oe_str_of(out->b, out->n);
}

/* THE CUT. Over OE_PYREPR_LIMIT bytes, pydantic keeps the first
 * OE_PYREPR_HEAD and the last OE_PYREPR_TAIL with `...` between them — so a
 * reader sees both ends of the value rather than a prefix that could have been
 * anything. Each end is then moved to a character boundary: the head BACKWARDS,
 * because a cut mid-character is invalid UTF-8 and a text frame carrying that
 * obliges the peer to hang up (RFC 6455 section 8.1); the tail FORWARDS, past
 * the continuation bytes of a character whose lead byte was already lost. */
static oe_str finish_input(sink *s, oe_pyrepr *out)
{
    size_t pre;
    size_t off;

    out->n = 0;
    if (s->total <= OE_PYREPR_LIMIT) {
        /* It fits, so `head` holds the whole thing: OE_PYREPR_LIMIT is smaller
         * than OE_PYREPR_MAX by construction. */
        return emit(out, s->head, s->total);
    }

    pre = oe_utf8_truncate(s->head, OE_PYREPR_HEAD);
    (void) emit(out, s->head, pre);
    (void) emit(out, "...", 3);

    off = s->total - OE_PYREPR_TAIL;
    while (off < s->total && is_cont(tail_byte(s, off))) {
        off++;
    }
    while (off < s->total) {
        char c = tail_byte(s, off);

        (void) emit(out, &c, 1);
        off++;
    }
    return oe_str_of(out->b, out->n);
}

/* No cut at all — an f-string interpolates the whole value — so the only bound
 * is the buffer, and a caller that echoes this into a message still owes the
 * peer its own reflection cap. The one thing this DOES do is keep the result
 * valid UTF-8 when the buffer was the limit. */
static oe_str finish_plain(sink *s, oe_pyrepr *out)
{
    out->n = 0;
    if (s->total <= OE_PYREPR_MAX) {
        return emit(out, s->head, s->total);
    }
    return emit(out, s->head, oe_utf8_truncate(s->head, OE_PYREPR_MAX));
}

oe_str oe__pyrepr_input(oe_pyrepr *out, const oe_json *v, oe_arena *a)
{
    sink s;

    if (out == NULL) {
        return oe_str_empty();
    }
    sink_init(&s, a);
    walk(&s, v);
    return finish_input(&s, out);
}

/* The walk's string arm, reachable on its own. Nothing new is decided here: it
 * is put_str_repr and finish_plain, which is what `repr()` of a string is once
 * pydantic's cut is out of the picture. A caller that has an oe_str rather than
 * a node — the trainer door's `tool_name`, which a pydantic model on the
 * reference has already made a string — would otherwise have to build a JSON
 * node just to render it. */
oe_str oe__pyrepr_of_str(oe_pyrepr *out, oe_str v)
{
    sink s;

    if (out == NULL) {
        return oe_str_empty();
    }
    sink_init(&s, NULL);
    put_str_repr(&s, v);
    return finish_plain(&s, out);
}

oe_str oe__pyrepr_str(oe_pyrepr *out, const oe_json *v, oe_arena *a)
{
    sink   s;
    oe_str text;

    if (out == NULL) {
        return oe_str_empty();
    }
    sink_init(&s, a);

    /* THE ONE PLACE `str` AND `repr` DISAGREE, and it is why this function
     * exists at all: `f"{x}"` calls `str(x)`, and `str` of a string is that
     * string — no quotes, no escapes. Every other kind has no `__str__` of its
     * own and falls back to `__repr__`, so the walk below is identical.
     *
     * Corpus case 55 is the proof: `{"type":"bogus"}` comes back as
     * `Unknown message type: bogus`, not `... 'bogus'`. */
    if (oe_json_str(v, &text)) {
        put(&s, text);
    } else {
        walk(&s, v);
    }
    return finish_plain(&s, out);
}
