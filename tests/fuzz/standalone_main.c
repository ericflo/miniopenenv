/* standalone_main.c — a fuzzer, when there is no fuzzer. Not protocol; see
 * docs/FUZZING.md.
 *
 * WHAT THIS IS. The `main` libFuzzer would have supplied. It replays a corpus
 * through LLVMFuzzerTestOneInput, then mutates that corpus in a loop until a
 * time budget runs out. Two hundred lines, no dependencies, and it works with
 * whatever C99 compiler is on the machine.
 *
 * WHAT THIS IS NOT, AND THE DIFFERENCE MATTERS. It is BLACK-BOX. libFuzzer
 * instruments every branch and keeps an input that reached a new one, so it
 * discovers the shape of the grammar by walking it; this loop cannot see
 * inside the program at all and only ever knows that nothing crashed. It is
 * therefore a strictly weaker engine, and the seed corpus and the per-target
 * dictionary are doing most of the work. That is stated plainly rather than
 * glossed, because "we fuzz" means very different things with and without
 * coverage feedback, and a repository that blurs the two teaches the wrong
 * lesson about its own test depth.
 *
 * gcc is why it exists: gcc has no libFuzzer, and `-fsanitize-coverage=` on gcc
 * offers only `trace-pc`, whose callback identifies an edge by a return
 * address. Using it would put a compiler builtin and a second #ifdef-bearing
 * file into a project whose portability claim is "every #ifdef is in
 * src/wire/net.c". The honest trade is a weaker engine and an unbroken claim.
 *
 * WHAT MAKES A CRASH ACTIONABLE.
 *   - Every run prints its seed. The whole loop is a deterministic function of
 *     (seed, corpus), so `--seed N` reproduces a run exactly.
 *   - The input about to be executed is written to `--dump PATH` first. When
 *     the process dies, that file is the input that killed it — which is what
 *     you then add to tests/fuzz/corpus/<target>/ as a regression case.
 *
 * USAGE
 *   fuzz_<t> [options] [file|dir ...]
 *     --secs N     mutate for N seconds after the replay (default 0: replay only)
 *     --seed N     the PRNG seed (default 1)
 *     --dump PATH  write each candidate here before running it
 *     --max N      cap generated inputs at N bytes (default 65536)
 *     --quiet      one summary line instead of a progress bar
 *
 * A directory argument reads the files directly inside it, not recursively. It
 * uses <dirent.h>, which is POSIX and not C99 — hence the feature-test macro
 * below, in the .c file where CONVENTIONS.md section 10 requires it, so that
 * `make check-portability` still compiles this translation unit with no -D
 * flags of the Makefile's.
 */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE 1
#endif

#include "fuzz.h"

#include <dirent.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* =============================================================================
 * 1. The corpus, in memory
 *
 * A fixed table, because a fuzzer that has to grow a heap to hold its own
 * corpus is a fuzzer whose allocator is under test alongside the target. The
 * bytes come from one arena-free static pool for the same reason: this file is
 * the only thing in the tree that is not allowed to report its own bugs.
 * ========================================================================== */

#define CORPUS_MAX  4096                   /* files                          */
#define POOL_BYTES  (16u * 1024u * 1024u)  /* total corpus bytes we will hold */
#define INPUT_MAX   (1024u * 1024u)        /* ceiling on one generated input  */

static unsigned char pool[POOL_BYTES];
static size_t        pool_used;

typedef struct {
    const unsigned char *p;
    size_t               n;
    const char          *from;
} seed;

static seed   corpus[CORPUS_MAX];
static size_t corpus_n;
static bool   truncated;

/* The names are kept because a replay failure must say which file did it, and
 * a path is short. */
static char   names[CORPUS_MAX][256];

static bool add_seed(const char *path)
{
    FILE  *f = fopen(path, "rb");
    size_t n;
    size_t room;

    if (f == NULL) {
        (void) fprintf(stderr, "fuzz: cannot open %s\n", path);
        return false;
    }
    if (corpus_n >= CORPUS_MAX) {
        /* Said once, and loudly: a replay that silently dropped half the corpus
         * is a green transcript about inputs nobody ran. A flag rather than a
         * count past the end, because corpus_n indexes the array. */
        if (!truncated) {
            truncated = true;
            (void) fprintf(stderr,
                           "fuzz: corpus truncated at %d files; %s and the rest "
                           "were NOT run\n", CORPUS_MAX, path);
        }
        (void) fclose(f);
        return false;
    }
    room = sizeof pool - pool_used;
    n    = fread(pool + pool_used, 1, room, f);
    if (!feof(f)) {
        (void) fprintf(stderr, "fuzz: %s does not fit in the corpus pool\n", path);
        (void) fclose(f);
        return false;
    }
    (void) fclose(f);

    (void) snprintf(names[corpus_n], sizeof names[0], "%s", path);
    corpus[corpus_n].p    = pool + pool_used;
    corpus[corpus_n].n    = n;
    corpus[corpus_n].from = names[corpus_n];
    corpus_n++;
    pool_used += n;
    return true;
}

/* A directory argument means "every file directly inside", which is how both
 * engines are told where a corpus is. Subdirectories are skipped rather than
 * descended: a corpus with a tree in it is a corpus with a story nobody wrote
 * down. */
static bool add_path(const char *path)
{
    DIR           *d = opendir(path);
    struct dirent *ent;
    char           joined[512];

    if (d == NULL) {
        return add_seed(path); /* not a directory: it is a file */
    }
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.') {
            continue;
        }
        if (snprintf(joined, sizeof joined, "%s/%s", path, ent->d_name)
            >= (int) sizeof joined) {
            continue;
        }
        (void) add_seed(joined);
    }
    (void) closedir(d);
    return true;
}

/* =============================================================================
 * 2. The random source
 *
 * xorshift64*, because the C library's own generator is banned in this tree —
 * CONVENTIONS.md §9, and the reason applies here too: its sequence is not
 * specified, so a crash found on one machine could not be replayed on another.
 * Seven lines, deterministic, and the same sequence everywhere.
 * ========================================================================== */

static uint64_t rng_state = 1;
static uint64_t rng_seed;   /* what rng_state started at, for the transcript */

static uint64_t next64(void)
{
    rng_state ^= rng_state >> 12;
    rng_state ^= rng_state << 25;
    rng_state ^= rng_state >> 27;
    return rng_state * 2685821657736338717u;
}

static size_t below(size_t n)
{
    return (n == 0) ? 0 : (size_t) (next64() % (uint64_t) n);
}

/* =============================================================================
 * 3. The mutator
 *
 * Eight operators, one chosen per input by `next64() % 8`. Everything a
 * coverage-free fuzzer can do is in here, and the one that earns its place is
 * case 5, the dictionary splice: a blind byte mutator will not assemble the
 * token `"observation"` before the heat death of the universe, and every target
 * hands us the tokens its grammar is made of. Case 6, the corpus splice, is the
 * second: it is the only operator that can combine two recorded exchanges, and
 * a protocol's interesting states are between messages.
 * ========================================================================== */

/* clang-format off */
static const unsigned char interesting[] = {
    0x00, 0x01, 0x02, 0x07, 0x08, 0x09, 0x0a, 0x0d, 0x1f, 0x20,
    0x22, 0x27, 0x2c, 0x2e, 0x2f, 0x3a, 0x3b, 0x3d, 0x3f, 0x40,
    0x5b, 0x5c, 0x5d, 0x7b, 0x7d, 0x7e, 0x7f, 0x80, 0xbf, 0xc0,
    0xc2, 0xe0, 0xed, 0xf0, 0xf4, 0xf5, 0xfe, 0xff
};
/* clang-format on */

static size_t dict_len;

static void dict_measure(void)
{
    while (oe_fz_dict[dict_len].p != NULL) {
        dict_len++;
    }
}

/* Copy `src` into `buf`, apply one mutation, return the new length. `cap` is
 * the caller's ceiling and is never exceeded. */
static size_t mutate(unsigned char *buf, size_t cap, const unsigned char *src,
                     size_t n)
{
    size_t at;
    size_t run;

    if (n > cap) {
        n = cap;
    }
    if (n > 0) {
        memcpy(buf, src, n);
    }

    switch (next64() % 8u) {
    case 0: /* flip one bit */
        if (n > 0) {
            at = below(n);
            buf[at] = (unsigned char) (buf[at] ^ (1u << (next64() % 8u)));
        }
        break;

    case 1: /* set one byte to an interesting value */
        if (n > 0) {
            buf[below(n)] = interesting[below(sizeof interesting)];
        }
        break;

    case 2: /* set one byte at random */
        if (n > 0) {
            buf[below(n)] = (unsigned char) (next64() & 0xffu);
        }
        break;

    case 3: /* delete a run */
        if (n > 1) {
            at  = below(n);
            run = 1 + below(n - at);
            memmove(buf + at, buf + at + run, n - at - run);
            n -= run;
        }
        break;

    case 4: /* duplicate a run in place */
        if (n > 0 && n < cap) {
            at  = below(n);
            run = 1 + below(n - at);
            if (run > cap - n) {
                run = cap - n;
            }
            memmove(buf + at + run, buf + at, n - at);
            memcpy(buf + at, buf + at + run, run);
            n += run;
        }
        break;

    case 5: /* splice a dictionary token in */
        if (dict_len > 0) {
            oe_str tok = oe_fz_dict[below(dict_len)];
            size_t tn  = tok.n;

            at = below(n + 1);
            if (tn > cap - n) {
                tn = cap - n;
            }
            memmove(buf + at + tn, buf + at, n - at);
            memcpy(buf + at, tok.p, tn);
            n += tn;
        }
        break;

    case 6: /* splice another corpus entry onto the tail */
        if (corpus_n > 0) {
            const seed *other = &corpus[below(corpus_n)];
            size_t      tn    = other->n;

            at = below(n + 1);
            if (tn > cap - at) {
                tn = cap - at;
            }
            if (tn > 0) {
                memcpy(buf + at, other->p, tn);
            }
            n = at + tn;
        }
        break;

    default: /* truncate */
        if (n > 0) {
            n = below(n);
        }
        break;
    }
    return n;
}

/* =============================================================================
 * 4. The loop
 * ========================================================================== */

static const char *dump_path;

/* Written before the input is executed, so that whatever the process does next
 * — abort, segfault, a sanitizer report — the file on disk is the input that
 * caused it. Truncating by reopening rather than by ftruncate keeps this
 * function C99 with no descriptor arithmetic. */
static void dump(const unsigned char *p, size_t n)
{
    FILE *f;

    if (dump_path == NULL) {
        return;
    }
    f = fopen(dump_path, "wb");
    if (f == NULL) {
        return;
    }
    if (n > 0) {
        (void) fwrite(p, 1, n, f);
    }
    (void) fclose(f);
}

static unsigned char candidate[INPUT_MAX];

int main(int argc, char **argv)
{
    long        secs    = 0;
    size_t      cap     = 65536;
    bool        quiet   = false;
    int         i;
    size_t      j;
    unsigned long execs = 0;
    time_t      started = (time_t) 0;

    for (i = 1; i < argc; i++) {
        const char *a = argv[i];

        if (strcmp(a, "--secs") == 0 && i + 1 < argc) {
            secs = strtol(argv[++i], NULL, 10);
        } else if (strcmp(a, "--seed") == 0 && i + 1 < argc) {
            rng_state = strtoull(argv[++i], NULL, 10);
            if (rng_state == 0) {
                rng_state = 1; /* xorshift's one fixed point is zero */
            }
        } else if (strcmp(a, "--dump") == 0 && i + 1 < argc) {
            dump_path = argv[++i];
        } else if (strcmp(a, "--max") == 0 && i + 1 < argc) {
            cap = (size_t) strtoul(argv[++i], NULL, 10);
            if (cap == 0 || cap > INPUT_MAX) {
                cap = INPUT_MAX;
            }
        } else if (strcmp(a, "--quiet") == 0) {
            quiet = true;
        } else if (a[0] == '-') {
            (void) fprintf(stderr, "fuzz_%s: unknown option %s\n", oe_fz_name, a);
            return 2;
        } else {
            (void) add_path(a);
        }
    }
    dict_measure();
    rng_seed = rng_state;

    /* The seed is printed because it is the whole reproduction recipe: this
     * loop is a deterministic function of (seed, corpus), so `--seed N` with
     * the same corpus replays a run exactly. */
    (void) printf("fuzz_%s: %lu seed inputs, %lu dictionary tokens, seed %lu\n",
                  oe_fz_name, (unsigned long) corpus_n, (unsigned long) dict_len,
                  (unsigned long) rng_seed);

    /* Pass one: the corpus, unmutated. This is the part `make fuzz-run` with no
     * SECONDS is, and it is the part that a regression case added after a crash
     * makes permanent. */
    for (j = 0; j < corpus_n; j++) {
        if (!quiet) {
            (void) printf("  replay %s (%lu bytes)\n", corpus[j].from,
                          (unsigned long) corpus[j].n);
            (void) fflush(stdout);
        }
        dump(corpus[j].p, corpus[j].n);
        (void) LLVMFuzzerTestOneInput(corpus[j].p, corpus[j].n);
        execs++;
    }

    /* Pass two: mutation, until the budget is spent. With no corpus there is
     * nothing to mutate, so the loop starts from the empty input, which is a
     * legitimate seed and a surprisingly good one. */
    if (secs > 0) {
        started = time(NULL);
        for (;;) {
            const seed *src = (corpus_n > 0) ? &corpus[below(corpus_n)] : NULL;
            size_t      n;

            n = mutate(candidate, cap, (src != NULL) ? src->p : NULL,
                       (src != NULL) ? src->n : 0);
            dump(candidate, n);
            (void) LLVMFuzzerTestOneInput(candidate, n);
            execs++;

            if ((execs & 0x3ffu) == 0) {
                if (time(NULL) - started >= secs) {
                    break;
                }
                if (!quiet) {
                    (void) printf("\r  %lu execs", execs);
                    (void) fflush(stdout);
                }
            }
        }
        if (!quiet) {
            (void) printf("\r");
        }
    }

    (void) printf("fuzz_%s: %lu execs, no crash (seed %lu)\n", oe_fz_name, execs,
                  (unsigned long) rng_seed);
    return 0;
}
