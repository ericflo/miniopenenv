/* fuzz_json.c — RFC 8259 in, tagged tree out, and four things that must hold.
 * Not protocol; see docs/FUZZING.md.
 *
 * The parser is the largest attack surface in the program: every byte of every
 * request body and every WebSocket text frame reaches it, and it is the one
 * place where an attacker chooses the nesting depth, the escape sequence and
 * the number of digits. So this target does not merely call it and hope for a
 * sanitizer report — it checks the four properties the header promises.
 *
 *   1. NOTHING GROWS. Every string and every key in the tree is no longer than
 *      the document it was parsed from, and every container has fewer members
 *      than the document has bytes. An escape SHRINKS (`A` is six bytes in
 *      and one out) and nothing else expands, so a string that got longer is a
 *      length computed from the wrong end.
 *   2. THE TREE IS WALKABLE. Every node is visited, every key is read back and
 *      looked up, every scalar is decoded. A tree that parses and cannot be
 *      traversed is a bug the return code did not report.
 *   3. WRITE THEN RE-PARSE. Our own output is a document we must accept, and
 *      writing it twice must produce the same bytes. That is the round-trip
 *      oracle, and it is what catches an encoder that mangles what the parser
 *      accepted — \u escapes, control bytes, 3 versus 3.0, key order.
 *   4. A COPY OWNS ITS BYTES. oe_json_dup is the one escape from the memory
 *      rule, and it is only an escape if the copy shares nothing with the
 *      source. So the source arena is released while the copy is still live,
 *      and the copy is walked afterwards: a dup that kept a slice is a
 *      use-after-free the sanitizer reports at the read.
 */

#include "fuzz.h"

#include "openenv/openenv.h"
#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/json.h"
#include "wire/json_write.h"
#include "wire/limits.h"
#include "wire/str.h"

#include <stdbool.h>
#include <string.h>

const char *const oe_fz_name = "json";

/* The tokens a blind mutator would never assemble. Escapes, the two numeric
 * spellings the parser keeps apart, the depth-cap bait, and the shapes that
 * separate a JSON parser from a nearly-JSON parser. */
/* clang-format off */
const oe_str oe_fz_dict[] = {
    OE_STR_INIT("{}"), OE_STR_INIT("[]"), OE_STR_INIT("null"),
    OE_STR_INIT("true"), OE_STR_INIT("false"), OE_STR_INIT("\"\""),
    OE_STR_INIT(":"), OE_STR_INIT(","),
    OE_STR_INIT("0"), OE_STR_INIT("-0"), OE_STR_INIT("1e400"),
    OE_STR_INIT("-1e-400"), OE_STR_INIT("3"), OE_STR_INIT("3.0"),
    OE_STR_INIT("1E+2"), OE_STR_INIT("0.0000000000000000001"),
    OE_STR_INIT("9223372036854775807"), OE_STR_INIT("-9223372036854775808"),
    OE_STR_INIT("18446744073709551616"),
    OE_STR_INIT("\\\""), OE_STR_INIT("\\\\"), OE_STR_INIT("\\/"),
    OE_STR_INIT("\\b"), OE_STR_INIT("\\f"), OE_STR_INIT("\\n"),
    OE_STR_INIT("\\r"), OE_STR_INIT("\\t"),
    OE_STR_INIT("\\u0000"), OE_STR_INIT("\\u001f"), OE_STR_INIT("\\ud834"),
    OE_STR_INIT("\\udd1e"), OE_STR_INIT("\\ud834\\udd1e"),
    OE_STR_INIT("\\uDBFF\\uDFFF"),
    OE_STR_INIT("\xef\xbb\xbf"),                        /* a UTF-8 BOM        */
    OE_STR_INIT("\xc2\x80"), OE_STR_INIT("\xe0\xa0\x80"),
    OE_STR_INIT("\xf0\x90\x80\x80"),                    /* shortest forms     */
    OE_STR_INIT("\xc0\x80"), OE_STR_INIT("\xed\xa0\x80"),
    OE_STR_INIT("\xf4\x90\x80\x80"),                    /* the three refusals */
    OE_STR_INIT("[[[[[[[[[["), OE_STR_INIT("]]]]]]]]]]"),
    OE_STR_INIT("{\"a\":{\"a\":{\"a\":"), OE_STR_INIT("{\"a\":1,\"a\":2}"),
    OE_STR_INIT("  \t\r\n"),
    { NULL, 0 }
};
/* clang-format on */

/* The document under test, so property 1 is a fact about this input and not a
 * constant. Set once per call; read by walk(). */
static const char *doc_p;
static size_t      doc_n;

/* Properties 1, 2 and 4, together, because they are the same walk.
 *
 * `copied` says which tree this is. In the source tree an unescaped string IS a
 * slice of the document, which is the zero-copy claim; in a tree oe_json_dup
 * produced, none of them may be, because the document the caller was escaping
 * is exactly what a shared slice would keep it tied to.
 *
 * `depth` is carried so that a tree deeper than the parser's own cap — which
 * would mean the cap did not hold — is caught here rather than by the stack.
 * It counts CONTAINERS ABOVE this node, which is the parser's own arithmetic:
 * the root is 0, and a scalar inside sixty-four arrays is at sixty-four and is
 * legal. Getting that off by one is how this file first reported
 * `[` x 64 + `1` + `]` x 64 as a violation, and following that input is how
 * oe_json_dup's real off-by-one was found. */
static void walk(const oe_json *v, int depth, bool copied)
{
    size_t i;

    OE_FZ_CHECK(depth <= OE_JSON_MAX_DEPTH);
    if (v == NULL) {
        return;
    }
    switch (oe_json_kind_of(v)) {
    case OE_NULL:
        OE_FZ_CHECK(oe_json_is_null(v));
        break;
    case OE_BOOL:
        (void) oe_json_bool(v, false);
        break;
    case OE_INT:
        /* The property this parser exists for: a number written without a
         * fraction or an exponent is an INT and stays one. */
        OE_FZ_CHECK(!oe_json_is_real(v) && oe_json_is_num(v));
        (void) oe_json_int(v, 0);
        (void) oe_json_real(v, 0.0);
        break;
    case OE_REAL:
        OE_FZ_CHECK(!oe_json_is_int(v) && oe_json_is_num(v));
        (void) oe_json_real(v, 0.0);
        break;
    case OE_STR: {
        oe_str s = oe_str_empty();

        OE_FZ_CHECK(oe_json_str(v, &s));
        OE_FZ_CHECK(s.n <= doc_n);
        if (copied) {
            OE_FZ_CHECK(!oe_json_str_is_slice(v, doc_p, doc_n));
        }
        break;
    }
    case OE_ARR:
        /* A member costs at least one byte of document, so a container with as
         * many members as the document has bytes is a count that came from
         * somewhere other than the input. */
        OE_FZ_CHECK(oe_json_len(v) <= doc_n);
        for (i = 0; i < oe_json_len(v); i++) {
            walk(oe_json_at(v, i), depth + 1, copied);
        }
        break;
    case OE_OBJ:
        OE_FZ_CHECK(oe_json_len(v) <= doc_n);
        for (i = 0; i < oe_json_len(v); i++) {
            oe_str key = oe_str_empty();

            OE_FZ_CHECK(oe_json_key_at(v, i, &key));
            OE_FZ_CHECK(key.n <= doc_n);
            /* Every key is findable, and lookup answers with SOME member —
             * not necessarily this one, because a duplicate key resolves to the
             * last, which is CPython's rule and is pinned in t_json_parse.c. */
            OE_FZ_CHECK(oe_json_get(v, key) != NULL);
            walk(oe_json_at(v, i), depth + 1, copied);
        }
        break;
    default:
        OE_FZ_CHECK(0); /* a tag outside the seven the grammar has */
        break;
    }
}

/* Property 3. Write the tree, parse what we wrote, write that, and require the
 * two renderings to be byte-identical.
 *
 * The comparison is between the FIRST and SECOND renderings, never between a
 * rendering and the input: a writer is not obliged to reproduce the peer's
 * whitespace, its A for "A", or its 1E2 for 1e2. What it is obliged to do
 * is agree with itself, and that is the property that fails the moment a byte
 * survives the parser and does not survive the writer. */
static void round_trip(oe_arena *a, const oe_json *v)
{
    oe_buf  *first  = oe_buf_new(a);
    oe_buf  *second = oe_buf_new(a);
    oe_json *again  = NULL;
    oe_str   s1;
    oe_err   e = OE_OK;

    if (first == NULL || second == NULL) {
        return; /* the arena is out of budget; there is nothing to compare */
    }
    if (oe_json_write(v, first) != OE_OK || !oe_buf_ok(first)) {
        return;
    }
    s1    = oe_buf_str(first);
    again = oe_json_parse(a, s1.p, s1.n, &e);
    if (again == NULL) {
        /* The one legitimate reason our own output will not re-parse is that
         * the arena ran out while re-parsing it. Anything else means we emit
         * bytes we would refuse from a peer, which is the bug this looks for. */
        OE_FZ_CHECK(e == OE_ENOMEM);
        return;
    }
    if (oe_json_write(again, second) != OE_OK || !oe_buf_ok(second)) {
        return;
    }
    OE_FZ_CHECK(oe_buf_len(first) == oe_buf_len(second));
    OE_FZ_CHECK(memcmp(s1.p, oe_buf_str(second).p, oe_buf_len(first)) == 0);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    /* Two arenas, because property 4 needs the source one to die first. */
    oe_arena    *a    = oe_arena_new(0, OE_MSG_ARENA_MAX);
    oe_arena    *b    = oe_arena_new(0, OE_MSG_ARENA_MAX);
    oe_json     *v    = NULL;
    oe_json     *copy = NULL;
    oe_json_diag diag;
    oe_err       e;

    if (a == NULL || b == NULL) {
        oe_arena_free(a);
        oe_arena_free(b);
        return 0;
    }
    oe_json_diag_init(&diag);
    doc_p = (const char *) data;
    doc_n = size;

    e = oe_json_parse_diag(a, doc_p, size, &v, &diag);

    /* The diagnostic is on the wire — the WebSocket error frame carries it
     * verbatim — so its buffer discipline is a protocol-visible property and
     * not a debugging convenience. */
    OE_FZ_CHECK(diag.len < sizeof diag.text);
    OE_FZ_CHECK(diag.text[diag.len] == '\0');
    OE_FZ_CHECK(diag.msg_len <= diag.len);
    OE_FZ_CHECK(oe_json_diag_text(&diag).n == diag.len);
    OE_FZ_CHECK(oe_json_diag_msg(&diag).n == diag.msg_len);

    if (e != OE_OK) {
        OE_FZ_CHECK(v == NULL);
        oe_arena_free(a);
        oe_arena_free(b);
        return 0;
    }
    OE_FZ_CHECK(v != NULL);
    OE_FZ_CHECK(diag.msg == OE_JSONMSG_NONE);

    walk(v, 0, false);
    round_trip(a, v);

    copy = oe_json_dup(v, b);
    oe_arena_free(a);
    a = NULL;
    if (copy != NULL) {
        walk(copy, 0, true);
    }

    oe_arena_free(a);
    oe_arena_free(b);
    return 0;
}
