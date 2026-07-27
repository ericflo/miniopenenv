#!/bin/sh
# =============================================================================
# tools/demo.sh — the ten-second proof that HTTP cannot hold an episode.
#
# WHAT THIS IS      One environment, two transports, the same two actions. Over
#                   HTTP the counter reads 2 and then 2 again; over the
#                   WebSocket it reads 2 and then 4. Nothing is misconfigured
#                   and neither answer is a bug: POST /reset and POST /step
#                   construct an environment, run one call and destroy it, so
#                   there is nowhere for a second step to accumulate. WS /ws is
#                   the only transport in OpenEnv on which an episode exists.
#
# WHY IT IS A TARGET AND NOT A PARAGRAPH. This is the sharpest artifact the
# project can produce and README.md prints its transcript, so it has to be
# reproducible by a reader in one command — and it has to FAIL if the claim ever
# stops being true. The last thing this script does is assert its own punchline:
# the two HTTP bodies must be identical and the two WebSocket observations must
# not be. A demo that cannot fail is a screenshot.
#
# WHAT THIS IS NOT  Part of `make check`. It binds a port and shells out to
#                   curl, and `make check` is hermetic on purpose. It skips
#                   cleanly without curl rather than failing a build for a tool
#                   this project does not ship.
#
# POSIX sh only, same as everything else in tools/.
#
# Knobs:  PORT=8990  BIN=build/rel/bin
#
# Exit status: 0 if the demo ran and both assertions held, 1 otherwise.
# =============================================================================

set -u

cd "$(dirname "$0")/.." || exit 1

PORT=${PORT:-8990}
BIN=${BIN:-build/rel/bin}
SERVER=$BIN/counter
PROBE=$BIN/oe_probe

if ! command -v curl >/dev/null 2>&1; then
    printf 'demo: curl is not installed — skipping.\n'
    printf 'demo: the same exchange is in README.md and in docs/PROTOCOL.md.\n'
    exit 0
fi
for f in "$SERVER" "$PROBE"; do
    if [ ! -x "$f" ]; then
        printf 'demo: %s is not built. Run `make` first.\n' "$f" >&2
        exit 1
    fi
done

# A leftover server on this port would answer every request below and the
# transcript would be about somebody else's process. Same reasoning as
# tools/interop.sh, same check.
if curl -fsS -m 1 "http://127.0.0.1:$PORT/health" >/dev/null 2>&1; then
    printf 'demo: something already answers GET /health on port %s.\n' "$PORT" >&2
    printf 'demo: set PORT= to something free, or kill it.\n' >&2
    exit 1
fi

TMPD=$(mktemp -d "${TMPDIR:-/tmp}/oedemo.XXXXXX") || exit 1
PID=''
cleanup() {
    [ -n "$PID" ] && kill "$PID" 2>/dev/null
    [ -n "$PID" ] && wait "$PID" 2>/dev/null
    rm -rf "$TMPD"
}
trap cleanup EXIT HUP INT TERM

"$SERVER" --host 127.0.0.1 --port "$PORT" >"$TMPD/server.log" 2>&1 &
PID=$!

# Poll rather than sleep: a fixed sleep is either flaky or slow, and this
# server is usually listening before the shell gets back to us.
i=0
while [ "$i" -lt 100 ]; do
    curl -fsS -m 1 "http://127.0.0.1:$PORT/health" >/dev/null 2>&1 && break
    kill -0 "$PID" 2>/dev/null || { cat "$TMPD/server.log" >&2; exit 1; }
    i=$((i + 1))
done
if [ "$i" -ge 100 ]; then
    printf 'demo: the server never answered GET /health.\n' >&2
    cat "$TMPD/server.log" >&2
    exit 1
fi

URL=http://127.0.0.1:$PORT
JSON='content-type: application/json'
STEP='{"action":{"amount":2}}'

# --- half one: HTTP ----------------------------------------------------------

printf '=== envs/counter.c over HTTP — POST /step, twice ===================\n\n'

printf '$ curl -s -X POST %s/reset -H '\''%s'\'' -d '\''{}'\''\n' "$URL" "$JSON"
curl -s -X POST "$URL/reset" -H "$JSON" -d '{}' | tee "$TMPD/reset.txt"
printf '\n\n'

n=1
while [ "$n" -le 2 ]; do
    printf '$ curl -s -X POST %s/step -H '\''%s'\'' -d '\''%s'\''\n' "$URL" "$JSON" "$STEP"
    curl -s -X POST "$URL/step" -H "$JSON" -d "$STEP" | tee "$TMPD/step$n.txt"
    printf '\n\n'
    n=$((n + 1))
done

printf 'The counter reads 2 both times. Each call built an environment, ran one\n'
printf 'step and destroyed it — src/server/http_stateless.c is named for it.\n\n'

# --- half two: the WebSocket -------------------------------------------------

printf '=== the same two steps over WS /ws =================================\n\n'

printf '$ %s %s --episode --steps 2 --action '\''{"amount":2}'\''\n' "$PROBE" "$URL"
"$PROBE" "$URL" --episode --steps 2 --action '{"amount":2}' >"$TMPD/ws.txt" 2>&1 \
    || { printf 'demo: oe_probe failed\n' >&2; cat "$TMPD/ws.txt" >&2; exit 1; }
grep -E '^(>>|<<) \{' "$TMPD/ws.txt" >"$TMPD/frames.txt"
sed 's/^/  /' "$TMPD/frames.txt"
printf '\n'
printf '2, then 4. One connection is one session is one environment instance,\n'
printf 'and that is the only place in OpenEnv an episode can exist.\n\n'

# --- the punchline, asserted -------------------------------------------------

FAILED=0

if cmp -s "$TMPD/step1.txt" "$TMPD/step2.txt"; then
    printf 'ok    two POST /step calls returned identical bytes\n'
else
    printf 'FAIL  two POST /step calls returned different bytes\n'
    printf '      HTTP is supposed to be stateless here; something now carries state\n'
    diff "$TMPD/step1.txt" "$TMPD/step2.txt" | sed 's/^/      /'
    FAILED=1
fi

# The WebSocket half must be the opposite: the two observation frames differ.
grep '^<< {"type":"observation"' "$TMPD/frames.txt" >"$TMPD/obs.txt"
first=$(sed -n '2p' "$TMPD/obs.txt")
second=$(sed -n '3p' "$TMPD/obs.txt")
if [ -n "$first" ] && [ -n "$second" ] && [ "$first" != "$second" ]; then
    printf 'ok    two WS step frames returned different bytes\n'
else
    printf 'FAIL  the two WS step frames did not differ\n'
    printf '      an episode is the one thing WS /ws is for\n'
    sed 's/^/      /' "$TMPD/obs.txt"
    FAILED=1
fi

printf '\n'
if [ "$FAILED" -eq 0 ]; then
    printf 'demo: both halves behaved as documented.\n'
    exit 0
fi
printf 'demo: the transcript above no longer matches the claim.\n'
exit 1
