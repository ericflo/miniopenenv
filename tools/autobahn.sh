#!/bin/sh
# =============================================================================
# tools/autobahn.sh — the Autobahn|Testsuite, against src/wire/ws.c.
#
# WHAT THIS IS      517 RFC 6455 conformance cases, run by the reference
#                   implementation of the specification's own test suite, in a
#                   container, against tests/autobahn/echo.c.
# WHAT THIS IS NOT  Part of `make check`. It needs docker and a network to pull
#                   an image with, and a gate that cannot run offline is a gate
#                   contributors learn to skip. The offline half of the same
#                   coverage is tests/t_ws.c, which runs in `make test`.
#
# WHY THE SUBJECT IS AN ECHO SERVER AND NOT `envs/counter`: the banner at the
# top of tests/autobahn/echo.c, in full. Short version — Autobahn tests RFC 6455
# by echoing, and the /ws route answers with observations, so the suite would be
# measuring the protocol layer with an instrument that knows nothing about it.
#
# WHY IT SKIPS RATHER THAN FAILS WITHOUT DOCKER: `pip install autobahntestsuite`
# is a Python 2 package. On this machine, `python3 --version` says 3.14.6 and
# there is no pip at all; the container is the only route that works, and
# claiming a suite ran when it did not is the one thing this repository must
# never do.
#
# POSIX sh only, like everything in tools/.
#
# Knobs:  PORT=9101  IMAGE=crossbario/autobahn-testsuite  CASES='*'
# =============================================================================

set -u

cd "$(dirname "$0")/.." || exit 1

CC=${CC:-cc}
PORT=${PORT:-9101}
IMAGE=${IMAGE:-crossbario/autobahn-testsuite}
CASES=${CASES:-'*'}
OUT=build/autobahn

if ! command -v docker >/dev/null 2>&1; then
    printf 'autobahn: SKIP — docker is not installed.\n'
    printf 'autobahn: the suite is Python 2 and does not pip-install on a\n'
    printf 'autobahn: modern interpreter; the container is the only route.\n'
    printf 'autobahn: the offline half of this coverage is tests/t_ws.c.\n'
    exit 0
fi
if ! docker info >/dev/null 2>&1; then
    printf 'autobahn: SKIP — docker is installed but the daemon is not reachable.\n'
    exit 0
fi

# --- 1. build the two programs -----------------------------------------------
# Ordinary flags, not the sanitizer's: this is the subject of a conformance
# suite, and a subject that is ten times slower changes what the timing-
# sensitive cases measure. The sanitized version of the same code is what
# `make fuzz` exercises.
WARN='-std=c99 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wswitch-enum'
WARN="$WARN -Wvla -Wstrict-prototypes -Wmissing-prototypes -Wold-style-definition"
WARN="$WARN -Wwrite-strings -Wpointer-arith -Wcast-qual -Wformat=2 -Wundef"

mkdir -p "$OUT/reports" || exit 1
# No `make` here: the Makefile target already depends on $(LIB), and a recursive
# make spelled without $(MAKE) is how a -j flag stops propagating.
# The Makefile hands us the archive for the variant it just built. Guessing
# instead — `find build -name libopenenv.a` — picks up build/san/libopenenv.a on
# a tree where `make test` has run and then fails to link, because gcc's
# sanitizer runtime is not in an ordinary link line.
LIB=${LIB:-build/rel/libopenenv.a}
if [ ! -f "$LIB" ]; then
    printf 'autobahn: no %s — run make first\n' "$LIB" >&2
    exit 1
fi
# shellcheck disable=SC2086
$CC $WARN -O2 -g -Iinclude -Isrc tests/autobahn/echo.c "$LIB" -o "$OUT/ws_echo" \
    || exit 1
# shellcheck disable=SC2086
$CC $WARN -O2 -g -Iinclude -Isrc tests/autobahn/report.c "$LIB" -o "$OUT/report" \
    || exit 1

# The committed spec names port 9101 and the whole case set; both are knobs, so
# the runtime copy is derived rather than hand-maintained.
sed -e "s/9101/$PORT/" -e "s/\"\\*\"/\"$CASES\"/" \
    tests/autobahn/fuzzingclient.json > "$OUT/fuzzingclient.json" || exit 1

# --- 2. run ------------------------------------------------------------------
"$OUT/ws_echo" "$PORT" >"$OUT/echo.log" 2>&1 &
ECHO_PID=$!
trap 'kill $ECHO_PID 2>/dev/null; exit 130' HUP INT TERM

# Wait for the listening line rather than sleeping: a fixed sleep is either
# flaky or slow, and this program prints exactly one line when it is ready.
i=0
while [ $i -lt 100 ]; do
    grep -q 'listening' "$OUT/echo.log" 2>/dev/null && break
    i=$((i + 1))
    sleep 0.05 2>/dev/null || sleep 1
done
if ! grep -q 'listening' "$OUT/echo.log" 2>/dev/null; then
    printf 'autobahn: the echo server did not start:\n'
    cat "$OUT/echo.log"
    kill $ECHO_PID 2>/dev/null
    exit 1
fi
printf 'autobahn: %s\n' "$(cat "$OUT/echo.log")"

# --network host so that 127.0.0.1 inside the container is the loopback the
# echo server bound. --user so the reports belong to whoever ran make, not to
# root.
docker run --rm --network host --user "$(id -u):$(id -g)" \
    -v "$(pwd)/$OUT:/config" -v "$(pwd)/$OUT/reports:/reports" \
    "$IMAGE" wstest --mode fuzzingclient --spec /config/fuzzingclient.json \
    > "$OUT/wstest.log" 2>&1
rc=$?

kill $ECHO_PID 2>/dev/null
wait $ECHO_PID 2>/dev/null

if [ $rc -ne 0 ]; then
    printf 'autobahn: wstest exited %d\n' "$rc"
    tail -20 "$OUT/wstest.log"
    exit 1
fi

# --- 3. read the verdict -----------------------------------------------------
printf '\n'
"$OUT/report" "$OUT/reports/index.json" tests/autobahn/expected.txt
rc=$?
printf '\n  the full HTML report is %s/reports/index.html\n' "$OUT"
exit $rc
