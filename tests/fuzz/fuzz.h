/* fuzz.h — the seam between a fuzz target and whichever engine is driving it.
 * Not protocol; see docs/FUZZING.md.
 *
 * WHAT A FUZZ TARGET IS, IN THIS PROJECT.
 *   One function. `LLVMFuzzerTestOneInput` takes a span of attacker bytes,
 *   pushes them through one entry point of the library, checks whatever
 *   invariants that entry point promises, releases everything it allocated, and
 *   returns 0. It never exits, never prints, and never decides that an input is
 *   "invalid" — every byte sequence is a legal input to a network parser,
 *   which is the whole reason parsers are fuzzed.
 *
 *   The name is libFuzzer's, and it is kept even where libFuzzer is absent so
 *   that the same four files serve both engines with no #ifdef anywhere.
 *
 * THE TWO ENGINES, AND WHY THERE ARE TWO.
 *   clang     `-fsanitize=fuzzer` links libFuzzer, which is COVERAGE-GUIDED: it
 *             watches which branches an input reached and keeps the inputs that
 *             reached new ones. That is what finds the bug behind four nested
 *             conditions.
 *   gcc       tests/fuzz/standalone_main.c supplies a `main` instead. It replays
 *             the corpus, then mutates it in a loop. It has NO coverage
 *             feedback — it cannot, because gcc does not ship libFuzzer — so it
 *             is a strictly weaker engine and the seed corpus is doing most of
 *             the work. That is stated here rather than glossed, because a
 *             black-box fuzzer presented as a coverage-guided one is a claim
 *             about test depth that is not true.
 *
 * WHAT A TARGET OWES.
 *   - Return 0. Always. A crash IS the report; there is no other channel.
 *   - Free every arena on every path, so a leak is a finding and not noise.
 *   - Assert invariants with oe_fz_check(), not with <assert.h>: NDEBUG must not
 *     be able to switch an oracle off.
 *   - Offer a dictionary. A blind mutator will not type `"observation"` in the
 *     lifetime of the universe; oe_fz_dict is how a target hands the standalone
 *     mutator the tokens its grammar is made of.
 */
#ifndef OE_TESTS_FUZZ_FUZZ_H
#define OE_TESTS_FUZZ_FUZZ_H

#include "wire/str.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

/* THE ENTRY POINT. Defined by each fuzz_*.c; called by libFuzzer, or by
 * standalone_main.c, and by nothing else. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

/* --- what a target exports for the standalone engine -------------------------
 * Two symbols, both const, both defined once per target. They are read only by
 * standalone_main.c; libFuzzer ignores them. */

/* The target's short name — "json", "http", "ws", "session". It names the
 * corpus directory and it is what a crash report leads with. */
extern const char *const oe_fz_name;

/* The tokens the target's grammar is made of, terminated by a zero entry. The
 * mutator splices these in whole, which is the difference between a fuzzer that
 * explores this protocol and one that explores the space of random bytes.
 *
 * They are oe_str and not `char *` because half the interesting tokens in RFC
 * 6455 contain a zero byte — `\x88\x00` is a Close with no payload — and a
 * dictionary that stopped at the first NUL would hand the mutator one byte of
 * every frame header worth splicing. Build the table with OE_STR_INIT. */
extern const oe_str oe_fz_dict[];

/* --- the oracle --------------------------------------------------------------
 * An invariant a fuzz target checks. Deliberately not <assert.h>: assert()
 * compiles to nothing under NDEBUG, and NDEBUG is set by every release
 * configuration in the C world — a fuzzing run that silently checks nothing is
 * worse than no fuzzing run, because it produces a green transcript.
 *
 * It does not return when the invariant fails: a broken invariant is a bug, and
 * the process dying at the point of the failure is the report. abort() rather
 * than exit() so that a sanitizer prints the stack and a core file survives.
 *
 * Inline in the header, like everything in tests/t.h, because a test harness
 * with a build step of its own is a test harness people stop building. */
static inline void oe_fz_check(int cond, const char *what, const char *file, int line)
{
    if (!cond) {
        (void) fprintf(stderr, "\nFUZZ INVARIANT FAILED  %s\n  at %s:%d\n",
                       what, file, line);
        (void) fflush(stderr);
        abort();
    }
}

#define OE_FZ_CHECK(c) oe_fz_check((c) ? 1 : 0, #c, __FILE__, __LINE__)

#endif /* OE_TESTS_FUZZ_FUZZ_H */
