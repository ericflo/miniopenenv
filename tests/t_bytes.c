/* t_bytes.c — the byte helpers and the arithmetic that refuses to overflow.
 *
 * It also serves as the worked example of what a test file looks like here: no
 * registration, no fixtures directory, no runner. A file, a main, T_RUN. */

#include "t.h"
#include "wire/bytes.h"
#include "wire/err.h"
#include "wire/limits.h"

#include <stdint.h>

static void be_roundtrip(void)
{
    unsigned char b[8];

    /* The 126 and 127 length forms of an RFC 6455 frame header are read exactly
     * like this, which is why these three functions exist at all. */
    oe_wr_be16(b, 0x1234u);
    T_EQ_INT(b[0], 0x12);
    T_EQ_INT(b[1], 0x34);
    T_EQ_INT(oe_rd_be16(b), 0x1234);

    oe_wr_be32(b, 0xdeadbeefu);
    T_EQ_INT(oe_rd_be32(b), 0xdeadbeef);

    oe_wr_be64(b, UINT64_C(0x0123456789abcdef));
    T_EQ_INT(b[0], 0x01);
    T_EQ_INT(b[7], 0xef);
    T_TRUE(oe_rd_be64(b) == UINT64_C(0x0123456789abcdef));
}

static void high_bit_is_not_negative(void)
{
    /* The failure this guards: reading length bytes through a plain (possibly
     * signed) char turns 0x80 into -128, and the promotion that follows turns
     * that into a very large number. Every accessor takes unsigned char. */
    const unsigned char b[2] = { 0x80u, 0x00u };
    T_EQ_INT(oe_rd_be16(b), 0x8000);
}

static void checked_arithmetic(void)
{
    size_t n = 12345;

    T_TRUE(oe_add_size(2, 3, &n));
    T_EQ_INT(n, 5);
    T_TRUE(oe_mul_size(6, 7, &n));
    T_EQ_INT(n, 42);

    /* On overflow the helpers return false AND leave the destination alone, so
     * a caller who ignores the result at least does not get a wrapped value. */
    n = 999;
    T_TRUE(!oe_add_size(SIZE_MAX, 1, &n));
    T_EQ_INT(n, 999);
    T_TRUE(!oe_mul_size(SIZE_MAX / 2 + 1, 2, &n));
    T_EQ_INT(n, 999);

    /* Zero is the case a naive `b > SIZE_MAX / a` gets wrong by dividing. */
    T_TRUE(oe_mul_size(0, SIZE_MAX, &n));
    T_EQ_INT(n, 0);
}

static void room_and_narrowing(void)
{
    size_t n = 0;

    /* The check every length claim goes through, phrased on the limit so that
     * the check itself cannot overflow. */
    T_TRUE(oe_room_ok(0, 16, 16));
    T_TRUE(!oe_room_ok(1, 16, 16));
    T_TRUE(!oe_room_ok(17, 0, 16));
    T_TRUE(!oe_room_ok(8, UINT64_MAX, OE_WS_MAX_MESSAGE));

    T_TRUE(oe_size_from_u64(1024, &n));
    T_EQ_INT(n, 1024);
#if SIZE_MAX < UINT64_MAX
    T_TRUE(!oe_size_from_u64(UINT64_MAX, &n));
#endif
}

static void limits_are_sane(void)
{
    /* Not a tautology check: these two relations are load-bearing. Connections
     * must outnumber sessions or an idle socket becomes a way to deny a real
     * one, and the per-message arena ceiling must exceed a maximal frame or a
     * legal message could never be parsed. */
    T_TRUE(OE_MAX_CONNECTIONS > OE_MAX_SESSIONS);
    T_TRUE(OE_MSG_ARENA_MAX > OE_WS_MAX_FRAME);
    T_TRUE(OE_WS_MAX_MESSAGE >= OE_WS_MAX_FRAME);
    T_TRUE(OE_HTTP_MAX_BODY < OE_HTTP_MAX_HEADER_BYTES * 64);
}

static void error_names(void)
{
    T_EQ_STR(oe_err_name(OE_OK), "OE_OK");
    T_EQ_STR(oe_err_name(OE_ENOMEM), "OE_ENOMEM");
    T_EQ_STR(oe_err_name(OE_EUSAGE), "OE_EUSAGE");
    /* A logger must never be the thing that crashes. */
    T_EQ_STR(oe_err_name((oe_err) 999), "OE_E?");
}

int main(void)
{
    T_RUN(be_roundtrip);
    T_RUN(high_bit_is_not_negative);
    T_RUN(checked_arithmetic);
    T_RUN(room_and_narrowing);
    T_RUN(limits_are_sane);
    T_RUN(error_names);
    return T_SUMMARY("t_bytes");
}
