/* t_pyrepr.c — the two arms of Python's repr that no other binary reached.
 *
 * WHAT THIS IS. A unit test over src/proto/pyrepr.c, the file that spells a JSON
 * value the way CPython's `repr()` spells it so a `-32600` error frame and a
 * `Unknown tool: {name!r}` sentence carry the reference's own bytes. Every other
 * test in the suite reaches pyrepr THROUGH a codec — t_jsonrpc, t_tool, t_decode
 * and t_encoders all drive it with the values those codecs happen to pass — and
 * two arms of it are on no codec's happy path, so `make coverage` reported them
 * executed by ZERO of the twenty-three binaries:
 *
 *   pyrepr.c:198-202  the `\xNN` arm of put_str_repr. A byte below 0x20 that is
 *                     not one of the three NAMED C0 escapes (\n \r \t), or 0x7f,
 *                     is spelled `\x` and two lowercase hex nibbles. No corpus
 *                     field name or method name contains such a byte, so the
 *                     codecs never handed one down.
 *   pyrepr.c:349      finish_plain's over-MAX cut. `oe__pyrepr_str` and
 *                     `oe__pyrepr_of_str` are bounded only by OE_PYREPR_MAX
 *                     (96); the branch that fires when a value is longer than
 *                     the buffer had never been driven, because the values the
 *                     codecs pass are short.
 *
 * That is the WS-reward-encoder blind spot again — declared, defined, linked,
 * and run by nothing — and the cost of closing it is this one small file. The
 * before/after is in the coverage data: `make coverage` shows those lines at
 * `#####` without this binary and non-zero with it.
 *
 * WHAT THIS IS NOT. A test of the truncation the PROTOCOL performs — pydantic's
 * fifty-byte `repr[:25] + "..." + repr[-24:]` cut on `input_value=`. That is
 * finish_INPUT, it is byte-pinned against the corpus in t_jsonrpc.c, and it is a
 * different finisher from the one below. finish_PLAIN is the hard cut at the
 * buffer's edge, with no ellipsis, which is all the buffer bound owes a caller
 * that still has its own reflection cap to apply.
 */

#include "proto/pyrepr.h"
#include "t.h"
#include "wire/arena.h"
#include "wire/json.h"
#include "wire/limits.h"
#include "wire/str.h"

#include <string.h>

#define T_SLICE_IS(sl, want)                                                   \
    do {                                                                       \
        oe_str oe_t_s_ = (sl);                                                 \
        T_EQ_MEM(oe_t_s_.p, oe_t_s_.n, "" want, sizeof(want) - 1);             \
    } while (0)

static oe_arena *arena_new(void)
{
    oe_arena *a = oe_arena_new(0, (size_t) 262144);

    T_TRUE(a != NULL);
    return a;
}

/* THE `\xNN` ARM, driven directly through `oe__pyrepr_of_str` — the renderer the
 * trainer door uses for `Unknown tool: {name!r}` (src/proto/tool.c). A byte
 * below 0x20 that is not \n, \r or \t, and the byte 0x7f, is the only input that
 * reaches pyrepr.c:198-202. */
static void a_control_byte_is_spelled_backslash_x_and_two_hex_nibbles(void)
{
    oe_pyrepr out;

    /* 0x00, 0x1f, 0x7f — chosen so the four hex nibbles that get looked up are
     * 0, 1, 7 and f, i.e. both ends of the `hex[]` table. A string literal
     * cannot carry the NUL, so the input is a counted byte array. Quote stays
     * `'` because the value holds neither `'` nor `"`. */
    static const char in[] = { 0x00, 0x1f, 0x7f };

    T_SLICE_IS(oe__pyrepr_of_str(&out, oe_str_of(in, sizeof in)),
               "'\\x00\\x1f\\x7f'");

    /* The arm sits BELOW the three named C0 escapes in the same if/else chain,
     * so a value that mixes them proves the ordering: \t is `\t` (the named
     * arm, pyrepr.c:194-195) and 0x01 is `\x01` (the arm under test). */
    {
        static const char mixed[] = { 'a', 0x09, 'b', 0x01, 'c' };

        T_SLICE_IS(oe__pyrepr_of_str(&out, oe_str_of(mixed, sizeof mixed)),
                   "'a\\tb\\x01c'");
    }

    /* And a printable byte still passes through as itself (the else arm,
     * pyrepr.c:204), so the escape is a property of the byte and not of the
     * function — `'plain'`, quotes and all, with nothing escaped. */
    T_SLICE_IS(oe__pyrepr_of_str(&out, OE_STR("plain")), "'plain'");
}

/* FINISH_PLAIN'S OVER-MAX CUT, pyrepr.c:349. A repr longer than the buffer is
 * cut to exactly OE_PYREPR_MAX bytes at a UTF-8 boundary, with NO `...` — this
 * is the buffer's edge, not the protocol's fifty-byte cut. */
static void a_plain_repr_over_the_buffer_is_cut_to_the_buffer(void)
{
    oe_pyrepr out;
    oe_str    r;
    char      expect[OE_PYREPR_MAX];
    char      hundred[100];

    memset(hundred, 'a', sizeof hundred);

    /* `repr` of 100 a's is `'` + 100 a's + `'` = 102 bytes, over the 96-byte
     * buffer, so finish_plain returns the first 96: the opening quote and 95
     * a's, and NOT the closing quote — which is the visible proof the cut fired
     * rather than the whole value fitting. */
    r = oe__pyrepr_of_str(&out, oe_str_of(hundred, sizeof hundred));
    T_EQ_INT((long long) r.n, (long long) OE_PYREPR_MAX);

    expect[0] = '\'';
    memset(expect + 1, 'a', OE_PYREPR_MAX - 1);
    T_EQ_MEM(r.p, r.n, expect, OE_PYREPR_MAX);

    /* The last byte is a value byte, not the closing quote: the tail was cut. */
    T_EQ_INT(r.p[OE_PYREPR_MAX - 1], 'a');

    /* A repr that DOES fit takes the other arm (pyrepr.c:347) and keeps its
     * closing quote, so the two are told apart by one byte. */
    r = oe__pyrepr_of_str(&out, OE_STR("short"));
    T_SLICE_IS(r, "'short'");
    T_TRUE(r.n < OE_PYREPR_MAX);
}

/* THE SAME TWO ARMS, REACHED THROUGH THE OTHER TWO ENTRY POINTS, so the fix is
 * not pinned to one helper. `oe__pyrepr_input` is the `input_value=` renderer a
 * `-32600` carries (src/proto/jsonrpc.c); `oe__pyrepr_str` is the f-string
 * `{value}` renderer. Both walk the same put_str_repr and both end in the same
 * finish_plain / finish_input. */
static void the_input_and_str_renderers_reach_the_same_two_arms(void)
{
    oe_arena      *a = arena_new();
    oe_pyrepr      out;
    const oe_json *node;
    oe_str         r;
    char           doc[128];
    char           expect[OE_PYREPR_MAX];

    /* input_value of a string of control bytes escapes them the same way. The
     * parser turns a \u0001 escape into the raw 0x01 byte (t_json_parse.c
     * pins that), so this is the escape arm on the actual error-frame path.
     * Well under the fifty-byte protocol cut, so finish_input keeps it whole. */
    node = oe_json_parse(a, "\"\\u0001\\u001f\\u007f\"", 20, NULL);
    T_TRUE(oe_json_is_str(node));
    T_SLICE_IS(oe__pyrepr_input(&out, node, a), "'\\x01\\x1f\\x7f'");

    /* str() of a long string comes back BARE — no quotes — and finish_plain
     * still cuts it at the buffer: 100 a's become 96 a's, exercising pyrepr.c:349
     * from `oe__pyrepr_str` this time. */
    doc[0] = '"';
    memset(doc + 1, 'a', 100);
    doc[101] = '"';
    node     = oe_json_parse(a, doc, 102, NULL);
    T_TRUE(oe_json_is_str(node));

    r = oe__pyrepr_str(&out, node, a);
    T_EQ_INT((long long) r.n, (long long) OE_PYREPR_MAX);
    memset(expect, 'a', OE_PYREPR_MAX);
    T_EQ_MEM(r.p, r.n, expect, OE_PYREPR_MAX);

    oe_arena_free(a);
}

int main(void)
{
    T_RUN(a_control_byte_is_spelled_backslash_x_and_two_hex_nibbles);
    T_RUN(a_plain_repr_over_the_buffer_is_cut_to_the_buffer);
    T_RUN(the_input_and_str_renderers_reach_the_same_two_arms);
    return T_SUMMARY("t_pyrepr");
}
