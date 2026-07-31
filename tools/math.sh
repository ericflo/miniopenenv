#!/bin/sh
# Run and record the eight text-first math environments.
#
# `play` starts one server, shows one deliberately wrong hand episode, runs
# mathlab's independent solver and adversarial checks, then stops the server.
# `record` repeats that block for all eight and atomically replaces the named
# recording. The server's own output stays out of the transcript so scheduling
# cannot reorder committed lines.

set -u

cd "$(dirname "$0")/.." || exit 1

BIN=${BIN:-build/rel/bin}
PROBE=$BIN/oe_probe
MATHLAB=$BIN/mathlab
SEED=${SEED:-7}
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
        printf 'math: %s is not built. Run `make math` first.\n' "$1" >&2
        exit 1
    fi
}

start_server() {
    _name=$1
    _port=$2

    if "$PROBE" "http://127.0.0.1:$_port" --health >/dev/null 2>&1; then
        printf 'math: something already answers on port %s.\n' "$_port" >&2
        exit 1
    fi
    "$BIN/$_name" --host 127.0.0.1 --port "$_port" >"$TMPD/$_name.log" 2>&1 &
    PID=$!
    _tries=0
    while [ "$_tries" -lt 100 ]; do
        if ! kill -0 "$PID" 2>/dev/null; then
            printf 'math: %s exited before it listened:\n' "$_name" >&2
            cat "$TMPD/$_name.log" >&2
            exit 1
        fi
        "$PROBE" "http://127.0.0.1:$_port" --health >/dev/null 2>&1 && return 0
        _tries=$((_tries + 1))
    done
    printf 'math: %s never answered on port %s:\n' "$_name" "$_port" >&2
    cat "$TMPD/$_name.log" >&2
    exit 1
}

stop_server() {
    _pid=$PID
    PID=''
    [ -n "$_pid" ] && kill "$_pid" 2>/dev/null
    [ -n "$_pid" ] && wait "$_pid" 2>/dev/null
    return 0
}

one_block() {
    _name=$1
    _port=$2
    shift 2

    start_server "$_name" "$_port"
    printf '%s\n\n' "--- $_name --------------------------------------------------------"
    printf '$ %s/%s --host 127.0.0.1 --port %s &\n\n' "$BIN" "$_name" "$_port"
    printf "\$ %s http://127.0.0.1:%s --episode --steps 1 --action " \
        "$PROBE" "$_port"
    printf "'{\"answer\":\"FINAL: 0\"}' | grep '^[<>][<>] {'\n"
    "$PROBE" "http://127.0.0.1:$_port" --episode --steps 1 \
        --action '{"answer":"FINAL: 0"}' >"$TMPD/probe.txt" 2>&1
    _rc=$?
    if [ "$_rc" -ne 0 ]; then
        cat "$TMPD/probe.txt" >&2
        stop_server
        return 1
    fi
    if ! grep '^[<>][<>] {' "$TMPD/probe.txt"; then
        printf 'math: oe_probe produced no episode frames for %s\n' "$_name" >&2
        stop_server
        return 1
    fi
    printf '\n$ %s %s http://127.0.0.1:%s --seed %s%s\n' \
        "$MATHLAB" "$_name" "$_port" "$SEED" \
        "$(printf ' %s' "$@" | sed 's/^ $//')"
    "$MATHLAB" "$_name" "http://127.0.0.1:$_port" --seed "$SEED" "$@"
    _rc=$?
    stop_server
    return "$_rc"
}

MODE=${1:-}
[ $# -gt 0 ] && shift

case "$MODE" in
play)
    if [ $# -lt 2 ]; then
        printf 'usage: tools/math.sh play NAME PORT [mathlab args]\n' >&2
        exit 2
    fi
    need "$BIN/$1"
    need "$PROBE"
    need "$MATHLAB"
    TMPD=$(mktemp -d "${TMPDIR:-/tmp}/oemath.XXXXXX") || exit 1
    one_block "$@" || exit 1
    ;;
record)
    if [ $# -ne 1 ]; then
        printf 'usage: NAMES="..." PORTS="..." tools/math.sh record OUT\n' >&2
        exit 2
    fi
    OUT=$1
    NAMES=${NAMES:-'measure algebra change space discrete chance evidence reason'}
    PORTS=${PORTS:-'8831 8832 8833 8834 8835 8836 8837 8838'}
    need "$PROBE"
    need "$MATHLAB"
    TMPD=$(mktemp -d "${TMPDIR:-/tmp}/oemath.XXXXXX") || exit 1
    : >"$TMPD/recording"
    _first=yes
    # shellcheck disable=SC2086
    set -- $PORTS
    for _name in $NAMES; do
        [ $# -gt 0 ] || {
            printf 'math: fewer ports than names\n' >&2
            exit 1
        }
        need "$BIN/$_name"
        if [ "$_first" = no ]; then
            printf '\n' >>"$TMPD/recording"
        fi
        _first=no
        one_block "$_name" "$1" >>"$TMPD/recording" || exit 1
        shift
    done
    [ $# -eq 0 ] || {
        printf 'math: more ports than names\n' >&2
        exit 1
    }
    mv "$TMPD/recording" "$OUT"
    printf 'math: wrote %s\n' "$OUT"
    ;;
*)
    printf 'usage: tools/math.sh play NAME PORT [args]\n' >&2
    printf '       NAMES="..." PORTS="..." tools/math.sh record OUT\n' >&2
    exit 2
    ;;
esac
