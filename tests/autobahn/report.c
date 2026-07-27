/* report.c — Autobahn's verdict, read by the parser Autobahn was testing.
 * Not protocol; see docs/FUZZING.md.
 *
 * WHAT THIS IS. `wstest` writes reports/index.json: one entry per case, with a
 * `behavior` and a `behaviorClose`. This reads it, compares every case against
 * tests/autobahn/expected.txt, prints the exceptions with the reason each one
 * is expected, and exits non-zero if any case moved.
 *
 * WHY IT IS A C PROGRAM AND NOT SIX LINES OF PYTHON. `make autobahn` already
 * needs docker; needing a second interpreter to read the answer would make the
 * target depend on two things instead of one. And there is a JSON parser right
 * here, three directories away, which the suite has just spent 517 cases
 * examining from the other side.
 *
 * THE EXPECTATIONS FILE IS THE POINT, and it is the same device as
 * tests/t_replay.c's "not replayed, and why": a suite with failures in it
 * teaches nothing unless each failure is named, explained, and pinned, so that
 * the thirty-ninth is loud. A case that is expected to fail and passes is
 * ALSO a mismatch, because an expectation that has quietly become wrong is how
 * a list of thirty-eight becomes a list nobody reads.
 */
#include "wire/arena.h"
#include "wire/json.h"
#include "wire/limits.h"
#include "wire/str.h"

#include <stdbool.h>
#include <stdio.h>

#define REPORT_ARENA_MAX ((size_t) (16u * 1024u * 1024u))
#define EXPECT_MAX       128

/* One line of expected.txt. `id` may end in '*', which matches a prefix — that
 * is how 216 permessage-deflate cases are one line instead of 216. */
typedef struct {
    oe_str   id;
    oe_str   behavior;
    oe_str   close;
    oe_str   why;
    bool     prefix; /* the id ended in '*'                            */
    unsigned hits;   /* cases it covered; summarised instead of listed */
} expectation;

static expectation want[EXPECT_MAX];
static size_t      want_n;

/* --- reading a file into an arena ------------------------------------------ */

/* Sized from the file rather than from a constant, because two files are read
 * into one arena and a fixed slice each would spend the whole budget on the
 * first one. */
static bool slurp(const char *path, oe_arena *a, oe_str *out)
{
    FILE  *f = fopen(path, "rb");
    char  *p;
    long   end;
    size_t n;

    if (f == NULL) {
        return false;
    }
    if (fseek(f, 0, SEEK_END) != 0 || (end = ftell(f)) < 0
        || fseek(f, 0, SEEK_SET) != 0) {
        (void) fclose(f);
        return false;
    }
    n = (size_t) end;
    p = oe_arena_alloc(a, n + 1);
    if (p == NULL) {
        (void) fclose(f);
        return false;
    }
    n    = fread(p, 1, n, f);
    p[n] = '\0';
    (void) fclose(f);
    *out = oe_str_of(p, n);
    return true;
}

/* --- expected.txt ----------------------------------------------------------
 * Four whitespace-separated columns: case, behavior, behaviorClose, reason.
 * The reason runs to end of line. `#` starts a comment and a blank line is
 * nothing. No quoting, no escapes, no format to get wrong. */

static oe_str next_field(oe_str *rest)
{
    const char *base  = rest->p;
    size_t      start = 0;
    size_t      end;

    while (start < rest->n && oe_is_ascii_space(base[start])) {
        start++;
    }
    end = start;
    while (end < rest->n && !oe_is_ascii_space(base[end])) {
        end++;
    }
    *rest = oe_str_of(base + end, rest->n - end);
    return oe_str_of(base + start, end - start);
}

static void load_expectations(oe_str text)
{
    oe_str rest = text;

    while (rest.n > 0) {
        oe_str line;
        oe_str id;
        size_t at = 0;

        if (!oe_str_chr(rest, '\n', &at)) {
            at = rest.n;
            line = rest;
            rest = oe_str_empty();
        } else {
            line = oe_str_of(rest.p, at);
            rest = oe_str_of(rest.p + at + 1, rest.n - at - 1);
        }
        line = oe_str_trim_ows(line);
        if (line.n == 0 || line.p[0] == '#') {
            continue;
        }
        id = next_field(&line);
        if (id.n == 0 || want_n >= EXPECT_MAX) {
            continue;
        }
        want[want_n].id       = id;
        want[want_n].behavior = next_field(&line);
        want[want_n].close    = next_field(&line);
        want[want_n].why      = oe_str_trim_ows(line);
        want[want_n].prefix   = (id.p[id.n - 1] == '*');
        want[want_n].hits     = 0;
        want_n++;
    }
}

static expectation *expectation_for(oe_str id)
{
    size_t i;

    for (i = 0; i < want_n; i++) {
        oe_str w = want[i].id;

        if (want[i].prefix) {
            if (oe_str_starts_with(id, oe_str_of(w.p, w.n - 1))) {
                return &want[i];
            }
        } else if (oe_str_eq(id, w)) {
            return &want[i];
        }
    }
    return NULL;
}

/* --- ordering --------------------------------------------------------------
 * "9.10" sorts after "9.9" and "2.2" after "2.10" only if the dotted numbers
 * are compared as numbers. Autobahn's own index is a Python dict in string
 * order, so without this the exception list reads 1.1.1, 1.2.1, 10.1, 2.1. */
static int case_cmp(oe_str a, oe_str b)
{
    size_t i = 0;
    size_t j = 0;

    while (i < a.n || j < b.n) {
        long x = 0;
        long y = 0;

        while (i < a.n && oe_is_digit(a.p[i])) {
            x = x * 10 + (a.p[i++] - '0');
        }
        while (j < b.n && oe_is_digit(b.p[j])) {
            y = y * 10 + (b.p[j++] - '0');
        }
        if (x != y) {
            return (x < y) ? -1 : 1;
        }
        if (i < a.n) { i++; } /* the '.' */
        if (j < b.n) { j++; }
    }
    return 0;
}

/* --- the report ------------------------------------------------------------ */

static oe_str field(const oe_json *obj, const char *key)
{
    oe_str s = oe_str_empty();

    (void) oe_json_str(oe_json_get(obj, oe_str_cstr(key)), &s);
    return s;
}

int main(int argc, char **argv)
{
    oe_arena      *a;
    oe_str         doc = oe_str_empty();
    oe_str         exp = oe_str_empty();
    oe_json       *root;
    const oe_json *agent;
    oe_str         agent_name = oe_str_empty();
    oe_err         e          = OE_OK;
    size_t         i;
    size_t         n;
    size_t         order[1024];
    unsigned       n_ok         = 0;
    unsigned       n_expected   = 0;
    unsigned       n_unexpected = 0;
    unsigned       n_stale      = 0;

    if (argc != 3) {
        (void) fprintf(stderr, "usage: report <index.json> <expected.txt>\n");
        return 2;
    }
    a = oe_arena_new(0, REPORT_ARENA_MAX);
    if (a == NULL) {
        return 1;
    }
    if (!slurp(argv[1], a, &doc)) {
        (void) fprintf(stderr, "autobahn: no report at %s\n", argv[1]);
        oe_arena_free(a);
        return 1;
    }
    if (!slurp(argv[2], a, &exp)) {
        (void) fprintf(stderr, "autobahn: no expectations at %s\n", argv[2]);
        oe_arena_free(a);
        return 1;
    }
    load_expectations(exp);

    root = oe_json_parse(a, doc.p, doc.n, &e);
    if (root == NULL || !oe_json_is_obj(root) || oe_json_len(root) == 0) {
        (void) fprintf(stderr, "autobahn: %s is not a report (%s)\n", argv[1],
                       oe_err_name(e));
        oe_arena_free(a);
        return 1;
    }
    /* One agent, because tests/autobahn/fuzzingclient.json names one. */
    (void) oe_json_key_at(root, 0, &agent_name);
    agent = oe_json_at(root, 0);
    n     = oe_json_len(agent);
    if (n > sizeof order / sizeof order[0]) {
        /* Said out loud, because a report that quietly stopped reading at case
         * 1024 would print a summary about the cases it happened to reach and
         * look exactly like a clean run. The suite has 517 today. */
        (void) fprintf(stderr,
                       "autobahn: %lu cases in the report, %lu slots here; "
                       "the rest were NOT compared\n",
                       (unsigned long) n,
                       (unsigned long) (sizeof order / sizeof order[0]));
        n = sizeof order / sizeof order[0];
        n_unexpected++;
    }

    /* Insertion sort over the indices. n is 517 and this runs once. */
    for (i = 0; i < n; i++) {
        oe_str id = oe_str_empty();
        size_t j  = i;

        (void) oe_json_key_at(agent, i, &id);
        order[i] = i;
        while (j > 0) {
            oe_str prev = oe_str_empty();

            (void) oe_json_key_at(agent, order[j - 1], &prev);
            if (case_cmp(prev, id) <= 0) {
                break;
            }
            order[j] = order[j - 1];
            j--;
        }
        order[j] = i;
    }

    (void) printf("autobahn: %lu cases against agent \"%.*s\"\n",
                  (unsigned long) n, (int) agent_name.n, agent_name.p);
    (void) printf("  every case not listed below is OK / OK\n\n");

    for (i = 0; i < n; i++) {
        const oe_json *c   = oe_json_at(agent, order[i]);
        oe_str         id  = oe_str_empty();
        oe_str         beh = field(c, "behavior");
        oe_str         clo = field(c, "behaviorClose");
        expectation   *w;

        (void) oe_json_key_at(agent, order[i], &id);
        if (oe_str_eq(beh, OE_STR("OK")) && oe_str_eq(clo, OE_STR("OK"))) {
            n_ok++;
            w = expectation_for(id);
            if (w != NULL) {
                w->hits++;
                n_unexpected++;
                (void) printf("  MOVED       %-8.*s now OK / OK; expected "
                              "%.*s / %.*s\n",
                              (int) id.n, id.p, (int) w->behavior.n, w->behavior.p,
                              (int) w->close.n, w->close.p);
            }
            continue;
        }
        w = expectation_for(id);
        if (w == NULL) {
            n_unexpected++;
            (void) printf("  UNEXPECTED  %-8.*s %.*s / %.*s\n", (int) id.n, id.p,
                          (int) beh.n, beh.p, (int) clo.n, clo.p);
            continue;
        }
        w->hits++;
        if (!oe_str_eq(beh, w->behavior) || !oe_str_eq(clo, w->close)) {
            n_unexpected++;
            (void) printf("  MOVED       %-8.*s %.*s / %.*s; expected %.*s / %.*s\n",
                          (int) id.n, id.p, (int) beh.n, beh.p, (int) clo.n, clo.p,
                          (int) w->behavior.n, w->behavior.p,
                          (int) w->close.n, w->close.p);
            continue;
        }
        n_expected++;
        /* A prefix expectation covers hundreds of cases with one reason;
         * printing it once per case would bury the four lines that matter
         * under two hundred identical ones. It is summarised below instead. */
        if (!w->prefix) {
            (void) printf("  %-13.*s %-8.*s %.*s\n", (int) w->behavior.n,
                          w->behavior.p, (int) id.n, id.p, (int) w->why.n,
                          w->why.p);
        }
    }

    for (i = 0; i < want_n; i++) {
        if (want[i].prefix && want[i].hits > 0) {
            (void) printf("  %-13.*s %-8.*s %.*s  [%u cases]\n",
                          (int) want[i].behavior.n, want[i].behavior.p,
                          (int) want[i].id.n, want[i].id.p,
                          (int) want[i].why.n, want[i].why.p, want[i].hits);
        }
    }

    /* An expectation nothing matched is the other direction of the same defect:
     * a line describing a case that no longer runs, kept because nobody looked. */
    for (i = 0; i < want_n; i++) {
        if (want[i].hits == 0) {
            n_stale++;
            (void) printf("  STALE         %.*s in expected.txt matched no case\n",
                          (int) want[i].id.n, want[i].id.p);
        }
    }

    (void) printf("\n  ----------------------------------------------------\n");
    (void) printf("  OK / OK                %5u\n", n_ok);
    (void) printf("  expected exceptions    %5u\n", n_expected);
    (void) printf("  UNEXPECTED             %5u\n", n_unexpected);
    (void) printf("  stale expectations     %5u\n", n_stale);
    (void) printf("  ----------------------------------------------------\n");

    oe_arena_free(a);
    return (n_unexpected == 0 && n_stale == 0) ? 0 : 1;
}
