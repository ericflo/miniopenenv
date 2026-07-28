/* =============================================================================
 * pyrepr.h — a JSON value, spelled the way Python spells it.
 *
 * WHAT THIS IS      Two renderers over one walk. A C server owes the wire a
 *                   Python `repr()` in two unrelated places, and this is the
 *                   only file that knows how one is spelled.
 * WHAT THIS IS NOT  A serialiser. Nothing here produces JSON, nothing here is
 *                   parseable by anything, and no client may read the result as
 *                   data: both outputs land INSIDE an English sentence.
 * READ THIS AFTER   src/proto/jsonrpc.c PART 3, which is the argument for why a
 *                   Python exception's `str()` is protocol rather than a joke.
 * KEY FACT          THE TWO RENDERERS DIFFER IN TWO PLACES, and both differences
 *                   are the reference's rather than ours:
 *
 *                     oe__pyrepr_input   pydantic's `input_value=`. TRUNCATED at
 *                                        fifty bytes, `repr()` for every kind.
 *                     oe__pyrepr_str     an f-string's `{value}`, i.e. Python's
 *                                        `str()`. NOT truncated, and a STRING
 *                                        comes back BARE — no quotes, no
 *                                        escaping — while every other kind is
 *                                        its repr, because `str` and `repr`
 *                                        agree on everything except `str`.
 * EVIDENCE          Probed against pydantic 2.13.4, the version the reference
 *                   ran: 'A'*48 is echoed whole and 'A'*49 comes back as
 *                   24 A's + "..." + 23 A's. Corpus cases 32, 35, 38 pin the
 *                   untruncated shape; cases 55 and 56 pin the bare string.
 *
 * WHY IT IS BOUNDED, AND WHY THAT IS NOT A DIVERGENCE.
 *   The value being rendered is the PEER'S, so its repr is as long as the peer
 *   likes. pydantic's own answer to that is the fifty-byte cut above, which
 *   means the interesting output is 52 bytes whatever arrives. So the walk keeps
 *   the first OE_PYREPR_MAX bytes, a ring of the last OE_PYREPR_TAIL, and a
 *   count — three fixed-size fields, no allocation for the text, and no
 *   dependence on how big the peer's document was.
 * ========================================================================== */
#ifndef OE_PROTO_PYREPR_H
#define OE_PROTO_PYREPR_H

#include "wire/arena.h"
#include "wire/json.h"
#include "wire/limits.h"
#include "wire/str.h"

#include <stddef.h>

/* [SDK] The result, and the storage behind it. Declare one on the stack beside
 * the sentence it is going into; the returned oe_str points into it and dies
 * with it. Nothing here is owned and nothing here is freed. */
typedef struct {                /* [SDK] */
    char   b[OE_PYREPR_MAX];
    size_t n;
} oe_pyrepr;

/* [WIRE] pydantic's `input_value=<repr>`, truncated exactly as pydantic
 * truncates it: at most OE_PYREPR_LIMIT bytes pass through whole, and anything
 * longer comes back as the first OE_PYREPR_HEAD bytes, `...`, and the last
 * OE_PYREPR_TAIL — each end moved to a UTF-8 character boundary, so the result
 * is always a legal string in a text frame.
 *
 * `a` is used for exactly one thing: spelling a NUMBER, which goes through the
 * JSON writer because `repr(1e-05)` and `json.dumps(1e-05)` are the same five
 * characters and this program already owns that rule once. A NULL arena, or an
 * exhausted one, leaves numbers out of the sentence rather than failing. */
oe_str oe__pyrepr_input(oe_pyrepr *out, const oe_json *v, oe_arena *a);

/* [WIRE] Python's `str(value)`, as it appears interpolated into an f-string.
 * Identical to the above for every kind EXCEPT a string, which comes back with
 * no quotes and no escaping, and with no fifty-byte cut anywhere.
 *
 * It is bounded only by OE_PYREPR_MAX, which is deliberately larger than
 * OE_REFLECT_MAX: a caller echoing this into a message still owes the peer its
 * own reflection cap, and this buffer is sized so that cap can still tell it
 * fired. */
oe_str oe__pyrepr_str(oe_pyrepr *out, const oe_json *v, oe_arena *a);

/* [WIRE] `repr()` of a STRING, which is the one thing the two above cannot
 * spell: `oe__pyrepr_input` reprs it and then applies pydantic's fifty-byte
 * cut, and `oe__pyrepr_str` is the arm that deliberately drops the quotes.
 *
 * It exists because the trainer door owes one sentence that neither of those
 * produces. FastMCP raises `NotFoundError(f"Unknown tool: {name!r}")`
 * (fastmcp/server/server.py:1300) — `!r`, so quoted and escaped — and that
 * string is a captured byte: corpus case 74 frame 4 is
 * `"message":"Unknown tool: 'nope'"`. src/proto/tool.c composes the sentence
 * around this call.
 *
 * No arena, because a string has no number in it to spell. Bounded by
 * OE_PYREPR_MAX like its neighbour, and for the same reason. */
oe_str oe__pyrepr_of_str(oe_pyrepr *out, oe_str v);

#endif /* OE_PROTO_PYREPR_H */
