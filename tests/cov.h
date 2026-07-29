/* =============================================================================
 * tests/cov.h — make a forked-and-killed server measurable under `make coverage`.
 *
 * WHAT THIS IS      Five tiny helpers the two tests that fork a real server
 *                   (t_conform.c, t_client.c) use to flush gcov counters before
 *                   the child dies.
 * WHAT THIS IS NOT  A coverage framework, and not something the library links.
 *                   It is test scaffolding, active only in a --coverage build.
 *
 * THE DEFECT IT CLOSES. A server test forks a child, drives it over a socket,
 * then kills it. A SIGKILLed child never writes its .gcda, and `_exit()` skips
 * the atexit hook libgcov installs — so src/server/serve.c reported 0% however
 * hard the suite drove `oe_server_new` / `oe_server_tick` / `oe_server_free` in
 * that child. There was nothing wrong with the tests; the counters just died
 * with the process.
 *
 * THE FIX, AND WHY IT CHANGES NOTHING OFF COVERAGE. Under coverage the child
 * arms SIGTERM (oe_cov_child_arm), leaves its loop when the parent asks
 * (oe_cov_stop_requested), and calls __gcov_dump() before it exits
 * (oe_cov_flush_exit); the parent sends SIGTERM rather than SIGKILL
 * (oe_cov_kill_sig). Every one of those is gated on __gcov_dump being linked,
 * which it is ONLY in a build that passed `--coverage -u __gcov_dump` (the
 * Makefile's coverage variant). In every other build the weak reference is
 * NULL, oe_cov_enabled() is false, every helper is the identity of the old
 * behaviour, and the teardown is the SIGKILL it always was. No -D flag, no
 * runtime cost, no change to what the suite asserts.
 *
 * WHY THE WEAK REFERENCE PLUS A FORCED LINK. `__attribute__((weak))` lets a
 * normal build link with __gcov_dump resolved to NULL (libgcov is not present).
 * But a weak *undefined* reference does not, on its own, pull the archive member
 * out of libgcov.a in a coverage build either — it would stay NULL and the
 * flush would silently no-op. So the coverage link line carries `-u __gcov_dump`
 * to force the member in, and only then does the weak reference bind to the real
 * function. Both halves live where they belong: the declaration here, the force
 * in the Makefile's coverage variant.
 * =============================================================================
 */
#ifndef OE_TESTS_COV_H
#define OE_TESTS_COV_H

#include <signal.h>
#include <unistd.h>

/* Present in a --coverage build (libgcov), absent otherwise. The weak reference
 * makes a non-coverage link resolve it to NULL rather than failing. */
#if defined(__GNUC__)
__attribute__((weak)) extern void __gcov_dump(void);
#endif

/* Set from the SIGTERM handler; read at the top of the child's serve loop. */
static volatile sig_atomic_t oe_cov_stop = 0;

static void oe_cov_on_term(int sig)
{
    (void) sig;
    oe_cov_stop = 1;
}

/* True exactly when libgcov's __gcov_dump is linked — i.e. this is a coverage
 * build. Every other helper is a no-op when this is false. */
static int oe_cov_enabled(void)
{
#if defined(__GNUC__)
    return __gcov_dump != 0;
#else
    return 0;
#endif
}

/* Child side: catch SIGTERM so the parent can end the loop cleanly instead of
 * killing the process outright. A no-op off coverage, where the parent SIGKILLs
 * exactly as before. */
static void oe_cov_child_arm(void)
{
    if (oe_cov_enabled()) {
        oe_cov_stop = 0;
        (void) signal(SIGTERM, oe_cov_on_term);
    }
}

/* Child side, checked at the top of the serve loop: has the parent asked us to
 * stop? Always 0 off coverage, so the loop runs its full bound as before. */
static int oe_cov_stop_requested(void)
{
    return oe_cov_stop != 0;
}

/* Child side: flush coverage counters (if any) and leave. Off coverage this is
 * a bare _exit(code), byte-for-byte the old teardown. */
static void oe_cov_flush_exit(int code)
{
#if defined(__GNUC__)
    if (__gcov_dump) {
        __gcov_dump();
    }
#endif
    _exit(code);
}

/* Parent side: SIGTERM lets the child flush and exit; SIGKILL is the original,
 * faster teardown a non-coverage run still wants. */
static int oe_cov_kill_sig(void)
{
    return oe_cov_enabled() ? SIGTERM : SIGKILL;
}

#endif /* OE_TESTS_COV_H */
