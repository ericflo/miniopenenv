/* json.h — the tagged value RFC 8259 describes, and nothing about what any of
 * the values mean. Not protocol; see docs/TOUR.md.
 *
 * THE ONE PROPERTY THIS FILE EXISTS FOR: 3 IS NOT 3.0.
 *   Most C JSON parsers keep one number type, a double, because every JSON
 *   number fits in one. That is true of the VALUE and false of the TEXT, and it
 *   is the text that goes on a wire. A peer that sends `3` and a peer that sends
 *   `3.0` have sent two different documents; a parser that forgets which one it
 *   read can only ever re-emit one of them, and it will re-emit the wrong one
 *   for half the traffic it sees.
 *
 *   The application layer above this file carries a field whose type is
 *   `null | bool | int | float` — all four, on one key, chosen per message — and
 *   the server this project was built to reproduce really does emit bare `3`
 *   where a double-only implementation emits `3.0`. So OE_INT and OE_REAL are
 *   separate tags, `oe_json_int` and `oe_json_real` are separate accessors, and
 *   a value that arrived without a `.` or an `e` never grows one. Everything
 *   else in this file is ordinary; this is the part that is load-bearing.
 *
 *   The rule for which is which is the same one CPython's `json` uses, and it is
 *   purely syntactic: a number with a fraction or an exponent is a real, and a
 *   number with neither is an integer. `1e2` is a real that happens to be 100.
 *
 * ZERO-COPY STRINGS, AND THE INVARIANT THAT PAYS FOR THEM.
 *   A string with no escapes is not copied. Its oe_str points INTO the document
 *   buffer you handed the parser, so the tree is only as valid as that buffer.
 *
 *     THE BUFFER-STABILITY INVARIANT
 *     The bytes passed to oe_json_parse must stay put, unmodified and
 *     unreallocated, for as long as any value in the resulting tree is read.
 *
 *   The connection layer keeps that invariant by giving each message a
 *   fixed-capacity buffer that is never grown while a message is live; this file
 *   cannot check it and does not try. Only a string containing an escape is
 *   materialised, into the arena, because `é` is two bytes of output that
 *   exist nowhere in the input. `oe_json_str_is_slice` tells the two apart, and
 *   exists so that the test suite can assert the zero-copy claim rather than
 *   describe it.
 *
 * WHAT THIS TYPE IS NOT.
 *   It is not a schema, not a validator, and not a mapping to any application
 *   struct. It knows objects keep insertion order (because key order is visible
 *   on a wire) and it knows nothing else about meaning.
 */
#ifndef OE_WIRE_JSON_H
#define OE_WIRE_JSON_H

#include "wire/arena.h"
#include "wire/err.h"
#include "wire/limits.h"
#include "wire/str.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* =============================================================================
 * RFC 8259, THE WHOLE GRAMMAR, IN THE ORDER json_parse.c IMPLEMENTS IT
 *
 *   JSON-text = ws value ws
 *
 *   ws        = *( %x20 / %x09 / %x0A / %x0D )   space, tab, LF, CR. Four bytes,
 *                                                and no others: not %x0B, not
 *                                                %x0C, not %xA0, and nothing a
 *                                                locale would like to add.
 *
 *   value     = false / null / true / object / array / number / string
 *   false     = %x66.61.6C.73.65                 "false"
 *   null      = %x6E.75.6C.6C                    "null"
 *   true      = %x74.72.75.65                    "true"
 *
 *   object    = "{" ws [ member *( "," ws member ) ] "}"
 *   member    = string ws ":" ws value ws
 *
 *   array     = "[" ws [ value ws *( "," ws value ws ) ] "]"
 *
 *   number    = [ "-" ] int [ frac ] [ exp ]
 *   int       = "0" / ( %x31-39 *DIGIT )         one leading zero is a whole
 *                                                number; "01" is two tokens
 *   frac      = "." 1*DIGIT                      the digit is not optional
 *   exp       = ( "e" / "E" ) [ "-" / "+" ] 1*DIGIT
 *
 *   string    = %x22 *char %x22
 *   char      = %x20-21 / %x23-5B / %x5D-10FFFF  anything but " and \ and the
 *             / "\" ( %x22 / %x5C / %x2F         C0 control range
 *                   / %x62 / %x66 / %x6E         b f n
 *                   / %x72 / %x74                r t
 *                   / %x75 4HEXDIG )             uXXXX
 *
 * Read it once for what is there, then once for what is not: no comments, no
 * trailing comma, no single-quoted string, no unquoted key, no hexadecimal, no
 * leading "+", no leading zero, no NaN, no Infinity, and no way to write a
 * character outside Unicode. Nearly every "JSON" bug between two systems is one
 * of those nine, and every one of them is a line this parser refuses.
 * ========================================================================== */

/* --- the tag -----------------------------------------------------------------
 * Seven, and they are the seven the grammar has. The installed header spells
 * this enum out a second time so that an embedder never includes src/; the guard
 * is what lets one translation unit include both, exactly as oe_err does. */
#ifndef OE_KIND_DEFINED
#define OE_KIND_DEFINED
typedef enum {
    OE_NULL = 0,
    OE_BOOL,
    OE_INT,   /* a number written with no fraction and no exponent */
    OE_REAL,  /* a number written with either                      */
    OE_STR,
    OE_ARR,
    OE_OBJ
} oe_kind;
#endif

#ifndef OE_JSON_DEFINED
#define OE_JSON_DEFINED
typedef struct oe_json oe_json;
#endif

/* --- the value ---------------------------------------------------------------
 * The fields are visible because this is an internal header and a reader
 * following the parser should be able to see what it is filling in. They are not
 * an interface: the accessors below are, and they are the ones that check the
 * tag and survive a NULL.
 *
 * Arrays and objects share one representation, a grown-in-place vector of
 * (key, value) pairs with the key left empty for an array. One shape means one
 * bounds check, one growth path and one iteration idiom for both containers,
 * which is worth the sixteen bytes an array element spends on a key it does not
 * have. Insertion order is the storage order because key order is observable on
 * a wire (GAP-03), so there is no hash table here and no "replace" operation. */
typedef struct {
    oe_str   key; /* empty for an array element */
    oe_json *val;
} oe_json_member;

typedef struct {
    oe_arena       *a;   /* where it grew, and where it will grow again */
    oe_json_member *at;  /* `cap` slots, `len` of them live             */
    size_t          len;
    size_t          cap;
} oe_json_coll;

struct oe_json {
    oe_kind kind;
    /* The retained-pointer guard from wire/arena.h. A tree kept across the
     * oe_arena_reset that reclaimed it still reads as structurally plausible
     * bytes belonging to somebody else; these two fields turn the first such
     * read into an abort at the read site instead.
     *
     * THEY ARE PRESENT IN EVERY BUILD, and that is a deliberate reversal. The
     * obvious thing is to compile them out under NDEBUG — but OE_ARENA_DEBUG is
     * derived from NDEBUG (wire/arena.h), NDEBUG is the one flag every release
     * build in the C world defines, and a struct whose LAYOUT depends on it is
     * a struct two translation units can disagree about while still linking.
     * `sizeof(oe_json)` was 56 without NDEBUG and 40 with it; an embedder who
     * vendors src/ into a CMake Release build (which adds -DNDEBUG for them)
     * would have read `as.coll.len` out of the wrong offset and got a plausible
     * number. Twelve to sixteen bytes on a node that already carries a 16-byte
     * union is the cheapest possible price for one ABI. The CHECKING is still
     * conditional — see OE_JSON_GUARD below — so a release build still pays
     * nothing at runtime. */
    oe_arena *born_in;
    uint32_t  born_gen;
    union {
        bool         b;
        int64_t      i;
        double       d;
        oe_str       s;
        oe_json_coll coll;
    } as;
};

#if OE_ARENA_DEBUG
#define OE_JSON_GUARD(v) OE_ARENA_ASSERT_GEN((v)->born_in, (v)->born_gen)
#else
#define OE_JSON_GUARD(v) ((void) 0)
#endif

/* =============================================================================
 * Diagnostics
 *
 * The reference implementation hands CPython's `json` a str and, when it fails,
 * puts the exception's text straight into the frame it sends back:
 *
 *     Invalid JSON: Expecting property name enclosed in double quotes: line 1
 *     column 2 (char 1)
 *
 * That string is therefore on the wire, and a client is entitled to it. So this
 * parser reproduces CPython's diagnostic surface exactly: the eleven messages,
 * the byte each one is reported at, and the `: line L column C (char N)` suffix
 * that JSONDecodeError appends. Pinned against CPython 3.13.7, which is the
 * interpreter the captured corpus was taken from; two of the eleven are newer
 * than the eight the older tutorials list, and four of them changed position
 * between 3.12 and 3.13, so "CPython-compatible" is a claim with a version
 * number attached.
 *
 * L, C and N count CODE POINTS, not bytes, because CPython counts them in a str
 * that has already been decoded. A document with one two-byte character before
 * the error reports a column one lower than the byte offset would suggest, and
 * getting that wrong is the difference between matching the reference and
 * nearly matching it.
 *
 * The struct is caller-owned and contains no pointer into anything: reporting a
 * failure must not itself be able to fail, including when the failure being
 * reported is that memory ran out.
 * ========================================================================== */

/* clang-format off */
typedef enum {
    OE_JSONMSG_NONE = 0,

    /* CPython's eleven, in the order a document meets them. */
    OE_JSONMSG_BOM,                 /* Unexpected UTF-8 BOM (decode using utf-8-sig) */
    OE_JSONMSG_EXPECTING_VALUE,     /* Expecting value                            */
    OE_JSONMSG_EXPECTING_PROPERTY,  /* Expecting property name enclosed in ...    */
    OE_JSONMSG_EXPECTING_COLON,     /* Expecting ':' delimiter                    */
    OE_JSONMSG_EXPECTING_COMMA,     /* Expecting ',' delimiter                    */
    OE_JSONMSG_TRAILING_COMMA_OBJ,  /* Illegal trailing comma before end of object*/
    OE_JSONMSG_TRAILING_COMMA_ARR,  /* Illegal trailing comma before end of array */
    OE_JSONMSG_UNTERMINATED_STRING, /* Unterminated string starting at            */
    OE_JSONMSG_INVALID_CONTROL,     /* Invalid control character at               */
    OE_JSONMSG_INVALID_ESCAPE,      /* Invalid \escape                            */
    OE_JSONMSG_INVALID_UESCAPE,     /* Invalid \uXXXX escape                      */
    OE_JSONMSG_EXTRA_DATA,          /* Extra data                                 */

    /* Five of ours, for the four limits and the one refusal CPython does not
     * have. Each is a place where this parser is deliberately stricter or
     * smaller than the reference, and each is explained at the line that
     * raises it in json_parse.c. */
    OE_JSONMSG_NOT_UTF8,
    OE_JSONMSG_LONE_SURROGATE,
    OE_JSONMSG_TOO_DEEP,
    OE_JSONMSG_STRING_TOO_LONG,
    OE_JSONMSG_NO_MEMORY
} oe_json_msg;
/* clang-format on */

typedef struct {
    oe_json_msg msg;     /* OE_JSONMSG_NONE if nothing went wrong            */
    size_t      at;      /* 0-based BYTE offset — ours, for our own logs     */
    size_t      cpos;    /* 0-based CODE POINT offset — CPython's "(char N)" */
    size_t      line;    /* 1-based                                          */
    size_t      column;  /* 1-based, in code points                          */
    size_t      msg_len; /* bytes of `text` before ": line ..." begins       */
    size_t      len;     /* bytes of `text`, not counting the NUL            */
    char        text[OE_DIAG_MSG_MAX]; /* always NUL-terminated              */
} oe_json_diag;

void oe_json_diag_init(oe_json_diag *d);

/* The message alone ("Expecting value"), and the message with CPython's
 * position suffix ("Expecting value: line 1 column 1 (char 0)"). Both forms are
 * on the wire in different places: the HTTP validation body carries the bare
 * message and the WebSocket error frame carries the positioned one. */
oe_str oe_json_diag_msg(const oe_json_diag *d);
oe_str oe_json_diag_text(const oe_json_diag *d);

/* =============================================================================
 * Parsing
 * ========================================================================== */

/* Parse `n` bytes into `a`. Returns OE_OK and a non-NULL *out, or one of:
 *
 *   OE_EUTF8    the document is not well-formed UTF-8. Checked FIRST, in one
 *               pass, before any structure is looked at — which is also the
 *               order the reference works in, since it decodes bytes to a str
 *               before `json` ever sees them. Every oe_str in a tree this
 *               function returns is therefore valid UTF-8, and the layers above
 *               may rely on that without re-checking.
 *   OE_EJSON    the bytes are not JSON. `diag` says where and why.
 *   OE_EDEPTH   nesting beyond OE_JSON_MAX_DEPTH.
 *   OE_ETOOBIG  a single string longer than OE_JSON_MAX_STRING.
 *   OE_ENOMEM   the arena's budget was reached.
 *   OE_EUSAGE   a NULL arena or a NULL out-parameter. A bug in the caller.
 *
 * `diag` may be NULL if the caller only wants the code. When it is not NULL it
 * is initialised on entry, so it is meaningful after OE_OK too (as "nothing").
 *
 * DANGER, restated because it is the one thing that bites: the tree borrows the
 * document. See the buffer-stability invariant at the top of this file. */
oe_err oe_json_parse_diag(oe_arena *a, const char *doc, size_t n, oe_json **out,
                          oe_json_diag *diag);

/* The short form, and the one the installed header re-declares. `st` may be
 * NULL. Returns NULL on any failure. */
oe_json *oe_json_parse(oe_arena *a, const char *doc, size_t n, oe_err *st);

/* =============================================================================
 * Reading a tree
 *
 * Every one of these tolerates a NULL value and a wrong tag, and every one that
 * could fail takes the answer to give instead. There is deliberately no error
 * path here: code that reads a message should read like the message, and a
 * missing key is a fact about the message, not an exception.
 * ========================================================================== */

oe_kind oe_json_kind_of(const oe_json *v); /* OE_NULL for NULL */

bool oe_json_is_null(const oe_json *v);
bool oe_json_is_bool(const oe_json *v);
bool oe_json_is_int(const oe_json *v);  /* written without . or e */
bool oe_json_is_real(const oe_json *v); /* written with either    */
bool oe_json_is_num(const oe_json *v);  /* either of the two      */
bool oe_json_is_str(const oe_json *v);
bool oe_json_is_arr(const oe_json *v);
bool oe_json_is_obj(const oe_json *v);

/* Elements of an array, or members of an object. `oe_json_len` answers 0 for a
 * scalar, `oe_json_at` answers NULL past the end, and for an object `oe_json_at`
 * gives the i-th VALUE in insertion order — pair it with oe_json_key_at to walk
 * an object whose keys you do not know. */
size_t         oe_json_len(const oe_json *v);
const oe_json *oe_json_at(const oe_json *v, size_t i);
bool           oe_json_key_at(const oe_json *obj, size_t i, oe_str *out);

/* Look a key up. NULL if absent, if `obj` is not an object, or if `obj` is NULL.
 *
 * A duplicate key is legal JSON and nothing says which one wins. CPython builds
 * a dict, so the LAST one does, and this returns the last one for the same
 * reason every other choice in this directory was made: it is what the bytes on
 * the wire were produced by. Both members stay in the tree, in order, so a
 * document that is read and written back is unchanged (GAP-03, GAP-16). */
const oe_json *oe_json_get(const oe_json *obj, oe_str key);

/* Scalars. `oe_json_int` refuses to truncate a real and `oe_json_real` widens an
 * integer, which is the asymmetry the wire actually has: 3.7 is not an integer
 * in any sense a peer would accept, while 3 is exactly the real 3.0. The
 * widening is exact up to 2^53 and rounds above it, as C says it does. */
bool    oe_json_bool(const oe_json *v, bool fallback);
int64_t oe_json_int(const oe_json *v, int64_t fallback);
double  oe_json_real(const oe_json *v, double fallback);

/* The bytes of a string. False, and *out untouched, for anything else. The
 * slice may contain an interior NUL: that is a legal UTF-8 string and this layer
 * will not shorten it behind your back (GAP-11). */
bool oe_json_str(const oe_json *v, oe_str *out);

/* True if this string's bytes live in the document rather than in the arena —
 * that is, if it contained no escapes. Nothing in the library branches on this;
 * it exists so that the zero-copy claim is a test and not a paragraph. */
bool oe_json_str_is_slice(const oe_json *v, const char *doc, size_t n);

/* =============================================================================
 * Construction — internal, and shared with the codec above this file
 *
 * `oe__` means "internal, but visible across translation units". These two are
 * the whole of node construction: everything that builds a tree, in this
 * directory or above it, goes through them, so the generation stamp and the
 * growth policy exist in exactly one place. They return NULL / false when the
 * arena refuses, and they NEVER hand back a short buffer.
 * ========================================================================== */
oe_json *oe__json_new(oe_arena *a, oe_kind kind);
bool     oe__json_push(oe_json *container, oe_str key, oe_json *val);

/* The arena a value was born in, or NULL for a NULL value. Every node already
 * carries it — the generation guard above needs it in every build — so this
 * exposes a field rather than adding one.
 *
 * It exists for the ergonomic layer above: an accessor that must hand a caller
 * a NUL-terminated C string cannot point into a tree, because a string in a
 * tree is a slice of the document and the byte after it is a quotation mark.
 * The copy has to live somewhere, the caller supplied no arena, and the VALUE
 * knows one whose lifetime is exactly right — a copy taken here dies when the
 * value does, which is what "everything dies at your next call" already
 * promises. */
oe_arena *oe__json_arena(const oe_json *v);

/* Turning a tree back INTO bytes is wire/json_write.h — a separate header
 * because it is a separate translation unit, and because a reader following
 * the parser does not need it yet. */

#endif /* OE_WIRE_JSON_H */
