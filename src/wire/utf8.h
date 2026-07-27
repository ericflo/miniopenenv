/* utf8.h — UTF-8 validation that survives being interrupted, plus the code-point
 * conversions a JSON codec needs. Not protocol; see docs/TOUR.md.
 *
 * WHY THIS IS NOT JUST `bool valid(buf, len)`.
 *   A WebSocket text message may arrive as any number of frames, cut at any byte
 *   the sender likes — including the second byte of a three-byte character. So
 *   there are exactly three ways to answer "is this message valid UTF-8?", and
 *   two of them are wrong:
 *     - validate each frame on its own: rejects legal messages, because the tail
 *       of one frame and the head of the next are halves of one character;
 *     - buffer the whole message and validate at the end: correct, but it means
 *       accepting up to OE_WS_MAX_MESSAGE bytes of a message already known to be
 *       garbage, and RFC 6455 5.6/8.1 wants the failure as soon as it is known;
 *     - carry the half-finished character across the call. That is this file.
 *   Feed it any slicing of the same byte stream and the answer is identical.
 *   t_utf8.c asserts exactly that, by splitting each vector at every offset.
 *
 * WHAT IT REFUSES (RFC 3629, Unicode Table 3-7): overlong encodings, the
 * surrogate range U+D800..U+DFFF, anything above U+10FFFF, the obsolete five-
 * and six-byte forms, and a sequence that simply stops early. There is no
 * substitution mode: nothing here ever silently turns bad bytes into U+FFFD,
 * because a validator that repairs its input is a validator that cannot be used
 * to decide whether to hang up. */
#ifndef OE_WIRE_UTF8_H
#define OE_WIRE_UTF8_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "wire/err.h"

/* RFC 3629 capped UTF-8 at four bytes when it capped Unicode at U+10FFFF. */
#define OE_UTF8_MAX_BYTES 4

/* The largest scalar value there is. Above this, no encoding exists. */
#define OE_UTF8_CP_MAX ((uint32_t) 0x10FFFFu)

/* --- the incremental validator ----------------------------------------------
 * Three bytes of memory, and that is the whole trick. `need` is how many
 * continuation bytes the character in progress still owes; `lo`/`hi` are the
 * range the next one of them must fall in, which is where overlongs and
 * surrogates die (see the table in utf8.c).
 *
 * A zeroed struct is a valid starting point — need == 0 means "the next byte
 * begins a character" — so a connection block that came from
 * oe_arena_alloc_zero is already initialised. Call oe_utf8_init anyway where it
 * costs nothing: a reader should not have to know that to trust the code. */
typedef struct {
    unsigned char need; /* continuation bytes still owed: 0..3        */
    unsigned char lo;   /* the next byte must be >= this ...          */
    unsigned char hi;   /* ... and <= this. Only meaningful if need>0 */
} oe_utf8;

void oe_utf8_init(oe_utf8 *v);

/* Consume n bytes. Returns OE_OK if everything seen so far is either valid or a
 * legal prefix of something valid, OE_EUTF8 the moment it cannot be.
 *
 * OE_EUTF8 is final: the validator is left holding whatever it was holding, and
 * a caller that has been told the stream is broken has nothing left to decide
 * (over WebSocket it owes the peer a 1007 close). Re-init before reuse. */
oe_err oe_utf8_feed(oe_utf8 *v, const char *p, size_t n);

/* True if a character is half-delivered. At the END of a text message this is a
 * failure, not a pause — the message ended mid-character. Checking it is the
 * caller's job precisely because only the caller knows where the end is. */
bool oe_utf8_pending(const oe_utf8 *v);

/* The one-shot form, for bytes that are all present at once: init, feed, and
 * require that nothing is left half-delivered. */
bool oe_utf8_valid(const char *p, size_t n);

/* The largest m <= n that does not cut a character in half, for a buffer that
 * must be shortened to fit a fixed capacity. Truncating mid-character produces
 * a text frame the peer is obliged to reject, so this is a safety function, not
 * a convenience one. It is not a validator: if the tail is not well-formed
 * UTF-8 in the first place it returns n, there being no boundary to protect. */
size_t oe_utf8_truncate(const char *p, size_t n);

/* --- one character at a time ------------------------------------------------
 * The pair the JSON codec is built on. Reading, it turns bytes into a number so
 * an escape can be compared against one; writing, it turns the number a \uXXXX
 * escape denoted back into bytes. */

/* Decode the character beginning at p[0]. Returns how many bytes it used (1..4)
 * and stores the code point, or returns 0 and touches nothing if p[0..n) is not
 * a complete, well-formed, shortest-form character. Accepts exactly what
 * oe_utf8_feed accepts, because both are driven by the same table. */
size_t oe_utf8_decode(const char *p, size_t n, uint32_t *out_cp);

/* Write cp as UTF-8 into dst, which must have room for OE_UTF8_MAX_BYTES.
 * Returns the number of bytes written, or 0 for a value that is not a scalar —
 * a surrogate or something above U+10FFFF. Nothing is written in that case; a
 * "best effort" encoder here is how WTF-8 gets onto a wire. */
size_t oe_utf8_encode(uint32_t cp, char *dst);

/* What oe_utf8_encode would write, without writing it. 0 for a non-scalar. */
size_t oe_utf8_len(uint32_t cp);

/* A Unicode scalar value: in range and not half of a surrogate pair. Note that
 * noncharacters (U+FFFE, U+FFFF, U+FDD0..U+FDEF) ARE scalar values and are
 * accepted; they are well-formed UTF-8 and filtering them is not a transport's
 * business. */
bool oe_utf8_cp_is_scalar(uint32_t cp);

/* --- the UTF-16 half of \uXXXX ----------------------------------------------
 * JSON's escape is a UTF-16 code unit, not a code point, so a character above
 * U+FFFF arrives as a PAIR of them: the two escapes D83D and DCA9 are one
 * character, U+1F4A9. A reader that treats them as two emits two lone
 * surrogates, which is WTF-8, which is not UTF-8, which the peer must reject.
 * Hence these three. */
bool oe_utf16_is_high(uint32_t unit); /* U+D800..U+DBFF — a pair starts here */
bool oe_utf16_is_low(uint32_t unit);  /* U+DC00..U+DFFF — and ends here      */

/* Combine a checked pair into the code point it denotes. Returns false, and
 * leaves *out_cp alone, if the two units are not a well-formed pair — so a lone
 * surrogate cannot reach the encoder by way of this function either. */
bool oe_utf16_pair(uint32_t high, uint32_t low, uint32_t *out_cp);

#endif /* OE_WIRE_UTF8_H */
