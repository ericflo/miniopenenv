#!/bin/sh
# =============================================================================
# tools/check-negative.sh — prove every rule in tools/check.sh actually FIRES.
#
# WHAT THIS IS      The negative image of `make check`. For each rule, it injects
#                   the one violation that rule guards against, runs check.sh,
#                   and asserts the rule now FAILS by name. Then it reverts and
#                   moves to the next.
# WHAT THIS IS NOT  Part of `make check`. It mutates the tree dozens of times and
#                   runs the whole gate for each — minutes, not milliseconds — so
#                   it is a MANUAL target, `make check-negative`, exactly like the
#                   mutation sweep. Nothing in the hermetic gate depends on it.
#
# THE DESIGN CONSTRAINT IS THE PROBE'S SILENT-ZERO INCIDENT. A rule that greps
# for a shape the tree never took passes forever while checking nothing — the
# `[0-9]+ cases` rule saw none of the word-form drift, and reported green. A
# check that can only ever pass is worse than no check, because its green is
# read as evidence. So this file's OWN failure mode is the one it hunts: if an
# injection does NOT make its target rule fail, that is an ANCHOR-MISS, and an
# anchor-miss is a LOUD failure of check-negative — the injection is wrong, or
# the rule is silently passing, and either way a human must look.
#
# WHAT IS OUT OF SCOPE IS LISTED, NOT FAKED. A handful of rules cannot be driven
# to failure by a localized edit to the tree — the fuzz replay needs a committed
# crashing seed and a rebuilt target; the NDEBUG-layout probe's violation IS an
# ifdef'd struct field, which is the defect it describes rather than an injection
# of it; the tag-row extractor's negative test is reverting tools/gendocs.sh, not
# touching the tree. Those appear in the OUT-OF-SCOPE table below with the reason,
# so the reader sees a decision and not a gap.
#
# Usage:
#   sh tools/check-negative.sh            run the whole table
#   sh tools/check-negative.sh <substr>   run only rows whose rule matches substr
# =============================================================================
set -u

cd "$(dirname "$0")/.." || exit 1
CC=${CC:-cc}
CC_PROG=${CC%% *}
FILTER=${1:-}

WORK=$(mktemp -d "${TMPDIR:-/tmp}/oeneg.XXXXXX") || exit 1
trap 'rm -rf "$WORK"' EXIT HUP INT TERM

PROBED=0
HITS=0
MISSES=0
OOS=0

# --- the machinery -----------------------------------------------------------

# Run check.sh, leaving its output in $WORK/out and its status in $WORK/rc.
run_check() {
    CC="$CC" sh tools/check.sh > "$WORK/out" 2>&1
    printf '%s' $? > "$WORK/rc"
}

# Did a FAIL line naming this rule appear? -F so a rule name with parens or a
# slash is matched literally.
rule_failed() {                            # rule_failed SUBSTR
    grep '^FAIL  ' "$WORK/out" | grep -Fq -- "$1"
}

# The whole probe: back up the files a row touches, call its injection function,
# (optionally) rebuild, run check.sh, judge, then restore byte-for-byte.
probe() {                                  # probe SUBSTR "FILES" REBUILD INJECT_FN
    _sub=$1; _files=$2; _rebuild=$3; _fn=$4
    if [ -n "$FILTER" ]; then
        case "$_sub" in *"$FILTER"*) ;; *) return ;; esac
    fi
    PROBED=$((PROBED + 1))

    _i=0
    for _f in $_files; do
        _i=$((_i + 1))
        cp "$_f" "$WORK/bak.$_i" || { echo "cannot back up $_f"; exit 1; }
    done

    "$_fn"                                 # inject the violation
    [ "$_rebuild" = 1 ] && make >/dev/null 2>&1

    run_check
    _rc=$(cat "$WORK/rc")
    _nfail=$(grep -c '^FAIL  ' "$WORK/out")

    if rule_failed "$_sub"; then
        _res=HIT; HITS=$((HITS + 1))
    else
        _res=MISS; MISSES=$((MISSES + 1))
    fi

    _i=0
    for _f in $_files; do
        _i=$((_i + 1))
        cp "$WORK/bak.$_i" "$_f"
    done
    [ "$_rebuild" = 1 ] && make >/dev/null 2>&1

    if [ "$_res" = HIT ]; then
        printf '  HIT   %-58s (%s rule[s] fired)\n' "$_sub" "$_nfail"
    else
        printf '  MISS  %-58s <-- ANCHOR-MISS\n' "$_sub"
        printf '        injected the violation; check.sh rc=%s and this rule still passed.\n' "$_rc"
        printf '        rules that DID fail: %s\n' \
            "$(grep '^FAIL  ' "$WORK/out" | sed 's/^FAIL  //' | tr '\n' ';' | sed 's/;$//')"
        printf '        this is check-negative failing itself: the injection is wrong, or the rule is blind.\n'
    fi
}

oos() {                                    # oos RULE REASON
    OOS=$((OOS + 1))
    printf '  OOS   %-58s %s\n' "$1" "$2"
}

# Insert TEXT into a public header BEFORE its include-guard #endif, so the
# compiler (not just grep) sees it. Used for the C++ and link/execute rows.
hins() {                                   # hins FILE TEXT
    awk -v ins="$2" '
        /#endif \/\* OPENENV_OPENENV_H \*\// && !d { print ins; d = 1 }
        { print }
    ' "$1" > "$WORK/hins" && cat "$WORK/hins" > "$1"
}

# --- the injections ----------------------------------------------------------
# Each writes exactly one violation. Grep-based rules take a comment appended to
# a file (grep sees a comment as text); structure/compile rules take real code.

inj_nul()        { printf 'x\000y\n' >> tests/t_bytes.c; }
inj_banned()     { printf '/* neg: strcpy( */\n' >> src/proto/openapi.c; }
inj_ctype()      { printf '/* neg: #include <ctype.h> */\n' >> src/proto/openapi.c; }
inj_goto()       { printf '/* neg: goto neg_label; */\n' >> src/proto/openapi.c; }
inj_alloc()      { printf '/* neg: malloc( */\n' >> src/proto/openapi.c; }
inj_oetry()      { printf '/* neg: OE_TRY( */\n' >> src/proto/openapi.c; }
inj_tierA()      { printf '/* neg: observation */\n' >> src/wire/base64.c; }
inj_tierB()      { printf '/* neg wire path: "/reset */\n' >> src/wire/base64.c; }
inj_ftm()        { printf '/* neg: _GNU_SOURCE */\n' >> include/openenv/openenv.h; }
inj_posix()      { printf '/* neg: #include <unistd.h> */\n' >> include/openenv/openenv.h; }
inj_hdrstd()     { printf '#error CHECKNEG_PROBE\n' >> tests/counter_env.h; }
inj_cxx()        { hins include/openenv/openenv.h 'typedef int class;'; }
inj_symns()      { printf 'void checkneg_leaked_symbol(void);\nvoid checkneg_leaked_symbol(void){}\n' >> src/wire/base64.c; }
inj_errenum()    { awk '{ print } /OE_OK[ ]*=[ ]*0,/ && !d { print "    OE_NEG_PROBE_ONLY_HERE = -12321,"; d=1 }' src/wire/err.h > "$WORK/e" && cat "$WORK/e" > src/wire/err.h; }
inj_echo()       { printf '/* neg: oe_arena */\n' >> envs/echo.c; }
inj_echotools()  { printf '/* neg: oe_arena */\n' >> envs/echo_tools.c; }
inj_citedoc()    { printf '/* neg: docs/NOPE_PROBE.md */\n' >> src/proto/openapi.c; }
inj_citesec()    { printf '/* neg: PROTOCOL.md section 99.99 */\n' >> src/proto/openapi.c; }
inj_stub()       { printf 'Stub: injected probe\n' >> docs/PROTOCOL.md; }
inj_guard()      { sed 's/OE_STR_DEFINED/OE_STRNEGGUARD/g' src/wire/str.h > "$WORK/s" && cat "$WORK/s" > src/wire/str.h; }
inj_protoOS()    { printf '/* neg: #include <unistd.h> */\n' >> src/proto/openapi.c; }
inj_protosys()   { printf '/* neg call: read( */\n' >> src/proto/openapi.c; }
inj_protostat()  { printf 'static int oe_neg_probe_writable_static;\n' >> src/proto/openapi.c; }
inj_hdrcite()    { printf '/* neg: src/proto/nope_probe.c */\n' >> include/openenv/openenv.h; }
inj_pathline()   { printf '/* neg: src/proto/value.c:999999 */\n' >> src/proto/openapi.c; }
inj_halftag()    { printf '\ntypedef struct {\n    int a;\n    int b; /* [WIRE] */\n} oe_neg_half_tagged;\n' >> src/wire/base64.c; }
inj_gendocs()    { printf '| `neg` | `src/wire/base64.c:1` | injected stale row |\n' >> docs/BOUNDARY.md; }
inj_links()      { hins include/openenv/openenv.h 'void oe_neg_links_probe(void);'; }
inj_executes()   { hins include/openenv/openenv.h 'void oe_neg_exec_probe(void);'; }
inj_wcfile()     { printf 'It is a 99999 lines of C against 109 lines of Python file.\n' >> tour/README.md; }
inj_envswc()     { sed 's|\(wc -l envs/\*\.c[[:space:]]*#[[:space:]]*\)[0-9]\{1,\}|\19999|' envs/README.md > "$WORK/r" && cat "$WORK/r" > envs/README.md; }
inj_caps()       { printf '#define OE_NEG_PROBE_UNREFERENCED_CAP 1\n' >> src/wire/limits.h; }
inj_read()       { printf '/* neg: READ:99 */\n' >> src/proto/openapi.c; }
inj_dockport()   { sed 's/CMD \["--port", "8000"\]/CMD ["--port", "9999"]/' Dockerfile > "$WORK/d" && cat "$WORK/d" > Dockerfile; }
inj_version()    { sed 's/return "0.1.0";/return "9.9.9";/' src/proto/value.c > "$WORK/v" && cat "$WORK/v" > src/proto/value.c; }

# Derived-number rows: append one sentence that states a WRONG number in the
# shape the pin looks for. The file's real occurrence still matches; the injected
# one does not, so the pin fails — and this needs no knowledge of the exact prose
# already there.
inj_corpuscount(){ printf 'This tree has 99999 captured cases.\n' >> README.md; }
inj_perkind()    { printf 'Across 99999 captured HTTP responses.\n' >> README.md; }
inj_manifest()   { grep -v '^fastmcp==' interop/requirements.txt > "$WORK/req" && cat "$WORK/req" > interop/requirements.txt; }
inj_replayv()    { printf 'There are 99999 divergences.\n' >> docs/PROVENANCE.md; }
inj_checksum()   { printf 'It runs 99999 checks, run twice.\n' >> README.md; }
inj_oracles()    { printf 'There are 99999 live oracles.\n' >> README.md; }
inj_cleanroom()  { printf 'See the 99999 `.py` in the tree.\n' >> README.md; }
inj_measured()   { printf 'It is 999.99 bytes of arena per byte of source.\n' >> README.md; }
inj_rulecount()  { printf 'There are 99999 structural rules here.\n' >> README.md; }
inj_clientproto(){ printf 'It is 99999 statements of client protocol.\n' >> README.md; }

# --- baseline ----------------------------------------------------------------
printf 'check-negative — %s\n\n' "$(pwd)"

if ! command -v "$CC_PROG" >/dev/null 2>&1; then
    echo "check-negative: no compiler ($CC); cannot establish a baseline." >&2
    exit 1
fi

echo "baseline: building, then confirming check.sh is all-green before injecting..."
make >/dev/null 2>&1 || { echo "baseline build failed"; exit 1; }
if command -v gcov >/dev/null 2>&1; then
    make coverage >/dev/null 2>&1   # so the 'every function executes' row has data
    HAVE_COV=1
else
    HAVE_COV=0
fi
run_check
if [ "$(cat "$WORK/rc")" != 0 ]; then
    echo "baseline check.sh is NOT green; a negative test needs a green baseline."
    echo "rules failing now:"
    grep '^FAIL  ' "$WORK/out" | sed 's/^FAIL  /  /'
    exit 1
fi
echo "baseline: check.sh green. Injecting violations one at a time."
echo

# --- the table ---------------------------------------------------------------
#     rule substring (as check.sh prints it)                 files to restore                 rebuild  injection
probe 'sources are text'                                     'tests/t_bytes.c'                0 inj_nul
probe 'banned functions'                                     'src/proto/openapi.c'            0 inj_banned
probe 'banned header <ctype.h>'                              'src/proto/openapi.c'            0 inj_ctype
probe 'no goto'                                              'src/proto/openapi.c'            0 inj_goto
probe 'allocator confined to src/wire/arena.c'              'src/proto/openapi.c'            0 inj_alloc
probe 'OE_TRY only under src/wire/'                          'src/proto/openapi.c'            0 inj_oetry
probe 'tier A: words'                                        'src/wire/base64.c'              0 inj_tierA
probe 'tier B: wire tokens'                                  'src/wire/base64.c'              0 inj_tierB
probe 'public headers define no feature-test macros'        'include/openenv/openenv.h'      0 inj_ftm
probe 'public headers include no POSIX headers'             'include/openenv/openenv.h'      0 inj_posix
probe 'headers compile standalone'                          'tests/counter_env.h'            0 inj_hdrstd
probe 'public headers compile as C++'                       'include/openenv/openenv.h'      0 inj_cxx
probe 'symbol namespace (oe_)'                               'src/wire/base64.c'              1 inj_symns
probe 'oe_err is identical in both headers'                 'src/wire/err.h'                 0 inj_errenum
probe 'envs/echo.c has zero allocator'                      'envs/echo.c'                    0 inj_echo
probe 'envs/echo_tools.c has zero allocator'                'envs/echo_tools.c'              0 inj_echotools
probe 'every citation resolves'                             'src/proto/openapi.c'            0 inj_citedoc
probe 'a citation that names a section resolves'            'src/proto/openapi.c'            0 inj_citesec
probe 'no document under docs/ is a stub'                   'docs/PROTOCOL.md'               0 inj_stub
probe 'types the public header re-spells are guarded apart' 'src/wire/str.h'                 0 inj_guard
probe 'src/proto/ includes no header that reaches the OS'   'src/proto/openapi.c'            0 inj_protoOS
probe 'src/proto/ calls no syscall'                         'src/proto/openapi.c'            0 inj_protosys
probe 'src/proto/ owns no writable file-scope memory'      'src/proto/openapi.c'            0 inj_protostat
probe 'every path an installed header'                      'include/openenv/openenv.h'      0 inj_hdrcite
probe 'every in-repo path:line citation lands inside'       'src/proto/openapi.c'            0 inj_pathline
probe 'an aggregate is tagged at the type level'           'src/wire/base64.c'              0 inj_halftag
probe 'generated docs are current'                          'docs/BOUNDARY.md'               0 inj_gendocs
probe 'every declared public function links'                'include/openenv/openenv.h'      0 inj_links
if [ "$HAVE_COV" = 1 ]; then
    probe 'every public function executes at least once'    'include/openenv/openenv.h'      0 inj_executes
else
    oos 'every public function executes at least once' 'no gcov: the rule itself skips, so it cannot be driven to FAIL here'
fi
probe 'whole-file line counts in prose match wc -l'         'tour/README.md'                 0 inj_wcfile
probe "envs/README.md's wc -l transcript is current"        'envs/README.md'                 0 inj_envswc
probe 'every cap in wire/limits.h is referenced'            'src/wire/limits.h'              0 inj_caps
probe 'the READ: markers are the steps'                     'src/proto/openapi.c'            0 inj_read
probe 'the Dockerfile states one port'                      'Dockerfile'                     0 inj_dockport
probe 'the version is the same in the Makefile'             'src/proto/value.c'              0 inj_version
probe 'the corpus case count in prose'                      'README.md'                      0 inj_corpuscount
probe 'the corpus per-kind split in prose'                  'README.md'                      0 inj_perkind
probe 'every launcher and pin the corpus manifest names'    'interop/requirements.txt'       0 inj_manifest
probe 'the replay verdict in prose'                         'docs/PROVENANCE.md'             0 inj_replayv
probe 'the check sum is stated only where'                  'README.md'                      0 inj_checksum
probe 'the oracle count in prose'                           'README.md'                      0 inj_oracles
probe 'the cleanroom audit counts'                          'README.md'                      0 inj_cleanroom
probe 'the measured constants agree'                        'README.md'                      0 inj_measured
probe 'the rule count in prose'                             'README.md'                      0 inj_rulecount
probe 'the counted client protocol size in prose'           'README.md'                      0 inj_clientproto

# --- out of scope, declared not faked ----------------------------------------
oos "README's line-count transcript is current" \
    'a 10% tolerance on a make lines transcript; the drift it guards is a whole layer, not a localized edit'
oos 'the fuzz oracles and committed seeds replay' \
    'the violation is a committed crashing seed + a rebuilt sanitizer target; the FAIL/SKIP split is guarded by fuzz.sh'
oos 'no struct layout depends on NDEBUG' \
    'the violation IS an #ifdef NDEBUG struct field — authoring the defect, not injecting it; the two-way probe is its own proof'
oos 'no generated tag row is indexed under a type' \
    'its negative test is reverting the tools/gendocs.sh extractor (the four callbacks), which rule 28 catches before this one'

# --- summary -----------------------------------------------------------------
echo
printf 'check-negative: %d probed, %d fired (HIT), %d anchor-miss, %d out of scope.\n' \
    "$PROBED" "$HITS" "$MISSES" "$OOS"
if [ "$MISSES" -ne 0 ]; then
    echo 'check-negative: FAILED — an injection did not make its rule fail. A rule may be silently passing.'
    exit 1
fi
echo 'check-negative: every injected violation was caught by the rule that guards it.'
exit 0
