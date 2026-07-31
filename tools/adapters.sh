#!/bin/sh
# =============================================================================
# tools/adapters.sh — the shipped training adapters, driven against the real
# arcade with no GPU and no model weights.
#
# WHAT THIS IS      Four legs over `interop/adapters_smoke.py`. A scripted
#                   answerer stands in for the model: it types six real Wordle
#                   words, a bare `1`, or a sentence naming a connect4 column.
#                   Leg S reads the sources. Leg 0 drives
#                   `interop/openenv_text.py` against the running servers. Leg A
#                   puts upstream's own harness in front of our TRL session. Leg
#                   D pickles the Tinker builder.
#
# WHAT LEGS 0 AND A ARE PARTICULARLY FOR. An integer-action game played end to
# end, because a field the schema calls `integer` is still a decision written in
# text and these adapters have to be able to answer one. And a completion the
# episode cannot go on from — a reply with no digits in it, and a column the game
# refuses — which must score zero and must not raise. A training batch holds
# thousands of rollouts and one shrug should cost one of them.
#
# WHAT THIS IS NOT  An oracle, and it deliberately does not use
#                   `tools/interop.sh`'s `oracle N:` label. That number is
#                   derived by `tools/check.sh` rule 22f and restated in eleven
#                   files, and these legs test adapters we wrote against
#                   environments we wrote. That is a smoke test. Calling it an
#                   independent judge to buy a number would be salesmanship.
#                   Leg A is the exception in substance and not in labelling: it
#                   runs production code we did not write.
#
# WHAT IT NEEDS     A running arcade. `make arcade-up` starts one and writes the
#                   manifest this reads; `make arcade-down` stops it. This
#                   script binds no port of its own and starts no server, which
#                   is the one way it differs from every other target here.
#
# HOW IT SKIPS      Loudly, and never fatally. arcade/CHARTER.md's first promise
#                   is that deleting the directory leaves every proof in this
#                   repository standing, so a missing binary is a SKIP in the
#                   same voice `tools/interop.sh` oracle 8 uses for the same
#                   reason. Every skip names the missing thing AND the command
#                   that supplies it. Leg S needs nothing, so this target is
#                   never silent.
#
# THE VENV IS READ, NEVER WRITTEN. `tools/interop.sh:211` treats a drifted
# interop venv as a FAILURE, because the corpus is a recording of one set of
# libraries answering. This script uses that venv for `openenv` and installs
# nothing into it, ever.
#
# POSIX sh only, same as tools/check.sh and tools/interop.sh.
#
# Exit status: 0 if every leg passes or is cleanly skipped, 1 otherwise.
# =============================================================================

set -u

cd "$(dirname "$0")/.." || exit 1
ROOT=$(pwd)

# All overridable, so a reader running this by hand against servers somewhere
# else does not have to edit the script. The Makefile passes BIN and MANIFEST.
BIN=${BIN:-$ROOT/build/rel/bin}
MANIFEST=${MANIFEST:-$ROOT/build/rel/arcade.json}
REF=${REF:-$ROOT/reference/OpenEnv}
PY=${PY:-$REF/.venv-oe/bin/python}
COOKBOOK=${COOKBOOK:-$ROOT/reference/tinker-cookbook}
PYTHON=${PYTHON:-python3}
SMOKE=$ROOT/interop/adapters_smoke.py

FAILED=0
SKIPPED=0

ok() {
    printf 'ok    %s\n' "$1"
    [ -n "${2:-}" ] && printf '      %s\n' "$2"
    return 0
}
skip() {
    printf 'skip  %s\n' "$1"
    printf '      %s\n' "$2"
    SKIPPED=$((SKIPPED + 1))
    return 0
}
fail() {
    printf 'FAIL  %s\n' "$1"
    printf '      why: %s\n' "$2"
    [ -n "${3:-}" ] && printf '%s\n' "$3" | sed 's/^/      /'
    FAILED=$((FAILED + 1))
    return 0
}

# THE SENTINEL IS CHECKED AND NOT JUST THE EXIT STATUS. A leg that died in its
# first import exits non-zero, and so does a leg that asserted five things and
# failed the sixth — but a leg that printed nothing and exited 0 would be
# indistinguishable from a pass. `adapters_smoke.py` prints `ADAPTERS <leg> OK`
# only after its last assertion held.
run_leg() {                               # run_leg LEG TITLE PYTHON PYTHONPATH
    _leg=$1
    _title=$2
    _py=$3
    _path=$4
    if _out=$(PYTHONPATH="$_path" "$_py" "$SMOKE" "$_leg" \
              --manifest "$MANIFEST" 2>&1) \
       && printf '%s\n' "$_out" | grep -q "^ADAPTERS $_leg OK\$"; then
        ok "$_title" "$(printf '%s\n' "$_out" | sed -n 's/^summary: //p')"
    else
        fail "$_title" "the leg did not reach \`ADAPTERS $_leg OK\`" "$_out"
    fi
}

# `command -v` finds a name on PATH; a path with a slash in it is not on PATH
# and has to be tested as a file. Both spellings are legal in the variables
# above and both are used by default — `python3` is a name, `$PY` is a path.
have_python() {                           # have_python CANDIDATE
    case "$1" in
    */*) [ -x "$1" ] ;;
    *)   command -v "$1" >/dev/null 2>&1 ;;
    esac
}

printf 'adapters.sh — the shipped adapters, no GPU and no model\n'
printf '  arcade %s, manifest %s\n\n' "$BIN" "$MANIFEST"

# --- leg S — the source shape ------------------------------------------------
#
# The only leg with no dependency at all, and the reason it exists is the
# regression it catches. Leg A imports `ManifestSessionFactory` on a machine
# that has `openenv` and no `trl`; a column-0 `import trl` in that file turns
# the one leg driving upstream's real adapter code into a skip, silently, on
# every machine that was going to skip it anyway.

if ! have_python "$PYTHON"; then
    skip 'leg S: every shipped adapter parses, and TRL stays lazy' \
         "no $PYTHON on this machine — every leg below needs one too"
else
    run_leg s 'leg S: every shipped adapter parses, and TRL stays lazy' \
        "$PYTHON" "$ROOT/interop"
fi

# --- leg 0 — the shipped core against the real binaries ----------------------
#
# Fourteen schemas read, fourteen episodes played, and the reward channel proved
# live rather than merely plumbed: a run in which every reward is zero cannot
# tell a working environment from a dead one. Then connect4 played to the end
# from a board render and a sentence per column, and both of the completions an
# episode cannot go on from scored zero without raising.

if ! have_python "$PYTHON"; then
    skip 'leg 0: the shipped core reads every arcade schema and plays an episode' \
         "no $PYTHON on this machine"
elif [ ! -x "$BIN/wordle" ]; then
    skip 'leg 0: the shipped core reads every arcade schema and plays an episode' \
         "no $BIN/wordle — the arcade is optional, and these legs are optional with it"
elif [ ! -f "$MANIFEST" ]; then
    skip 'leg 0: the shipped core reads every arcade schema and plays an episode' \
         "no $MANIFEST — run \`make arcade-up\` first, and \`make arcade-down\` after"
else
    run_leg 0 'leg 0: the shipped core reads every arcade schema and plays an episode' \
        "$PYTHON" "$ROOT/interop"
fi

# --- leg A — upstream drives our session -------------------------------------
#
# The one leg that executes code we did not write, on the path
# docs/TRAINING.md recommends: MCPHarnessAdapter.run_white_box walking
# StepEnvSessionAdapter, both OpenEnv's, over a real WebSocket to a real server.
# The model is a list of canned tool calls, because what is under test is the
# seam. run_white_box calls call_tool with no `except` of its own, so this is
# also the only place train_trl.py's forfeit is exercised against the real
# harness: one bad completion has to come back as a scored result there too.

if [ ! -x "$PY" ]; then
    skip 'leg A: upstream drives our session, with no TRL and no model' \
         "no reference venv at $PY — \`sh interop/setup.sh\` builds it"
elif [ ! -x "$BIN/wordle" ]; then
    skip 'leg A: upstream drives our session, with no TRL and no model' \
         "no $BIN/wordle — the arcade is optional, and these legs are optional with it"
elif [ ! -f "$MANIFEST" ]; then
    skip 'leg A: upstream drives our session, with no TRL and no model' \
         "no $MANIFEST — run \`make arcade-up\` first, and \`make arcade-down\` after"
else
    run_leg a 'leg A: upstream drives our session, with no TRL and no model' \
        "$PY" "$REF/src:$ROOT/interop"
fi

# --- leg D — the Tinker builder pickles --------------------------------------
#
# The one assertion a CPU can make about interop/train_tinker.py, and the one
# the cookbook itself ships a test for. It will skip on most machines, and that
# is honest: `chz` and `tinker_cookbook` are not in the interop venv and this
# script does not install them, because that venv is a recording.

TINKER_PY=''
for _cand in "$PY" "$PYTHON"; do
    have_python "$_cand" || continue
    if PYTHONPATH="$COOKBOOK:$ROOT/interop" "$_cand" \
       -c 'import chz, tinker_cookbook' >/dev/null 2>&1; then
        TINKER_PY=$_cand
        break
    fi
done

if [ -z "$TINKER_PY" ]; then
    skip 'leg D: the Tinker dataset builder survives a pickle round trip' \
         "no interpreter here imports both chz and tinker_cookbook — \`pip install chz tinker\` beside $COOKBOOK"
elif [ ! -f "$MANIFEST" ]; then
    skip 'leg D: the Tinker dataset builder survives a pickle round trip' \
         "no $MANIFEST — run \`make arcade-up\` first, and \`make arcade-down\` after"
else
    run_leg d 'leg D: the Tinker dataset builder survives a pickle round trip' \
        "$TINKER_PY" "$COOKBOOK:$ROOT/interop"
fi

# --- what this target did not test -------------------------------------------
#
# PRINTED ALWAYS, AND NOT ONLY ON A SKIP. A green run of this target says the
# session halves work; it does not say a model learned anything. The gap between
# those two sentences is where a reader's trust goes if nobody names it, so it
# is named here rather than in a document that could go stale beside it.

printf '\n'
printf 'not tested here, on any machine:\n'
printf '  the trainers.       No optimizer step is taken. TRL, prime-rl and the\n'
printf '                      Tinker loop each need a GPU and a model, and this\n'
printf '                      target has neither.\n'
printf '  the model.          Every reply above is scripted. Nothing measures\n'
printf '                      whether a language model can play these games.\n'
printf '  the prime-rl run.   interop/train_prime.py writes a config. Leg S reads\n'
printf '                      the file that writes it, and nothing here runs one.\n'
printf '  the renderer.       interop/train_tinker.py tokenizes through the\n'
printf '                      cookbook. Leg D pickles the builder and stops.\n'

printf '\n'
if [ "$FAILED" -eq 0 ] && [ "$SKIPPED" -eq 0 ]; then
    printf 'adapters.sh: every leg passed\n'
    exit 0
fi
if [ "$FAILED" -eq 0 ]; then
    printf 'adapters.sh: every leg that could run passed, %d skipped\n' "$SKIPPED"
    exit 0
fi
printf 'adapters.sh: %d leg(s) failed\n' "$FAILED"
exit 1
