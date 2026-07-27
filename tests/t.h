/* t.h — the entire test harness. Not protocol; see docs/TOUR.md.
 *
 * There is no framework, no registration macro, no runner binary and no
 * discovery: a test file is a program, `main` calls its cases in order, and the
 * exit status is the result. `make test` links each tests/t_*.c against the
 * library and runs it. That is all of it.
 *
 * The one thing worth more than sixty lines is the failure message, because a
 * byte-exact project fails by one byte. T_EQ_MEM prints both buffers escaped,
 * with a caret under the first byte that differs and its hex value — the
 * difference between "assertion failed" and knowing what to fix.
 *
 * RUN `V=1 make test` AND READ IT. Every case name in this suite is a sentence
 * — `a_control_frame_may_sit_between_two_fragments`,
 * `nesting_is_capped_before_the_stack_is`, `no_cut_changes_the_answer` — and
 * read end to end they are the specification of the wire layer, written for
 * exactly the reader this project is for. With V unset the suite prints one
 * line per binary; with V=1 it prints every claim it is about to check. */
#ifndef OE_TESTS_T_H
#define OE_TESTS_T_H

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int oe_t_checks = 0;
static int oe_t_fails  = 0;
static const char *oe_t_case = "(none)";

/* Renders bytes the way a JSON string would, and returns the printed width.
 * Called twice per failure: once to print, once to measure where the caret
 * goes. One function so the two can never disagree. */
static inline size_t oe_t_esc(const char *p, size_t n, int print)
{
    static const char hex[] = "0123456789abcdef";
    size_t w = 0;
    size_t i;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char) p[i];
        const char *two = NULL;
        if      (c == '\\') { two = "\\\\"; }
        else if (c == '\n') { two = "\\n";  }
        else if (c == '\r') { two = "\\r";  }
        else if (c == '\t') { two = "\\t";  }
        if (two != NULL) {
            if (print) { fputs(two, stdout); }
            w += 2;
        } else if (c >= 0x20 && c < 0x7f) {
            if (print) { putchar((int) c); }
            w += 1;
        } else {
            if (print) {
                fputs("\\x", stdout);
                putchar(hex[c >> 4]);
                putchar(hex[c & 0x0fu]);
            }
            w += 4;
        }
    }
    return w;
}

static inline void oe_t_fail_head(const char *file, int line, const char *what)
{
    oe_t_fails++;
    printf("FAIL  %s  %s:%d\n      %s\n", oe_t_case, file, line, what);
}

static inline void oe_t_mem(const char *file, int line, const char *what,
                            const char *got, size_t gn, const char *want, size_t wn)
{
    size_t i = 0;
    size_t col;
    oe_t_checks++;
    if (gn == wn && (gn == 0 || memcmp(got, want, gn) == 0)) {
        return;
    }
    oe_t_fail_head(file, line, what);
    while (i < gn && i < wn && got[i] == want[i]) {
        i++;
    }
    printf("      length: got %lu, want %lu; first difference at byte %lu\n",
           (unsigned long) gn, (unsigned long) wn, (unsigned long) i);
    printf("      got : ");
    (void) oe_t_esc(got, gn, 1);
    putchar('\n');
    printf("      want: ");
    (void) oe_t_esc(want, wn, 1);
    putchar('\n');
    col = oe_t_esc(want, i < wn ? i : wn, 0);
    printf("      %*s^\n", (int) (col + 6), "");
}

static inline void oe_t_true(const char *file, int line, const char *what, int cond)
{
    oe_t_checks++;
    if (!cond) {
        oe_t_fail_head(file, line, what);
    }
}

static inline void oe_t_eqi(const char *file, int line, const char *what,
                            long long got, long long want)
{
    oe_t_checks++;
    if (got != want) {
        oe_t_fail_head(file, line, what);
        printf("      got %lld, want %lld\n", got, want);
    }
}

/* --- what a test file uses ------------------------------------------------- */

/* -1 until the environment has been consulted, so getenv is called once per
 * process and not once per case. */
static int oe_t_verbose = -1;

static inline int oe_t_is_verbose(void)
{
    if (oe_t_verbose < 0) {
        const char *v  = getenv("V");
        oe_t_verbose = (v != NULL && v[0] != '\0' && v[0] != '0') ? 1 : 0;
    }
    return oe_t_verbose;
}

#define T_RUN(fn)                                                              \
    do {                                                                       \
        oe_t_case = #fn;                                                       \
        if (oe_t_is_verbose()) {                                               \
            printf("  - %s\n", #fn);                                           \
        }                                                                      \
        (fn)();                                                                \
    } while (0)
#define T_TRUE(c)          oe_t_true(__FILE__, __LINE__, #c, (c) ? 1 : 0)
#define T_EQ_INT(g, w)     oe_t_eqi(__FILE__, __LINE__, #g " == " #w, \
                                    (long long) (g), (long long) (w))
#define T_EQ_MEM(g, gn, w, wn) \
    oe_t_mem(__FILE__, __LINE__, #g " == " #w, (g), (gn), (w), (wn))
#define T_EQ_STR(g, w)     do { const char *oe_t_g_ = (g); const char *oe_t_w_ = (w); \
                                oe_t_mem(__FILE__, __LINE__, #g " == " #w, \
                                         oe_t_g_, strlen(oe_t_g_), \
                                         oe_t_w_, strlen(oe_t_w_)); } while (0)

/* Returns the process exit status, so `return T_SUMMARY("t_bytes");` is the
 * last line of every test main(). */
#define T_SUMMARY(suite) \
    (printf("%-4s %s: %d checks, %d failed\n", \
            oe_t_fails ? "FAIL" : "ok", (suite), oe_t_checks, oe_t_fails), \
     oe_t_fails == 0 ? 0 : 1)

#endif /* OE_TESTS_T_H */
