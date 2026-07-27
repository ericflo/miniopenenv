/* str.h — oe_str: a borrowed pointer and a length. The only string type below
 * the application layer. Not protocol; see docs/TOUR.md.
 *
 * WHY A SECOND STRING TYPE.
 *   Every dangerous function in <string.h> is dangerous for one reason: the
 *   length of a C string is a property of its CONTENTS, so it must be
 *   discovered by scanning for a byte the sender chose. Carrying the length
 *   beside the pointer deletes three bug families at once — truncation (there
 *   is no destination to overflow), off-by-one on the terminator (there is no
 *   terminator), and the interior-NUL split, where the validator inspects
 *   `safe ; rm -rf /` and the consumer, reading through a const char *, acts on
 *   `safe`.
 *
 *   Slices are also what makes the parsers zero-copy: a string inside a request
 *   is a pointer into the request. That is sound only while the buffer holding
 *   it is fixed-capacity for the lifetime of one message, which is an invariant
 *   the connection layer states and keeps; nothing here can enforce it.
 *
 * BORROWED, ALWAYS.
 *   An oe_str owns nothing and frees nothing. It is exactly as valid as the
 *   bytes it points at and not one instruction longer. `p` may be NULL only
 *   when `n` is 0.
 *
 * AND WHY NO <ctype.h>.
 *   isspace(c) and friends are defined only for arguments representable as
 *   unsigned char, and for EOF. A plain char is signed on most machines, so
 *   isspace(buf[i]) for a byte of 0xB5 passes -75 and the standard stops
 *   describing what happens. Every byte in this program came off a socket, so
 *   that is not a corner case, it is Tuesday. The classifiers below take a
 *   char, are defined for all 256 values, know only ASCII, and consult no
 *   locale — which also means they cannot be changed underneath us by one.
 */
#ifndef OE_WIRE_STR_H
#define OE_WIRE_STR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The installed header spells this typedef out a second time so that an
 * embedder never sees src/. C99 makes a repeated typedef an error even when the
 * two agree (6.7p3), so the two spellings are guarded apart, exactly as oe_err
 * is in wire/err.h. tools/check.sh rule 12 keeps that mechanical. */
#ifndef OE_STR_DEFINED
#define OE_STR_DEFINED
typedef struct {
    const char *p; /* borrowed; NULL only when n == 0 */
    size_t      n; /* bytes, not code points, and no terminator is counted */
} oe_str;
#endif

/* --- constructors ------------------------------------------------------------
 * From bytes, and from a literal. A literal knows its own length at compile
 * time, and OE_STR is how that length gets used instead of recomputed: the
 * `"" lit` concatenation is a compile-time proof that the argument really is a
 * string literal, because concatenation is the one thing a `const char *`
 * cannot do.
 *
 * THERE ARE TWO FORMS, AND THE DIFFERENCE IS THE WORD "CONSTANT".
 *   OE_STR is an EXPRESSION. It expands to a call to the inline function below,
 *   which is perfect inside a function and illegal outside one: C99 6.7.8p4
 *   says an object with static storage duration must be initialised by a
 *   CONSTANT EXPRESSION, and a function call is not one. Nor, and this is the
 *   part that surprises people, is a compound literal — `((oe_str){ p, n })` is
 *   rejected at file scope too, under -pedantic-errors, for the same reason.
 *
 *   OE_STR_INIT is a BRACED INITIALISER, which is not an expression at all: it
 *   is the syntax an aggregate initialiser wants, and every part of it is a
 *   constant expression, so it may initialise a static. A route table — a
 *   static array of slices, which is exactly what the layer above this one
 *   builds — is spelled with it:
 *
 *       static const oe_str ROUTES[] = { OE_STR_INIT("/alpha"),
 *                                        OE_STR_INIT("/beta") };
 *
 *   (Made-up paths, because this directory is not allowed to know the real
 *   ones — see src/wire/README.md.)
 *
 *   Because OE_STR_INIT names no function it also cannot be used where an
 *   expression is expected: the two forms are disjoint, on purpose. */

static inline oe_str oe_str_of(const char *p, size_t n)
{
    oe_str s;
    s.p = p;
    s.n = n;
    return s;
}

#define OE_STR(lit)      (oe_str_of("" lit, sizeof(lit) - 1))
#define OE_STR_INIT(lit) { "" lit, sizeof(lit) - 1 }

static inline oe_str oe_str_empty(void)
{
    return oe_str_of(NULL, 0);
}

/* For a NUL-terminated string that is not a literal — an argv entry, a name out
 * of a caller's struct. This is the only place a scan for the terminator
 * happens, which is the point: it is a boundary between C strings and slices,
 * and there is exactly one of it. */
oe_str oe_str_cstr(const char *z);

static inline bool oe_str_is_empty(oe_str s)
{
    return s.n == 0;
}

/* --- ASCII, and nothing but ASCII --------------------------------------------
 * Each takes a char and is total over all 256 values. A byte >= 0x80 read
 * through a signed char is negative, fails every range test below, and is
 * therefore returned unchanged and classified as nothing — which is the correct
 * answer for a byte-oriented protocol layer, and the answer <ctype.h> declines
 * to define. */

static inline bool oe_is_digit(char c)
{
    return c >= '0' && c <= '9';
}

/* The six bytes C calls whitespace, spelled out so that no locale can add a
 * seventh. Callers that need a narrower set say so: HTTP's optional whitespace
 * is space and tab only (oe_str_trim_ows), and JSON's is those two plus CR and
 * LF. */
static inline bool oe_is_ascii_space(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v'
        || c == '\f';
}

static inline char oe_ascii_lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char) (c + ('a' - 'A')) : c;
}

static inline char oe_ascii_upper(char c)
{
    return (c >= 'a' && c <= 'z') ? (char) (c - ('a' - 'A')) : c;
}

/* --- comparison ---------------------------------------------------------------
 * Byte comparisons over the whole length. Nothing here stops at a NUL, so a
 * value containing one compares as the bytes it actually is. */

bool oe_str_eq(oe_str a, oe_str b);

/* ASCII case folding only: 'A'..'Z' fold to 'a'..'z' and every other byte
 * compares as itself. Two things this deliberately does NOT do, both of which
 * are how the obvious implementations get it wrong:
 *
 *   - it does not set bit 0x20, which would also equate '[' with '{', '@' with
 *     '`', '\' with '|' and '_' with DEL — six pairs of punctuation that are
 *     0x20 apart and are not letters;
 *   - it does not fold anything >= 0x80, so no locale can decide that 0xC4 and
 *     0xE4 are the same header name.
 *
 * This is the fold HTTP field names and the WebSocket handshake tokens are
 * defined in terms of, and it is the only case-insensitive comparison in the
 * program. */
bool oe_str_ieq(oe_str a, oe_str b);

bool oe_str_starts_with(oe_str s, oe_str prefix);

/* True if `s` contains a NUL byte. A string that is valid UTF-8 and contains a
 * NUL is legal on the wire and illegal as a C string; the accessor that hands
 * one to application code has to know which it is holding. */
bool oe_str_has_nul(oe_str s);

/* --- cutting -------------------------------------------------------------- */

/* Index of the first `c`, or false. A hand loop rather than memchr, because
 * memchr(NULL, c, 0) is undefined behaviour and an empty slice is an ordinary
 * value here, not an error. */
bool oe_str_chr(oe_str s, char c, size_t *at);

/* Split at the first `sep`. Returns true when the separator was found; when it
 * was not, *head is the whole slice and *tail is empty. `s` is taken by value
 * and both outputs are computed before either is written, so
 *
 *     while (rest.n > 0) { (void) oe_str_split(rest, ',', &item, &rest); ... }
 *
 * is safe. `head` and `tail` must be different pointers. */
bool oe_str_split(oe_str s, char sep, oe_str *head, oe_str *tail);

/* Strip leading and trailing space and horizontal tab — RFC 7230's OWS, which
 * is what surrounds an HTTP field value and is narrower than "whitespace". */
oe_str oe_str_trim_ows(oe_str s);

/* --- integers off the wire ----------------------------------------------------
 * SAFETY: these two are security-critical, and they are the reason this file
 * bans atoi and sscanf rather than merely disliking them. Every length a peer
 * declares arrives as text and passes through here: an HTTP Content-Length, a
 * WebSocket 126/127 payload length once it has been read as digits, a chunk
 * size. A parser that saturates, wraps, or reports 0 for both "0" and "not a
 * number" hands an attacker the difference between the length we believe and
 * the length we read.
 *
 * The contract, therefore, is strict and total:
 *   - the slice must be non-empty and every byte must be an ASCII digit. No
 *     sign, no whitespace, no 0x prefix, no trailing junk, no partial parse.
 *     Leading zeros are accepted, because 1*DIGIT permits them.
 *   - overflow is detected BEFORE it happens, by dividing the ceiling rather
 *     than multiplying the accumulator, and is reported as failure.
 *   - on any failure *out is left untouched, so a caller who ignores the return
 *     value gets whatever it initialised the variable to and never a wrapped
 *     length.
 *
 * A `size_t` result goes through oe_size_from_u64 in wire/bytes.h — the one
 * audited narrowing in the program, so that `grep -rn oe_size_from_u64 src/`
 * stays the complete list of places a peer's number changes width. On a 32-bit
 * target a perfectly well-formed twenty-digit length therefore fails here, and
 * failing is the correct answer. */
bool oe_parse_u64(oe_str s, uint64_t *out);
bool oe_parse_size(oe_str s, size_t *out);

#endif /* OE_WIRE_STR_H */
