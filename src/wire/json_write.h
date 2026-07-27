/* json_write.h — turning a value back into bytes. The other half of wire/json.h,
 * in its own header because it documents a different translation unit. Not
 * protocol; see docs/TOUR.md.
 *
 * WHY IT IS SPLIT OFF. wire/json.h is what a reader arriving from docs/TOUR.md
 * reads before json_parse.c, and they need the value type, the grammar and the
 * parse contract. The writing API is a hundred and fifty lines about a file
 * they are not reading yet, and it is the only reason json.h would have to
 * include wire/buf.h. Two headers, two translation units, one concept each.
 *
 * Include this one to build or serialise JSON; include wire/json.h alone to
 * read it. This header includes that one, so including both is fine. */
#ifndef OE_WIRE_JSON_WRITE_H
#define OE_WIRE_JSON_WRITE_H

#include "wire/buf.h"
#include "wire/err.h"
#include "wire/json.h"
#include "wire/limits.h"
#include "wire/str.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* =============================================================================
 * WRITING
 *
 * THREE OUTPUT STYLES, BECAUSE ONE SERVER REALLY DOES SPEAK THREE.
 *   The reference implementation this project reproduces has three JSON
 *   encoders in one process, and all three are on the wire:
 *
 *     A  compact separators (`,` `:`), and the interpreter's own float repr.
 *        Its HTTP bodies.
 *     B  the SAME encoder left at its default separators (`, ` `: `). One
 *        endpoint. Compare cases 65 and 68 of the corpus: identical values,
 *        captured bytes differing in exactly those spaces.
 *     C  a DIFFERENT library — the one that serialises the response objects —
 *        with compact separators and its own, different, float rule. This is
 *        the encoder that produces every WebSocket frame, which is to say
 *        every byte the application layer above this one ever exchanges.
 *
 *   A writer with one style cannot reproduce two, and a project whose
 *   acceptance test is a byte diff has to reproduce all three. So the style is
 *   a parameter, and it is the only formatting knob there is: no indentation,
 *   no newlines, no sorting.
 *
 *   A AND C DIFFER ONLY IN HOW A REAL IS SPELLED, and only for small
 *   magnitudes — but they differ on 0.8% of all finite doubles, and the
 *   difference is on the path that carries the numbers this protocol is for:
 *
 *               1e-4     1e-5      1e-6     2.5e-6    1e-7
 *     A/B      0.0001    1e-05     1e-06    2.5e-06   1e-07
 *     C        0.0001    0.00001   1e-6     2.5e-6    1e-7
 *
 *   Two knobs, both visible above: C stays in fixed notation one decade further
 *   down, and C does not pad a one-digit exponent to two. Positive exponents
 *   are unaffected, because scientific notation does not begin until 1e16 and
 *   that exponent already has two digits.
 *
 * CONTROLLED KEY ORDER IS THE POINT OF THE BUILDER.
 *   Nothing in RFC 8259 makes object key order meaningful, and everything in a
 *   byte-exact fixture comparison does. So there is no "set key" operation that
 *   might reorder, no hash table, and no sort: oe_jw_key writes a key where the
 *   caller writes it, and the order of the calls is the order on the wire. A
 *   tree written with oe_json_write comes out in the tree's insertion order for
 *   the same reason.
 *
 * IT CANNOT FAIL FROM THE CALLER'S POINT OF VIEW.
 *   Every oe_jw_* call returns void and every one is safe on an exhausted
 *   arena, a poisoned buffer, a NULL writer and a writer that already failed.
 *   The first failure is latched and everything after it writes nothing —
 *   never a truncated prefix. One oe_jw_finish at the end is the whole error
 *   surface, exactly as oe_buf does it, and for the same reason: half a
 *   message must never be mistaken for a message.
 *
 * WHAT IT GUARANTEES ABOUT ITS OUTPUT.
 *   If oe_jw_finish returns OE_OK then the bytes appended since oe_jw_init are
 *   one complete, well-formed RFC 8259 document in valid UTF-8. There is no
 *   configuration under which this writer emits `NaN`, `Infinity`, an unquoted
 *   key, a trailing comma, or a byte sequence that is not valid UTF-8 — the
 *   four things a JSON writer is usually willing to emit and no JSON reader is
 *   obliged to accept.
 * ========================================================================== */

/* Encoder A, B and C of the three above. The suffix on the third names the one
 * thing that distinguishes it: it spells a real with the fewest exponents it
 * can, reaching for scientific notation a decade later and never padding the
 * exponent. Everything else about it is OE_JSON_COMPACT. */
typedef enum {
    OE_JSON_COMPACT = 0,     /* A: {"a":1,"b":[2,3]}      1e-05, 1e-06     */
    OE_JSON_SPACED,          /* B: {"a": 1, "b": [2, 3]}  1e-05, 1e-06     */
    OE_JSON_COMPACT_LEAN_EXP /* C: {"a":1,"b":[2,3]}      0.00001, 1e-6    */
} oe_json_style;

/* THE WRITER'S CAP IS NOT THE PARSER'S, AND THE DIFFERENCE IS DELIBERATE.
 *
 * A caller that has to re-emit a value it was GIVEN — an error report echoing
 * the offending document back inside an envelope of its own — needs to write at
 * a greater depth than that value was read at. If the two caps were equal, a
 * document the parser accepted at exactly OE_JSON_MAX_DEPTH could not be
 * written back inside so much as one wrapping object, and the failure would
 * land on the party that did nothing wrong: the answer would be lost, not the
 * input refused. So the writer gets OE_JSON_ECHO_HEADROOM extra levels, whose
 * reason lives beside the number in wire/limits.h.
 *
 * Nothing about the input side changes. The parser still refuses past
 * OE_JSON_MAX_DEPTH, so this cannot be used to get a deeper document accepted;
 * it only makes an accepted one writable. */
#define OE_JW_MAX_DEPTH (OE_JSON_MAX_DEPTH + OE_JSON_ECHO_HEADROOM)

/* The open containers, innermost last. `kind` is what a close must match,
 * `started` is whether a comma is owed before the next item, and `keyed` is
 * whether an object is presently between its key and its value. Three bytes per
 * level and OE_JW_MAX_DEPTH levels: the writer's whole memory, on the caller's
 * stack, so serialising cannot allocate. */
typedef struct {
    unsigned char kind;
    bool          started;
    bool          keyed;
} oe_jw_level;

typedef struct {
    oe_buf       *out;
    oe_json_style style;
    oe_err        err;   /* the FIRST failure, latched; OE_OK while healthy */
    int           depth; /* open containers; 0 is the top level            */
    oe_jw_level   lv[OE_JW_MAX_DEPTH + 1];
} oe_jw;

void oe_jw_init(oe_jw *w, oe_buf *out, oe_json_style style);

/* True while nothing has gone wrong. Useful in a long loop that would otherwise
 * keep formatting values into a buffer that has already refused them; skipping
 * that work is an optimisation, never a correctness requirement. */
bool oe_jw_ok(const oe_jw *w);

/* The one check. OE_OK, or the first thing that went wrong:
 *   OE_ENOMEM  the arena behind the buffer refused, so the bytes are incomplete
 *   OE_EDEPTH  nesting past OE_JW_MAX_DEPTH — the parser's cap plus the echo
 *              headroom argued above
 *   OE_EUTF8   a string was not valid UTF-8 (see oe_jw_str)
 *   OE_EUSAGE  a structural misuse: a value with no key inside an object, a key
 *              outside one, a container closed with the wrong bracket, a
 *              container left open, or a second value at the top level. Every
 *              one of those is a bug in the calling code, not in the input. */
oe_err oe_jw_finish(oe_jw *w);

void oe_jw_obj_open(oe_jw *w);
void oe_jw_obj_close(oe_jw *w);
void oe_jw_arr_open(oe_jw *w);
void oe_jw_arr_close(oe_jw *w);

/* A member name, written where the caller writes it. Must be followed by
 * exactly one value. */
void oe_jw_key(oe_jw *w, oe_str key);

void oe_jw_null(oe_jw *w);
void oe_jw_bool(oe_jw *w, bool v);
void oe_jw_int(oe_jw *w, int64_t v);

/* A real. Emitted as the shortest decimal string that reads back as this exact
 * double, and always recognisable AS a real: an integral value comes out with a
 * trailing `.0`, because a peer that reads `2` and a peer that reads `2.0` have
 * read two different documents and the reference emits the second one.
 *
 * The style decides where fixed notation gives way to scientific and how the
 * exponent is spelled — see the table above oe_json_style. Everything else
 * about the number, including which digits it has, is the same in all three.
 *
 * RFC 8259 has no production for an infinity and none for a NaN, so neither has
 * a spelling this function could use. Both are written as `null` — which is
 * also what all three reference encoders emit for them. */
void oe_jw_real(oe_jw *w, double v);

/* A string. The bytes go out as they came in — raw UTF-8, no \u escaping of
 * anything above ASCII — with `"`, `\` and the C0 controls escaped and nothing
 * else. The slice must be valid UTF-8; if it is not, the writer latches
 * OE_EUTF8 rather than emitting it, because a text frame carrying malformed
 * UTF-8 obliges the peer to drop the connection (RFC 6455 §8.1), which turns
 * one bad string into a lost session. An interior NUL is legal UTF-8, is
 * written as the six-byte escape for U+0000, and never treated as an end. */
void oe_jw_str(oe_jw *w, oe_str s);

/* A whole subtree, in insertion order, through the same primitives above. */
void oe_jw_json(oe_jw *w, const oe_json *v);

/* Tree -> bytes, in one call. `oe_json_write` is the compact form and is the
 * spelling the installed header re-declares. Both return what oe_jw_finish
 * returns, and both append nothing at all when they return non-OK... with the
 * one exception every arena-backed builder shares: a buffer that ran out of
 * room mid-document holds a prefix, which is why the caller must look at the
 * return value before sending anything. */
oe_err oe_json_write_style(const oe_json *v, oe_buf *out, oe_json_style style);
oe_err oe_json_write(const oe_json *v, oe_buf *out);

#endif /* OE_WIRE_JSON_WRITE_H */
