#!/bin/sh
# =============================================================================
# tools/arcade.sh — run the arcade, and record it.
#
# WHAT THIS IS      The two ways the ten arcade games are ever run by a
#                   target. `play` starts one game on a loopback port, trains
#                   against it over a real WebSocket, prints the curve and
#                   stops the server. `record` does that for all ten, plus
#                   one hand-driven episode each, and writes the whole session
#                   to arcade/recordings.txt.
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
#   BIN=... GAMES='bandit ...' PORTS='8801 ...' sh tools/arcade.sh record OUT
#
# Exit status: 0 when every game ran and every trainer exited 0.
# =============================================================================

set -u

cd "$(dirname "$0")/.." || exit 1
ROOT=$(pwd)

BIN=${BIN:-build/rel/bin}
PROBE=$BIN/oe_probe
TRAIN=$BIN/train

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
HAND_STEPS=${HAND_STEPS:-3}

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
    *)         printf '{}' ;;
    esac
}

# Extra oe_probe flags, per game. Empty for nine of the ten; see above.
hand_flags() {
    case "$1" in
    kuhn) printf -- ' --past-done' ;;
    *)    printf '' ;;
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

# --- the block one game contributes ------------------------------------------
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

game_block() {
    _game=$1
    _port=$2
    shift 2

    start_game "$_game" "$_port"

    printf '$ %s/%s --host 127.0.0.1 --port %s &\n' "$BIN" "$_game" "$_port"
    printf '\n'

    _act=$(hand_action "$_game")
    _flags=$(hand_flags "$_game")
    printf "\$ %s http://127.0.0.1:%s --episode --steps %s --action '%s'%s | grep '^[<>][<>] {'\n" \
        "$PROBE" "$_port" "$HAND_STEPS" "$_act" "$_flags"
    # shellcheck disable=SC2086
    "$PROBE" "http://127.0.0.1:$_port" --episode --steps "$HAND_STEPS" \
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
        "$TRAIN" "$_game" "$_port" "$SEED" "$(printf ' %s' "$@" | sed 's/^ $//')"
    "$TRAIN" "$_game" "http://127.0.0.1:$_port" --seed "$SEED" "$@"
    _rc=$?
    stop_game
    if [ "$_rc" -ne 0 ]; then
        printf 'arcade: train %s exited %d\n' "$_game" "$_rc" >&2
        return 1
    fi
    return 0
}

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
record)
    OUT=${1:-arcade/recordings.txt}
    GAMES=${GAMES:-'bandit cartpole snake g2048 wordle blackjack maze pong connect4 kuhn'}
    PORTS=${PORTS:-'8801 8802 8803 8804 8805 8806 8807 8808 8809 8810'}
    need "$TRAIN"
    need "$PROBE"
    for g in $GAMES; do need "$BIN/$g"; done
    TMPD=$(mktemp -d "${TMPDIR:-/tmp}/oearcade.XXXXXX") || exit 1
    ;;
*)
    printf 'usage: sh tools/arcade.sh play GAME PORT [args] | record [OUT]\n' >&2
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
    printf 'Each game is started on a pinned loopback port, met first by oe_probe (which\n'
    printf 'prints every byte of an exchange and knows nothing about any game) and then\n'
    printf 'by the trainer, which learns over a real WebSocket. Seed %s throughout, so the\n' "$SEED"
    printf 'games replay; the wall-clock figures are measured and therefore move.\n'
    printf '\n'
    printf 'Two sections at the end have a judge that is not ours: the reference\n'
    printf 'project'"'"'s own conformance validator run against three of the games, and the\n'
    printf 'same trainer pointed at one game served two ways — arcade/bandit.c, and\n'
    printf 'interop/bandit_env.py on the reference'"'"'s FastAPI stack. Both skip, in\n'
    printf 'writing, when the reference virtualenv is absent.\n'
    printf '\n'
    printf 'date      %s\n' "$(date -u '+%Y-%m-%d')"
    printf 'host      %s\n' "$(uname -srm)"
    printf 'compiler  %s\n' "$(${CC:-cc} --version 2>/dev/null | head -1)"
    printf 'build     make — release, -O2, one core, no GPU\n'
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

if [ "$TOTAL_FAIL" -ne 0 ]; then
    printf 'arcade: recording FAILED; %s is unchanged\n' "$OUT" >&2
    exit 1
fi

# The two sections whose judge is upstream's code. Neither can fail the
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

# The ratio section, last, because it reads the bandit block above it.
printf 'arcade: recording the reference-stack comparison on port %s\n' "$PORT_REF" >&2
{
    printf -- '--- the same game on the reference stack %s\n' \
        '-----------------------'
    printf '\n'
} >> "$NEW"
ref_block "$NEW" >> "$NEW"

mv "$NEW" "$OUT" || exit 1
printf 'arcade: recorded %s games -> %s (%s lines)\n' \
    "$(printf '%s\n' $GAMES | grep -c .)" "$OUT" "$(grep -c '' "$OUT")"
exit 0
