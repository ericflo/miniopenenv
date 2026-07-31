#!/bin/sh
# =============================================================================
# tools/arcade.sh — run the arcade, and record it.
#
# WHAT THIS IS      The ways the fourteen arcade servers are ever run by a
#                   target. `play` starts one game on a loopback port, trains
#                   against it over a real WebSocket, prints the curve and
#                   stops the server. `play-task` does the same for one of the
#                   four synth-lab task servers, with `synthlab` as the client
#                   instead of `train`. `record` does both for all fourteen,
#                   plus one hand-driven episode each, and writes the whole
#                   session to arcade/recordings.txt, the four judged sections
#                   at the end included.
#
# WHY IT MATTERS    site/arcade.html quotes that file and nothing else, and
#                   `make site` refuses to publish a transcript line the file
#                   does not contain. So this script is where every number on
#                   that page is born: no fixtures, no hand-editing, no
#                   figure that was not printed by a binary in build/.
#
# WHAT THIS IS NOT  Part of `make check`. It binds ports and runs for about a
#                   minute. Nothing under arcade/ is cited by a test, an
#                   oracle or a ledger — that is the point of the directory —
#                   so nothing here can fail the gate, and nothing here is
#                   allowed into it.
#
# THE SERVER IS NEVER IN THE TRANSCRIPT. Two processes writing to one terminal
# interleave differently every time, and a recording that reorders itself is a
# recording that cannot be re-made. The game's own stdout goes to a log, which
# is printed only when the game fails to start.
#
# POSIX sh only, same as everything else in tools/. No curl: the health poll is
# our own oe_probe, so recording the arcade needs nothing this repository does
# not build.
#
#   BIN=build/rel/bin sh tools/arcade.sh play snake 8803 [--episodes 400]
#   BIN=build/rel/bin sh tools/arcade.sh play-task dyna 8821 [--tasks 300]
#   BIN=... GAMES='bandit ...' PORTS='8801 ...' \
#           TASKS='dyna ...' TASK_PORTS='8821 ...' sh tools/arcade.sh record OUT
#
# Exit status: 0 when every server ran, every client exited 0, and every
# pre-registered bar in the battery section held. A failed bar exits 1 with the
# recording written; a battery that cannot re-derive its own answers exits 1
# with the recording left untouched.
# =============================================================================

set -u

cd "$(dirname "$0")/.." || exit 1
ROOT=$(pwd)

BIN=${BIN:-build/rel/bin}
PROBE=$BIN/oe_probe
TRAIN=$BIN/train
# The wing's client. It is a SECOND binary and not a subcommand of the first
# because the family is different: no member of it keeps a Q row and three of
# the four learn nothing at all (CHARTER §3c). Nothing here is shared with
# $TRAIN but the shape of a block.
SYNTHLAB=$BIN/synthlab

# The parity oracle, which needs reference/synthlm — the owner's generator — and
# reference/ is gitignored. Absent, its section says so in writing and prints no
# verdict, the same bargain the validator and the ratio already strike.
PARITY=${PARITY:-tools/synthlab_parity.py}
# The hundred saved rows per family. The path moved under reference/ between
# wave 3 and wave 3b — it was two directories deeper, inside the generator's own
# checkout — and the default is corrected here rather than left to an
# environment variable, because a default that points at nothing turns a judged
# section into a skipped one and the transcript would say "not measured here"
# with the rows sitting on the disk.
ROWS=${ROWS:-reference/synthlm-rows}
PARITY_PY=${PARITY_PY:-python3}
# THE PROVER'S STATUS IS CARRIED OUT, which it was not: this script ran the
# parity tool WITHOUT --prove and threw its exit code away, so both of the
# review's red families — an inducto oracle that could not build the env's own
# rulebook, and a dyna reveal read one step too early — sat under a green `make
# check` and a green `make test` for a whole wave. It runs --prove now and this
# flag rides out beside BATTERY_FAIL below.
PARITY_FAIL=0

# The second implementation, for the one comparison this file records. Absent,
# the ratio section prints why it is absent and nothing else: a steps/s figure
# with no peer beside it is a number, and this file only publishes measurements.
REF=${REF:-reference/OpenEnv}
PY=${PY:-$REF/.venv-oe/bin/python}
PORT_REF=${PORT_REF:-8811}
# Relative on purpose: this string is both passed to the server and printed into
# the recording, and a recording that quotes somebody's home directory is a
# recording nobody else can retype. It is correct for the default REF, two
# directories down from here; override both together or neither.
REF_PYPATH=${REF_PYPATH:-src:../../interop}
# The interpreter is launched from inside $REF, so a relative $PY would resolve
# against the wrong directory. Absolute here, relative in the printed command.
case "$PY" in
/*) PY_ABS=$PY ;;
*)  PY_ABS=$ROOT/$PY ;;
esac

# The seed the trainer runs under. Its own default is 7 and it is repeated here
# rather than left implicit, because a recording whose reproduction depends on
# a default nobody wrote down is a recording nobody reproduces. The env is
# reset with this same number, so the games are the same games on the next
# machine; only the clock moves.
SEED=${SEED:-7}

# The hand-driven episode: three steps, one fixed action, before any learning.
# It is there to show the shape of an observation, not to play well. The action
# is the one thing about a game this script has to know, so it is written down
# once, here, beside the game's name.
#
# ONE OF WAVE 2'S GAMES ENDS BEFORE ITS THIRD STEP, AND THAT IS THE FEATURE.
# A Kuhn hand is over after two bets, so a third one is taken PAST the end —
# and `--past-done` is what makes oe_probe take it, because without the flag it
# stops at the terminal frame and the rule after that frame cannot be shown.
# That third exchange is the one thing five recordings never contained: CHARTER
# §1's after-done rule, printed rather than promised — the terminal observation
# unchanged, `reward` null, `done` still true.
#
# NO OTHER GAME GETS THE FLAG, INCLUDING BLACKJACK. Its hand busts on exactly
# the third hit, so the flag would print nothing extra and a published command
# would carry an argument that did no work.
#
# ALL FOUR OF WAVE 3'S TASK SERVERS GET IT, for the opposite reason: three of
# them have an episode ONE step long by design — a prompt in, an answer out,
# done — so every probe step after the first is a demonstration of the
# after-done rule. Kuhn showed one frozen frame; the wing shows freezing as the
# episode's normal shape.
#
# AND DYNA IS THE ONE THAT TAKES A FOURTH STEP (CHARTER §2d). Its episode asks
# three questions of one arrangement, a step each, so three steps would end
# exactly on the terminal frame and the flag would print nothing extra — the
# same argument that keeps blackjack off it, arriving at the opposite number.
# Four steps show all three queries AND the freeze after them, which is why the
# step count is a function of the server here and not one constant for all
# fourteen.
#
# THE FOUR CANNED ANSWERS ARE FIXED IN THE CHARTER (§4) BEFORE ANY RECORDING
# EXISTS, and they are not tuned to seed 7's tasks. The frame prints whichever
# verdict the env returns, and a reward 0 in the hand episode beside the
# client's 500/500 is the channel shown discriminating, not a blemish to edit
# out. Note also what the hand episode is: a reset with NO parameters, which
# every one of these envs reads as difficulty 1 — the presets above it are
# moved by the client's sweep, three rows deep, not by this probe.
HAND_STEPS=${HAND_STEPS:-3}

hand_steps() {
    case "$1" in
    dyna) printf '%s' "$((HAND_STEPS + 1))" ;;
    *)    printf '%s' "$HAND_STEPS" ;;
    esac
}

hand_action() {
    case "$1" in
    bandit)    printf '{"arm":3}' ;;
    cartpole)  printf '{"push":1}' ;;
    snake)     printf '{"turn":1}' ;;
    g2048)     printf '{"dir":0}' ;;
    wordle)    printf '{"guess":"crane"}' ;;
    blackjack) printf '{"hit":1}' ;;
    maze)      printf '{"move":1}' ;;
    pong)      printf '{"paddle":1}' ;;
    connect4)  printf '{"col":3}' ;;
    kuhn)      printf '{"bet":1}' ;;
    dyna)      printf '{"answer":"B"}' ;;
    inducto)   printf '{"answer":"A B C"}' ;;
    logic)     printf '{"answer":"1"}' ;;
    filtro)    printf '{"answer":"alpha"}' ;;
    *)         printf '{}' ;;
    esac
}

# Extra oe_probe flags, per server. Empty for nine of the ten games; see above.
hand_flags() {
    case "$1" in
    kuhn|dyna|inducto|logic|filtro) printf -- ' --past-done' ;;
    *)                              printf '' ;;
    esac
}

PID=''
TMPD=''

cleanup() {
    if [ -n "$PID" ]; then
        kill "$PID" 2>/dev/null
        wait "$PID" 2>/dev/null
        PID=''
    fi
    [ -n "$TMPD" ] && rm -rf "$TMPD"
}
trap 'cleanup' EXIT HUP INT TERM

need() {
    if [ ! -x "$1" ]; then
        printf 'arcade: %s is not built. Run `make` first.\n' "$1" >&2
        exit 1
    fi
}

# --- one game, started and stopped -------------------------------------------
# `start_game GAME PORT` leaves the server running and $PID set, or exits.
# A port that already answers is somebody else's process, and a transcript of
# somebody else's process is worse than no transcript.

start_game() {
    _game=$1
    _port=$2

    if "$PROBE" "http://127.0.0.1:$_port" --health >/dev/null 2>&1; then
        printf 'arcade: something already answers GET /health on port %s.\n' "$_port" >&2
        printf 'arcade: kill it, or pass PORT= something free.\n' >&2
        exit 1
    fi

    "$BIN/$_game" --host 127.0.0.1 --port "$_port" >"$TMPD/$_game.log" 2>&1 &
    PID=$!

    # Poll rather than sleep. These servers are usually listening before the
    # shell gets back to us, and a fixed sleep is either flaky or slow.
    _i=0
    while [ "$_i" -lt 100 ]; do
        "$PROBE" "http://127.0.0.1:$_port" --health >/dev/null 2>&1 && return 0
        if ! kill -0 "$PID" 2>/dev/null; then
            printf 'arcade: %s exited before it listened:\n' "$_game" >&2
            cat "$TMPD/$_game.log" >&2
            exit 1
        fi
        _i=$((_i + 1))
    done
    printf 'arcade: %s never answered GET /health on port %s.\n' "$_game" "$_port" >&2
    cat "$TMPD/$_game.log" >&2
    exit 1
}

stop_game() {
    cleanup_pid=$PID
    PID=''
    [ -n "$cleanup_pid" ] && kill "$cleanup_pid" 2>/dev/null
    [ -n "$cleanup_pid" ] && wait "$cleanup_pid" 2>/dev/null
    return 0
}

# --- the block one server contributes -----------------------------------------
# Printed to stdout, identical in `play` and in `record`, so the interactive
# run and the committed recording can never say different things. Every line
# beginning `$ ` is a command that was really just run, spelled the way it was
# really run — including `--host 127.0.0.1`, which is not decoration: these are
# development servers and they have no business on 0.0.0.0.
#
# THE PIPE IS IN THE PRINTED COMMAND ON PURPOSE. oe_probe --episode prints every
# byte of the handshake and every bit of every frame header — a hundred and
# fifty lines per game, and the masking keys differ on every run, so a recording
# of them could not be re-made. The grep keeps the JSON payloads, which are the
# whole conversation and are identical on every machine. It is printed as part
# of the command because a reader has to be able to retype the line above the
# output and get the output.
#
# THE CLIENT IS A PARAMETER AND NOT A DUPLICATED BLOCK. Wave 3's four servers
# are driven by `synthlab` rather than `train`, and that is the ONLY difference
# between their block and a game's: same start, same probe, same shape of the
# command line, same teardown. Duplicating fifty lines to change one word would
# have given the recorder two ways to print a section, which is how a recording
# starts contradicting itself.

server_block() {
    _client=$1
    _game=$2
    _port=$3
    shift 3

    start_game "$_game" "$_port"

    printf '$ %s/%s --host 127.0.0.1 --port %s &\n' "$BIN" "$_game" "$_port"
    printf '\n'

    _act=$(hand_action "$_game")
    _flags=$(hand_flags "$_game")
    _steps=$(hand_steps "$_game")
    printf "\$ %s http://127.0.0.1:%s --episode --steps %s --action '%s'%s | grep '^[<>][<>] {'\n" \
        "$PROBE" "$_port" "$_steps" "$_act" "$_flags"
    # shellcheck disable=SC2086
    "$PROBE" "http://127.0.0.1:$_port" --episode --steps "$_steps" \
        --action "$_act" $_flags > "$TMPD/probe.txt" 2>&1
    _rc=$?
    if [ "$_rc" -ne 0 ]; then
        printf 'arcade: oe_probe exited %d against %s\n' "$_rc" "$_game" >&2
        cat "$TMPD/probe.txt" >&2
        stop_game
        return 1
    fi
    grep '^[<>][<>] {' "$TMPD/probe.txt"
    printf '\n'

    printf '$ %s %s http://127.0.0.1:%s --seed %s%s\n' \
        "$_client" "$_game" "$_port" "$SEED" "$(printf ' %s' "$@" | sed 's/^ $//')"
    "$_client" "$_game" "http://127.0.0.1:$_port" --seed "$SEED" "$@"
    _rc=$?
    stop_game
    if [ "$_rc" -ne 0 ]; then
        printf 'arcade: %s %s exited %d\n' "$(basename "$_client")" "$_game" "$_rc" >&2
        return 1
    fi
    return 0
}

game_block() { _g=$1; _p=$2; shift 2; server_block "$TRAIN" "$_g" "$_p" "$@"; }
task_block() { _g=$1; _p=$2; shift 2; server_block "$SYNTHLAB" "$_g" "$_p" "$@"; }

# --- the conformance suite, on the fun ----------------------------------------
# `openenv validate` is the reference project's own answer to "is this thing an
# OpenEnv environment?", and it grades six required criteria. tools/interop.sh
# oracle 1 already runs it against envs/counter.c, the teaching oracle. This
# runs it against three of the games, because "built ON the protocol" is a claim
# and the only judge of it that is not ours is upstream's.
#
# CONNECT4 IS THE THIRD FOR A REASON (wave 2). Its observation carries a
# `legal_actions` array, which is an ordinary field this env invented and not a
# thing the protocol has ever heard of — so a conformance pass over that server,
# graded by upstream's own code, is the boundary lesson taken out of the prose
# and put in front of a judge.
#
# The pipe is in the printed command for the same reason it is in the oe_probe
# line above: the validator prints two hundred lines of criteria JSON, all of it
# reproducible and none of it readable in a transcript. The summary object is
# the verdict; retype the line and you get what is under it.
validate_block() {
    for _pair in "bandit $1" "snake $2" "connect4 $3"; do
        # shellcheck disable=SC2086
        set -- $_pair
        _g=$1
        _p=$2

        if [ ! -x "$PY_ABS" ]; then
            printf 'Not measured here: no reference virtualenv at %s, so\n' "$PY"
            printf 'upstream'"'"'s conformance suite is not present to run. `sh interop/setup.sh`\n'
            printf 'builds it; `make interop` runs the same validator against envs/counter.c.\n'
            return 0
        fi
        start_game "$_g" "$_p"
        printf '$ %s/%s --host 127.0.0.1 --port %s &\n' "$BIN" "$_g" "$_p"
        printf '\n'
        printf '$ (cd %s && PYTHONPATH=src .venv-oe/bin/python -m openenv.cli validate --url http://127.0.0.1:%s) | sed -n %s\n' \
            "$REF" "$_p" "'/\"summary\"/,/}/p'"
        (cd "$REF" && PYTHONPATH=src "$PY_ABS" -m openenv.cli validate \
            --url "http://127.0.0.1:$_p" 2>&1) | sed -n '/"summary"/,/}/p'
        stop_game
        printf '\n'
    done
    return 0
}

# --- grammar parity, against the generator that made the datasets -------------
# THE WING'S ONE CLAIM THAT NEEDS AN ORACLE OUTSIDE ITSELF. arcade/dyna.c and
# its three siblings are original C implementations of the owner's own task
# specifications, written from reference/synthlm's four task_*.py files and from
# a hundred real rows per family pulled out of the published datasets. The claim
# is GRAMMAR PARITY: an `input_text` this env mints parses under the same
# grammar a dataset row does — same keywords, same separators, same op and gate
# and rule spellings, same query forms, the text ending `->` with the answer
# held back. It is NOT byte equality with any frozen row, and it is not that
# seed N reproduces row N: nothing here replays Python's Mersenne Twister, and
# saying otherwise would be the one dishonest sentence available to this wing.
#
# THE SECTION LIVES HERE AND NOT IN `make check` because check.sh must pass on a
# stranger's clone, and a stranger's clone has no reference/ — it is gitignored,
# it is the owner's repository, and none of it is vendored. So this skips in
# writing, the same bargain the two sections above strike, and it names what is
# missing rather than going quiet.
parity_block() {
    if [ ! -d "$ROWS" ]; then
        printf 'Not measured here: no saved dataset rows under %s,\n' "$ROWS"
        printf 'so the grammar has nothing to be graded against. reference/ is gitignored:\n'
        printf 'it holds the owner'"'"'s own generator and a hundred published rows per family,\n'
        printf 'and none of it is vendored into this repository. On a clone without it the\n'
        printf 'four servers still mint tasks and still grade them — what goes unmeasured is\n'
        printf 'whether their text parses the way a published row does.\n'
        printf '\n'
        return 0
    fi
    if [ ! -f "$PARITY" ]; then
        printf 'Not measured here: the grammar oracle %s is not in\n' "$PARITY"
        printf 'this tree yet, so neither side is parsed and no verdict is printed. What it\n'
        printf 'grades when it lands is GRAMMAR — every keyword, separator, operation, gate\n'
        printf 'and rule spelling, both vocabularies, both query forms — over the hundred\n'
        printf 'saved rows per family and a thousand fresh resets of the running server.\n'
        printf 'Byte equality with a frozen row is not claimed here, not checked, and not\n'
        printf 'true: nothing in this repository replays the generator'"'"'s Mersenne Twister,\n'
        printf 'and a seed is not a row id.\n'
        printf '\n'
        return 0
    fi
    if ! command -v "$PARITY_PY" >/dev/null 2>&1; then
        printf 'Not measured here: no %s on PATH to run %s.\n' "$PARITY_PY" "$PARITY"
        printf '\n'
        return 0
    fi

    for _pair in "dyna $1" "inducto $2" "logic $3" "filtro $4"; do
        # shellcheck disable=SC2086
        set -- $_pair
        _pg=$1
        _pp=$2
        start_game "$_pg" "$_pp"
        printf '$ %s %s %s %s/%s.json http://127.0.0.1:%s --prove\n' \
            "$PARITY_PY" "$PARITY" "$_pg" "$ROWS" "$_pg" "$_pp"
        "$PARITY_PY" "$PARITY" "$_pg" "$ROWS/$_pg.json" \
            "http://127.0.0.1:$_pp" --prove 2>&1
        _rc=$?
        stop_game
        printf '\n'
        if [ "$_rc" -ne 0 ]; then
            PARITY_FAIL=$_rc
            printf 'The prover above is RED for %s (exit %d): determinism, distinctness or\n' "$_pg" "$_rc"
            printf 'the reference/synthlm round trip did not hold, and this run carries that\n'
            printf 'out in its exit status the way a failed battery bar does.\n'
            printf '\n'
        fi
    done
    return 0
}

# --- heuristic resistance, graded against pre-registered bars ------------------
# THE SECOND JUDGE THE WING NEEDS, AND THE ONE WAVE 3B ADDS. Parity above says
# our text parses the way a published row does. It says nothing about whether
# the text is WORTH parsing — a task a fixed-position reader solves without
# separating the streams is a task in the shape of a task. So this runs
# interop/exploit_battery.py: named cheap solvers over 2,000 fresh tasks per
# family per difficulty from our own servers, with the SAME solvers scored on
# 100 published rows per family beside them, and CHARTER §2d's pre-registered
# bars graded on our columns at the end.
#
# THE REAL COLUMNS ARE THE POINT OF THE SECTION. A number that says "our
# positional reader scores 18%" means nothing on its own; the same reader on the
# -50M rows scores 100%, and the pair of numbers is the whole excellence claim.
# Which is why this section, like parity above, needs reference/ and skips in
# writing without it: half a contrast is a boast.
#
# THE BATTERY OWNS ITS OWN SERVERS, on ports 9821-9824 — one decade above the
# arcade's pins — so it cannot collide with a recording in progress, and it
# starts and stops them itself. Nothing above this line is running by then.
#
# TWO EXIT CONDITIONS, AND THEY ARE NOT THE SAME. The battery's ORACLE row is
# its own solver re-deriving every graded answer of both populations: under 100%
# it is measuring its own bugs, and the recording stops there with nothing
# written. A failed BAR is a red run and is recorded: the section keeps the
# failing rows, this script's exit status carries the failure out, and
# arcade/recordings.txt is still moved into place, because a recording that
# documents its own red bars is worth more than no recording at all.
BATTERY=${BATTERY:-interop/exploit_battery.py}
# TWO THOUSAND AND NOT FIVE HUNDRED, because a bar has to be about the
# generator and not about the sample. logic's answer is one bit, so a reader at
# chance still lands 2.2 points either side of 50 on 500 tasks — the ±4 bar §2d
# pre-registers is then 1.8 sigma, and a re-run at a fresh seed base reds a row
# by luck about once per run. At 2,000 the same sigma is 1.1 and the bar is 3.6
# of them; measured across three independent seed bases, 30 bars, 0 failed each
# time. The whole battery costs about nine seconds either way.
BATTERY_TASKS=${BATTERY_TASKS:-2000}
BATTERY_FAIL=0

battery_block() {
    if [ ! -d "$ROWS" ]; then
        printf 'Not measured here: no saved dataset rows under %s, so the\n' "$ROWS"
        printf 'cheap solvers below have only one population to run against and the\n'
        printf 'contrast that makes them mean anything is missing. reference/ is\n'
        printf 'gitignored. On a clone without it the four servers still mint and grade\n'
        printf 'tasks; what goes unmeasured is how much of that grading a reader who\n'
        printf 'never does the work can collect.\n'
        printf '\n'
        return 0
    fi
    if [ ! -f "$BATTERY" ]; then
        printf 'Not measured here: %s is not in this tree.\n' "$BATTERY"
        printf '\n'
        return 0
    fi
    if ! command -v "$PARITY_PY" >/dev/null 2>&1; then
        printf 'Not measured here: no %s on PATH to run %s.\n' "$PARITY_PY" "$BATTERY"
        printf '\n'
        return 0
    fi

    printf '$ %s %s --tasks %s --grade\n' "$PARITY_PY" "$BATTERY" "$BATTERY_TASKS"
    "$PARITY_PY" "$BATTERY" --tasks "$BATTERY_TASKS" --grade 2>"$TMPD/battery.err"
    _rc=$?
    printf '\n'
    case "$_rc" in
    0) return 0 ;;
    2)
        printf 'The battery stopped: its own solver did not re-derive every graded\n'
        printf 'answer, so it and the generators are not two implementations of one\n'
        printf 'specification and no number above this line is a measurement.\n'
        cat "$TMPD/battery.err" >&2
        return 1
        ;;
    *)
        BATTERY_FAIL=$_rc
        printf 'A pre-registered bar FAILED (exit %d). The rows are above, this run is\n' "$_rc"
        printf 'red, and the recording is written anyway: a transcript that carries its\n'
        printf 'own red rows is worth more than a missing one.\n'
        cat "$TMPD/battery.err" >&2
        return 0
        ;;
    esac
}

# --- the second implementation, and the only ratio this file prints -----------
# ONE STEPS/S FIGURE IS A NUMBER; TWO ARE A MEASUREMENT. `interop/bandit_env.py`
# is arcade/bandit.c ported onto the reference project's own server — their
# create_app, their FastAPI routing, their pydantic validation, under uvicorn —
# so this runs the SAME trainer, at the SAME seed, over the SAME protocol,
# against two implementations of one game and prints what each cost.
#
# THE PORT IS CHECKED BEFORE THE RATIO IS BELIEVED. Both environments are
# deterministic in the seed and the trainer is deterministic in what comes back,
# so the two runs must print the same curve line for line. Everything but the
# server line and the wall-clock finale is diffed here, and a difference is
# reported instead of a ratio: two servers playing different games have no
# comparable cost.
#
# WHY NOT THE REFERENCE'S OWN snake_env, which would be the obvious peer: it
# imports marlenv, which pulls gym and numpy into a virtualenv that is pinned
# byte for byte against the corpus. interop/bandit_env.py's header has the full
# argument. Absent the venv this section says so and prints no number at all.
ref_block() {
    _sofar=$1
    _rate_c=$(awk '/^--- bandit /{f = 1} f && / steps\/s /{print; exit}' "$_sofar" \
              | sed -n 's/.* \([0-9][0-9]*\) steps\/s .*/\1/p')

    if [ ! -x "$PY_ABS" ]; then
        printf 'Not measured here: there is no reference virtualenv at\n'
        printf '%s, so there is no second implementation to\n' "$PY"
        printf 'compare against and no ratio is printed. `sh interop/setup.sh`\n'
        printf 'builds one; it is about 200 MB of disk and a minute of network.\n'
        return 0
    fi

    printf '$ (cd %s && PYTHONPATH=%s %s -m uvicorn bandit_env:app --host 127.0.0.1 --port %s) &\n' \
        "$REF" "$REF_PYPATH" ".venv-oe/bin/python" "$PORT_REF"
    printf '\n'
    (cd "$REF" && PYTHONPATH="$REF_PYPATH" exec "$PY_ABS" -m uvicorn bandit_env:app \
        --host 127.0.0.1 --port "$PORT_REF" --log-level warning) >"$TMPD/ref.log" 2>&1 &
    PID=$!

    # uvicorn is not listening by the time the shell gets back to us the way our
    # C servers are, so this poll sleeps between tries rather than spinning.
    _i=0
    while [ "$_i" -lt 150 ]; do
        "$PROBE" "http://127.0.0.1:$PORT_REF" --health >/dev/null 2>&1 && break
        if ! kill -0 "$PID" 2>/dev/null; then
            printf 'Not measured here: the reference server exited before it listened.\n'
            printf '%s\n' "$(tail -3 "$TMPD/ref.log" 2>/dev/null)"
            PID=''
            return 0
        fi
        _i=$((_i + 1))
        sleep 0.2
    done
    if [ "$_i" -ge 150 ]; then
        printf 'Not measured here: the reference server never answered GET /health.\n'
        stop_game
        return 0
    fi

    printf '$ %s bandit http://127.0.0.1:%s --seed %s\n' "$TRAIN" "$PORT_REF" "$SEED"
    "$TRAIN" bandit "http://127.0.0.1:$PORT_REF" --seed "$SEED" >"$TMPD/ref-train.txt" 2>&1
    _rc=$?
    stop_game
    if [ "$_rc" -ne 0 ]; then
        printf 'Not measured here: train bandit exited %d against the reference server.\n' "$_rc"
        printf '%s\n' "$(tail -5 "$TMPD/ref-train.txt")"
        return 0
    fi
    cat "$TMPD/ref-train.txt"
    printf '\n'

    # The two runs, with the two lines that are ALLOWED to differ removed: the
    # server line names a different port, and the finale names a clock.
    awk '/^--- bandit /{f = 1; next} /^--- /{f = 0} f' "$_sofar" \
        | grep -v '^server ' | grep -v ' steps/s ' | grep -v '^\$ ' \
        | grep -v '^[<>][<>] ' | grep -v '^$' > "$TMPD/curve-c.txt"
    grep -v '^server ' "$TMPD/ref-train.txt" | grep -v ' steps/s ' \
        | grep -v '^$' > "$TMPD/curve-ref.txt"

    _rate_p=$(sed -n 's/.* \([0-9][0-9]*\) steps\/s .*/\1/p' "$TMPD/ref-train.txt")
    if diff "$TMPD/curve-c.txt" "$TMPD/curve-ref.txt" >"$TMPD/curve.diff" 2>&1; then
        printf 'Both runs printed the same curve, line for line: the two servers\n'
        printf 'dealt the same ladder and paid the same coins, so what is left\n'
        printf 'between them is the cost of serving one step.\n'
        printf '\n'
        printf '  arcade/bandit.c          %8s steps/s   C, one core, no framework\n' "$_rate_c"
        printf '  interop/bandit_env.py    %8s steps/s   uvicorn, FastAPI, pydantic\n' "$_rate_p"
        if [ -n "$_rate_c" ] && [ -n "$_rate_p" ] && [ "$_rate_p" -gt 0 ] 2>/dev/null; then
            printf '  ratio                    %8s x         same game, same client, same wire\n' \
                "$(awk -v a="$_rate_c" -v b="$_rate_p" 'BEGIN { printf "%.1f", a / b }')"
        fi
        printf '\n'
        printf 'That ratio compares two IMPLEMENTATIONS of one game, not two\n'
        printf 'algorithms and not two projects. One client, one connection, one\n'
        printf 'request in flight at a time: it is latency, not saturation, and\n'
        printf 'the reference is doing general work — validating any environment\n'
        printf 'against a schema — that a single hand-written C env does not do.\n'
    else
        printf 'The two runs did NOT print the same curve, so no ratio is printed:\n'
        printf 'the port in interop/bandit_env.py has drifted from arcade/bandit.c\n'
        printf 'and the two servers are no longer playing the same game.\n'
        printf '\n'
        cat "$TMPD/curve.diff"
    fi
    return 0
}

# --- modes --------------------------------------------------------------------

MODE=${1:-}
[ $# -ge 1 ] && shift

case "$MODE" in
play)
    if [ $# -lt 2 ]; then
        printf 'usage: BIN=... sh tools/arcade.sh play GAME PORT [train args]\n' >&2
        exit 2
    fi
    GAME=$1
    PORT=$2
    shift 2
    need "$BIN/$GAME"
    need "$TRAIN"
    need "$PROBE"
    TMPD=$(mktemp -d "${TMPDIR:-/tmp}/oearcade.XXXXXX") || exit 1
    game_block "$GAME" "$PORT" "$@" || exit 1
    exit 0
    ;;
play-task)
    if [ $# -lt 2 ]; then
        printf 'usage: BIN=... sh tools/arcade.sh play-task TASK PORT [synthlab args]\n' >&2
        exit 2
    fi
    GAME=$1
    PORT=$2
    shift 2
    need "$BIN/$GAME"
    need "$SYNTHLAB"
    need "$PROBE"
    TMPD=$(mktemp -d "${TMPDIR:-/tmp}/oearcade.XXXXXX") || exit 1
    task_block "$GAME" "$PORT" "$@" || exit 1
    exit 0
    ;;
record)
    OUT=${1:-arcade/recordings.txt}
    GAMES=${GAMES:-'bandit cartpole snake g2048 wordle blackjack maze pong connect4 kuhn'}
    PORTS=${PORTS:-'8801 8802 8803 8804 8805 8806 8807 8808 8809 8810'}
    TASKS=${TASKS:-'dyna inducto logic filtro'}
    TASK_PORTS=${TASK_PORTS:-'8821 8822 8823 8824'}
    need "$TRAIN"
    need "$SYNTHLAB"
    need "$PROBE"
    for g in $GAMES $TASKS; do need "$BIN/$g"; done
    TMPD=$(mktemp -d "${TMPDIR:-/tmp}/oearcade.XXXXXX") || exit 1
    ;;
*)
    printf 'usage: sh tools/arcade.sh play GAME PORT [args]\n' >&2
    printf '       sh tools/arcade.sh play-task TASK PORT [args]\n' >&2
    printf '       sh tools/arcade.sh record [OUT]\n' >&2
    exit 2
    ;;
esac

# --- record -------------------------------------------------------------------
# Everything below happens once, into $OUT. The file opens with the context a
# steps/s figure is meaningless without — machine, compiler, build — because
# the whole page rests on numbers measured here and a reader is owed the
# conditions. It is written to a temporary file and moved into place, so an
# interrupted recording cannot leave the site quoting half a run.

TOTAL_FAIL=0
NEW=$TMPD/recordings.txt

{
    printf '=== arcade recordings ==========================================================\n'
    printf '\n'
    printf 'Recorded by `make record-arcade`, from the real binaries. Every number on\n'
    printf 'site/arcade.html is a line of this file; `make site` refuses any transcript\n'
    printf 'line on that page this file does not contain. Do not hand-edit — re-record.\n'
    printf '\n'
    printf 'Each server is started on a pinned loopback port, met first by oe_probe (which\n'
    printf 'prints every byte of an exchange and knows nothing about any of them) and then\n'
    printf 'by a client over a real WebSocket: `train` for the ten games, `synthlab` for\n'
    printf 'the four synth-lab task servers. Seed %s throughout, so the runs replay; the\n' "$SEED"
    printf 'wall-clock figures are measured and therefore move.\n'
    printf '\n'
    printf 'Four sections at the end have a judge that is not ours: the reference\n'
    printf 'project'"'"'s own conformance validator run against three of the games; the four\n'
    printf 'task servers parsed under the grammar of the datasets they replicate; those\n'
    printf 'same four run against a battery of cheap solvers, with the published rows\n'
    printf 'scored beside them and the charter'"'"'s pre-registered bars graded; and the\n'
    printf 'same trainer pointed at one game served two ways — arcade/bandit.c, and\n'
    printf 'interop/bandit_env.py on the reference'"'"'s FastAPI stack. All four skip, in\n'
    printf 'writing, when what they need is absent.\n'
    printf '\n'
    printf 'date      %s\n' "$(date -u '+%Y-%m-%d')"
    printf 'host      %s\n' "$(uname -srm)"
    printf 'compiler  %s\n' "$(${CC:-cc} --version 2>/dev/null | head -1)"
    printf 'build     make — release, -O2, one core, no GPU\n'
    # THE FILE STATES ITS OWN ROSTER SIZE, because this file is the producer of
    # that number everywhere else: tools/site.py counts the `--- <name> ---`
    # blocks below and refuses any page, README or link preview whose count
    # disagrees. Printing it here means the count a reader meets at the top of
    # the recording and the count the guard derives from the bottom of it are
    # the same arithmetic.
    printf 'servers   %s — ten games driven by `train`, four synth-lab tasks by `synthlab`\n' \
        "$(printf '%s\n' $GAMES $TASKS | grep -c .)"
    printf '\n'
    printf '$ make arcade\n'
    # --no-print-directory because the printed command has to produce the
    # printed output. This script is itself run BY make, so a bare `make arcade`
    # here emits `make[1]: Entering directory ...` — two lines a reader typing
    # `make arcade` at a shell never sees, and two lines site/arcade.html could
    # not quote without either inventing a cut or printing make's bookkeeping
    # as though it were the arcade's.
    ${MAKE:-make} --no-print-directory arcade 2>&1
    printf '\n'
} > "$NEW"

# Positional pairing: the Nth game gets the Nth port. Both lists come from the
# Makefile, which is where the pins are written down.
i=1
for g in $GAMES; do
    p=$(printf '%s\n' $PORTS | sed -n "${i}p")
    if [ -z "$p" ]; then
        printf 'arcade: no port for %s (GAMES and PORTS must pair up)\n' "$g" >&2
        exit 1
    fi
    printf 'arcade: recording %s on port %s\n' "$g" "$p" >&2
    {
        printf -- '--- %s %s\n' "$g" \
            '--------------------------------------------------------'
        printf '\n'
    } >> "$NEW"
    if game_block "$g" "$p" >> "$NEW"; then
        printf '\n' >> "$NEW"
    else
        TOTAL_FAIL=1
        break
    fi
    i=$((i + 1))
done

# THE WING RECORDS IN THE SAME LOOP SHAPE AND WITH THE SAME SEPARATOR, because
# site/arcade.html's own guard reads `--- <name> ---` to decide which servers
# the recording knows about, and a section that named itself differently would
# be a plate the page could publish with nothing behind it. What differs is one
# word: the client is $SYNTHLAB.
i=1
for g in $TASKS; do
    [ "$TOTAL_FAIL" -eq 0 ] || break
    p=$(printf '%s\n' $TASK_PORTS | sed -n "${i}p")
    if [ -z "$p" ]; then
        printf 'arcade: no port for %s (TASKS and TASK_PORTS must pair up)\n' "$g" >&2
        exit 1
    fi
    printf 'arcade: recording %s on port %s\n' "$g" "$p" >&2
    {
        printf -- '--- %s %s\n' "$g" \
            '--------------------------------------------------------'
        printf '\n'
    } >> "$NEW"
    if task_block "$g" "$p" >> "$NEW"; then
        printf '\n' >> "$NEW"
    else
        TOTAL_FAIL=1
        break
    fi
    i=$((i + 1))
done

if [ "$TOTAL_FAIL" -ne 0 ]; then
    printf 'arcade: recording FAILED; %s is unchanged\n' "$OUT" >&2
    exit 1
fi

# The three sections whose judge is not this repository's. None can fail the
# recording: a missing virtualenv is a missing peer, not a broken arcade, and
# each says so in the file instead of in an exit status.
printf 'arcade: recording the reference validator on bandit, snake and connect4\n' >&2
{
    printf -- '--- the reference validator, on three of them %s\n' \
        '------------------'
    printf '\n'
} >> "$NEW"
validate_block "$(printf '%s\n' $PORTS | sed -n 1p)" \
               "$(printf '%s\n' $PORTS | sed -n 3p)" \
               "$(printf '%s\n' $PORTS | sed -n 9p)" >> "$NEW"

printf 'arcade: recording the synth-lab grammar parity on ports %s\n' "$TASK_PORTS" >&2
{
    printf -- '--- the synth lab, under the grammar of the datasets %s\n' \
        '------------'
    printf '\n'
} >> "$NEW"
parity_block "$(printf '%s\n' $TASK_PORTS | sed -n 1p)" \
             "$(printf '%s\n' $TASK_PORTS | sed -n 2p)" \
             "$(printf '%s\n' $TASK_PORTS | sed -n 3p)" \
             "$(printf '%s\n' $TASK_PORTS | sed -n 4p)" >> "$NEW"

# The battery, after parity and on its own ports, because the two sections judge
# different things about the same four servers: parity says the text parses like
# a published row, the battery says the text is worth parsing.
printf 'arcade: recording the exploit battery on ports 9821-9824\n' >&2
{
    printf -- '--- the synth lab, against cheap solvers %s\n' \
        '-----------------------'
    printf '\n'
} >> "$NEW"
if ! battery_block >> "$NEW"; then
    printf 'arcade: recording FAILED at the battery; %s is unchanged\n' "$OUT" >&2
    exit 1
fi

# The ratio section, last, because it reads the bandit block above it.
printf 'arcade: recording the reference-stack comparison on port %s\n' "$PORT_REF" >&2
{
    printf -- '--- the same game on the reference stack %s\n' \
        '-----------------------'
    printf '\n'
} >> "$NEW"
ref_block "$NEW" >> "$NEW"

mv "$NEW" "$OUT" || exit 1
printf 'arcade: recorded %s servers -> %s (%s lines)\n' \
    "$(printf '%s\n' $GAMES $TASKS | grep -c .)" "$OUT" "$(grep -c '' "$OUT")"
if [ "$BATTERY_FAIL" -ne 0 ]; then
    printf 'arcade: RED — a pre-registered bar failed; the rows are in %s\n' "$OUT" >&2
    exit 1
fi
if [ "$PARITY_FAIL" -ne 0 ]; then
    printf 'arcade: RED — the parity prover failed; the section is in %s\n' "$OUT" >&2
    exit 1
fi
exit 0
