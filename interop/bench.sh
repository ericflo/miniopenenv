#!/bin/sh
# =============================================================================
# interop/bench.sh — the runner for interop/bench.py.
#
# WHAT THIS IS      bench.py measures our server and asserts its RSS stays flat;
#                   that needs nothing but a built binary. This adds the second
#                   column when it can: if the reference venv is present it starts
#                   the same counter environment under uvicorn — the exact
#                   `probe_env.py` on the exact command the corpus was captured
#                   with — and points bench.py at it, so "ours" prints beside
#                   "reference". Without a venv, bench.py prints UNMEASURED HERE
#                   for that column and measures ours anyway.
#
# WHAT THIS IS NOT  Part of `make check`, and not a benchmark-war claim — the
#                   framing for both lives in bench.py's header and is not
#                   repeated here. The RSS gate is the only thing that can fail;
#                   the throughput numbers are for scale.
#
# WHY bench.py RUNS UNDER SYSTEM python3, NOT THE VENV. bench.py is stdlib-only
# and hand-builds its HTTP, so it has no reason to touch the venv. The venv is
# for the REFERENCE SERVER alone — the thing bench.py is a client of, never the
# thing it runs inside. Keeping them apart means the leak gate runs on a bare
# checkout with no Python packages installed at all.
#
# POSIX sh only, same as tools/interop.sh.
#
# Knobs:  OE_ENV=counter  BIN=<binary>  REF=<checkout>  PY=<venv python>
#         PORT_REF=<port>  PYBIN=<python3 for bench.py>
#
# Exit status: bench.py's — 0 if RSS stayed flat (or the binary was absent and it
# skipped), 1 on a leak.
# =============================================================================

set -u

cd "$(dirname "$0")/.." || exit 1
ROOT=$(pwd)

OE_ENV=${OE_ENV:-counter}
BIN=${BIN:-$ROOT/build/rel/bin/$OE_ENV}
REF=${REF:-$ROOT/reference/OpenEnv}
PY=${PY:-$REF/.venv-oe/bin/python}
PYBIN=${PYBIN:-python3}

ok()   { printf 'ok    %s\n' "$1"; }
skip() { printf 'skip  %s  (%s)\n' "$1" "$2"; }

REF_PID=''
cleanup() {
    [ -n "$REF_PID" ] && kill "$REF_PID" 2>/dev/null
    [ -n "$REF_PID" ] && wait "$REF_PID" 2>/dev/null
    return 0
}
trap 'cleanup' EXIT HUP INT TERM

# --- our binary is the whole floor -------------------------------------------
# Without it there is nothing to bench. This is OUR artifact, not a peer, so the
# fix is `make`, not a checkout — but it is still a clean skip, because bench is
# a manual target and not a gate.
if [ ! -x "$BIN" ]; then
    skip 'bench' "no server binary at $BIN — run make first"
    exit 0
fi
if ! command -v "$PYBIN" >/dev/null 2>&1; then
    skip 'bench' "no python3 to run bench.py ($PYBIN)"
    exit 0
fi

# --- the reference column, when the venv can provide it ----------------------
REF_URL=''
# The import check must use the SAME cwd and PYTHONPATH as the launch below:
# `openenv` is not pip-installed in the venv, it is imported from src/, so a bare
# `import openenv` would falsely report the venv unusable.
if [ -x "$PY" ] \
   && ( cd "$REF" && PYTHONPATH=src "$PY" -c 'import uvicorn, openenv' ) >/dev/null 2>&1; then
    # A free port, asked of the OS rather than guessed, so a busy machine does
    # not turn into a false failure about somebody else's software.
    PORT_REF=${PORT_REF:-$("$PYBIN" -c 'import socket;s=socket.socket();s.bind(("127.0.0.1",0));print(s.getsockname()[1]);s.close()')}
    ( cd "$REF" && PYTHONPATH=src:"$ROOT/interop" exec "$PY" -m uvicorn probe_env:app \
        --host 127.0.0.1 --port "$PORT_REF" --log-level warning ) \
        >/dev/null 2>&1 &
    REF_PID=$!

    # Poll /health rather than sleep: uvicorn import time varies. Give it 15s.
    if "$PYBIN" - "$PORT_REF" <<'PY'
import socket, sys, time
port = int(sys.argv[1])
deadline = time.monotonic() + 15.0
req = b"GET /health HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n"
while time.monotonic() < deadline:
    try:
        s = socket.create_connection(("127.0.0.1", port), timeout=1)
        s.sendall(req)
        if s.recv(64).startswith(b"HTTP/1.1 200"):
            sys.exit(0)
        s.close()
    except OSError:
        time.sleep(0.1)
sys.exit(1)
PY
    then
        REF_URL="http://127.0.0.1:$PORT_REF"
        ok "reference counter server up on $REF_URL (probe_env.py under uvicorn)"
    else
        skip 'reference column' 'the reference server did not become healthy'
        cleanup; REF_PID=''
    fi
else
    skip 'reference column' "no reference venv with uvicorn+openenv at $PY"
fi

# --- run the bench, gate and all ---------------------------------------------
if [ -n "$REF_URL" ]; then
    "$PYBIN" "$ROOT/interop/bench.py" --bin "$BIN" --ref-url "$REF_URL"
else
    "$PYBIN" "$ROOT/interop/bench.py" --bin "$BIN"
fi
exit $?
