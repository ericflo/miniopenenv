#!/bin/sh
# =============================================================================
# tools/coverage.sh — read a --coverage build's gcov data two ways.
#
#   report OBJDIR   per-file LINE coverage for the library, printed ASCENDING
#                   (worst first). This is what `make coverage` shows, and it is
#                   a measurement, never a gate.
#   funcs  OBJDIR   one line per instrumented library function:
#                       RAN   <execpercent> <function> <source>
#                       ZERO  0.00          <function> <source>
#                   which is what tools/check.sh reads to decide whether every
#                   PUBLIC function actually executed, not merely linked.
#
# WHY A SCRIPT AND NOT A MAKE RECIPE. The gcov invocation is the same for both
# callers — the same objects, the same source list, the same parsing — and the
# every-function RULE needs it as much as the human REPORT does. One place to be
# right about how gcov is spelled is one place to fix when it changes.
#
# POSIX sh, no bashisms, no `grep -P`. gcov itself is the only tool assumed, and
# the callers check for it: this script prints nothing and exits 2 if gcov is
# absent or the coverage tree has no data, so a caller can tell "no gcov" and
# "no run yet" apart from a real answer.
# =============================================================================
set -u

cmd=${1:-report}
OBJDIR=${2:-build/cov}

command -v gcov >/dev/null 2>&1 || exit 2

# The library sources only. envs/, tour/, examples/ and tests/ are exercised as
# programs, not shipped, so their line coverage is noise in this report and their
# functions are not the public surface the every-function rule is about.
srcs=$(find src -type f -name '*.c' 2>/dev/null | sort)
[ -n "$srcs" ] || exit 2

# Is there any run data at all? .gcno appears at compile, .gcda only after the
# suite has run. No .gcda means "built coverage but never ran it".
have_data=$(find "$OBJDIR" -name '*.gcda' 2>/dev/null | head -1)
[ -n "$have_data" ] || exit 2

# gcov writes .gcov files into the current directory; run it in a scratch dir so
# the tree stays clean, then throw the scratch away.
WORK=$(mktemp -d "${TMPDIR:-/tmp}/oecov.XXXXXX") || exit 2
trap 'rm -rf "$WORK"' EXIT HUP INT TERM

# gcov -o wants the directory the .gcno/.gcda live in, which mirrors the source
# path under OBJDIR: src/wire/foo.c -> OBJDIR/src/wire/{foo.gcno,foo.gcda}.
run_gcov() {                              # run_gcov EXTRAFLAGS SOURCE
    _flags=$1; _src=$2
    _dir=$OBJDIR/$(dirname "$_src")
    [ -f "$_dir/$(basename "${_src%.c}").gcno" ] || return 1
    ( cd "$WORK" && gcov -n $_flags -o "$OE_ABS/$_dir" "$OE_ABS/$_src" 2>/dev/null )
}
OE_ABS=$(pwd)

case "$cmd" in
report)
    # One `file pct lines` row per source, sorted ascending on pct. gcov prints
    #   File '.../src/wire/foo.c'
    #   Lines executed:73.20% of 209
    # and we pair the two lines. A source with no .gcda (never entered) reports
    # as 0.00% so it sorts to the top, which is the point of "worst first".
    for s in $srcs; do
        out=$(run_gcov '' "$s") || continue
        pct=$(printf '%s\n' "$out" \
              | sed -n 's/^Lines executed:\([0-9.]*\)% of \([0-9]*\)/\1 \2/p' \
              | head -1)
        [ -n "$pct" ] || pct="0.00 0"
        printf '%s %s\n' "$s" "$pct"
    done | sort -k2 -n | awk '
        BEGIN {
            printf "%-34s %8s %7s\n", "FILE", "LINE%", "LINES"
            printf "%s\n", "---------------------------------------------------------"
        }
        { printf "%-34s %7.2f%% %7d\n", $1, $2, $3
          tot += $3; cov += $3 * $2 / 100 }
        END {
            printf "%s\n", "---------------------------------------------------------"
            if (tot > 0) printf "%-34s %7.2f%% %7d\n", "TOTAL (library)", cov * 100 / tot, tot
        }'
    ;;
funcs)
    # gcov -f prints, per function:
    #   Function 'oe_server_tick'
    #   Lines executed:88.00% of 25
    # A function that never ran shows 0.00%. `sed` normalises the two spellings
    # into `FN <name>` / `LE <pct>` lines first — the single quote gcov wraps a
    # name in is a literal inside the double-quoted sed script and never reaches
    # awk — and awk then pairs them into one line per function.
    for s in $srcs; do
        out=$(run_gcov '-f' "$s") || continue
        printf '%s\n' "$out" | sed -n "
            s/^Function '\(.*\)'\$/FN \1/p
            s/^Lines executed:\([0-9.]*\)%.*/LE \1/p
        " | awk -v src="$s" '
            /^FN / { name = substr($0, 4); next }
            /^LE / {
                p = substr($0, 4)
                if (name == "") next
                if (p + 0 == 0) printf "ZERO  %-6s %s %s\n", "0.00", name, src
                else            printf "RAN   %-6s %s %s\n", p,      name, src
                name = ""
            }'
    done
    ;;
*)
    echo "usage: coverage.sh {report|funcs} [objdir]" >&2
    exit 2
    ;;
esac
