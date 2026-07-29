#!/bin/sh
# =============================================================================
# tools/fuzz.sh — build and run the six fuzz targets, with whatever is here.
#
# WHAT THIS IS      The whole fuzzing build. It picks an engine, compiles the
#                   library and the targets against it under ASan + UBSan,
#                   derives the seed corpus from the recorded reference
#                   exchanges, and runs.
# WHAT THIS IS NOT  A gate on its own. A fuzzing CAMPAIGN has a time budget, and
#                   a step whose duration is a parameter does not belong in the
#                   gate every contributor runs on every commit. But the corpus
#                   REPLAY is fast and deterministic — `make fuzz-run` with no
#                   SECONDS is exactly that — so `tools/check.sh` DOES call
#                   `fuzz.sh run 0`: the property oracles and every committed
#                   seed run under ASan + UBSan on every `make check`, and only
#                   the mutation stays out.
#
# THE ENGINE, DECIDED BY PROBE AND NOT BY GUESS.
#   clang with libFuzzer   coverage-guided. The real thing.
#   anything else          tests/fuzz/standalone_main.c: corpus replay plus a
#                          black-box mutator. Weaker, and it says so.
#
#   The probe is a compile, not a `command -v clang`: a clang that is installed
#   without its runtime library fails at the link, which is a different and much
#   more confusing failure than not having clang at all.
#
# POSIX sh only, like everything in tools/.
#
# Usage:  sh tools/fuzz.sh build
#         sh tools/fuzz.sh run [SECONDS]
# =============================================================================

set -u

cd "$(dirname "$0")/.." || exit 1

CC=${CC:-cc}
CC_PROG=${CC%% *}
ACTION=${1:-build}
SECS=${2:-0}

OUT=build/fuzz
GEN=$OUT/corpus
SEEDS=tests/fuzz/corpus
TARGETS='json http ws session client tool'

TMPD=$(mktemp -d "${TMPDIR:-/tmp}/oefuzz.XXXXXX") || exit 1
trap 'rm -rf "$TMPD"' EXIT HUP INT TERM

# The Makefile's warning set, verbatim. A fuzz target is code in this tree and
# is held to the same bar; the sanitizer flags are the addition.
WARN='-std=c99 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wswitch-enum'
WARN="$WARN -Wvla -Wstrict-prototypes -Wmissing-prototypes -Wold-style-definition"
WARN="$WARN -Wwrite-strings -Wpointer-arith -Wcast-qual -Wformat=2 -Wundef"
# float-cast-overflow is named because it is in clang's `undefined` group and
# not in gcc's, and it is the check that caught validate.c's out-of-range
# double-to-int64 conversion. See the same note in the Makefile.
SAN='-fsanitize=address,undefined,float-cast-overflow -fno-sanitize-recover=all'
OPT='-O1 -g -fno-omit-frame-pointer'
INC='-Iinclude -Isrc -Itests -Itests/fuzz'

# --- 1. which engine ---------------------------------------------------------

probe_libfuzzer() {
    command -v clang >/dev/null 2>&1 || return 1
    cat > "$TMPD/probe.c" <<'PROBE'
#include <stddef.h>
#include <stdint.h>
int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n);
int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n) { (void) d; (void) n; return 0; }
PROBE
    clang -fsanitize=fuzzer,address -o "$TMPD/probe" "$TMPD/probe.c" \
        >/dev/null 2>&1 || return 1
    return 0
}

if probe_libfuzzer; then
    ENGINE=libFuzzer
    FCC=clang
    ENGINE_FLAGS='-fsanitize=fuzzer'
    # THE LIBRARY NEEDS THE INSTRUMENTATION, NOT JUST THE TARGET, and getting
    # this wrong is silent: everything builds, everything runs, and libFuzzer
    # reports `cov: 52` for a JSON parser because the only edges it can see are
    # the ones in tests/fuzz/fuzz_json.c. `-fsanitize=fuzzer-no-link` is the
    # spelling for "instrument this translation unit but do not give it a main",
    # and without it on the library the whole engine is a random byte generator
    # with extra steps.
    LIB_FLAGS='-fsanitize=fuzzer-no-link'
    ENGINE_SRC=''
else
    ENGINE=standalone
    FCC=$CC
    ENGINE_FLAGS=''
    LIB_FLAGS=''
    ENGINE_SRC='tests/fuzz/standalone_main.c'
fi

# The objects and the archive carry the engine in their name. Without that, a
# tree where `make fuzz` ran under gcc and then under clang reuses the first
# one's objects — which fails at the link, loudly, but for a reason nobody
# would guess from the message.
OBJ=$OUT/obj-$ENGINE
ARCHIVE=$OUT/lib-$ENGINE.a

# --- 2. build ----------------------------------------------------------------

LIB_SRC=$(find src -name '*.c' | sort)

build() {
    mkdir -p "$OBJ" "$OUT" || exit 1

    # The library, compiled with the fuzzing compiler and the fuzzing flags.
    # It cannot be build/san/libopenenv.a: that archive was compiled by $(CC),
    # and clang's sanitizer runtime and gcc's do not link into one program.
    stale=0
    if [ ! -f "$ARCHIVE" ]; then
        stale=1
    else
        for f in $LIB_SRC $(find src include -name '*.h'); do
            [ "$f" -nt "$ARCHIVE" ] && stale=1
        done
    fi
    if [ "$stale" -eq 1 ]; then
        printf 'fuzz: compiling the library with %s (%s)\n' "$FCC" "$ENGINE"
        objs=''
        for f in $LIB_SRC; do
            o=$OBJ/$(printf '%s' "$f" | tr '/' '_' | sed 's/\.c$/.o/')
            # shellcheck disable=SC2086
            $FCC $WARN $OPT $SAN $LIB_FLAGS $INC -c "$f" -o "$o" || exit 1
            objs="$objs $o"
        done
        rm -f "$ARCHIVE"
        # shellcheck disable=SC2086
        ar rcs "$ARCHIVE" $objs || exit 1
    fi

    for t in $TARGETS; do
        printf 'fuzz: linking fuzz_%s\n' "$t"
        # shellcheck disable=SC2086
        $FCC $WARN $OPT $SAN $ENGINE_FLAGS $INC \
             "tests/fuzz/fuzz_$t.c" $ENGINE_SRC "$ARCHIVE" \
             -o "$OUT/fuzz_$t" || exit 1
    done

    # The seed generator is a build step and not a subject, but it links the
    # same archive — so it is built by the same compiler. Building it with $CC
    # while the archive came from clang is a sanitizer-runtime mismatch at the
    # link, and it is the sort of failure that reads like a broken toolchain.
    # shellcheck disable=SC2086
    $FCC $WARN -O2 -g $SAN $INC tests/fuzz/mkseeds.c "$ARCHIVE" \
        -o "$OUT/mkseeds" || exit 1

    for t in $TARGETS; do
        mkdir -p "$GEN/$t" "$SEEDS/$t" || exit 1
    done
    "$OUT/mkseeds" tests/fixtures/reference-corpus.json "$GEN" || exit 1

    # The generated directory is also libFuzzer's WRITABLE corpus, so after a
    # coverage-guided run it holds far more than mkseeds put there. That is the
    # point of a corpus and it is why the two counts are labelled differently:
    # one is derived and reproducible, the other is whatever fuzzing has found
    # so far on this machine.
    #
    # "committed" IS COUNTED FROM THE INDEX AND NOT FROM THE DISK. The two are
    # the same number only when somebody has committed, and for a while they
    # were not: eighty-two seeds sat on the author's disk while this line called
    # them committed, and a cloner got none of them. A tool that asserts its own
    # claim is a tool that can be wrong forever.
    tracked=$(git ls-files "$SEEDS" 2>/dev/null | wc -l | tr -d ' ')
    ondisk=$(find "$SEEDS" -type f | wc -l | tr -d ' ')
    if [ "${tracked:-0}" = "$ondisk" ]; then
        seedword="$ondisk committed"
    else
        seedword="$ondisk on disk, of which ${tracked:-0} committed"
    fi
    printf 'fuzz: engine=%s  targets=%s  corpus=%s in %s + %s\n' \
        "$ENGINE" "$(printf '%s' "$TARGETS" | wc -w | tr -d ' ')" \
        "$(find "$GEN" -type f | wc -l | tr -d ' ')" "$GEN" "$seedword"
}

# --- 3. run ------------------------------------------------------------------

# THE INPUT CEILING IS CHOSEN AGAINST THE CAPS, NOT LEFT TO THE ENGINE.
#
# Both engines have a default and both defaults are below the interesting sizes:
# the standalone generator caps at 65,536 bytes (tests/fuzz/standalone_main.c)
# and libFuzzer at 4,096. Every harness builds its arenas at the REAL budgets —
# fuzz_session.c, fuzz_ws.c, fuzz_http.c and fuzz_client.c all do — so the
# harnesses were right and only the input size was wrong: the smallest document
# that exhausts OE_CONN_MSG_MAX is about 68 KB and OE_WS_MAX_MESSAGE is 512 KB,
# so hundreds of millions of executions had never once reached an
# arena-exhaustion path. A fuzzer whose inputs cannot reach a cap is not fuzzing
# that cap.
#
# 786,432 clears OE_WS_MAX_MESSAGE, OE_HTTP_MAX_BODY and every parse budget with
# room, and stays under standalone_main.c's own 1 MiB INPUT_MAX.
MAXLEN=786432


run() {
    rc=0
    for t in $TARGETS; do
        printf '\n=== fuzz_%s  (%s, %ss) ===\n' "$t" "$ENGINE" "$SECS"
        if [ "$ENGINE" != libFuzzer ]; then
            "$OUT/fuzz_$t" --secs "$SECS" --dump "$OUT/fuzz_$t.last" --quiet \
                --max "$MAXLEN" "$GEN/$t" "$SEEDS/$t" || rc=1
        elif [ "$SECS" -eq 0 ]; then
            # SECONDS=0 IS A REPLAY, AND libFuzzer SPELLS THAT WITH FILES.
            # Handed a DIRECTORY it loads the corpus and then fuzzes forever,
            # and -max_total_time=0 means "no limit" rather than "no time" — so
            # the obvious spelling of this branch is an infinite `make check`.
            # Handed FILES it runs each one once and exits, which is exactly
            # what the deterministic replay is.
            # shellcheck disable=SC2046
            "$OUT/fuzz_$t" $(find "$GEN/$t" "$SEEDS/$t" -type f | sort) || rc=1
        else
            # -artifact_prefix puts a crashing input beside the binary rather
            # than in the working directory of whoever ran make.
            "$OUT/fuzz_$t" -max_total_time="$SECS" -print_final_stats=1 \
                -max_len="$MAXLEN" \
                -artifact_prefix="$OUT/" "$GEN/$t" "$SEEDS/$t" || rc=1
        fi
    done
    if [ "$rc" -ne 0 ]; then
        printf '\nfuzz: A TARGET DIED. The input that did it is in %s.\n' "$OUT"
        printf 'fuzz: that is a bug in the library, not a finding to report:\n'
        printf 'fuzz: fix it, then commit the input under %s/ as a regression.\n' \
            "$SEEDS"
        return 1
    fi
    printf '\nfuzz: %s targets, no crash\n' \
        "$(printf '%s' "$TARGETS" | wc -w | tr -d ' ')"
    return 0
}

case "$ACTION" in
    build) build ;;
    run)   build && run ;;
    *)     printf 'usage: %s {build|run [SECONDS]}\n' "$0" >&2; exit 2 ;;
esac
