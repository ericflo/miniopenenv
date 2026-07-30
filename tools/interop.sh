#!/bin/sh
# =============================================================================
# tools/interop.sh — the half of correctness `make test` deliberately cannot
# reach: a second implementation.
#
# WHAT THIS IS      Fourteen oracles, and the judge in every one of them is
#                   somebody else's code: the reference project's own conformance
#                   validator (1), the genuine upstream Python client driving
#                   four different servers of ours (2a-2e), our client — the
#                   library and the hand-written wire/-only client tour, matched
#                   frame for frame — driving the genuine upstream Python server
#                   (3a-3d), the official
#                   Model Context Protocol SDK refusing both servers the same
#                   way (4), a stdlib-only Python server that bounds how small a
#                   tool surface can be (5), a real trainer's own tool-discovery
#                   predicate deciding whether our schema advertises tools (6),
#                   and a live clock and a second request measuring the connection
#                   lifetime — time-to-EOF and keep-alive — that the corpus forced
#                   `Connection: close` and so never saw (7). Between them they
#                   close both directions of the protocol, both doors of the
#                   architecture, and the connection lifetime the fossil cannot record.
#
# THE NUMBERING, BECAUSE THERE ARE TWO SCHEMES AND THEY DISAGREE.
# `MCP-STORY.md` SS4 numbers eight acceptance oracles for the whole project,
# most of which are C tests. This file numbers the ones that need a second
# implementation, and it has done so since before that document existed. Where
# they overlap the mapping is stated at each section rather than reconciled:
#
#   here            MCP-STORY.md SS4
#   oracle 1   ==   oracle 4    `openenv validate --url` still reports 6/6
#   oracle 2e  ==   oracle 1    the genuine MCPToolClient drives echo_tools
#   oracle 4   ==   oracle 6    a real MCP client fails identically to the
#                               reference
#   oracle 5   ==   oracle 8    the minimality twin
#
# Oracles 2 and 3 predate MCP-STORY.md and have no number there; oracles 6 and 7
# postdate it; its oracles 2, 3, 5 and 7 are hermetic C tests and live in
# `make test`, which is where a check that needs no peer belongs.
# WHAT THIS IS NOT  Part of `make test`. `make test` is hermetic on purpose —
#                   no Python, no network, no clock — so it can run anywhere and
#                   never flake. This target is the opposite by design: it needs
#                   a checked-out reference tree and a working virtualenv, and
#                   it SKIPS cleanly when they are absent rather than failing a
#                   build for a dependency this project does not ship.
# TO MAKE IT RUN    sh interop/setup.sh — one command, about 200 MB of disk and
#                   a minute of network, and it touches nothing outside the
#                   gitignored reference/ directory. Without it this script
#                   prints SKIP, which is honest and is not evidence.
#
# WHY A SECOND IMPLEMENTATION IS THE POINT. tests/t_replay.c replays 91 captured
# exchanges byte for byte, which proves we still agree with what the reference
# said in the past. It cannot prove we agree with what the reference DOES —
# a capture is a fossil, and a fossil cannot be asked a new question. Only a
# live peer can. Oracle 3 especially: nothing else in this tree ever puts our
# client in front of a server we did not write, and a client tested only against
# its own server is a mirror, not a measurement.
#
# POSIX sh only, same as tools/check.sh.
#
# Exit status: 0 if every oracle passes or is cleanly skipped, 1 otherwise.
# =============================================================================

set -u

cd "$(dirname "$0")/.." || exit 1
ROOT=$(pwd)

# Overridable so the skip path below can actually be exercised, and so a
# reference tree checked out somewhere else still works.
REF=${REF:-$ROOT/reference/OpenEnv}
PY=${PY:-$REF/.venv-oe/bin/python}
BIN=${BIN:-$ROOT/build/rel/bin}
# A SECOND reference tree, and the only oracle that reads it. `verifiers` is not
# the OpenEnv repo — it is a trainer that CONSUMES OpenEnv — so it has its own
# checkout and oracle 6 skips cleanly when it is absent, exactly as every oracle
# skips when the OpenEnv venv is absent.
VERIFIERS=${VERIFIERS:-$ROOT/reference/verifiers}

FAILED=0
PIDS=''

# Ports. Overridable because a developer running two copies of this at once
# should not have to edit the script.
PORT_COUNTER=${PORT_COUNTER:-8960}
PORT_REWARDS=${PORT_REWARDS:-8961}
PORT_MINIMAL=${PORT_MINIMAL:-8962}
PORT_TOOLS=${PORT_TOOLS:-8963}
PORT_PYTHON=${PORT_PYTHON:-8901}

TMPD=$(mktemp -d "${TMPDIR:-/tmp}/oeinterop.XXXXXX") || exit 1

# Kill every server we started, whatever happens. A trap and not a tidy exit
# path: the interesting failures here are the ones that leave a socket bound.
cleanup() {
    for p in $PIDS; do kill "$p" 2>/dev/null; done
    for p in $PIDS; do wait "$p" 2>/dev/null; done
    rm -rf "$TMPD"
}
trap cleanup EXIT HUP INT TERM

ok()   { printf 'ok    %s\n' "$1"; }
skip() { printf 'skip  %s  (%s)\n' "$1" "$2"; }
fail() {
    printf 'FAIL  %s\n' "$1"
    printf '      why: %s\n' "$2"
    [ -n "${3:-}" ] && printf '%s\n' "$3" | sed 's/^/      /'
    FAILED=$((FAILED + 1))
}

# =============================================================================
# ARE WE TALKING TO THE PROCESS WE STARTED?
#
# THIS SECTION EXISTS BECAUSE THE ANSWER USED TO BE "NOBODY CHECKED", AND THE
# CONSEQUENCE WAS THAT EVERY ORACLE BELOW COULD PASS WITHOUT TESTING ANYTHING.
# Each server is launched on a hardcoded port. If something is already bound
# there, the launch dies of EADDRINUSE — and `wait_health` proves only that
# SOMETHING answers GET /health on that port, so the whole file then interrogates
# the squatter and exits 0.
#
# Reproduced twice, from a clean tree, with no edits to this script:
#   - squat 8901 with our own build/rel/bin/counter, and oracle 3b prints
#     "same client, both servers — 5 replies identical byte for byte" having
#     just diffed our C server against our C server;
#   - squat 8960 with genuine uvicorn, and oracle 1 prints "reference validator
#     — 6/6" having just validated the reference against the reference, while
#     build/rel/bin/counter had already exited 1 with "cannot bind".
#
# Three assertions close it, and any one of them would have caught both
# imposters. Refuse a busy port before starting anything; prove the process we
# started is still alive after health says yes; and prove it is the IMPLEMENTA-
# TION we meant, which is free — real uvicorn sends `server: uvicorn` and ours
# sends no Server header at all.
# =============================================================================

# A port nothing is listening on. Called before the first server starts.
require_free_port() {                     # require_free_port PORT WHAT
    if curl -fsS -m 1 "http://127.0.0.1:$1/health" >/dev/null 2>&1; then
        fail "port $1 is free for $2" \
             "something already answers GET /health on port $1 — a leftover server from an" \
             "earlier session will silently replace $2 and every oracle below will grade it instead.
Set PORT_COUNTER / PORT_REWARDS / PORT_PYTHON to unused ports, or kill it."
        return 1
    fi
    return 0
}

# Wait for a server to answer GET /health. Polling and not `sleep 2`: uvicorn's
# start-up time is not a constant, and a fixed sleep is either flaky or slow.
#
# It also proves the PID we recorded is still running. A server that died of
# EADDRINUSE cannot be the thing answering, and this is the cheapest place to
# notice.
wait_health() {                           # wait_health PORT NAME PID
    i=0
    while [ "$i" -lt 100 ]; do
        if curl -fsS -m 2 "http://127.0.0.1:$1/health" >/dev/null 2>&1; then
            if ! kill -0 "$3" 2>/dev/null; then
                fail "$2 is the process we started" \
                     "port $1 answers 200 but our pid $3 is gone — we are grading somebody else's server" \
                     "$(tail -5 "$TMPD/$2.log" 2>/dev/null)"
                return 1
            fi
            return 0
        fi
        if ! kill -0 "$3" 2>/dev/null; then
            fail "$2 came up" "our pid $3 exited before answering GET /health on port $1" \
                 "$(tail -5 "$TMPD/$2.log" 2>/dev/null)"
            return 1
        fi
        i=$((i + 1))
        sleep 0.1
    done
    fail "$2 came up" "no 200 from GET /health on port $1 after 10s" \
         "$(tail -5 "$TMPD/$2.log" 2>/dev/null)"
    return 1
}

# The identity assertion, and it is the one that survives a PID being recycled.
# `want` is `uvicorn` for the reference and `none` for ours.
require_server_header() {                 # require_server_header PORT WANT NAME
    # -D - dumps the response head of a GET. Not -I: that sends HEAD, which is a
    # method neither server supports on this route, and asking the identity
    # question with a request the peer refuses is asking a different question.
    h=$(curl -s -m 2 -D - -o /dev/null "http://127.0.0.1:$1/health" 2>/dev/null \
        | grep -i '^server:' | tr -d '\r')
    case "$2:$h" in
        uvicorn:*[Uu][Vv][Ii][Cc][Oo][Rr][Nn]*) return 0;;
        none:) return 0;;
    esac
    fail "$3 on port $1 is the implementation we meant" \
         "the Server header says the peer is not what this oracle is about to grade" \
         "wanted: $2
saw:    ${h:-<no Server header>}"
    return 1
}

printf 'interop.sh — %s\n\n' "$ROOT"

# --- preconditions -----------------------------------------------------------
# Every one of these is a SKIP and not a FAIL. The reference tree is a research
# artifact this project reads; it is not a build dependency, and a clone without
# it must still be able to run every other target.

if [ ! -x "$PY" ]; then
    skip 'every oracle' "no reference venv at $PY"
    printf '\ninterop.sh: skipped. To build the peer these oracles are graded\n'
    printf 'against, one command:  sh interop/setup.sh\n'
    exit 0
fi

# THE VENV IS PINNED, AND A DRIFTED ONE IS A FAILURE RATHER THAN A SKIP.
#
# The corpus is a recording of one set of libraries answering, down to the
# wording of a pydantic diagnostic and the shape of a fastmcp `tools/list` reply.
# Graded against different libraries, a byte diff is upstream's change and not
# our regression — and the suite would report it as ours, which is the worst of
# both. So the versions are checked, and the check names the command that fixes
# it.
#
# THE PIN IS READ FROM THE CORPUS, NOT FROM requirements.txt, AND THAT IS THE
# FIX. This used to check `pydantic` and nothing else, against a number scraped
# out of interop/requirements.txt — so it compared one hand-maintained file
# against a venv while the FOSSIL ITSELF, which is the only document with
# authority here, sat unread two directories away. `captured_with.packages` in
# tests/fixtures/reference-corpus.json is written by interop/recapture.py at
# capture time and by nothing else; it is what the bytes below are actually
# graded against, so it is what the venv is compared to. requirements.txt is
# then compared to the same manifest, which makes IT a checked artifact rather
# than a second opinion.
#
# `fastmcp` is the package that made this necessary. The six MCP rows among the
# fourteen divergences tests/t_replay.c prints are its serialisations — the
# nine-key `mcp.types.Tool.model_dump()`, `x-fastmcp-wrap-result` inside a
# published JSON Schema, `meta.fastmcp` on two doors, and a
# `fastmcp.client.client.CallToolResult` in two `result` values — and
# requirements.txt pinned everything except it, under a header arguing that it
# need not be pinned. The classifier refutes that argument on every run.
CORPUS_JSON="$ROOT/tests/fixtures/reference-corpus.json"
if [ ! -f "$CORPUS_JSON" ]; then
    fail 'the venv is the one the corpus was captured against' \
         'there is no corpus to read the pin out of' \
         "missing: $CORPUS_JSON"
    printf '\ninterop.sh: 1 oracle(s) failed\n'
    exit 1
fi

# One "NAME WANTED HAVE REQTXT" line per package the manifest records. The venv's
# own python does the reading, because it is the interpreter whose site-packages
# the answer is about.
PINS=$("$PY" - "$CORPUS_JSON" "$ROOT/interop/requirements.txt" <<'PY' 2>/dev/null
import importlib.metadata as md
import json
import re
import sys

manifest = json.load(open(sys.argv[1]))["captured_with"]["packages"]
req = {}
for line in open(sys.argv[2]):
    m = re.match(r"^([A-Za-z0-9._-]+)==([^\s#]+)", line)
    if m:
        req[m.group(1).lower()] = m.group(2)
for name in sorted(manifest):
    try:
        have = md.version(name)
    except md.PackageNotFoundError:
        have = "ABSENT"
    print(name, manifest[name], have, req.get(name.lower(), "UNPINNED"))
PY
)
if [ -z "$PINS" ]; then
    fail 'the venv is the one the corpus was captured against' \
         "captured_with.packages could not be read out of the corpus" \
         "tried: $PY - $CORPUS_JSON"
    printf '\ninterop.sh: 1 oracle(s) failed\n'
    exit 1
fi

drift=''
for want_have in $(printf '%s\n' "$PINS" | tr ' ' '/'); do
    name=$(printf '%s' "$want_have" | cut -d/ -f1)
    want=$(printf '%s' "$want_have" | cut -d/ -f2)
    have=$(printf '%s' "$want_have" | cut -d/ -f3)
    inreq=$(printf '%s' "$want_have" | cut -d/ -f4)
    [ "$have" = "$want" ] || drift="$drift  venv has $name $have, the corpus was captured with $want
"
    [ "$inreq" = "$want" ] \
        || drift="$drift  interop/requirements.txt says $name $inreq, the corpus says $want
"
done
if [ -n "$drift" ]; then
    fail 'the venv is the one the corpus was captured against' \
         'every byte below is graded against the libraries the corpus recorded, so a different one reports upstream'\''s change as our regression' \
         "$drift
fix:  $PY -m pip install -r interop/requirements.txt
or:   sh interop/setup.sh"
    printf '\ninterop.sh: 1 oracle(s) failed\n'
    exit 1
fi
printf 'pinned peer: %s\n\n' \
       "$(printf '%s\n' "$PINS" | awk '{printf "%s%s %s", (NR>1 ? ", " : ""), $1, $2}')"

if ! command -v curl >/dev/null 2>&1; then
    skip 'every oracle' 'curl is not installed'
    exit 0
fi
for b in counter rewards echo_tools oe_agent oe_probe 01_minimal 03_client; do
    if [ ! -x "$BIN/$b" ]; then
        fail 'our binaries exist' "$BIN/$b is missing — run make first" ''
        exit 1
    fi
done

# --- our servers -------------------------------------------------------------
# Every port is proved free BEFORE anything is started, so a leftover server
# cannot be mistaken for one of ours.

require_free_port "$PORT_COUNTER" counter || exit 1
require_free_port "$PORT_REWARDS" rewards || exit 1
require_free_port "$PORT_MINIMAL" minimal || exit 1
require_free_port "$PORT_TOOLS"   tools   || exit 1
require_free_port "$PORT_PYTHON"  python  || exit 1

"$BIN/counter" --host 127.0.0.1 --port "$PORT_COUNTER" >"$TMPD/counter.log" 2>&1 &
PID_COUNTER=$!
PIDS="$PIDS $PID_COUNTER"
"$BIN/rewards" --host 127.0.0.1 --port "$PORT_REWARDS" >"$TMPD/rewards.log" 2>&1 &
PID_REWARDS=$!
PIDS="$PIDS $PID_REWARDS"
# tour/01_minimal.c: two endpoints, no protocol library, and the whole of
# milestone 1.
"$BIN/01_minimal" --port "$PORT_MINIMAL" >"$TMPD/minimal.log" 2>&1 &
PID_MINIMAL=$!
PIDS="$PIDS $PID_MINIMAL"
# envs/echo_tools.c: the only environment here that declares a tool table, and
# the only one the agent door has anything to say about.
"$BIN/echo_tools" --host 127.0.0.1 --port "$PORT_TOOLS" >"$TMPD/tools.log" 2>&1 &
PID_TOOLS=$!
PIDS="$PIDS $PID_TOOLS"
wait_health "$PORT_COUNTER" counter "$PID_COUNTER" || exit 1
wait_health "$PORT_REWARDS" rewards "$PID_REWARDS" || exit 1
wait_health "$PORT_MINIMAL" minimal "$PID_MINIMAL" || exit 1
wait_health "$PORT_TOOLS"   tools   "$PID_TOOLS"   || exit 1
require_server_header "$PORT_COUNTER" none 'envs/counter.c' || exit 1
require_server_header "$PORT_REWARDS" none 'envs/rewards.c' || exit 1
require_server_header "$PORT_TOOLS"   none 'envs/echo_tools.c' || exit 1

# =============================================================================
# ORACLE 1 — the reference project's own conformance validator.
# (MCP-STORY.md §4 oracle 4.)
#
# `openenv.cli validate` is upstream's answer to "is this thing an OpenEnv
# environment?". It is the only judge in this file we did not write a single
# line of, and it grades six required criteria.
#
# AND IT IS NOT AN ARGUMENT FOR TOOL SUPPORT, which has to be said because the
# opposite was once assumed here. `_validation.py:340-378` posts `{}` to /mcp
# and checks only `status_code == 200 and mcp_json["jsonrpc"] == "2.0"` — the
# `-32600` body an environment with no tool surface answers already satisfies
# it, and did before any of this landed. The oracle exists to prove the tool
# vocabulary did not BREAK it.
# =============================================================================

out=$(cd "$REF" && PYTHONPATH=src "$PY" -m openenv.cli validate \
      --url "http://127.0.0.1:$PORT_COUNTER" 2>&1)
printf '%s\n' "$out" >"$TMPD/validate.json"

# Parse without jq: it is not installed everywhere and this is two fields.
req_pass=$(printf '%s\n' "$out" | sed -n 's/.*"required_passed_count": *\([0-9]*\).*/\1/p')
req_total=$(printf '%s\n' "$out" | sed -n 's/.*"required_total_count": *\([0-9]*\).*/\1/p')

if [ "${req_pass:-x}" = "${req_total:-y}" ] && [ -n "${req_pass:-}" ] && [ "$req_pass" -gt 0 ]; then
    ok "oracle 1: reference validator — $req_pass/$req_total required criteria"
else
    fail 'oracle 1: reference validator' \
         "required_passed_count=${req_pass:-?} of ${req_total:-?}" "$out"
fi

# =============================================================================
# ORACLE 2 — the genuine upstream Python EnvClient driving OUR server.
#
# Not a client we wrote to match our server: `openenv.core.env_client.EnvClient`
# out of the reference tree, with its own WebSocket library, its own pydantic
# models and its own opinions about the envelope.
# =============================================================================

if out=$(cd "$REF" && PYTHONPATH=src "$PY" "$ROOT/interop/interop_client.py" \
         "http://127.0.0.1:$PORT_COUNTER" 2>&1) \
   && printf '%s\n' "$out" | grep -q '^INTEROP OK$'; then
    ok 'oracle 2a: upstream EnvClient drove envs/counter.c to done'
else
    fail 'oracle 2a: upstream EnvClient -> envs/counter.c' 'no INTEROP OK' "$out"
fi

# The rewards half. This is the one that would catch a reward encoder that
# collapsed true, 1 and 1.0 — the script pins the Python TYPE of every reward,
# because `True == 1 == 1.0` and a value-only assertion proves nothing here.
if out=$(cd "$REF" && PYTHONPATH=src "$PY" "$ROOT/interop/interop_rewards.py" \
         "http://127.0.0.1:$PORT_REWARDS" 2>&1) \
   && printf '%s\n' "$out" | grep -q '^INTEROP REWARDS OK$'; then
    ok 'oracle 2b: upstream EnvClient read bool/int/float rewards back as themselves'
else
    fail 'oracle 2b: upstream EnvClient -> envs/rewards.c' 'no INTEROP REWARDS OK' "$out"
fi

# 2c: WHERE OUR FRAME CAP ACTUALLY BITES, measured against the real client
# rather than argued from a capture.
#
# src/wire/limits.h caps one inbound frame at a server at 256 KiB, against the
# reference's 16 MiB, and the genuine upstream EnvClient does not fragment — so
# a large enough action loses the message AND the connection. That is a real
# cost of a real decision, and pinning it here means the day somebody raises
# OE_WS_MAX_FRAME the suite says what changed instead of going quiet.
#
# The assertion is deliberately about the SHAPE of the result and not about an
# exact byte count: 100 KB must work and 300 KB must not.
if out=$(cd "$REF" && PYTHONPATH=src "$PY" "$ROOT/interop/interop_bigframe.py" \
         "http://127.0.0.1:$PORT_COUNTER" 100 300 2>&1); then
    small=$(printf '%s\n' "$out" | grep '^100KB ' | awk '{print $2}')
    large=$(printf '%s\n' "$out" | grep '^300KB ' | awk '{print $2}')
    if [ "${small:-x}" = ok ] && [ "${large:-x}" = closed ]; then
        ok 'oracle 2c: our frame cap costs the real client a 300 KB action, exactly as limits.h says'
    else
        fail 'oracle 2c: the frame cap is not where wire/limits.h says it is' \
             "expected 100KB ok and 300KB closed; got 100KB=${small:-?} 300KB=${large:-?}" "$out"
    fi
else
    fail 'oracle 2c: frame-cap measurement' 'the measuring script itself failed' "$out"
fi

# =============================================================================
# ORACLE 2d — THE MILESTONE-1 CLAIM, GUARDED.
#
# `tour/01_minimal.c` is sixty-four statements of C that link no protocol
# library: two endpoints, string literals, and a hand-written frame reader. The
# sharpest pedagogical claim in this repository is that the genuine upstream
# EnvClient drives it to `done` — the first commit in the git log is titled
# exactly that — and until this oracle existed, nothing checked it. Every other
# oracle drives envs/counter.c, which is the full four-thousand-line library, so
# a regression in the hand-written literal path would have survived all of them.
#
# It is the same script as 2a, pointed at a different port. That is the point:
# the client cannot tell which of the two it is talking to.
# =============================================================================

if out=$(cd "$REF" && PYTHONPATH=src "$PY" "$ROOT/interop/interop_client.py" \
         "http://127.0.0.1:$PORT_MINIMAL" 2>&1) \
   && printf '%s\n' "$out" | grep -q '^INTEROP OK$'; then
    ok 'oracle 2d: upstream EnvClient drove tour/01_minimal.c to done — the two-endpoint claim'
else
    fail 'oracle 2d: upstream EnvClient -> tour/01_minimal.c' 'no INTEROP OK' "$out"
fi

# =============================================================================
# ORACLE 2e — THE AGENT HALF OF THE DUAL API BOUNDARY.
# (MCP-STORY.md §4 oracle 1 — the one that would embarrass us most if it
# failed, because the judge is a peer we did not write.)
#
# A different upstream client from the one 2a-2d use: `openenv.core.mcp_client.
# MCPToolClient`, the reference's only consumer of a tool table, unmodified and
# in its shipped default mode, against `envs/echo_tools.c`. It reads the table
# into a pydantic model with `extra="forbid"` and exactly three fields, so a
# fourth key on the wire fails before any assertion of ours runs.
#
# Its default door is the TRAINER's WebSocket and not `POST /mcp`
# (`mcp_client.py:157`), which is the finding in MCP-STORY.md §1.2 and is why
# this grades the step door. The agent door's bytes are graded by t_replay.c
# against captured reference traffic instead — there is no shipped client that
# drives it, and inventing one to grade ourselves with would be a mirror.
# =============================================================================

if out=$(cd "$REF" && PYTHONPATH=src "$PY" "$ROOT/interop/interop_tools.py" \
         "http://127.0.0.1:$PORT_TOOLS" 2>&1) \
   && printf '%s\n' "$out" | grep -q '^INTEROP TOOLS OK$'; then
    ok 'oracle 2e: the genuine MCPToolClient listed and called two tools on envs/echo_tools.c'
else
    fail 'oracle 2e: upstream MCPToolClient -> envs/echo_tools.c' \
         'no INTEROP TOOLS OK' "$out"
fi

# =============================================================================
# ORACLE 3 — OUR client driving the genuine upstream Python server.
#
# The reverse direction, and the only test in this project that puts our client
# in front of a server we did not write. Everything else about the client is
# self-consistency; this is the measurement.
# =============================================================================

# THE REFERENCE SERVER, WITH A WS-FRAME TAP AROUND IT. This is the genuine
# reference app (interop/probe_env.py) wrapped in one ASGI middleware that logs
# every client TEXT frame it receives — unmasked, because uvicorn's `websockets`
# has already stripped the mask — to $WSLOG, one JSON document per line. HTTP and
# everything non-WebSocket pass through untouched, so oracles 3a, 3b, 3c, 4 and 7 see
# exactly the server they saw before; the tap exists only so oracle 3d can
# capture what a CLIENT sends, which is the one thing no capture of a server can
# record. It is a heredoc rather than a committed .py file on purpose: the
# cleanroom audit counts the Python in this tree, and a tap is a test fixture,
# not a second implementation of anything.
WSLOG="$TMPD/wsframes.log"
: > "$WSLOG"
(cd "$REF" && PYTHONPATH=src:"$ROOT/interop" exec "$PY" - "$PORT_PYTHON" "$WSLOG" <<'PY'
import sys, uvicorn, probe_env
port, log = int(sys.argv[1]), sys.argv[2]

class Tap:
    def __init__(self, app):
        self.app = app

    async def __call__(self, scope, receive, send):
        if scope["type"] != "websocket":
            return await self.app(scope, receive, send)
        f = open(log, "a")

        async def recv():
            ev = await receive()
            if ev["type"] == "websocket.receive" and ev.get("text") is not None:
                f.write(ev["text"] + "\n")
                f.flush()
            return ev

        try:
            return await self.app(scope, recv, send)
        finally:
            f.close()

uvicorn.run(Tap(probe_env.app), host="127.0.0.1", port=port, log_level="warning")
PY
) >"$TMPD/python.log" 2>&1 &
PID_PYTHON=$!
PIDS="$PIDS $PID_PYTHON"

if wait_health "$PORT_PYTHON" python "$PID_PYTHON" \
   && require_server_header "$PORT_PYTHON" uvicorn 'the reference server'; then
    # 3a: the schema-driven agent, which contains no field name for any
    # environment — it reads GET /schema and invents actions from it.
    if out=$("$BIN/oe_agent" "http://127.0.0.1:$PORT_PYTHON" \
             --episodes 2 --max-steps 20 2>&1) \
       && printf '%s\n' "$out" | grep -q 'done=true'; then
        ok 'oracle 3a: examples/oe_agent drove the real Python server to done'
    else
        fail 'oracle 3a: our client -> real Python server' 'no episode reached done' "$out"
    fi

    # 3b: the strongest form of the claim. Run the SAME client, with the same
    # action, against the real Python server and against ours, and compare every
    # JSON payload of the episode. Identical output means the two servers are
    # indistinguishable to a client that reads bytes — which is the only
    # definition of protocol compatibility that means anything.
    for pair in "python:$PORT_PYTHON" "c:$PORT_COUNTER"; do
        "$BIN/oe_probe" "http://127.0.0.1:${pair##*:}" --episode --steps 4 \
            --action '{"amount":1,"note":"hello"}' 2>&1 \
            | grep -E '^(>>|<<) \{' >"$TMPD/wire-${pair%%:*}.txt"
    done
    if d=$(diff "$TMPD/wire-python.txt" "$TMPD/wire-c.txt" 2>&1); then
        n=$(grep -c '^<<' "$TMPD/wire-python.txt")
        ok "oracle 3b: same client, both servers — $n replies identical byte for byte"
    else
        fail 'oracle 3b: our server and the Python server differ on the wire' \
             'the same client saw different payloads' "$d"
    fi

    # =========================================================================
    # ORACLE 3c — THE COUNTED CLIENT ARTIFACT DRIVES THE GENUINE REFERENCE.
    #
    # tour/03_client.c is the client half of the protocol hand-written with
    # src/wire/ and nothing from src/proto/ or src/client/ — the counted twin of
    # tour/01_minimal.c, standing behind docs/PROTOCOL.md's twenty 8.B client
    # MUSTs the way 01_minimal stands behind the 8.A server ones. This is the
    # client-side mirror of oracle 2d: the hand-written literal path, driven
    # against a server we did not write, reaching `done`. Every other client
    # test in the tree is self-consistency; this is the measurement.
    # =========================================================================
    if out=$("$BIN/03_client" "http://127.0.0.1:$PORT_PYTHON" 2>&1) \
       && printf '%s\n' "$out" | grep -q '^  done after'; then
        ok 'oracle 3c: tour/03_client.c drove the real Python server to done — the hand-written client'
    else
        fail 'oracle 3c: tour/03_client.c -> real Python server' 'no episode reached done' "$out"
    fi

    # =========================================================================
    # ORACLE 3d — SAME EPISODE, IDENTICAL CLIENT FRAMES.
    #
    # The client-side twin of 3b. examples/oe_agent drives an episode through the
    # LIBRARY client (src/client + src/proto/client_codec.c); tour/03_client
    # drives the SAME episode hand-written on src/wire/. Both are captured at the
    # WS-frame tap around the reference server, and every JSON frame they SEND is
    # compared. oe_agent chooses its action from GET /schema with a seeded
    # generator — so the action is read back out of its OWN captured frame and
    # handed to the hand-written client, which then puts byte-for-byte the same
    # bytes on the wire. Masking makes the raw frames differ every run, so the
    # comparison is on the unmasked payloads the tap records: the only comparison
    # that means anything, and the exact client-side diff no fossil can hold.
    #
    # Seed 1's episode is a single step (the counter is done at total three and
    # the synthesised amount clears it at once), which is what lets one --action
    # replay it; if that ever stops being true the diff fails loudly rather than
    # comparing a one-step client against a many-step agent.
    # =========================================================================
    : > "$WSLOG"
    "$BIN/oe_agent" "http://127.0.0.1:$PORT_PYTHON" --episodes 1 --max-steps 20 --seed 1 \
        >"$TMPD/agent3d.log" 2>&1
    cp "$WSLOG" "$TMPD/frames-agent.txt"
    a3d_step=$(grep -c '"type":"step"' "$TMPD/frames-agent.txt" 2>/dev/null || printf 0)
    a3d_action=$("$PY" - "$TMPD/frames-agent.txt" <<'PY'
import json, sys
for line in open(sys.argv[1]):
    try:
        m = json.loads(line)
    except ValueError:
        continue
    if m.get("type") == "step":
        print(json.dumps(m["data"], separators=(",", ":")))
        break
PY
)
    : > "$WSLOG"
    "$BIN/03_client" "http://127.0.0.1:$PORT_PYTHON" --action "$a3d_action" \
        >"$TMPD/client3d.log" 2>&1
    cp "$WSLOG" "$TMPD/frames-client.txt"
    if [ "$a3d_step" != 1 ] || [ ! -s "$TMPD/frames-agent.txt" ]; then
        fail 'oracle 3d: the two clients sent identical frames' \
             "oe_agent's seed-1 episode captured $a3d_step step frame(s), not the single one this replays" \
             "$(cat "$TMPD/frames-agent.txt" 2>/dev/null)"
    elif d=$(diff "$TMPD/frames-agent.txt" "$TMPD/frames-client.txt" 2>&1); then
        n=$(grep -c . "$TMPD/frames-agent.txt")
        ok "oracle 3d: examples/oe_agent (library) and tour/03_client (wire) sent $n identical client frames byte for byte"
    else
        fail 'oracle 3d: the library client and the hand-written client differ on the wire' \
             'the same episode produced different client frames' \
             "action replayed: ${a3d_action:-<none captured>}
$d"
    fi

    # =========================================================================
    # ORACLE 4 — A REAL MCP CLIENT FAILS, ON PURPOSE, IDENTICALLY TO THE
    # REFERENCE.  (MCP-STORY.md §4 oracle 6.)
    #
    # Every other oracle in this file is a peer succeeding. This one is a peer
    # FAILING, at both servers, with the same sentence — which is the only form
    # of evidence that can distinguish "we did not implement spec-MCP" from "we
    # implemented it badly". `initialize` is the single measured blocker, and it
    # blocks the reference exactly as hard as it blocks us.
    #
    # It lives inside this block because it needs BOTH servers up, and the
    # reference one is started above for oracle 3.
    # =========================================================================
    if ! "$PY" -c 'import mcp' >/dev/null 2>&1; then
        skip 'oracle 4: the official mcp SDK refuses both servers alike' \
             "no `mcp` in $PY — pip install -r interop/requirements.txt"
    elif out=$(cd "$REF" && PYTHONPATH=src "$PY" \
               "$ROOT/interop/interop_specmcp.py" \
               "reference=http://127.0.0.1:$PORT_PYTHON" \
               "ours=http://127.0.0.1:$PORT_COUNTER" \
               "ours+tools=http://127.0.0.1:$PORT_TOOLS" 2>&1) \
         && printf '%s\n' "$out" | grep -q '^SPEC-MCP IDENTICAL'; then
        ok "oracle 4: $(printf '%s\n' "$out" | sed -n 's/^SPEC-MCP IDENTICAL: //p' \
            | sed 's/^/the official mcp SDK dies the same way on all three servers — /')"
    else
        fail 'oracle 4: the official mcp SDK refuses both servers alike' \
             'the two implementations do not decline a real MCP client the same way' \
             "$out"
    fi
fi

# =============================================================================
# ORACLE 5 — THE MINIMALITY TWIN.  (MCP-STORY.md §4 oracle 8.)
#
# `interop/mcp_minimal_server.py` is a stdlib-only Python server — socket,
# hashlib, base64, struct, json, and nothing else — that the genuine
# `MCPToolClient` completes against on BOTH doors with identical tool tables. It
# imports no openenv, no fastapi, no fastmcp, no uvicorn and no websockets, so
# what it measures is the SURFACE rather than any implementation of it.
#
# WHY THAT IS AN ORACLE AND NOT A CURIOSITY. This project's central claim is
# that the tool half of OpenEnv is small. A C implementation cannot demonstrate
# that on its own — a reader has no way to tell a small protocol from a large
# one implemented tersely. A second, independent, dependency-free
# implementation that the same client completes against is the demonstration,
# and it is the same argument `tour/01_minimal.c` makes one layer down.
#
# It binds its own port (8981) rather than taking one from this script, because
# it is a fixture a reader runs by hand and a fixture with a command line is a
# fixture with a manual.
# =============================================================================

if out=$(cd "$REF" && PYTHONPATH=src "$PY" \
         "$ROOT/interop/mcp_minimal_server.py" 2>&1) \
   && printf '%s\n' "$out" | grep -q '^RESULT: IDENTICAL TOOL TABLE VIA BOTH DOORS$'; then
    # CODE LINES, which means: past the module docstring, and not blank or a
    # comment. Counted here rather than hardcoded for the same reason
    # tools/check.sh rule 19c counts envs/*.c rather than trusting a README —
    # a size claim beside the command that refutes it is the worst kind of
    # stale. Roughly half of those lines are the two doors' framing (RFC 6455
    # and HTTP/1.1); the tool surface itself is under forty.
    n=$(sed '1,/^"""$/d' "$ROOT/interop/mcp_minimal_server.py" \
        | grep -cvE '^[[:space:]]*(#|$)')
    ok "oracle 5: $n lines of stdlib Python satisfy the genuine MCPToolClient on both doors"
else
    fail 'oracle 5: the minimality twin' \
         'no RESULT: IDENTICAL TOOL TABLE VIA BOTH DOORS' "$out"
fi

# =============================================================================
# ORACLE 6 — A REAL TRAINER'S TOOL-DISCOVERY PREDICATE, ON OUR /schema.
#
# Every oracle above asks whether a peer can DRIVE our server. This one asks a
# narrower question no byte-diff can: does the code a real trainer SHIPS decide
# that our tool environment has tools? `verifiers`' OpenEnv taskset reads exactly
# one field of GET /schema — `action.title` — and only if it is one of three
# names does it go looking for tools (v1/tasksets/openenv/taskset.py). Our old
# generated title, `EchoAction`, was in no such set, so against us that branch
# silently never fired and a tool environment was driven as a toolless one; item
# 7 publishes the captured `CallToolAction`, which is in the set. The judge is
# upstream's own literal, extracted from the taskset source at run time — see
# interop/interop_verifiers_schema.py — and the server it grades is the same
# echo_tools already up on $PORT_TOOLS.
#
# It reads the `verifiers` tree, not the OpenEnv one, so it SKIPS on its own when
# that checkout is absent even though the venv is present.
# =============================================================================

TASKSET="$VERIFIERS/verifiers/v1/tasksets/openenv/taskset.py"
if [ ! -f "$TASKSET" ]; then
    skip 'oracle 6: verifiers decides envs/echo_tools.c has tools' \
         "no verifiers taskset at $TASKSET"
elif out=$("$PY" "$ROOT/interop/interop_verifiers_schema.py" \
           "http://127.0.0.1:$PORT_TOOLS" "$TASKSET" 2>&1) \
     && printf '%s\n' "$out" | grep -q '^INTEROP VERIFIERS OK$'; then
    ok "oracle 6: verifiers's taskset predicate decides envs/echo_tools.c HAS tools"
else
    fail 'oracle 6: verifiers decides envs/echo_tools.c has tools' \
         'no INTEROP VERIFIERS OK' "$out"
fi

# =============================================================================
# ORACLE 7 — TIME-TO-EOF AND CONNECTION REUSE: THE LIFETIME THE CORPUS CANNOT SEE.
#
# tests/t_replay.c replays the captured corpus byte for byte, and every HTTP
# exchange in it forced `Connection: close` (interop/recapture.py:121). A fossil
# that always said "close" records neither how LONG a socket lived after its last
# byte nor whether it could have carried a SECOND request, so this whole class of
# behaviour is invisible to the byte diff BY CONSTRUCTION. GAP-23 in
# src/wire/http.h names the blind spot; this is the live measurement of it,
# against both servers, of the two things a capture throws away: a clock and a
# second request on one socket.
#
#   time-to-EOF   A read-to-EOF client learns a response is complete only at the
#                 FIN. Before the half-close (src/server/conn.c) ours arrived a
#                 full OE_CONN_LINGER_MS late — ~1001 ms for an answer computed in
#                 a fraction of a millisecond; measured here it is sub-millisecond
#                 at both servers, because the FIN now leaves the instant the
#                 answer is flushed. Asserted well under half the 1 s linger.
#   reuse         A second request on the SAME socket. Here it gets a clean EOF
#                 (or an RST): one exchange per connection, the smuggling posture
#                 GAP-23 describes. At the reference it gets a second answer —
#                 uvicorn honours HTTP/1.1 keep-alive. That divergence is REAL and
#                 it is exactly what the corpus cannot grade, because its capture
#                 client never asked for reuse. This oracle asserts it rather than
#                 hiding it: ours closes, the reference reuses, the fossil sees
#                 neither.
#
# It probes the reference started for oracle 3; if that server never came up the
# reference half is noted unmeasured and our own half still stands on its own.
# =============================================================================

# lifetime_probe HOST PORT -> "EOF_MS=<float> REUSE=<yes|no|reset|partial>"
lifetime_probe() {
    "$PY" - "$1" "$2" <<'PY' 2>/dev/null
import socket, sys, time
host, port = sys.argv[1], int(sys.argv[2])
def one_response(s):
    buf = b""
    while b"\r\n\r\n" not in buf:
        c = s.recv(65536)
        if not c:
            return None, buf
        buf += c
    head, rest = buf.split(b"\r\n\r\n", 1)
    clen = 0
    for line in head.split(b"\r\n")[1:]:
        if line.lower().startswith(b"content-length:"):
            clen = int(line.split(b":", 1)[1].strip())
    while len(rest) < clen:
        c = s.recv(65536)
        if not c:
            break
        rest += c
    return head, buf
# (1) time-to-EOF, framed by end-of-stream the way `Connection: close` invites
s = socket.create_connection((host, port), timeout=5)
t0 = time.monotonic()
s.sendall(("GET /health HTTP/1.1\r\nHost: %s:%d\r\nConnection: close\r\n\r\n"
           % (host, port)).encode())
while s.recv(65536):
    pass
eof_ms = (time.monotonic() - t0) * 1000.0
s.close()
# (2) reuse: one request WITHOUT close, then a second on the same socket
reuse = "no"
req = ("GET /health HTTP/1.1\r\nHost: %s:%d\r\n\r\n" % (host, port)).encode()
s = socket.create_connection((host, port), timeout=5)
s.sendall(req)
one_response(s)
try:
    s.sendall(req)
    h2, raw2 = one_response(s)
    if h2 and h2.startswith(b"HTTP/"):
        reuse = "yes"
    elif not raw2:
        reuse = "no"
    else:
        reuse = "partial"
except (BrokenPipeError, ConnectionResetError):
    reuse = "reset"
s.close()
print("EOF_MS=%.3f REUSE=%s" % (eof_ms, reuse))
PY
}

# Under half the 1 s linger (OE_CONN_LINGER_MS in src/wire/limits.h): fast enough
# to prove the answer did NOT wait for the linger. Before the half-close it was
# ~1001 ms. The `> 0` guard makes an empty or non-numeric probe result fail.
lifetime_fast() { awk -v v="$1" 'BEGIN { exit !(v + 0 > 0 && v + 0 < 500) }'; }

our=$(lifetime_probe 127.0.0.1 "$PORT_COUNTER")
our_eof=$(printf '%s' "$our" | sed -n 's/.*EOF_MS=\([0-9.]*\).*/\1/p')
our_reuse=$(printf '%s' "$our" | sed -n 's/.*REUSE=\([a-z]*\).*/\1/p')

# our server never reuses: a clean EOF (`no`) or an RST on the second write
# (`reset`) both mean one exchange per connection; only `yes` would be a regression.
our_ok=0
case "$our_reuse" in
    no | reset) lifetime_fast "${our_eof:-9999}" && our_ok=1 ;;
esac

ref_half=''
if kill -0 "$PID_PYTHON" 2>/dev/null \
   && curl -fsS -m2 "http://127.0.0.1:$PORT_PYTHON/health" >/dev/null 2>&1; then
    ref=$(lifetime_probe 127.0.0.1 "$PORT_PYTHON")
    ref_eof=$(printf '%s' "$ref" | sed -n 's/.*EOF_MS=\([0-9.]*\).*/\1/p')
    ref_reuse=$(printf '%s' "$ref" | sed -n 's/.*REUSE=\([a-z]*\).*/\1/p')
    ref_ok=0
    [ "$ref_reuse" = yes ] && lifetime_fast "${ref_eof:-9999}" && ref_ok=1
else
    ref_half='skip'
fi

if [ "$our_ok" -ne 1 ]; then
    fail 'oracle 7: our connection lifetime' \
         "expected sub-linger time-to-EOF and one exchange per connection here; got EOF_MS=${our_eof:-?} REUSE=${our_reuse:-?}" \
         "$our"
elif [ "$ref_half" = skip ]; then
    ok "oracle 7: time-to-EOF ${our_eof} ms here (was ~1001 ms before the half-close), one exchange per connection; reference half unmeasured — its server never came up"
elif [ "$ref_ok" -ne 1 ]; then
    fail 'oracle 7: the reference connection lifetime' \
         "expected sub-linger time-to-EOF and keep-alive reuse at the reference; got EOF_MS=${ref_eof:-?} REUSE=${ref_reuse:-?}" \
         "$ref"
else
    ok "oracle 7: time-to-EOF ${our_eof} ms here / ${ref_eof} ms at the reference (both sub-linger; ours was ~1001 ms before the half-close) — one socket carries one exchange here, a second at the reference (keep-alive): the lifetime divergence the corpus never captured"
fi

# =============================================================================
# ORACLE 8 — THE UPSTREAM CLIENT DOES NOT JUST TALK TO US, IT LEARNS FROM US.
#
# Every oracle above asks a question about BYTES: can the peer parse what we
# said, does it read a reward back as the type we sent, do two clients frame a
# call identically. None of them asks the question a person actually has when
# they find an environment server, which is whether anything can be TRAINED
# against it. That question has a different kind of answer — not a diff, but a
# curve — and this is the oracle that produces one.
#
# `interop/train_bandit.py` runs epsilon-greedy inside the genuine
# `openenv.core.env_client.EnvClient`, over a real WebSocket, against
# `arcade/bandit.c`. Forty visits of a hundred pulls, a fresh table each visit,
# the ladder 0.05 ... 0.95 hidden behind a different shuffle every time. It
# asserts three things about what came back: the last ten pulls of a visit pay
# better than the first ten, the rise is at least 0.10, and the arm it kept
# returning to pays at least 0.75 — which on that ladder means it found one of
# the top two rungs rather than settling for the middle.
#
# ARCADE/ IS NOT A DEPENDENCY OF THIS SUITE AND THIS ORACLE PROVES IT BY
# SKIPPING. arcade/CHARTER.md's first promise is that deleting the directory
# leaves every proof in the repository standing, so a missing `bandit` binary
# here is a SKIP, in the same voice as a missing virtualenv — never a FAIL. The
# other direction of this pair, our C trainer against the same game ported onto
# the reference's own server (interop/bandit_env.py), is measured by
# `make record-arcade` and published in arcade/recordings.txt, because what it
# produces is a throughput ratio and a ratio is not an assertion.
# =============================================================================

PORT_ARCADE=${PORT_ARCADE:-8964}

if [ ! -x "$BIN/bandit" ]; then
    skip 'oracle 8: the upstream EnvClient learns to play arcade/bandit.c' \
         "no $BIN/bandit — the arcade is optional, and this oracle is optional with it"
elif ! require_free_port "$PORT_ARCADE" bandit; then
    :
else
    "$BIN/bandit" --host 127.0.0.1 --port "$PORT_ARCADE" >"$TMPD/bandit.log" 2>&1 &
    PID_ARCADE=$!
    PIDS="$PIDS $PID_ARCADE"
    if ! wait_health "$PORT_ARCADE" bandit "$PID_ARCADE"; then
        :
    elif ! require_server_header "$PORT_ARCADE" none 'arcade/bandit.c'; then
        :
    elif out=$(cd "$REF" && PYTHONPATH=src "$PY" "$ROOT/interop/train_bandit.py" \
               "http://127.0.0.1:$PORT_ARCADE" 40 2>&1) \
         && printf '%s\n' "$out" | grep -q '^INTEROP TRAIN OK$'; then
        ok "oracle 8: the upstream EnvClient learned to play arcade/bandit.c — $(
            printf '%s\n' "$out" | sed -n 's/^first ten pulls /first ten pulls /p')"
    else
        fail 'oracle 8: upstream EnvClient -> arcade/bandit.c' \
             'no INTEROP TRAIN OK' "$out"
    fi
fi

# --- verdict -----------------------------------------------------------------

printf '\n'
if [ "$FAILED" -eq 0 ]; then
    printf 'interop.sh: every oracle passed\n'
    exit 0
fi
printf 'interop.sh: %d oracle(s) failed\n' "$FAILED"
exit 1
