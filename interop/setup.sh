#!/bin/sh
# =============================================================================
# interop/setup.sh — build the peer `make interop` grades this project against.
#
# WHAT THIS IS      The three commands that turn a fresh clone into one where
#                   `make interop` runs six oracles instead of printing SKIP:
#                   clone the reference at its pinned revision, make a venv,
#                   install interop/requirements.txt into it.
# WHAT THIS IS NOT  A build dependency. Nothing else in this repository needs
#                   Python, a network, or the tree this script fetches. `make`,
#                   `make test` and `make check` are hermetic and stay that way.
#
# WHY IT EXISTS. The interop oracles are this project's strongest evidence — the
# only place a peer we did not write grades us — and for a while the recipe that
# produced them existed only in the author's shell history. `make interop`
# printed SKIP on every fresh clone, forever, and the README's best section could
# not be re-run by the reader it was written for. A claim nobody else can
# reproduce is a claim, not a measurement.
#
# WHAT IT COSTS: about 200 MB of disk and a minute of network.
# WHAT IT TOUCHES: reference/ only, which is gitignored. Nothing else is written.
#
#   sh interop/setup.sh          # then: make interop
#
# Exit status: 0 when the venv is ready, 1 otherwise.
# =============================================================================

set -eu

cd "$(dirname "$0")/.." || exit 1
ROOT=$(pwd)

# The exact revision the corpus was captured against. Pinned, not tracked: a
# floating branch would silently re-grade every oracle the day upstream lands a
# commit, and the byte diff would look like our regression.
REPO=https://github.com/huggingface/OpenEnv
REV=60ecc7b7d6ecf830448aa9fbf330e3c7cecbc542
REF=${REF:-$ROOT/reference/OpenEnv}
VENV=${VENV:-$REF/.venv-oe}

command -v git >/dev/null 2>&1 || { echo "setup: git is not installed" >&2; exit 1; }

PY3=${PYTHON:-python3}
command -v "$PY3" >/dev/null 2>&1 || { echo "setup: $PY3 is not installed" >&2; exit 1; }

printf 'interop/setup.sh — %s\n\n' "$ROOT"

# --- 1. the reference tree ---------------------------------------------------
if [ -d "$REF/.git" ]; then
    printf '  reference tree exists: %s\n' "$REF"
else
    printf '  cloning %s\n' "$REPO"
    mkdir -p "$(dirname "$REF")"
    git clone --quiet "$REPO" "$REF"
fi

printf '  checking out %s\n' "$REV"
git -C "$REF" fetch --quiet origin "$REV" 2>/dev/null || git -C "$REF" fetch --quiet
git -C "$REF" checkout --quiet "$REV"

# --- 2. the venv -------------------------------------------------------------
if [ -x "$VENV/bin/python" ]; then
    printf '  venv exists: %s\n' "$VENV"
else
    printf '  creating venv: %s\n' "$VENV"
    "$PY3" -m venv "$VENV"
fi

printf '  installing interop/requirements.txt\n'
"$VENV/bin/python" -m pip install --quiet --upgrade pip
"$VENV/bin/python" -m pip install --quiet -r "$ROOT/interop/requirements.txt"

# --- 3. say what was actually installed --------------------------------------
# Printed rather than assumed, because tools/interop.sh refuses a venv whose
# pydantic does not match the pin and this is where a mismatch is cheapest to
# see.
printf '\n  installed:\n'
"$VENV/bin/python" - <<'PY'
import importlib.metadata as md
import sys
for name in ("fastapi", "pydantic", "starlette", "uvicorn", "websockets"):
    try:
        print(f"    {name:<12} {md.version(name)}")
    except md.PackageNotFoundError:
        print(f"    {name:<12} MISSING")
print(f"    {'python':<12} {sys.version.split()[0]}")
PY

printf '\nready. Now: make interop\n'
