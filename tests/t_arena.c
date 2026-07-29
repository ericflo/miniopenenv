/* t_arena.c — the memory model, tested at the five places it can go wrong.
 *
 * Every case here runs twice under `make test`: once as built, and once with
 * ASan, UBSan and OE_ARENA_DEBUG_MALLOC=1, which replaces the bump pointer with
 * one real allocation per request. The assertions below are deliberately
 * written to hold in BOTH modes — an assertion about a repeated address, for
 * instance, would pass in one and fail in the other, and the point of the
 * second pass is that it exercises the same contract. */

#include "t.h"

#include "wire/arena.h"
#include "wire/limits.h"

#include <stdint.h>

#define KIB(n) ((size_t) (n) * (size_t) 1024)

/* --- 1. the budget is mandatory and it is a ceiling, not a hint -------------- */

static void an_arena_without_a_budget_does_not_exist(void)
{
    /* Not "an arena with an unlimited budget": no arena at all. The type
     * exists to make the ceiling unavoidable, so it is not constructible
     * without one. */
    T_TRUE(oe_arena_new(0, 0) == NULL);

    /* A budget too small to pay for the arena's own header is refused for the
     * same reason: the number would then be a lie by the arena's own count. */
    T_TRUE(oe_arena_new(0, 1) == NULL);
}

static void a_request_larger_than_the_budget_is_refused(void)
{
    oe_arena *a = oe_arena_new(KIB(1), KIB(64));

    T_TRUE(a != NULL);
    T_TRUE(oe_arena_ok(a));

    /* This is the single choke point the whole design rests on: an
     * attacker-derived size meets the ceiling here and nowhere else. */
    T_TRUE(oe_arena_alloc(a, KIB(1024)) == NULL);
    T_TRUE(!oe_arena_ok(a));
    T_TRUE(oe_arena_reserved(a) <= KIB(64));

    oe_arena_free(a);
}

static void the_budget_is_never_exceeded_however_hard_you_push(void)
{
    oe_arena *a = oe_arena_new(OE_ARENA_CHUNK_MIN, KIB(128));
    int       over    = 0;
    int       refused = 0;
    int       i;

    /* 128 KiB in 64-byte bites is at most ~2048 successes; the loop bound is
     * only there so a bug cannot turn this test into a hang. */
    for (i = 0; i < 100000; i++) {
        void *p = oe_arena_alloc(a, 64);
        if (oe_arena_reserved(a) > KIB(128)) {
            over = 1;
        }
        if (p == NULL) {
            refused = 1;
            break;
        }
    }
    T_TRUE(!over);
    T_TRUE(refused);
    T_TRUE(!oe_arena_ok(a));

    oe_arena_free(a);
}

/* --- 2. the poison is sticky -------------------------------------------------- */

static void refusal_latches_until_the_next_reset(void)
{
    oe_arena *a = oe_arena_new(KIB(1), KIB(32));

    T_TRUE(oe_arena_alloc(a, 64) != NULL);
    T_TRUE(oe_arena_alloc(a, SIZE_MAX / 2) == NULL);
    T_TRUE(!oe_arena_ok(a));

    /* One byte would fit. It is refused anyway, and that is the whole point:
     * builders write nothing once the arena is poisoned, so a half-built
     * structure can never be handed to an encoder as though it were complete.
     * The single check happens later, at the encode boundary. */
    T_TRUE(oe_arena_alloc(a, 1) == NULL);
    T_TRUE(oe_arena_alloc_zero(a, 1) == NULL);
    T_EQ_INT(oe_arena_used(a) >= 64, 1);

    oe_arena_reset(a);
    T_TRUE(oe_arena_ok(a));
    T_TRUE(oe_arena_alloc(a, 1) != NULL);

    oe_arena_free(a);
}

/* --- 3. reset reclaims everything and the arena is reusable ------------------- */

static void reset_rewinds_and_advances_the_generation(void)
{
    oe_arena *a = oe_arena_new(KIB(4), KIB(1024));
    size_t    reserved_after_first_round;
    uint32_t  g0;
    void     *p;

    g0 = oe_arena_gen(a);
    T_TRUE(g0 != 0); /* 0 is reserved for "stamped by no arena" */

    p = oe_arena_alloc(a, 100);
    T_TRUE(p != NULL);
    T_EQ_INT(oe_arena_used(a) >= 100, 1);
    reserved_after_first_round = oe_arena_reserved(a);

    oe_arena_reset(a);
    T_EQ_INT(oe_arena_used(a), 0);
    T_TRUE(oe_arena_gen(a) != g0);
    T_TRUE(oe_arena_gen(a) != 0);

    /* The second round costs no new memory: in the bump build the chunk was
     * kept and rewound, and in the debug build the block really was released
     * and re-obtained. Either way the ceiling has not crept upward, which is
     * the property a long-lived per-message arena depends on. */
    T_TRUE(oe_arena_alloc(a, 100) != NULL);
    T_TRUE(oe_arena_reserved(a) <= reserved_after_first_round);

    oe_arena_free(a);
}

static void reused_memory_is_scrubbed_when_you_ask_for_zeroes(void)
{
    oe_arena      *a = oe_arena_new(KIB(4), KIB(64));
    unsigned char *p;
    size_t         i;
    int            dirty = 0;

    p = (unsigned char *) oe_arena_alloc(a, 64);
    T_TRUE(p != NULL);
    for (i = 0; i < 64; i++) {
        p[i] = 0xa5u;
    }

    oe_arena_reset(a);

    /* Every pointer from before this line is dangling, which is why the test
     * takes a fresh one. A bump allocator hands back the same bytes, so the
     * scrub is not an optimisation the _zero form may skip. */
    p = (unsigned char *) oe_arena_alloc_zero(a, 64);
    T_TRUE(p != NULL);
    for (i = 0; i < 64; i++) {
        if (p[i] != 0) {
            dirty = 1;
        }
    }
    T_TRUE(!dirty);

    oe_arena_free(a);
}

/* --- 4. alignment ------------------------------------------------------------- */

static void every_pointer_is_aligned_for_every_scalar(void)
{
    oe_arena  *a = oe_arena_new(KIB(4), KIB(256));
    oe_scalar *s;
    size_t     n;
    int        misaligned = 0;
    int        nulls      = 0;

    /* Sizes 0..47 cover every residue of the alignment and the zero case that
     * a naive implementation turns into a NULL. */
    for (n = 0; n < 48; n++) {
        void *p = oe_arena_alloc(a, n);
        if (p == NULL) {
            nulls = 1;
            continue;
        }
        if ((uintptr_t) p % (uintptr_t) OE_ARENA_SCALAR_ALIGN != 0) {
            misaligned = 1;
        }
    }
    T_TRUE(!nulls); /* zero bytes is an address, not a refusal */
    T_TRUE(!misaligned);

    /* The alignment claim, exercised rather than computed: writing the widest
     * scalar the implementation has through an arena pointer is what UBSan's
     * -fsanitize=alignment checks on the second pass. */
    s = (oe_scalar *) oe_arena_alloc(a, sizeof *s);
    T_TRUE(s != NULL);
    s->ld = 1.5L;
    T_TRUE(s->ld == 1.5L);

    /* The flat 16 in limits.h has to cover whatever the compiler computed. */
    T_TRUE(OE_ARENA_ALIGN >= OE_ARENA_SCALAR_ALIGN);

    oe_arena_free(a);
}

/* --- 5. size arithmetic refuses to wrap ---------------------------------------- */

static void a_size_that_cannot_be_rounded_up_is_refused(void)
{
    oe_arena *a = oe_arena_new(0, KIB(64));

    /* Rounding SIZE_MAX up to a 16-byte boundary wraps to a very small number.
     * An allocator that masks instead of checking returns a 0-byte buffer for
     * a SIZE_MAX request, and the caller then writes SIZE_MAX bytes into it.
     * Each of these must be NULL, and each must poison the arena. */
    T_TRUE(oe_arena_alloc(a, SIZE_MAX) == NULL);
    T_TRUE(!oe_arena_ok(a));

    oe_arena_reset(a);
    T_TRUE(oe_arena_alloc(a, SIZE_MAX - 1) == NULL);

    oe_arena_reset(a);
    T_TRUE(oe_arena_alloc(a, SIZE_MAX - 15) == NULL);

    oe_arena_reset(a);
    T_TRUE(oe_arena_alloc_zero(a, SIZE_MAX / 2) == NULL);
    T_TRUE(!oe_arena_ok(a));

    /* Nothing was handed out, so nothing was charged beyond the arena header. */
    T_TRUE(oe_arena_reserved(a) < KIB(64));

    oe_arena_free(a);
}

/* --- 6. a NULL arena is never a crash ------------------------------------------ */

static void the_reporting_path_cannot_itself_fail(void)
{
    /* An out-of-memory report is written by code that may itself hold nothing
     * but a NULL arena. None of these may fault. */
    T_TRUE(oe_arena_alloc(NULL, 8) == NULL);
    T_TRUE(oe_arena_alloc_zero(NULL, 8) == NULL);
    T_TRUE(!oe_arena_ok(NULL));
    T_EQ_INT(oe_arena_used(NULL), 0);
    T_EQ_INT(oe_arena_reserved(NULL), 0);
    T_EQ_INT(oe_arena_gen(NULL), 0);
    oe_arena_reset(NULL);
    oe_arena_free(NULL);
}

/* --- 7. many chunks, many rounds ------------------------------------------------ */

static void growth_and_reuse_survive_repetition(void)
{
    oe_arena *a = oe_arena_new(OE_ARENA_CHUNK_MIN, KIB(512));
    int       round;
    int       failed = 0;
    size_t    peak   = 0;

    /* Ten rounds of the same work. A per-message arena does exactly this for
     * the lifetime of a connection, so the interesting property is that round
     * ten reserves no more than round one. */
    for (round = 0; round < 10; round++) {
        int i;
        for (i = 0; i < 200; i++) {
            unsigned char *p = (unsigned char *) oe_arena_alloc(a, 137);
            if (p == NULL) {
                failed = 1;
                break;
            }
            p[0]   = (unsigned char) i;
            p[136] = (unsigned char) i;
        }
        if (round == 0) {
            peak = oe_arena_reserved(a);
        } else if (oe_arena_reserved(a) > peak) {
            failed = 1;
        }
        oe_arena_reset(a);
    }
    T_TRUE(!failed);
    T_TRUE(oe_arena_ok(a));

    oe_arena_free(a);
}

/* --- 8. a ceiling is not a reservation ------------------------------------------
 *
 * THE FACT THAT CLOSED THE PER-MESSAGE BUDGET QUESTION, AND THE FIRST THING
 * ANYBODY PROPOSING ONE AGAIN SHOULD READ. The argument for deriving each message's
 * budget from that message's own length assumes a large budget is expensive.
 * It is not: an arena obtains memory when something asks for it and never
 * because of what it was permitted, so two arenas doing identical work hold
 * identical bytes however far apart their ceilings are.
 *
 * What a budget buys is therefore the REFUSAL and nothing else — which is why
 * lowering one cannot save memory, and can only change which messages are
 * answered. wire/limits.h carries the rest of that argument at
 * OE_MSG_ARENA_FACTOR. */
static void a_ceiling_costs_nothing_until_it_is_used(void)
{
    oe_arena *tight = oe_arena_new(OE_ARENA_CHUNK_MIN, KIB(64));
    oe_arena *loose = oe_arena_new(OE_ARENA_CHUNK_MIN, OE_CONN_MSG_MAX);
    int       i;
    int       refused = 0;

    T_TRUE(tight != NULL && loose != NULL);
    /* Two budgets 133 times apart — 64 KiB against the 8.31 MiB a connection's
     * message arena really gets — doing the same 12,800 bytes of work. */
    for (i = 0; i < 200; i++) {
        if (oe_arena_alloc(tight, 64) == NULL
            || oe_arena_alloc(loose, 64) == NULL) {
            refused = 1;
        }
    }
    T_TRUE(!refused);
    T_EQ_INT(oe_arena_reserved(loose), oe_arena_reserved(tight));
    T_TRUE(oe_arena_reserved(loose) < KIB(64));

    oe_arena_free(tight);
    oe_arena_free(loose);
}

/* --- 9. fault injection fails exactly one allocation, and only its answer -----
 *
 * The mechanism behind tests/t_conn.c's fail-after sweep, tested here at the
 * allocator so the sweep can trust it. Two claims: the nth allocation is the one
 * that fails and it LATCHES like a real out-of-memory, and — the property the
 * whole design rests on — an armed-but-not-firing injector is byte-for-byte the
 * disarmed allocator, so the mode changes the answer to one caller and nothing
 * else about the program. Both hold in the bump build and under
 * OE_ARENA_DEBUG_MALLOC=1, because the injection sits ahead of the split. */

static void fault_injection_fails_exactly_the_nth_allocation(void)
{
    oe_arena *a = oe_arena_new(KIB(1), KIB(64));

    T_TRUE(a != NULL);
    oe__arena_fail_after(a, 3); /* fail the third live allocation, once */

    T_TRUE(oe_arena_alloc(a, 16) != NULL); /* the first two are untouched */
    T_TRUE(oe_arena_alloc(a, 16) != NULL);
    T_TRUE(oe_arena_ok(a));
    T_TRUE(!oe__arena_fail_fired());

    /* The third gets the NULL an out-of-memory system would have given it, and
     * the arena latches exactly as it does for a real refusal. */
    T_TRUE(oe_arena_alloc(a, 16) == NULL);
    T_TRUE(!oe_arena_ok(a));
    T_TRUE(oe__arena_fail_fired());

    /* One byte would fit; the latch refuses it, which is the invariant the
     * refusal path relies on to know the round is dead. */
    T_TRUE(oe_arena_alloc(a, 1) == NULL);

    /* The reset a refusal performs clears the latch, and because the injection
     * is one-shot the next allocation succeeds — which is what lets a 500 be
     * composed on the very arena that just refused. */
    oe_arena_reset(a);
    T_TRUE(oe_arena_ok(a));
    T_TRUE(oe_arena_alloc(a, 16) != NULL);

    oe__arena_fail_after(NULL, 0); /* never leak an arm into the next case */
    oe_arena_free(a);
}

static void an_armed_injector_that_never_fires_changes_nothing(void)
{
    oe_arena *plain = oe_arena_new(OE_ARENA_CHUNK_MIN, KIB(128));
    oe_arena *armed = oe_arena_new(OE_ARENA_CHUNK_MIN, KIB(128));
    int       i;
    int       diverged = 0;

    T_TRUE(plain != NULL && armed != NULL);

    /* `armed` runs the whole hit-check on every allocation — the counter
     * advances 300 times — but the failure point is far past the round, so it
     * never fires. If the mode disturbed anything other than its one refused
     * allocation, the two arenas would part company on a NULL, a used count or a
     * reserved count. They do not: mode-on-not-firing is mode-off is the
     * program. */
    oe__arena_fail_after(armed, 1000000);
    for (i = 0; i < 300; i++) {
        void *p = oe_arena_alloc(plain, 48);
        void *q = oe_arena_alloc(armed, 48);
        if ((p == NULL) != (q == NULL)) {
            diverged = 1;
        }
    }
    oe__arena_fail_after(NULL, 0);

    T_TRUE(!diverged);
    T_TRUE(!oe__arena_fail_fired()); /* it truly never fired */
    T_TRUE(oe_arena_ok(plain) && oe_arena_ok(armed));
    T_EQ_INT(oe_arena_used(armed), oe_arena_used(plain));
    T_EQ_INT(oe_arena_reserved(armed), oe_arena_reserved(plain));

    oe_arena_free(plain);
    oe_arena_free(armed);
}

int main(void)
{
    T_RUN(an_arena_without_a_budget_does_not_exist);
    T_RUN(a_request_larger_than_the_budget_is_refused);
    T_RUN(the_budget_is_never_exceeded_however_hard_you_push);
    T_RUN(refusal_latches_until_the_next_reset);
    T_RUN(reset_rewinds_and_advances_the_generation);
    T_RUN(reused_memory_is_scrubbed_when_you_ask_for_zeroes);
    T_RUN(every_pointer_is_aligned_for_every_scalar);
    T_RUN(a_size_that_cannot_be_rounded_up_is_refused);
    T_RUN(the_reporting_path_cannot_itself_fail);
    T_RUN(growth_and_reuse_survive_repetition);
    T_RUN(a_ceiling_costs_nothing_until_it_is_used);
    T_RUN(fault_injection_fails_exactly_the_nth_allocation);
    T_RUN(an_armed_injector_that_never_fires_changes_nothing);
    return T_SUMMARY("t_arena");
}
