/* t_buf.c — the output buffer: what it appends, and what it does when the arena
 * says no.
 *
 * The second group of cases is the one that matters. Every response this
 * program will ever send is built by appending to one of these without checking
 * anything, so the contract under exhaustion — latch, write nothing, keep the
 * length honest — is what stands between an out-of-memory condition and half a
 * message on the wire. */

#include "t.h"

#include "wire/arena.h"
#include "wire/buf.h"
#include "wire/str.h"

#include <stdint.h>

#define KIB(n) ((size_t) (n) * (size_t) 1024)

/* Compares a buffer's contents against a literal, with t.h's byte-diff printer
 * doing the work on a failure. */
#define T_BUF_IS(b, lit)                                                       \
    do {                                                                       \
        const char *oe_bp_;                                                    \
        size_t      oe_bn_;                                                    \
        oe_buf_bytes((b), &oe_bp_, &oe_bn_);                                   \
        T_EQ_MEM(oe_bp_, oe_bn_, "" lit, sizeof(lit) - 1);                     \
    } while (0)

/* --- 1. appending ------------------------------------------------------------ */

static void an_empty_buffer_still_answers_every_question(void)
{
    oe_arena   *a = oe_arena_new(0, KIB(64));
    oe_buf      b;
    const char *p = NULL;
    size_t      n = 999;

    T_TRUE(a != NULL);
    oe_buf_init(&b, a);
    T_TRUE(oe_buf_ok(&b));
    T_EQ_INT(oe_buf_len(&b), 0);

    /* Never NULL, so the result goes straight to a write() with no null check
     * in front of it. */
    oe_buf_bytes(&b, &p, &n);
    T_TRUE(p != NULL);
    T_EQ_INT(n, 0);
    T_TRUE(oe_str_is_empty(oe_buf_str(&b)));

    oe_arena_free(a);
}

static void appends_concatenate_in_order(void)
{
    oe_arena *a = oe_arena_new(0, KIB(64));
    oe_buf    b;

    T_TRUE(a != NULL);
    oe_buf_init(&b, a);

    oe_buf_put_cstr(&b, "HTTP/1.1 ");
    oe_buf_put_u64(&b, 200);
    oe_buf_put_char(&b, ' ');
    oe_buf_put_str(&b, OE_STR("OK"));
    oe_buf_put(&b, "\r\n\r\n", 4);

    T_BUF_IS(&b, "HTTP/1.1 200 OK\r\n\r\n");
    T_TRUE(oe_buf_ok(&b));

    /* Bytes are bytes: an embedded NUL is appended and counted like any other,
     * because the length is carried and never recomputed. */
    oe_buf_clear(&b);
    oe_buf_put(&b, "a\0b", 3);
    T_EQ_INT(oe_buf_len(&b), 3);
    T_BUF_IS(&b, "a\0b");

    /* Appending nothing is not a failure and does not disturb the length. */
    oe_buf_put(&b, NULL, 0);
    oe_buf_put_cstr(&b, NULL);
    oe_buf_put_str(&b, oe_str_empty());
    T_EQ_INT(oe_buf_len(&b), 3);
    T_TRUE(oe_buf_ok(&b));

    oe_arena_free(a);
}

static void integers_are_formatted_without_a_format_string(void)
{
    oe_arena *a = oe_arena_new(0, KIB(64));
    oe_buf    b;

    T_TRUE(a != NULL);
    oe_buf_init(&b, a);

    oe_buf_put_u64(&b, 0);
    oe_buf_put_char(&b, ' ');
    oe_buf_put_u64(&b, 7);
    oe_buf_put_char(&b, ' ');
    oe_buf_put_u64(&b, UINT64_MAX); /* twenty digits, the fixed local's size */
    T_BUF_IS(&b, "0 7 18446744073709551615");

    oe_buf_clear(&b);
    oe_buf_put_i64(&b, 0);
    oe_buf_put_char(&b, ' ');
    oe_buf_put_i64(&b, -1);
    oe_buf_put_char(&b, ' ');
    oe_buf_put_i64(&b, INT64_MAX);
    oe_buf_put_char(&b, ' ');
    /* The input for which `-v` is undefined behaviour. */
    oe_buf_put_i64(&b, INT64_MIN);
    T_BUF_IS(&b, "0 -1 9223372036854775807 -9223372036854775808");

    oe_arena_free(a);
}

static void growth_preserves_every_byte_already_written(void)
{
    oe_arena *a = oe_arena_new(0, KIB(256));
    oe_buf    b;
    size_t    i;
    int       wrong = 0;
    oe_str    got;

    T_TRUE(a != NULL);
    oe_buf_init(&b, a);

    /* Well past the first chunk, so the block really is reallocated and copied
     * several times over. A doubling bug shows up here as a lost prefix. */
    for (i = 0; i < 5000; i++) {
        oe_buf_put_char(&b, (char) ('a' + (int) (i % 26)));
    }
    T_TRUE(oe_buf_ok(&b));
    T_EQ_INT(oe_buf_len(&b), 5000);

    got = oe_buf_str(&b);
    for (i = 0; i < got.n; i++) {
        if (got.p[i] != (char) ('a' + (int) (i % 26))) {
            wrong = 1;
        }
    }
    T_TRUE(!wrong);

    oe_arena_free(a);
}

static void reserve_and_extend_hand_out_writable_room(void)
{
    oe_arena *a = oe_arena_new(0, KIB(64));
    oe_buf    b;
    char     *at;

    T_TRUE(a != NULL);
    oe_buf_init(&b, a);

    /* Sizing once is what a known-length message does to avoid the copies. */
    T_TRUE(oe_buf_reserve(&b, 1024));
    T_EQ_INT(oe_buf_len(&b), 0); /* reserving is not appending */

    oe_buf_put_cstr(&b, "mask=");
    at = oe_buf_extend(&b, 4);
    T_TRUE(at != NULL);
    at[0] = 'A';
    at[1] = 'B';
    at[2] = 'C';
    at[3] = 'D';
    T_BUF_IS(&b, "mask=ABCD");

    /* The length has already advanced when extend returns, which is the
     * contract that makes patching a frame header possible. */
    T_EQ_INT(oe_buf_len(&b), 9);

    oe_arena_free(a);
}

static void clear_keeps_the_arena_and_the_capacity(void)
{
    oe_arena *a = oe_arena_new(0, KIB(64));
    oe_buf    b;
    size_t    reserved_after_first_round;

    T_TRUE(a != NULL);
    oe_buf_init(&b, a);
    oe_buf_put_cstr(&b, "first round of output");
    reserved_after_first_round = oe_arena_reserved(a);

    oe_buf_clear(&b);
    T_EQ_INT(oe_buf_len(&b), 0);
    oe_buf_put_cstr(&b, "second");
    T_BUF_IS(&b, "second");

    /* The second round reuses the block: a per-connection buffer that grew once
     * must not grow again every time it is refilled. */
    T_EQ_INT(oe_arena_reserved(a), reserved_after_first_round);

    oe_arena_free(a);
}

/* --- 2. refusal --------------------------------------------------------------- */

static void a_buffer_with_no_arena_accepts_nothing(void)
{
    oe_buf b;

    oe_buf_init(&b, NULL);
    T_TRUE(!oe_buf_ok(&b));
    oe_buf_put_cstr(&b, "dropped");
    T_EQ_INT(oe_buf_len(&b), 0);
    T_TRUE(oe_buf_extend(&b, 4) == NULL);
    T_TRUE(!oe_buf_reserve(&b, 4));

    /* Nothing above may fault, and neither may any of these on a NULL buffer:
     * the code that reports a failure must not be able to cause one. */
    T_TRUE(!oe_buf_ok(NULL));
    T_EQ_INT(oe_buf_len(NULL), 0);
    T_TRUE(oe_str_is_empty(oe_buf_str(NULL)));
    T_TRUE(oe_buf_extend(NULL, 4) == NULL);
    oe_buf_put_cstr(NULL, "dropped");
    oe_buf_clear(NULL);
    oe_buf_init(NULL, NULL);
}

static void exhaustion_writes_nothing_and_latches(void)
{
    /* A budget small enough that a few kilobytes of output cannot fit, even
     * before the doubling abandons blocks along the way. */
    oe_arena *a = oe_arena_new(0, KIB(8));
    oe_buf    b;
    size_t    len_at_refusal = 0;
    int       i;

    T_TRUE(a != NULL);
    oe_buf_init(&b, a);

    for (i = 0; i < 4096; i++) {
        oe_buf_put_cstr(&b, "0123456789abcdef");
        if (!oe_buf_ok(&b)) {
            len_at_refusal = oe_buf_len(&b);
            break;
        }
    }
    T_TRUE(!oe_buf_ok(&b));

    /* The refused append wrote NO bytes — not a truncated prefix — so the
     * length is a whole number of successful appends. */
    T_EQ_INT(len_at_refusal % 16, 0);

    /* And the latch holds: one more byte would fit in the block that is already
     * there, and it is refused anyway, because a buffer that resumed accepting
     * output would hand an encoder a message with a hole in the middle of it. */
    oe_buf_put_char(&b, '!');
    T_EQ_INT(oe_buf_len(&b), len_at_refusal);
    T_TRUE(oe_buf_extend(&b, 1) == NULL);
    T_TRUE(!oe_buf_ok(&b));

    /* Clearing does not clear the latch. Re-initialising is what starts a new
     * round, and it is the only thing that does. */
    oe_buf_clear(&b);
    T_TRUE(!oe_buf_ok(&b));

    oe_arena_reset(a);
    oe_buf_init(&b, a);
    T_TRUE(oe_buf_ok(&b));
    oe_buf_put_cstr(&b, "again");
    T_BUF_IS(&b, "again");

    oe_arena_free(a);
}

static void an_impossible_length_is_refused_not_wrapped(void)
{
    oe_arena *a = oe_arena_new(0, KIB(64));
    oe_buf    b;

    T_TRUE(a != NULL);
    oe_buf_init(&b, a);
    oe_buf_put_cstr(&b, "abc");

    /* n + need overflows size_t. An implementation that adds without checking
     * asks the arena for a small block and then copies an enormous one into
     * it — a heap overflow with an attacker-chosen length. */
    T_TRUE(oe_buf_extend(&b, SIZE_MAX) == NULL);
    T_TRUE(!oe_buf_ok(&b));
    T_EQ_INT(oe_buf_len(&b), 3);

    oe_arena_free(a);
}

/* --- 3. the arena-allocated form ------------------------------------------------ */

static void the_handle_form_lives_in_the_arena_too(void)
{
    oe_arena *a = oe_arena_new(0, KIB(64));
    oe_buf   *b;

    T_TRUE(a != NULL);
    b = oe_buf_new(a);
    T_TRUE(b != NULL);
    T_TRUE(oe_buf_ok(b));

    oe_buf_put_cstr(b, "handed across a boundary");
    T_BUF_IS(b, "handed across a boundary");

    /* There is no oe_buf_free, and that is the point: freeing the arena frees
     * the header and the bytes together, because they came from the same
     * place. */
    oe_arena_free(a);

    /* A refusing arena yields no handle at all, rather than a handle that
     * silently drops output. */
    T_TRUE(oe_buf_new(NULL) == NULL);
}

int main(void)
{
    T_RUN(an_empty_buffer_still_answers_every_question);
    T_RUN(appends_concatenate_in_order);
    T_RUN(integers_are_formatted_without_a_format_string);
    T_RUN(growth_preserves_every_byte_already_written);
    T_RUN(reserve_and_extend_hand_out_writable_room);
    T_RUN(clear_keeps_the_arena_and_the_capacity);
    T_RUN(a_buffer_with_no_arena_accepts_nothing);
    T_RUN(exhaustion_writes_nothing_and_latches);
    T_RUN(an_impossible_length_is_refused_not_wrapped);
    T_RUN(the_handle_form_lives_in_the_arena_too);
    return T_SUMMARY("t_buf");
}
