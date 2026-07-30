#!/bin/sh
# =============================================================================
# tools/check.sh — the mechanical half of code review.
#
# WHAT THIS IS      Every rule in CONVENTIONS.md that a machine can decide.
#                   If a rule is in here it is a fact about the tree; if it is
#                   only in the prose it is an aspiration.
# WHAT THIS IS NOT  A linter. It has no opinions about style — that is
#                   .clang-format's job, and formatting is never a review topic.
#
# POSIX sh only. No `grep -P`, no `sed -i`, no `readlink -f`, no GNU-only
# find/xargs: running this unchanged on another machine — a macOS one — is what
# keeps that honest, and there is no service that does it for you.
#
# Exit status: 0 if every rule holds, 1 otherwise.
# =============================================================================

set -u

cd "$(dirname "$0")/.." || exit 1

CC=${CC:-cc}
# CC may carry flags ("gcc -m32"), which is how the 32-bit leg is spelled.
# `command -v` needs the program alone; the compile commands below want all of
# it, unquoted, so the flags survive.
CC_PROG=${CC%% *}
FAILED=0
TMPD=$(mktemp -d "${TMPDIR:-/tmp}/oecheck.XXXXXX") || exit 1
trap 'rm -rf "$TMPD"' EXIT HUP INT TERM

# --- reporting ---------------------------------------------------------------
#
# The tally is printed at the end because README.md quotes the number of rules,
# and a number in a document that the program does not also print is a number
# nobody re-checks. It counts SKIPS separately for the same reason: a rule whose
# tool is missing did not hold, it did not run, and "all rules hold" must not be
# able to mean "there were none".

PASSED=0
SKIPPED=0

ok()   { PASSED=$((PASSED + 1)); printf 'ok    %s\n' "$1"; }
skip() { SKIPPED=$((SKIPPED + 1)); printf 'skip  %s  (%s)\n' "$1" "$2"; }

fail() {                                  # fail RULE WHY HITS
    printf 'FAIL  %s\n' "$1"
    printf '      why: %s\n' "$2"
    printf '%s\n' "$3" | sed 's/^/      /'
    printf '\n'
    FAILED=$((FAILED + 1))
}

# Source files, newline-separated. `find` over a directory that does not exist
# is not an error here: this script must pass on a tree with no code in it yet.
sources() {
    find "$@" -type f \( -name '*.c' -o -name '*.h' \) 2>/dev/null | sort
}

# grep across a file list, printing file:line:text. The /dev/null argument is
# the portable way to force grep to print filenames when the list has one entry.
hits_for() {                              # hits_for GREPFLAGS PATTERN files...
    flags=$1; pat=$2; shift 2
    for f in "$@"; do
        [ -f "$f" ] && grep $flags "$pat" /dev/null "$f"
    done
}

# check RULE WHY GREPFLAGS PATTERN files...
check() {
    rule=$1; why=$2; flags=$3; pat=$4; shift 4
    if [ $# -eq 0 ]; then skip "$rule" "no files in scope"; return; fi
    h=$(hits_for "$flags" "$pat" "$@")
    if [ -n "$h" ]; then fail "$rule" "$why" "$h"; else ok "$rule"; fi
}

# --- derived numbers: the machinery ------------------------------------------
#
# THE POLICY THESE FOUR HELPERS EXIST TO ENFORCE: a derived count may live in
# prose ONLY where a rule can see it. Section 22 near the bottom of this file is
# where that gets spelled out claim by claim; this is the apparatus.
#
# THE INCIDENT. Four separate times a number some command here produces was
# typed into a document by hand and then drifted away from its producer. The
# fifth time it drifted in nine places at once — README.md's front page,
# site/index.html and docs/PROVENANCE.md's cleanroom audit all stating counts
# their own producers contradicted — and `make check` printed green through all
# of it, because the single rule guarding any of it grepped `[0-9]+ cases`.
# The drift had written `eleven`, `fourteen`, `ninety-one` and `six`: numbers a
# document writes and `[0-9]+` does not match. A rule that matches nothing does
# not fail. It passes, silently, forever.
#
# So three properties below are deliberate, and each one is a hole being closed:
#
#   DIGITS AND WORDS ARE THE SAME THING. `to_num` reads `91`, `ninety-one`,
#   `10,936`, `a hundred and six`, `twelfth` and `128.23` alike. The word forms
#   are not a nicety: they are the shape the drift actually took.
#
#   THE ADJECTIVES ARE SPELLED OUT, NEVER WILDCARDED. Every shape names the
#   words it tolerates between the number and its noun (`91 byte-exact captured
#   cases`). A wildcard gap would read `eight of the fourteen exchanges` as a
#   claim that eight exchanges diverge, and a rule that cries wolf gets deleted
#   by the next person it interrupts — which is worse than no rule, because the
#   deletion is quiet and the number stays.
#
#   A RULE THAT MATCHES NOTHING FAILS. Every file a rule names must state that
#   rule's claim at least once. Deleting the sentence is then a deliberate act
#   — take the file out of the rule's list — rather than a rule going blind
#   while still printing `ok`.

# Number words, for the matcher and for `to_num`. Ordinals are included because
# README.md's provenance paragraph says `the twelfth .py in the tree`, which is
# the same derived count as `git ls-files '*.py' | wc -l` and must move with it.
NUM_ONE='zero|one|two|three|four|five|six|seven|eight|nine|ten|eleven|twelve'
NUM_ONE="$NUM_ONE|thirteen|fourteen|fifteen|sixteen|seventeen|eighteen|nineteen"
NUM_ONE="$NUM_ONE|zeroth|first|second|third|fourth|fifth|sixth|seventh|eighth"
NUM_ONE="$NUM_ONE|ninth|tenth|eleventh|twelfth|thirteenth|fourteenth|fifteenth"
NUM_ONE="$NUM_ONE|sixteenth|seventeenth|eighteenth|nineteenth"
NUM_TEN='twenty|thirty|forty|fifty|sixty|seventy|eighty|ninety'
NUM_TEN="$NUM_TEN|twentieth|thirtieth|fortieth|fiftieth|sixtieth|seventieth"
NUM_TEN="$NUM_TEN|eightieth|ninetieth"
NUM_W="(($NUM_TEN)(-($NUM_ONE))?|$NUM_ONE)"
# `a hundred and six`, `one hundred and six`, `the hundred and six` — all three
# are in the tree, and all three are 106.
NUM_H='(a|the|one|two|three|four|five|six|seven|eight|nine) hundred'
# THE TOKEN EVERY SHAPE BELOW IS BUILT FROM. Digits with thousands separators
# and an optional decimal (the two measured constants are decimals), or a number
# spelled out to ninety-nine, or a hundred-and-something.
NUM="([0-9][0-9,]*(\.[0-9]+)?|$NUM_H( and $NUM_W)?|$NUM_W)"

# to_num PHRASE  ->  the number it means, on stdout; nothing if it means none.
# Decimals pass through as written, so `128.23` compares as a string and this
# script never has to do floating-point arithmetic in `sh`.
to_num() {
    printf '%s' "$1" | awk '
        BEGIN {
            split("zero one two three four five six seven eight nine ten " \
                  "eleven twelve thirteen fourteen fifteen sixteen " \
                  "seventeen eighteen nineteen", w, " ")
            for (i = 1; i <= 20; i++) { V[w[i]] = i - 1 }
            split("zeroth first second third fourth fifth sixth seventh " \
                  "eighth ninth tenth eleventh twelfth thirteenth fourteenth " \
                  "fifteenth sixteenth seventeenth eighteenth nineteenth", w, " ")
            for (i = 1; i <= 20; i++) { V[w[i]] = i - 1 }
            split("twenty thirty forty fifty sixty seventy eighty ninety", w, " ")
            for (i = 1; i <= 8; i++) { V[w[i]] = (i + 1) * 10 }
            split("twentieth thirtieth fortieth fiftieth sixtieth seventieth " \
                  "eightieth ninetieth", w, " ")
            for (i = 1; i <= 8; i++) { V[w[i]] = (i + 1) * 10 }
            V["a"] = 1; V["the"] = 1      # "a hundred and six", "the hundred and six"
        }
        {
            s = tolower($0)
            gsub(/,/, "", s)
            if (s ~ /^[0-9]+(\.[0-9]+)?$/) { print s; exit }
            n = 0
            if (s ~ / hundred/) {
                h = s; sub(/ hundred.*$/, "", h)
                if (!(h in V)) { exit }
                n = V[h] * 100
                sub(/^.* hundred/, "", s)
                sub(/^ and /, "", s); sub(/^ +/, "", s)
                if (s == "") { print n; exit }
            }
            k = index(s, "-")
            if (k > 0) {
                a = substr(s, 1, k - 1); b = substr(s, k + 1)
                if (!(a in V) || !(b in V)) { exit }
                print n + V[a] + V[b]; exit
            }
            if (!(s in V)) { exit }
            print n + V[s]
        }'
}

# The block printed at the end: one `producer -> value` line per number, so an
# author editing a sentence sees the truth in the same run that would have
# failed them. THIS IS THE HALF THAT IS NOT A GATE. A rule tells you that you
# are wrong; this tells you what right is, without making you go and find the
# command.
DERIVED=''
derive() {                                # derive PRODUCER VALUE
    DERIVED="$DERIVED$(printf '  %-56s %s' "$1" "$2")
"
}

# A pinned claim: `pin_begin` names the rule, `pin` compares one number against
# every named file, `pin_end` reports once. Several `pin` calls make one rule,
# because a reader looking at a failure wants "the corpus counts" and not eight
# rows that fire together.
PIN_RULE=''
PIN_BAD=''
PIN_SITES=0

pin_begin() { PIN_RULE=$1; PIN_BAD=''; PIN_SITES=0; }

# The shape with $NUM folded back into the word `<number>`, because $NUM expands
# to nine hundred characters of alternation and a failure message nobody can
# read is a failure message nobody acts on. Plain substring replacement — `s`
# and `n` are strings to awk here, never patterns.
pin_pretty() {
    awk -v s="$1" -v n="$NUM" 'BEGIN {
        while ((i = index(s, n)) > 0) {
            s = substr(s, 1, i - 1) "<number>" substr(s, i + length(n))
        }
        print s
    }'
}

# pin WANT SHAPE files...
#
# SHAPE is an ERE, matched case-insensitively, that contains $NUM once. The
# value is read back as the FIRST number-shaped token of the matched text, so a
# shape must not carry a second number in front of the one it is pinning.
pin() {
    _want=$1; _shape=$2; shift 2
    for _f in "$@"; do
        if [ ! -f "$_f" ]; then
            PIN_BAD="$PIN_BAD$_f: this rule names it and it is not in the tree
"
            continue
        fi
        grep -onEi "$_shape" "$_f" > "$TMPD/pin" 2>/dev/null
        if [ ! -s "$TMPD/pin" ]; then
            PIN_BAD="$PIN_BAD$_f: states this claim nowhere, so the rule is guarding nothing there
    (the shape it looked for: $(pin_pretty "$_shape"))
"
            continue
        fi
        while IFS= read -r _hit; do
            _ln=${_hit%%:*}
            _txt=${_hit#*:}
            PIN_SITES=$((PIN_SITES + 1))
            _got=$(to_num "$(printf '%s' "$_txt" | grep -oEi "$NUM" | head -1)")
            [ "$_got" = "$_want" ] || PIN_BAD="$PIN_BAD$_f:$_ln: \"$_txt\" — the producer says $_want
"
        done < "$TMPD/pin"
    done
}

# pin_one_of "WANT WANT ..." SHAPE files...
#
# The weaker form, and it is used exactly where the documents write two
# different derived counts with the same noun: `106 exchanges` is the corpus and
# `14 exchanges` is the bucket that diverges, and no regex can tell which one a
# sentence means. Every stated value must be one of the producer's, which is
# what catches a count going stale; it cannot catch one being swapped for
# another of the four, and that is stated here rather than implied.
pin_one_of() {
    _wants=$1; _shape=$2; shift 2
    for _f in "$@"; do
        if [ ! -f "$_f" ]; then
            PIN_BAD="$PIN_BAD$_f: this rule names it and it is not in the tree
"
            continue
        fi
        grep -onEi "$_shape" "$_f" > "$TMPD/pin" 2>/dev/null
        if [ ! -s "$TMPD/pin" ]; then
            PIN_BAD="$PIN_BAD$_f: states this claim nowhere, so the rule is guarding nothing there
    (the shape it looked for: $(pin_pretty "$_shape"))
"
            continue
        fi
        while IFS= read -r _hit; do
            _ln=${_hit%%:*}
            _txt=${_hit#*:}
            PIN_SITES=$((PIN_SITES + 1))
            _got=$(to_num "$(printf '%s' "$_txt" | grep -oEi "$NUM" | head -1)")
            case " $_wants " in
            *" $_got "*) ;;
            *) PIN_BAD="$PIN_BAD$_f:$_ln: \"$_txt\" — the producer says one of: $_wants
";;
            esac
        done < "$TMPD/pin"
    done
}

pin_note() { PIN_BAD="$PIN_BAD$1
"; }                                      # a non-grep finding, same report

pin_end() {                               # pin_end WHY
    if [ -n "$PIN_BAD" ]; then
        fail "$PIN_RULE" "$1" "$PIN_BAD"
    else
        ok "$PIN_RULE ($PIN_SITES sites)"
    fi
}

# --- file sets ---------------------------------------------------------------
#
# arcade/ IS IN EVERY SET A CONSUMER BELONGS IN, and that is the whole reason it
# can be trusted as a teaching artifact. It is ecosystem-side — no test, no
# oracle and no ledger cites it — but the banned functions, the `goto` rule, the
# OE_TRY dialect and the allocator confinement are properties of the CODE, not
# of who is calling it, and code held to a lower bar than the tree around it is
# code nobody should copy. It joined the sets the existing rules already read —
# nothing below was widened for it — and it has exactly two rules of its own,
# 19d and 19e, which are there because three documents had already promised
# them: the seven-line marking, and the shape of the Wordle dictionary.

ALL_SRC=$(sources src include envs arcade tour examples tests)
WIRE_SRC=$(sources src/wire)
PROTO_SRC=$(sources src/proto)
NONWIRE_SRC=$(sources src/proto src/server src/client include envs arcade tour examples tests)
PUBLIC_HDR=$(find include -type f -name '*.h' 2>/dev/null | sort)

# Everything except the one translation unit allowed to own memory.
NOALLOC_SRC=$(sources src include envs arcade tour examples tests | grep -v '^src/wire/arena\.c$')

printf 'check.sh — %s\n\n' "$(pwd)"

# =============================================================================
# 0. Sources are text.
#
# THIS RULE IS THE PRECONDITION OF EVERY RULE UNDER IT, which is why it runs
# first. Every other rule in this file is a `grep`, and `grep` — POSIX grep,
# GNU grep, ugrep, every one of them — is permitted to treat a file containing
# a NUL byte as binary: it prints `binary file matches` on STDERR and nothing
# on STDOUT. `check()` captures STDOUT. So one stray 0x00 anywhere in a source
# file turns that file's every rule into a silent pass — banned functions, the
# allocator confinement, the [WIRE]/[SDK]/[POLICY] tags, the citation rules —
# while the tally at the bottom still says every rule holds.
#
# That is not hypothetical. It happened to src/proto/jsonrpc.c during the MCP
# work: a raw NUL landed where the four characters `\x00` were meant, inside a
# comment, and `grep`'s binary heuristic exempted the 1,200-line JSON-RPC
# decoder — the file every `POST /mcp` byte enters — from this entire script.
# The gate said `all 35 rules hold`. It was checking 34 files' worth of them.
#
# A NUL is also not in C99's basic source character set (ISO 9899:1999 §5.2.1),
# so a conforming implementation owes you nothing for one even in a comment,
# and `git grep` goes quiet on the file for the next reader too.
#
# `tr` and `cmp` are POSIX and take no GNU-only flags, matching this file's own
# portability rule at the top.
bad=''
for f in $ALL_SRC; do
    LC_ALL=C tr -d '\000' < "$f" | cmp -s - "$f" ||
        bad="$bad$f: contains a NUL byte
"
done
if [ -n "$bad" ]; then
    fail 'sources are text' \
         'a NUL makes grep call the file binary, so every rule below skips it silently' \
         "$bad"
else
    ok 'sources are text'
fi

# =============================================================================
# 1. Banned functions.
#
# Each of these has a failure mode that is invisible at the call site: silent
# truncation, unbounded write, a return value that cannot distinguish 0 from an
# error, hidden global state, or undefined behaviour on ordinary byte values.
# oe_str (borrowed pointer + length) plus oe_buf (arena-backed, owns its growth)
# replace all of them. See CONVENTIONS.md §"Banned constructs".
# =============================================================================
BANNED='strcpy|strcat|sprintf|vsprintf|strtok|strtok_r|atoi|atol|atoll|atof'
BANNED="$BANNED|strncpy|strncat|alloca|strdup|strndup|sscanf|vsscanf|gets"
BANNED="$BANNED|rand|srand|random|srandom|drand48"

check 'banned functions' \
      'each has a silent-truncation, unbounded-write, or hidden-global failure mode; CONVENTIONS.md' \
      -nE "(^|[^A-Za-z0-9_])($BANNED)[[:space:]]*\(" \
      $ALL_SRC

# <ctype.h>: isspace((char) 0x80) is undefined behaviour, and every byte we
# classify came off a socket. wire/str.h answers these questions for bytes.
check 'banned header <ctype.h>' \
      'is*() on a plain char is UB for bytes >= 0x80, and every byte here is attacker-controlled' \
      -nE '#[[:space:]]*include[[:space:]]*<ctype\.h>' \
      $ALL_SRC

# =============================================================================
# 2. `goto`.
#
# The arena owns every allocation a function makes, so `return err;` is always
# a complete cleanup. That is the memory model paying for itself, and it is what
# makes this ban enforceable rather than merely tasteful. CONVENTIONS.md.
#
# The pattern matches a goto STATEMENT — keyword, label, semicolon — and not the
# word in prose, because a rule you cannot name in a comment is a rule nobody
# can explain. (A computed goto has no label to match, but it is a GNU extension
# and -pedantic-errors rejects it first.)
# =============================================================================
check 'no goto' \
      'errors propagate by `return err;` — the arena owns everything, so there is nothing to clean up' \
      -nE "(^|[^A-Za-z0-9_])goto[[:space:]]+[A-Za-z_][A-Za-z0-9_]*[[:space:]]*;" \
      $ALL_SRC

# =============================================================================
# 3. malloc/free live in exactly one translation unit.
#
# src/wire/arena.c is the only file allowed to call the C allocator. Every other
# byte in the program comes from an arena with a mandatory hard budget, which is
# what makes "an attacker-controlled size is refused in one place" true.
# =============================================================================
check 'allocator confined to src/wire/arena.c' \
      'every other allocation goes through an arena with a mandatory hard budget' \
      -nE "(^|[^A-Za-z0-9_])(malloc|calloc|realloc|reallocarray|aligned_alloc|free)[[:space:]]*\(" \
      $NOALLOC_SRC

# =============================================================================
# 4. OE_TRY is a wire/ dialect.
#
# In the codecs the error checks outnumber the logic and explicit `if`s bury the
# grammar. In proto/ every branch IS protocol semantics, and hiding a branch in
# a macro hides the lesson. So the macro is permitted below the protocol line
# and banned at and above it.
# =============================================================================
check 'OE_TRY only under src/wire/' \
      'above the wire layer every branch is protocol semantics and must be visible' \
      -nE "(^|[^A-Za-z0-9_])OE_TRY[[:space:]]*\(" \
      $NONWIRE_SRC

# =============================================================================
# 5. src/wire/ knows no application vocabulary.
#
# This is the load-bearing claim of the whole repository: the plumbing does not
# know what it is carrying. It is checked in two tiers because some words are
# genuinely generic.
#
#   Tier A — words with no plumbing meaning at all. Banned outright, in code and
#            in comments, case-insensitively.
#   Tier B — words a byte-level layer may legitimately use (`oe_arena_reset`,
#            "the next step", a connection's state machine). Banned only in
#            their wire form: as a quoted JSON token or a quoted URL path,
#            which is the only way they can reach a peer.
#
# Getting this distinction right is the difference between a check that is an
# index and a check that people learn to work around.
# =============================================================================
TIER_A='openenv|observations?|rewards?|episodes?|wserr|jsonrpc|json-rpc|pydantic'
check 'wire/ knows no application vocabulary (tier A: words)' \
      'src/wire/ is generic plumbing; it must be usable by a project that has never heard of this protocol' \
      -niE "(^|[^A-Za-z0-9_])($TIER_A)" \
      $WIRE_SRC

TIER_B_TOKEN='"(reset|step|done|action|metadata|episode_id|step_count|healthy)"'
TIER_B_PATH='"/(reset|step|state|health|metadata|schema|ws|mcp|openapi|list_environments)'
check 'wire/ knows no application vocabulary (tier B: wire tokens)' \
      'a quoted JSON key or URL path is application vocabulary no matter which file it sits in' \
      -niE "($TIER_B_TOKEN|$TIER_B_PATH)" \
      $WIRE_SRC

# =============================================================================
# 6. Public headers are free of platform leakage.
#
# A feature-test macro in an installed header applies to the CONSUMER's
# translation unit, silently changing what their <string.h> declares. A POSIX
# type in a prototype is worse: `struct pollfd *` in a declaration introduces a
# NEW incomplete type at prototype scope and breaks every caller.
# =============================================================================
if [ -n "$PUBLIC_HDR" ]; then
    check 'public headers define no feature-test macros' \
          'they would apply to the consumer TU; ours belong at the top of our .c files' \
          -nE '_(POSIX_C_SOURCE|GNU_SOURCE|DARWIN_C_SOURCE|DEFAULT_SOURCE|BSD_SOURCE)' \
          $PUBLIC_HDR
    check 'public headers include no POSIX headers' \
          'an installed header must compile on a platform that has none of these' \
          -nE '#[[:space:]]*include[[:space:]]*<(sys/|unistd\.h|poll\.h|signal\.h|netinet/|arpa/|fcntl\.h|pthread\.h)' \
          $PUBLIC_HDR
else
    skip 'public header hygiene' 'include/ has no headers yet'
fi

# =============================================================================
# 7. Every header compiles standalone, and twice.
#
# Standalone: a header that only works after some other header proves nothing
# about its own dependencies. Twice: the include guard is tested by using it.
# Compiled with the portability flag set and NO -D flags, exactly as a consumer
# who vendors us would.
# =============================================================================
ALL_HDR=$(sources src include tests | grep '\.h$')
if [ -z "$ALL_HDR" ]; then
    skip 'headers compile standalone' 'no headers yet'
elif ! command -v "$CC_PROG" >/dev/null 2>&1; then
    skip 'headers compile standalone' "no compiler ($CC)"
else
    bad=''
    for h in $ALL_HDR; do
        printf '#include "%s"\n#include "%s"\nint oe_check_main(void); int oe_check_main(void){return 0;}\n' \
               "$h" "$h" > "$TMPD/hdr.c"
        if ! out=$($CC -std=c99 -pedantic-errors -Wall -Wextra -Iinclude -Isrc -I. \
                       -fsyntax-only "$TMPD/hdr.c" 2>&1); then
            bad="$bad$h:
$out
"
        fi
    done
    if [ -n "$bad" ]; then
        fail 'headers compile standalone' \
             'a header must carry its own dependencies and survive double inclusion' "$bad"
    else
        ok 'headers compile standalone (and twice)'
    fi
fi

# Public headers additionally compile as C++, because a consumer will try.
if [ -n "$PUBLIC_HDR" ] && command -v c++ >/dev/null 2>&1; then
    bad=''
    for h in $PUBLIC_HDR; do
        printf '#include "%s"\nint main(){return 0;}\n' "$h" > "$TMPD/hdr.cpp"
        # -I. because $h is a path relative to the repository root and the
        # probe is compiled from a temporary directory. -Iinclude, and
        # deliberately NOT -Isrc: an installed header that needs src/ on the
        # include path is not installable, and this is where that is caught.
        out=$(c++ -x c++ -Wall -Wextra -I. -Iinclude -fsyntax-only "$TMPD/hdr.cpp" 2>&1) \
            || bad="$bad$h:
$out
"
    done
    if [ -n "$bad" ]; then
        fail 'public headers compile as C++' 'consumers will include them from C++' "$bad"
    else
        ok 'public headers compile as C++'
    fi
else
    skip 'public headers compile as C++' 'no public headers yet, or no c++ driver'
fi

# =============================================================================
# 8. Symbol namespace.
#
# `nm -g` on the archive must show only oe_-prefixed definitions (Mach-O adds a
# leading underscore). This is what makes it safe to link us next to a project
# that already has its own sha1 or base64.
#
# Identifiers beginning with two underscores are excluded, and that is not a
# loophole: C99 7.1.3 reserves them to the implementation, so by definition none
# of them can be ours. The 32-bit x86 leg is where this stops being theoretical
# — gcc -m32 emits a `__x86.get_pc_thunk.bx` into every position-independent
# object it compiles.
# =============================================================================
LIBS=$(find build -name 'libopenenv.a' 2>/dev/null | sort)
if [ -z "$LIBS" ]; then
    skip 'symbol namespace (oe_)' 'no libopenenv.a built yet — run make first'
elif ! command -v nm >/dev/null 2>&1; then
    skip 'symbol namespace (oe_)' 'nm not available'
else
    bad=''
    for lib in $LIBS; do
        # Column 2 is the type letter; U/u/w/v mean "referenced, not defined".
        leaked=$(nm -g "$lib" 2>/dev/null \
                 | awk 'NF >= 3 && $2 !~ /^[UuvVwW]$/ { print $3 }' \
                 | grep -vE '^_?oe_' | grep -vE '^__')
        [ -n "$leaked" ] && bad="$bad$lib:
$leaked
"
    done
    if [ -n "$bad" ]; then
        fail 'symbol namespace (oe_)' \
             'an exported symbol outside the oe_ namespace can collide inside a consumer' "$bad"
    else
        ok 'symbol namespace (oe_)'
    fi
fi

# =============================================================================
# 9. The error enum cannot drift.
#
# oe_err is written out in two places on purpose: src/wire/err.h is the internal
# definition and include/openenv/openenv.h is the installed one, and neither may
# include the other (wire/ must not see application vocabulary; an installed
# header must not reach into src/). So the text is compared instead.
# =============================================================================
# awk and not `sed -n '/OE_OK/,/oe_err;/p'`, because a sed range RESTARTS: the
# next OE_OK after the enum opens a second range, and in wire/err.h that is the
# OE_TRY macro, whose body then gets compared against nothing. awk stops at the
# first close.
enum_body() {                             # normalised text of the oe_err enum
    awk '/OE_OK/ { inside = 1 }
         inside { print }
         inside && /oe_err;/ { exit }' "$1" \
    | sed -e 's|/\*.*||' -e 's|\*/||' -e 's|//.*||' -e 's|[[:space:]]||g' \
    | grep -v '^$'
}
if [ -f src/wire/err.h ] && [ -f include/openenv/openenv.h ]; then
    a=$(enum_body src/wire/err.h)
    b=$(enum_body include/openenv/openenv.h)
    if [ "$a" != "$b" ]; then
        fail 'oe_err is identical in both headers' \
             'the internal and installed spellings of one enum must agree value for value' \
             "$(printf 'src/wire/err.h:\n%s\ninclude/openenv/openenv.h:\n%s\n' "$a" "$b")"
    else
        ok 'oe_err is identical in both headers'
    fi
else
    skip 'oe_err is identical in both headers' 'include/openenv/openenv.h does not exist yet'
fi

# =============================================================================
# 10. The author API stays free of ceremony.
#
# envs/echo.c is step 4 of docs/TOUR.md and the answer to "what must an
# environment author write". If it ever needs to name an arena, take an error
# branch, or free anything, the claim is false and its own banner is lying.
#
# envs/echo_tools.c IS HELD TO THE SAME BAR, AND THAT IS THE INTERESTING HALF.
# It declares a tool table, builds a JSON object as a tool result, and reads a
# peer's arguments — three things that in most libraries are exactly where the
# allocator turns up in author code. `oe_tool_obj` hands back a container that
# remembers its own arena, so the file that does all three still names none, and
# the claim in section 9 of <openenv/openenv.h> ("declaring two tools writes no
# arena token") is a build failure rather than a sentence.
# =============================================================================
for f in envs/echo.c envs/echo_tools.c; do
    if [ -f "$f" ]; then
        check "$f has zero allocator and zero arena tokens" \
              'it is the proof, and docs/TOUR.md step 4, that authoring costs no memory management' \
              -nE '(oe_arena|malloc|free|oe_err_name)' \
              "$f"
    else
        skip "$f has zero arena tokens" "$f does not exist yet"
    fi
done

# =============================================================================
# 11. Every citation resolves — FOR A CLONER, WHICH IS NOT THE SAME AS FOR YOU.
#
# ARCHITECTURE §8.5: "A citation that cannot be followed is worse than no
# citation." The orientation line of nearly every header in src/wire/ ends by
# pointing at docs/TOUR.md, so a missing file is not one dead link, it is the
# first sentence of twelve files in a row teaching the reader to stop following
# pointers.
#
# THE RULE USED TO TEST `[ -f "$d" ]` AND THAT WAS THE BUG. The working tree is
# the author's copy; the reader who cannot follow a citation is the CLONER, and
# a cloner receives the index, not the disk. A whole phase of work — nine
# documents, a Dockerfile, two tour programs, eighty-two fuzz seeds — once sat
# untracked while five shipped sentences said in the present tense that it was
# committed, and this rule reported ok on every one of the thirty dead links,
# because every one of them resolved on the machine that wrote them.
#
# So the test is `git ls-files --error-unmatch`, with the disk as the fallback
# for a tarball with no .git in it. And it covers Markdown link targets too, not
# only `docs/*.md` mentioned in source: the README's front page is where a
# stranger starts, and it was linking eight files a cloner would not receive.
# =============================================================================
resolves() {                              # resolves PATH  -> 0 if a cloner gets it
    if [ -z "$GIT_TREE" ]; then
        [ -e "$1" ]
    else
        git ls-files --error-unmatch "$1" >/dev/null 2>&1
    fi
}
GIT_TREE=$(git rev-parse --is-inside-work-tree 2>/dev/null || printf '')
[ "$GIT_TREE" = "true" ] || GIT_TREE=''

# (a) docs/… named anywhere in the source or the Makefile.
CITED=$(grep -rhoE 'docs/[A-Za-z0-9/_-]*\.md' $ALL_SRC Makefile 2>/dev/null \
        | sort -u)
# (b) every relative Markdown link target in the prose, resolved against the
#     directory of the file that wrote it. `../PROVENANCE.md` from docs/evidence/
#     is docs/PROVENANCE.md, and a reader clicking it does not care which.
for md in README.md CONVENTIONS.md $(find docs tests tour envs examples src -name '*.md' 2>/dev/null | sort); do
    [ -f "$md" ] || continue
    dir=$(dirname "$md")
    for t in $(grep -oE '\]\([^)#][^) ]*\)' "$md" 2>/dev/null \
               | sed 's/^](//; s/)$//; s/#.*//' \
               | grep -v '^[a-z][a-z0-9+.-]*:' | grep -v '^$' | sort -u); do
        case "$t" in
        /*) continue ;;                   # absolute: not this tree's business
        esac
        # Collapse one leading ../ per level; no realpath, which is not POSIX.
        p="$dir/$t"
        while :; do
            q=$(printf '%s' "$p" | sed 's|[^/][^/]*/\.\./||')
            [ "$q" = "$p" ] && break
            p=$q
        done
        p=$(printf '%s' "$p" | sed 's|^\./||')
        CITED="$CITED
$p"
    done
done
CITED=$(printf '%s\n' "$CITED" | grep -v '^$' | sort -u)

if [ -z "$CITED" ]; then
    skip 'every citation resolves, in the index and not only on disk' 'nothing cites anything'
else
    bad=''
    for d in $CITED; do
        if [ -e "$d" ]; then
            resolves "$d" || bad="$bad$d  (on disk, NOT in the index — a cloner does not get it)
"
        else
            bad="$bad$d  (does not exist)
"
        fi
    done
    if [ -n "$bad" ]; then
        fail 'every citation resolves, in the index and not only on disk' \
             'a citation that cannot be followed is worse than no citation (ARCHITECTURE 8.5), and the reader who cannot follow it is the cloner' \
             "$bad"
    else
        ok 'every citation resolves, in the index and not only on disk'
    fi
fi

# =============================================================================
# 11b. A citation that names a SECTION resolves to a heading.
#
# The other half of the same failure, and the one ARCHITECTURE §8.5 explicitly
# commissioned ("a CI check that every §N.M citation in src/ resolves to a real
# heading") and that was never built. The brief said CI; this repository has
# none and asks for none, so the rule lives here, in `make check`, where every
# other one does. Rule 11 passes a citation whose PATH
# resolves, which is how forty-four citations of
# `docs/evidence/REFERENCE-NOTES.md sections 3.0 … 9.1` sat green against a
# twenty-three-line file whose second line read "*Stub.*" — including the sole
# evidence line for WART-03, the most-repeated fact in the repository.
#
# Three families are checked, because the source cites three:
#   FILE.md section(s) N[.M]      -> a heading numbered N[.M] in that file
#   FILE.md §N[.M]                -> the same citation, written the short way
#   MUST 8.B.n / 8.A.n            -> a heading numbered 8.B.n in docs/PROTOCOL.md
#
# THE SECTION SIGN WAS THE HOLE, and it stayed open until the close-out sweep.
# `envs/rewards.c` cited `PROTOCOL.md §3.10` — a section of the AUTHOR'S notes,
# which are gitignored — while docs/PROTOCOL.md, the file a reader would open,
# numbers its headings only to 8. Rule 11 passed it because the path resolved
# and this rule passed it because it was not spelled "section". One `sed`
# normalises the two spellings into one and closes it.
# =============================================================================
# A section resolves if the target file carries it as a HEADING (`### 3.3 …`)
# or as the first cell of a TABLE ROW (`| 8.B.12 | … |`). Both are anchors a
# reader can land on; a numbered list would not be, which is why neither form
# below is a list.
heading_exists() {                        # heading_exists FILE NUMBER
    esc=$(printf '%s' "$2" | sed 's/\./\\./g')
    grep -qE "^(#+ +$esc[.: ]|\| *\*{0,2}$esc\*{0,2} *\|)" "$1" 2>/dev/null
}
bad=''
# One `file<TAB>numbers` line per citation. The number list may be
# "3.3", "3.3, 3.5, 3.10", "3.6 and 4", or "2, 3, 4 and 8".
{
    grep -rhoE '[A-Za-z0-9/_-]+\.md,? sections? [0-9][0-9.]*([,]? (and )?[0-9][0-9.]*)*' \
        $ALL_SRC docs/*.md 2>/dev/null
    grep -rhoE '[A-Za-z0-9/_-]+\.md,? § ?[0-9][0-9.]*' \
        $ALL_SRC docs/*.md 2>/dev/null | sed 's/§ */section /'
} | sort -u | while IFS= read -r cite; do
    f=$(printf '%s' "$cite" | sed 's/,\? sections\? .*//')
    nums=$(printf '%s' "$cite" | sed 's/^.*sections\? //; s/,/ /g; s/ and / /g')
    # The citation writes a bare name; find the file it means. docs/ first,
    # then the repository root, because CONVENTIONS.md is cited by section and
    # does not live under docs/.
    path=$(find docs -name "$(basename "$f")" 2>/dev/null | head -1)
    if [ -z "$path" ] && [ -f "$(basename "$f")" ]; then path=$(basename "$f"); fi
    [ -n "$path" ] || continue
    for n in $nums; do
        n=${n%.}
        heading_exists "$path" "$n" \
            || printf '%s section %s — no heading numbered %s in that file\n' "$path" "$n" "$n"
    done
done | sort -u > "$TMPD/sections"
bad=$(cat "$TMPD/sections")

if [ -f docs/PROTOCOL.md ]; then
    for n in $(grep -rhoE '8\.[AB]\.[0-9]+' $ALL_SRC docs/*.md 2>/dev/null | sort -uV); do
        heading_exists docs/PROTOCOL.md "$n" \
            || bad="$bad
MUST $n is cited and has no heading in docs/PROTOCOL.md"
    done
fi
bad=$(printf '%s' "$bad" | grep -v '^$')
if [ -n "$bad" ]; then
    fail 'a citation that names a section resolves to a heading' \
         'ARCHITECTURE 8.5 commissioned this: a number that points into a document with no such section is a dead link the path check cannot see' \
         "$bad"
else
    ok 'a citation that names a section resolves to a heading'
fi

# =============================================================================
# 11c. No document under docs/ describes itself as a stub.
#
# A file that says "this will be written" is cited exactly as confidently as one
# that was. The rule is one word because the failure was one word.
# =============================================================================
stubs=$(grep -rlniE '^\*?stub[.,: ]|^\*stub\*' docs/*.md docs/*/*.md 2>/dev/null)
if [ -n "$stubs" ]; then
    fail 'no document under docs/ is a stub' \
         'every one of them is cited in the present tense by something that ships' \
         "$stubs"
else
    ok 'no document under docs/ is a stub'
fi

# =============================================================================
# 12. A type the public header re-spells is guarded apart.
#
# C99 6.7p3 makes a repeated typedef an error even when the two spellings agree,
# and include/openenv/openenv.h must re-spell oe_err, oe_arena, oe_str, oe_buf,
# oe_json and oe_kind — it may not include src/, and src/wire/ may not see its
# application vocabulary. So each of those typedefs sits inside its own
# *_DEFINED guard, and this rule is what makes that mechanical rather than
# remembered: without it the omission is invisible until the day the installed
# header lands and the build breaks in a file nobody suspects.
# =============================================================================
GUARDED_TYPES='oe_err oe_arena oe_str oe_buf oe_json oe_kind'
bad=''
for t in $GUARDED_TYPES; do
    # The macro name the guard must use, and the header the typedef lives in.
    guard=$(printf 'OE_%s_DEFINED' "$(printf '%s' "$t" | sed 's/^oe_//')" \
            | tr 'a-z' 'A-Z')
    # Both spellings a typedef can end with: the one-liner `typedef struct X X;`
    # and the closing brace of an aggregate, `} X;`.
    hit=$(grep -lE "(^typedef .*[^A-Za-z0-9_]$t;|^\} $t;)" $WIRE_SRC 2>/dev/null \
          | head -1)
    if [ -z "$hit" ]; then
        continue                      # not defined here (yet); nothing to guard
    fi
    grep -q "define $guard" "$hit" || bad="$bad$hit: typedef $t is not inside #ifndef $guard
"
done
if [ -n "$bad" ]; then
    fail 'types the public header re-spells are guarded apart' \
         'C99 makes a repeated typedef an error even when the two spellings agree' "$bad"
else
    ok 'types the public header re-spells are guarded apart'
fi

# =============================================================================
# 13. No struct layout depends on NDEBUG.
#
# OE_ARENA_DEBUG is derived from NDEBUG, and NDEBUG is the one flag every
# release build in the C world sets — CMake adds it to Release without being
# asked. A field that exists only in a debug build changes sizeof and every
# offset after it, and a TU compiled the other way LINKS SILENTLY and then reads
# the wrong bytes. The check is a probe compiled both ways whose sizes must
# agree.
# =============================================================================
if ! command -v "$CC_PROG" >/dev/null 2>&1; then
    skip 'no struct layout depends on NDEBUG' "no compiler ($CC)"
else
    cat > "$TMPD/abi.c" <<'PROBE'
#include "wire/buf.h"
#include "wire/json_write.h"
#include <stdio.h>
int main(void)
{
    printf("json=%lu buf=%lu jw=%lu\n", (unsigned long) sizeof(oe_json),
           (unsigned long) sizeof(struct oe_buf), (unsigned long) sizeof(oe_jw));
    return 0;
}
PROBE
    a=''
    b=''
    if $CC -std=c99 -Iinclude -Isrc -o "$TMPD/abi_dbg" "$TMPD/abi.c" 2>/dev/null \
       && $CC -std=c99 -DNDEBUG -Iinclude -Isrc -o "$TMPD/abi_rel" "$TMPD/abi.c" 2>/dev/null; then
        a=$("$TMPD/abi_dbg")
        b=$("$TMPD/abi_rel")
    fi
    if [ -z "$a" ] || [ -z "$b" ]; then
        skip 'no struct layout depends on NDEBUG' 'the probe would not build or run'
    elif [ "$a" != "$b" ]; then
        fail 'no struct layout depends on NDEBUG' \
             'a TU built -DNDEBUG against a library built without it links silently and reads the wrong offsets' \
             "$(printf 'without NDEBUG: %s\nwith    NDEBUG: %s\n' "$a" "$b")"
    else
        ok "no struct layout depends on NDEBUG  ($a)"
    fi
fi

# =============================================================================
# 14. src/proto/ makes no syscall.
#
# The companion to rule 5, and the other half of the repository's load-bearing
# claim. Rule 5 says the plumbing cannot know what a byte MEANS; this one says
# the protocol layer cannot decide WHEN a byte moves. What is left between them
# is a pure function from one frame to one frame — which is why the whole
# captured reference corpus can be replayed with no socket, no port, no clock
# and no Python, and why the protocol can be embedded in somebody else's event
# loop without inheriting ours.
#
# Three things are banned, and each one would break the claim differently:
#
#   (a) a header that reaches the operating system. Including one is how the
#       next function on the list gets typed without anyone noticing.
#   (b) I/O, the clock, the environment, the process. `time()` is on this list
#       for the same reason `read()` is: a function that consults a clock is not
#       a function of its arguments, and it cannot be replayed.
#   (c) writable file-scope memory. A `static int` here is state two sessions
#       share, and it would make the frame handler's answer depend on what some
#       other connection did. Const tables are the point of this directory and
#       are what the pattern below deliberately permits.
#
# The `free` in (b)'s list is already covered by rule 3; malloc is not repeated
# here for the same reason.
# =============================================================================
if [ -z "$PROTO_SRC" ]; then
    skip 'src/proto/ makes no syscall' 'src/proto/ has no files yet'
else
    # (a) headers. wire/net.h is included because it is the one header in this
    # project that speaks to a socket; the rest are the C and POSIX surface.
    PROTO_HDRS='sys/[a-z]*\.h|unistd\.h|poll\.h|signal\.h|fcntl\.h|pthread\.h'
    PROTO_HDRS="$PROTO_HDRS|netinet/[a-z]*\.h|arpa/[a-z]*\.h|netdb\.h|dirent\.h"
    PROTO_HDRS="$PROTO_HDRS|time\.h|stdio\.h|stdlib\.h|setjmp\.h|locale\.h"
    check 'src/proto/ includes no header that reaches the OS' \
          'the protocol is a pure function; a syscall in it cannot be replayed or embedded' \
          -nE "#[[:space:]]*include[[:space:]]*[<\"]($PROTO_HDRS|wire/net\.h)[>\"]" \
          $PROTO_SRC

    # (b) the calls themselves, in case a declaration arrives some other way.
    # Every name here is matched only as a CALL — preceded by a non-identifier
    # byte and followed by '(' — so the JSON token "close" and a member named
    # should_close are untouched, which they must be: they are protocol
    # vocabulary this directory is supposed to contain.
    PROTO_FNS='socket|bind|listen|accept|accept4|connect|shutdown|setsockopt|getsockopt'
    PROTO_FNS="$PROTO_FNS|send|sendto|sendmsg|recv|recvfrom|recvmsg|select|poll|kqueue|epoll_wait"
    PROTO_FNS="$PROTO_FNS|read|write|open|creat|close|dup|dup2|pipe|fcntl|ioctl|mmap|munmap"
    PROTO_FNS="$PROTO_FNS|fopen|fclose|fread|fwrite|fgets|fputs|fprintf|printf|puts|putchar|perror"
    PROTO_FNS="$PROTO_FNS|time|clock|clock_gettime|gettimeofday|localtime|gmtime|mktime|difftime"
    PROTO_FNS="$PROTO_FNS|getenv|setenv|putenv|unsetenv|exit|_exit|abort|system|getpid"
    PROTO_FNS="$PROTO_FNS|fork|execv|execve|waitpid|signal|sigaction|raise|kill"
    PROTO_FNS="$PROTO_FNS|sleep|usleep|nanosleep|getaddrinfo|gethostbyname|inet_ntop|inet_pton"
    check 'src/proto/ calls no syscall, clock, or process function' \
          'a function that consults a clock or a socket is not a function of its arguments' \
          -nE "(^|[^A-Za-z0-9_])($PROTO_FNS)[[:space:]]*\(" \
          $PROTO_SRC

    # (c) writable file-scope state. A file-scope declaration is a data
    # declaration when it has no '(' on its line; if it also has no `const` it
    # is writable, and this directory is not allowed to have any. Route tables,
    # slug tables and message-format tables are all `static const` and are
    # exactly what this rule is shaped to permit.
    mutable=''
    for f in $PROTO_SRC; do
        [ -f "$f" ] || continue
        m=$(grep -nE '^[[:space:]]*static[[:space:]]' /dev/null "$f" \
            | grep -vE '\(' | grep -vE '[[:space:]]const[[:space:]]')
        [ -n "$m" ] && mutable="$mutable$m
"
    done
    if [ -n "$mutable" ]; then
        fail 'src/proto/ owns no writable file-scope memory' \
             'a static here is state two sessions share, and one frame handler could then depend on another connection' \
             "$mutable"
    else
        ok 'src/proto/ owns no writable file-scope memory'
    fi
fi

# =============================================================================
# 15. Every path an INSTALLED HEADER cites resolves.
#
# The companion to rule 11, which does this for docs/. An installed header is
# the first thing a reader opens and the sentences in it are the ones they act
# on, so a citation to a file that does not exist is worse there than anywhere
# else: it does not merely fail, it teaches the reader that this project's
# pointers are decorative. The rule was written because
# `include/openenv/openenv.h` said, in the present tense, that `envs/echo.c` is
# thirty-five lines — of a file that did not exist, citing an enforcement that
# was skipping.
#
# Only OUR directories are matched. A reference path like
# `src/openenv/core/env_server/http_server.py` names a file in somebody else's
# repository and is a citation of evidence, not of this tree.
#
# THE SCOPE IS INSTALLED HEADERS PLUS `tests/*.h`, and the second half arrived
# later. A fixture header is read exactly as an installed one is — it is where a
# reader goes to find out what a corpus case means — and `tests/echo_tools_env.h`
# spent a whole phase telling readers that a test lived in `tests/t_client.c`
# when it lived in `tests/t_replay.c`.
#
# BUT NOTE WHAT THIS RULE CANNOT DO, because that incident is also its limit: it
# checks that a cited PATH EXISTS, not that the citation is TRUE. `t_client.c`
# existed. It simply did not contain the symbol named beside it, and no grep
# this cheap can tell the difference. A rule that matched "`FILE`'s `SYMBOL`"
# and checked the symbol was considered and rejected: the tree contains two such
# citations, so it would assert almost nothing while reading as though it
# asserted a class. Reviewing a citation is still a human's job; this rule only
# removes the cheapest way to get one wrong.
# =============================================================================
CITE_HDR="$PUBLIC_HDR $(find tests -maxdepth 1 -name '*.h' 2>/dev/null | sort)"
if [ -z "$PUBLIC_HDR" ]; then
    skip 'every path an installed header cites resolves' 'include/ has no headers yet'
else
    CITED=$(grep -rhoE '(src/(wire|proto|server|client)|envs|tour|examples|tests|tools)/[A-Za-z0-9/_.-]+\.[a-z]+' \
            $CITE_HDR 2>/dev/null | sort -u)
    bad=''
    for f in $CITED; do
        [ -e "$f" ] || bad="$bad$f
"
    done
    if [ -n "$bad" ]; then
        fail 'every path an installed header or tests/*.h cites resolves' \
             'a header is the first thing a reader opens; a dead pointer there teaches them not to follow any' \
             "$bad"
    else
        ok 'every path an installed header or tests/*.h cites resolves'
    fi
fi

# =============================================================================
# 15b. Every in-repo `path:line` citation lands inside the file.
#
# Rule 11 and rule 15 prove a cited PATH resolves; neither looks at the line
# number stapled to it. A `src/proto/decode.c:1200` that names a file half that
# length is a pointer that opens the right file at the wrong place — and the
# generated tag tables (docs/BOUNDARY.md, docs/WARTS.md) are built ENTIRELY of
# `file:line` citations, several hundred of them, so a line that outruns its file
# is the citation failure this project is most exposed to. This is the cheap
# in-repo half of the citation-integrity work (NEXT item 29e); the wire-bearing
# half — citations INTO the un-vendored reference — is `make drift`'s job and
# needs the reference tree, so it is not this gate's business.
#
# SCOPE IS IN-REPO, DECIDED BY EXISTENCE. A citation counts here when its path
# resolves to a file in THIS tree. `envs/chess_env/client.py:73` and
# `src/openenv/core/env_server/serialization.py:137` name files in somebody
# else's repository — evidence, not this tree — and their paths do not exist, so
# they fall out by construction, exactly as rule 15 excludes reference paths by
# matching only our directory taxonomy. What is left is every citation a reader
# HERE could actually follow, and for each the line must be <= the file's length.
# EOF is counted with awk's NR so a final line with no newline still counts.
# =============================================================================
CITE_ROOTS='src/(wire|proto|server|client)|include/openenv|envs|tour|examples|tests|tools|docs|site|interop'
CITE_SCAN="$ALL_SRC README.md CONVENTIONS.md Makefile"
CITE_SCAN="$CITE_SCAN $(find docs site interop -type f \
    \( -name '*.md' -o -name '*.txt' -o -name '*.html' -o -name '*.py' \) 2>/dev/null | sort)"
badcite=$(grep -rhoE "($CITE_ROOTS)/[A-Za-z0-9/_.-]+\.[A-Za-z]+:[0-9]+" \
              $CITE_SCAN 2>/dev/null \
          | sort -u \
          | while IFS= read -r cite; do
                p=${cite%:*}; ln=${cite##*:}
                [ -f "$p" ] || continue   # not in this tree: reference, out of scope
                eof=$(awk 'END { print NR }' "$p")
                [ "$ln" -le "$eof" ] \
                    || printf '%s  (the file has %s lines)\n' "$cite" "$eof"
            done)
if [ -n "$badcite" ]; then
    fail 'every in-repo path:line citation lands inside the file' \
         'rules 11 and 15 prove the path resolves; this proves the line does too — a citation past EOF opens the right file at the wrong place' \
         "$badcite"
else
    ok 'every in-repo path:line citation lands inside the file'
fi

# =============================================================================
# 16. A half-tagged aggregate is not allowed.
#
# A struct may be tagged at the TYPE level, in which case the tag covers all of
# it, or PER MEMBER, in which case every member says which side of the boundary
# it is on. What it may not be is half of each, because then an untagged member
# is ambiguous between "covered by the type's tag" and "nobody looked" — and
# "nobody looked" is exactly how `oe_field` came to be tagged [SDK] with the
# sentence "None of it is on the wire" while src/proto/schema.c copied three of
# its four members onto the wire verbatim.
#
# So: once ANY member of an aggregate carries a tag, all of them must. A member
# is tagged either on its own line or by the doc comment immediately above it,
# which are the two placements CONVENTIONS.md section 5 allows.
# =============================================================================
bad=''
for f in $ALL_SRC; do
    [ -f "$f" ] || continue
    m=$(awk -v F="$f" '
        function tagged_line(t) { return (t ~ /\/\*[ \t]*\[(WIRE|SDK|POLICY)\]/) }
        # A member declaration: has a semicolon, is not inside a comment, and is
        # not a function prototype at file scope (we are inside a brace).
        function is_member(t) {
            if (t !~ /;/) { return 0 }
            if (t ~ /^[ \t]*[*]/) { return 0 }
            if (t ~ /^[ \t]*\/\*/ && t !~ /;[ \t]*(\/\*|$)/) { return 0 }
            return 1
        }
        !open_at && (/typedef[ \t]+(struct|enum)[ \t]*\{/ || /^[ \t]*(struct|enum)[ \t]*\{[ \t]*$/) {
            open_at = FNR; n = 0; tags = 0; pending = 0; untagged = ""
            next
        }
        open_at && /^\}/ {
            if (tags > 0 && tags < n) {
                printf "%s:%d: %d of %d members tagged; untagged:%s\n",
                       F, open_at, tags, n, untagged
            }
            open_at = 0
            next
        }
        open_at {
            line = $0
            if (is_member(line)) {
                n++
                if (tagged_line(line) || pending) { tags++ }
                else { untagged = untagged " " FNR }
                pending = 0
            } else if (tagged_line(line)) {
                pending = 1
            }
        }
    ' "$f")
    [ -n "$m" ] && bad="$bad$m
"
done
if [ -n "$bad" ]; then
    fail 'an aggregate is tagged at the type level or at every member, never half' \
         'an untagged member of a half-tagged struct is ambiguous, and that ambiguity is how a wrong tag survives' \
         "$bad"
else
    ok 'an aggregate is tagged at the type level or at every member, never half'
fi

# =============================================================================
# 17. The generated documents are current, and every marker is well formed.
#
# include/openenv/openenv.h promises that `make docs` turns the tags into an
# index "so the index of what is and is not protocol cannot drift from the
# code". A generator nobody runs is a promise nobody keeps, so the check is the
# generator in --check mode: a stale docs/BOUNDARY.md, docs/WARTS.md or
# docs/GAPS.md fails here, and so does a WART- or GAP- marker that has some of
# its fixed body and not the rest.
# =============================================================================
if [ ! -f tools/gendocs.sh ]; then
    skip 'generated docs are current' 'tools/gendocs.sh does not exist yet'
else
    out=$(sh tools/gendocs.sh --check 2>&1)
    if [ $? -ne 0 ]; then
        fail 'generated docs are current, and every marker is well formed' \
             'a generator nobody runs is an index that has already drifted' "$out"
    else
        ok 'generated docs are current, and every marker is well formed'
    fi
fi

# =============================================================================
# 18. Every function an installed header declares can be LINKED.
#
# A consumer who includes <openenv/openenv.h> and calls something that is not in
# libopenenv.a gets a link error, and the header gave them no warning. Phase
# boundaries make that easy to do by accident: the serving and client sections
# are declared in full and arrive later.
#
# So the rule is not "no unimplemented declarations" — it is "every one of them
# is on THIS list". The allowlist is the honest form of the promise, it is
# visible in one place, and it shrinks as the phases land. A name that resolves
# and is still listed here is also a failure, so the list cannot go stale in the
# other direction either.
# =============================================================================
# EMPTY, AND THAT IS THE POINT. It held the eight serving names and then the
# eleven oe_client_* ones, from the day the installed header declared them until
# the day each layer landed. The rule's other half — a name that resolves and is
# still listed here is ALSO a failure — is what made emptying this line part of
# finishing the work rather than a tidy-up nobody was owed.
NOT_YET=''

if [ -z "$LIBS" ]; then
    skip 'every declared public function links' 'no libopenenv.a built yet — run make first'
elif ! command -v nm >/dev/null 2>&1; then
    skip 'every declared public function links' 'nm not available'
elif [ -z "$PUBLIC_HDR" ]; then
    skip 'every declared public function links' 'include/ has no headers yet'
else
    # A prototype starts at column 0 and ends in a semicolon; the name is the
    # first oe_-identifier immediately followed by `(`. That deliberately misses
    # a function-POINTER member (indented) and a mention in prose (a comment).
    grep -hE '^[A-Za-z_].*;[[:space:]]*(/\*.*)?$' $PUBLIC_HDR 2>/dev/null \
    | grep -oE 'oe_[a-z0-9_]+[[:space:]]*\(' \
    | sed -e 's/[[:space:]]*($//' -e 's/($//' -e 's/(//' \
    | sort -u > "$TMPD/declared"
    for lib in $LIBS; do
        nm --defined-only "$lib" 2>/dev/null || nm -g "$lib" 2>/dev/null
    done | awk 'NF >= 3 && $2 ~ /^[TDBR]$/ { print $3 }' \
         | sed 's/^_//' | sort -u > "$TMPD/defined"

    missing=$(comm -23 "$TMPD/declared" "$TMPD/defined")
    bad=''
    for n in $missing; do
        case " $NOT_YET " in
            *" $n "*) ;;
            *) bad="$bad$n  declared in an installed header, defined nowhere
";;
        esac
    done
    for n in $NOT_YET; do
        if grep -qx "$n" "$TMPD/defined" 2>/dev/null; then
            bad="$bad$n  now links; remove it from the NOT_YET list in tools/check.sh
"
        fi
    done
    if [ -n "$bad" ]; then
        fail 'every declared public function links (or is on the not-yet list)' \
             'a consumer who calls a declared-but-absent function gets a link error and no warning' \
             "$bad"
    else
        ok "every declared public function links ($(printf '%s' "$NOT_YET" | wc -w | tr -d ' ') awaiting a later phase)"
    fi
fi

# =============================================================================
# 18b. Every public function EXECUTES at least once — not merely links.
#
# Rule 18 proves a declared function is DEFINED. `nm` cannot tell a working
# function from a plausible one: the WS reward encoder was linked, indexed and
# WRONG, run by zero of twenty-three binaries, and eight [SDK] value helpers plus
# oe_version sat the same way — declared, defined, linked, never once called.
# This rule reads the coverage a `make coverage` run leaves in build/cov and
# fails when a PUBLIC function executed zero times, unless it is on the ledger
# below with a reason. Adding the eight tests that now exercise those helpers is
# what emptied this rule of them; the ledger holds only what the hermetic suite
# genuinely cannot reach.
#
# IT IS NOT IN THE HERMETIC GATE, AND CANNOT BE. Its input is a --coverage build
# of the whole suite — a measurement `make coverage` produces, not a cost every
# `make check` may pay (item 18: coverage NEVER gates). So it LOUD-SKIPs two
# ways, kept apart: no gcov at all, or gcov present but no data captured yet.
# Run `make coverage`, then `make check`, and it is live. Same discipline as the
# nm, c++, gcov-less and fuzz rules: a tool or an input that is absent is a SKIP,
# never a silent pass and never a hard fail of a normal gate.
#
# THE LEDGER IS THE HONEST FORM OF "NOT COVERED". A name here is a decision a
# reader can see and argue with; a hole is not. Its other half — a ledger name
# that DID run is ALSO a failure — is what keeps it from fossilizing, exactly as
# rule 18's NOT_YET list does. The three below are the server's blocking edges:
#   oe_serve       the blocking accept loop. The suite drives the embeddable
#                  seam it wraps (oe_server_fds/tick, oe_server_poll), which
#                  shares its body; the blocking form owns the thread until a
#                  signal, and an in-process suite that must return to run the
#                  next case cannot host that. tools/docker.sh runs it for real.
#   oe_serve_stop  only reachable while oe_serve blocks; the suite exercises the
#                  wake-pipe path it uses through the SIGTERM handler
#                  oe_server_new installs, but never calls the public stopper
#                  because it never runs the loop that stopper is for.
#   oe_main        the argv dispatcher for the installed `openenv` binary. The
#                  suite links the library and drives oe_env/oe_server directly,
#                  and deliberately never spawns the CLI process (docker.sh and
#                  the demo do, and neither is hermetic).
# =============================================================================
COV_LEDGER='oe_serve oe_serve_stop oe_main'

if ! command -v gcov >/dev/null 2>&1; then
    skip 'every public function executes at least once' 'gcov not available'
elif [ -z "$PUBLIC_HDR" ]; then
    skip 'every public function executes at least once' 'include/ has no headers yet'
else
    cov_funcs=$(sh tools/coverage.sh funcs build/cov 2>/dev/null)
    if [ -z "$cov_funcs" ]; then
        skip 'every public function executes at least once' \
             'no coverage data in build/cov — run `make coverage` first'
    else
        # The public functions, extracted exactly as rule 18 extracts them, so
        # the two rules cannot disagree about what "public" means.
        grep -hE '^[A-Za-z_].*;[[:space:]]*(/\*.*)?$' $PUBLIC_HDR 2>/dev/null \
        | grep -oE 'oe_[a-z0-9_]+[[:space:]]*\(' \
        | sed -e 's/[[:space:]]*($//' -e 's/($//' -e 's/(//' \
        | sort -u > "$TMPD/pubfn"
        printf '%s\n' "$cov_funcs" | awk '$1 == "RAN" { print $3 }' | sort -u \
            > "$TMPD/ran"
        bad=''
        while IFS= read -r n; do
            [ -n "$n" ] || continue
            grep -qx "$n" "$TMPD/ran" && continue    # executed at least once: good
            case " $COV_LEDGER " in
                *" $n "*) ;;                          # deliberately unexercised
                *) bad="$bad$n  is public and executed zero times across the suite — add a test that calls it, or a COV_LEDGER entry with the reason
";;
            esac
        done < "$TMPD/pubfn"
        for n in $COV_LEDGER; do
            grep -qx "$n" "$TMPD/ran" \
                && bad="$bad$n  is on COV_LEDGER and now executes; remove it from the ledger in tools/check.sh
"
        done
        if [ -n "$bad" ]; then
            fail 'every public function executes at least once (or is on the coverage ledger)' \
                 'nm proves a function LINKS; only a run proves it WORKS, and this is what catches the plausible-but-never-called public function' \
                 "$bad"
        else
            ok "every public function executes at least once ($(printf '%s' "$COV_LEDGER" | wc -w | tr -d ' ') on the coverage ledger)"
        fi
    fi
fi

# =============================================================================
# 19. The README's `make lines` transcript is not structurally stale.
#
# docs/TOUR.md tells every reader to run `make lines` before reading anything,
# and README.md prints a recorded transcript of it as the project's sharpest
# claim. Those two drifted until the transcript said the protocol layer was 0
# lines while the target printed 7,719 — the exact opposite of the thesis,
# published by the instrument itself.
#
# The check is a TOLERANCE and not an equality on purpose. A one-line edit must
# not fail the build, and a transcript that has to be re-recorded on every
# commit is a transcript people learn to regenerate without reading. Ten percent
# catches the failure that actually happened — a whole layer appearing or
# doubling — and ignores the drift that does not matter.
#
# ONLY THE `CODE` COLUMN IS CHECKED, AND THAT IS DELIBERATE — but it was not
# STATED, which meant a reader of this rule reasonably assumed the whole
# transcript was covered and the TOTAL column drifted nine lines unnoticed
# during a documentation pass. TOTAL counts comments, and this project adds
# comments constantly and on purpose; a rule that fired every time somebody
# explained something would be a rule that taught people not to explain things.
# The CODE column is the one carrying the claim. TOTAL is re-pasted by hand when
# the transcript is re-recorded, and the two counts a reader might compare —
# `envs/` and the corpus — have rules of their own (19b, and section 22).
# =============================================================================
if [ ! -f README.md ] || [ ! -f Makefile ]; then
    skip "README's line-count transcript is current" 'no README.md yet'
else
    bad=''
    for row in 'proto  (THE PROTOCOL)' 'wire   (RFC plumbing)'; do
        # The CODE column is the first bare integer on the row, in both the
        # target's output and the README's transcript — which is what lets the
        # transcript carry a trailing "<- ..." annotation and still be read.
        first_int="{ for (i = 1; i <= NF; i++) if (\$i ~ /^[0-9]+\$/) { print \$i; exit } }"
        real=$(make --no-print-directory -s lines-row \
                    DIR=$(printf '%s' "$row" | awk '{print "src/" $1}') \
                    LABEL="$row" 2>/dev/null | awk "$first_int")
        shown=$(grep -F "$row" README.md | head -1 | awk "$first_int")
        case "${real:-}${shown:-}" in
            *[!0-9]*|'') bad="$bad$row: could not read both figures
"; continue;;
        esac
        # |real - shown| * 10 > real  =>  more than ten percent adrift.
        d=$((real - shown)); [ "$d" -lt 0 ] && d=$((-d))
        if [ "$real" -eq 0 ] || [ $((d * 10)) -gt "$real" ]; then
            bad="$bad$row: README says $shown, make lines says $real
"
        fi
    done
    if [ -n "$bad" ]; then
        fail "README's line-count transcript is current" \
             'the README prints a recorded run of `make lines`; a stale one publishes the opposite of the claim' \
             "$bad"
    else
        ok "README's line-count transcript is current (within 10%)"
    fi
fi

# =============================================================================
# 19b. A whole-file line count asserted in prose is the count `wc -l` prints.
#
# Rule 19 guards the README's `make lines` transcript, which is the aggregate.
# It cannot see a number a FILE states about ITSELF — and one of those went
# stale in the worst way available: tour/01_minimal.c said "449 lines of C",
# named `wc -l` on itself as the command that produces it, and was 460. A number
# that cites the command refuting it is worse than an unsourced one.
#
# Unlike rule 19 this is an EQUALITY and not a tolerance, because there is
# nothing to average: one file, one integer, one command. Adding a comment to
# 01_minimal.c is meant to fail this, and the fix is to change the digit.
# =============================================================================
if [ ! -f tour/01_minimal.c ]; then
    skip 'whole-file line counts in prose match wc -l' 'no tour/01_minimal.c'
else
    real=$(wc -l < tour/01_minimal.c | tr -d ' ')
    bad=''
    # `NNN lines of C against 109 lines of Python` — the whole-file comparison,
    # in the file itself and in the sibling README that argues the same point.
    # The trailing `109` is what distinguishes it from `64 lines of C against 78
    # lines of Python`, which is the PROTOCOL HALF and a different measurement
    # (rule 19 covers that one, via `make lines`). Two counts that read alike and
    # mean different things is exactly why the discriminator is spelled out.
    for f in tour/01_minimal.c tour/README.md; do
        [ -f "$f" ] || continue
        for shown in $(grep -oE '[0-9]{2,5} lines of C against 109' "$f" \
                       | awk '{print $1}'); do
            [ "$shown" = "$real" ] || bad="$bad$f: says $shown, wc -l says $real
"
        done
    done
    [ -n "$(grep -lE '[0-9]{2,5} lines of C against 109' tour/01_minimal.c \
                     tour/README.md 2>/dev/null)" ] \
        || bad="${bad}the claim this rule checks is not in either file any more
"
    if [ -n "$bad" ]; then
        fail 'whole-file line counts in prose match wc -l' \
             'a number that names the command which refutes it is the worst kind of stale' \
             "$bad"
    else
        ok "whole-file line counts in prose match wc -l ($real)"
    fi
fi

# =============================================================================
# 19c. envs/README.md's `wc -l envs/*.c` transcript is the real thing.
#
# The directory a new environment author is told to start in opens with that
# command and its answer. It said `180, 113, 173` while the answer was
# `180, 113, 175`, because envs/rewards.c gained two lines and the transcript
# did not. Same defect as 19b, different file, and cheap enough to check
# exactly.
#
# IT USED TO HARDCODE THREE NUMBERS AND THREE NAMES, and envs/echo_tools.c is
# what showed that up: a FOURTH environment made the pattern match nothing at
# all, and a row that matches nothing SKIPS rather than fails. So the numbers and
# the names now both come from the same `wc -l` the reader is told to run, and
# the transcript is compared against both — a fifth environment named in the
# wrong order is now a failure instead of a silent skip.
# =============================================================================
if [ ! -f envs/README.md ]; then
    skip "envs/README.md's wc -l transcript is current" 'no envs/README.md'
else
    real=$(wc -l envs/*.c 2>/dev/null | grep -v ' total$' \
           | awk '{printf "%s%s", sep, $1; sep=", "}')
    names=$(wc -l envs/*.c 2>/dev/null | grep -v ' total$' \
            | sed 's|.*/||; s|\.c$||' | awk '{printf "%s%s", sep, $1; sep=", "}')
    row=$(grep -oE '# *[0-9]+(, [0-9]+)* \([a-z_]+(, [a-z_]+)*\)' envs/README.md \
          | head -1)
    shown=$(printf '%s' "$row" | sed 's/^# *//; s/ *(.*//')
    shown_names=$(printf '%s' "$row" | sed 's/^[^(]*(//; s/)$//')
    if [ -z "$row" ]; then
        skip "envs/README.md's wc -l transcript is current" 'no transcript row found'
    elif [ "$shown" = "$real" ] && [ "$shown_names" = "$names" ]; then
        ok "envs/README.md's wc -l transcript is current ($real)"
    else
        fail "envs/README.md's wc -l transcript is current" \
             'the first command in the directory a new author is sent to must print what it says' \
             "README says $shown ($shown_names), wc -l says $real ($names)"
    fi
fi

# =============================================================================
# 19d. THE ARCADE BANNER IS ONE FILE'S COPY, AND EVERY ARCADE SOURCE HOLDS IT.
#
# arcade/ is the ecosystem side of this repository's own boundary, and the
# marking that says so is seven lines at the top of every `.c` and `.h` there.
# arcade/CHARTER.md §0 is the master: this rule reads the seven out of its first
# fenced block and `cmp`s them against the head of each file.
#
# WHY IT EXISTS, WHICH IS THE UNCOMFORTABLE PART. Three documents already
# CLAIMED this rule — the charter promised it, site/arcade.html told a reader
# that `tools/check.sh` "reads them back", and arcade/README.md said the banner
# is why every file opens the same way — and the rule had never been written.
# `grep -n 'ARCADE\|banner' tools/check.sh` returned nothing. The banner
# happened to be byte-identical in all seven files, so the claim was true and
# unenforced, which is the worst of the three possible states: nobody would
# find out on the day it stopped being true. A published statement about this
# repository's own gate is a statement the gate has to make good on.
#
# ONE FENCE, NOT A LINE RANGE. Extracting `sed -n '16,22p'` would break the day
# a paragraph is added above it and the rule would then be comparing prose.
# =============================================================================
ARCADE_SRC=$(sources arcade)
if [ -z "$ARCADE_SRC" ] || [ ! -f arcade/CHARTER.md ]; then
    skip 'every arcade source opens with the charter banner' \
         'no arcade/ sources or no arcade/CHARTER.md'
else
    banner=$(awk '/^```c$/ { inb = 1; next } inb && /^```$/ { exit } inb { print }' \
             arcade/CHARTER.md)
    lines=$(printf '%s\n' "$banner" | grep -c '')
    bad=''
    for f in $ARCADE_SRC; do
        if [ "$(head -"$lines" "$f")" != "$banner" ]; then
            bad="$bad$f  first $lines lines differ from arcade/CHARTER.md's fence
"
        fi
    done
    if [ -z "$banner" ] || [ "$lines" -lt 5 ]; then
        fail 'every arcade source opens with the charter banner' \
             'the master copy is the first ```c fence in arcade/CHARTER.md §0' \
             'that fence is missing or too short to be the banner'
    elif [ -n "$bad" ]; then
        fail 'every arcade source opens with the charter banner' \
             'a marking that drifts one file at a time is a marking nobody can trust' \
             "$bad"
    else
        ok "every arcade source opens with the charter banner ($lines lines, $(
            printf '%s\n' $ARCADE_SRC | grep -c '') files)"
    fi
fi

# =============================================================================
# 19e. arcade/words.h — THE SHAPE OF THE DICTIONARY IS A CONTRACT.
#
# Three readers depend on it: wordle.c's answer pick is
# `ARCADE_WORDS[mix(seed) % N]`, so a word inserted anywhere above the answer
# changes what EVERY seed selects and stales every transcript in
# arcade/recordings.txt; the lookup is a binary search, so the order is
# load-bearing; and `feedback` indexes letters by `c - 'a'`, so a byte outside
# [a-z] would run off a 26-slot table.
#
# words.h's own header states all five clauses and used to say "every clause of
# it is a check rule" while none of them was. It is checked here instead of
# trusted: lowercase, five letters, strictly ascending (which subsumes
# uniqueness and is what the binary search actually needs), and enough of them
# for the trainer's forty-opener sample to mean something.
#
# ONLY THE TABLE IS READ, not the file: the header's own prose contains
# `{"seed": N}`, and a naive `grep -o '"[a-z]*"'` over the whole file reads
# `seed` as a four-letter dictionary entry. The awk below starts at the array's
# definition and stops at its closing brace.
# =============================================================================
if [ ! -f arcade/words.h ]; then
    skip 'arcade/words.h is lowercase, five letters, ascending, and long enough' \
         'no arcade/words.h'
else
    verdict=$(awk '
        /^static const char ARCADE_WORDS/ { inb = 1; next }
        inb && /^};/                      { exit }
        inb {
            n = split($0, tok, "\"")
            for (i = 2; i <= n; i += 2) {
                w = tok[i]
                total += 1
                if (w !~ /^[a-z][a-z][a-z][a-z][a-z]$/) {
                    printf "not five lowercase letters: %s\n", w
                    bad += 1
                } else if (prev != "" && w <= prev) {
                    printf "not strictly after the word before it: %s after %s\n", w, prev
                    bad += 1
                }
                prev = w
                if (bad >= 5) { print "(more suppressed)"; exit }
            }
        }
        END {
            if (total < 800) {
                printf "only %d entries; the contract says at least eight hundred\n", total
            } else if (bad == 0) {
                printf "COUNT %d\n", total
            }
        }' arcade/words.h)
    case "$verdict" in
    'COUNT '*)
        ok "arcade/words.h is lowercase, five letters, ascending, and long enough (${verdict#COUNT })"
        ;;
    *)
        fail 'arcade/words.h is lowercase, five letters, ascending, and long enough' \
             'the order picks the answer for every seed and the binary search needs it' \
             "$verdict"
        ;;
    esac
fi

# =============================================================================
# 20. Every cap wire/limits.h defines is REFERENCED by the library.
#
# THE DEFECT THIS EXISTS TO CATCH IS PROSE DRIFTING AWAY FROM CODE, and it was
# a real one: OE_MSG_ARENA_FACTOR and OE_MSG_ARENA_SLACK were defined, were
# described in the present tense as the formula the server derived every message
# budget from, and were referenced by NOTHING. `grep -rn OE_MSG_ARENA_FACTOR
# src/server/` returned nothing at all, which is the mechanical signal that a
# documented defence is absent — and no other rule in this file could see it,
# because a comment that is merely false compiles perfectly.
#
# THE RULE IS NAMED FOR WHAT IT CHECKS, WHICH IS NOT ENFORCEMENT. It greps.
# A constant that appears only inside a comment counts, and so would one used by
# nothing but a test — so the search is `src include` and not the whole tree,
# which at least means a cap kept alive by a test is not certified as a defence.
# Whether a referenced cap is actually enforced at the right place is a question
# for a reader, and every one of the 55 was audited by hand; what this rule can
# see is the day one stops being mentioned at all.
#
# A constant used only inside limits.h (to build another constant) passes: that
# is a real use, and it is how the derived budget is spelled today. A constant
# used NOWHERE does not.
# =============================================================================
if [ -f src/wire/limits.h ]; then
    unused=''
    # The include guard is not a cap. Everything else on a `#define OE_...` line
    # in this file is.
    for name in $(sed -n 's/^#define \(OE_[A-Z0-9_]*\).*/\1/p' src/wire/limits.h \
                  | grep -v '^OE_WIRE_LIMITS_H$'); do
        # One use is the definition itself; anything past that is a reference.
        n=$(grep -rlF "$name" src include 2>/dev/null | wc -l)
        uses=$(grep -rhoF "$name" src include 2>/dev/null | wc -l)
        if [ "$n" -le 1 ] && [ "$uses" -le 1 ]; then
            unused="$unused$name is defined in wire/limits.h and referenced nowhere in src/ or include/
"
        fi
    done
    if [ -n "$unused" ]; then
        fail 'every cap in wire/limits.h is referenced by the library' \
             'a constant nothing reads is a defence the comment beside it claims and the code does not implement' \
             "$unused"
    else
        ok 'every cap in wire/limits.h is referenced by the library'
    fi
else
    skip 'every cap in wire/limits.h is referenced by the library' 'no wire/limits.h'
fi

# =============================================================================
# 20b. Every row of the generated tag tables names something declared where it
#      says it is.
#
# The regression test for the worst rows docs/BOUNDARY.md ever produced. The
# symbol extractor in tools/gendocs.sh took the RETURN TYPE of a function-pointer
# member, so `oe_err (*reset)(...)` indexed itself as `oe_err` and
# `void (*fini)(...)` as `void` — and the four `oe_env` callbacks, which are the
# whole authoring contract, appeared as four identical rows. A reader who opened
# the index to ask "is `reset` [WIRE] or [SDK]?" could not tell.
#
# The four callbacks ARE the negative test: revert the extractor and this rule
# fires on them.
# =============================================================================
#
# THE INVARIANT IS NOT A BLACKLIST — `oe_arena` and `oe_kind` are legitimate
# rows, because those types are themselves declared and tagged. It is:
#
#   A ROW WHOSE SYMBOL IS A TYPE NAME MUST BE THAT TYPE'S OWN DECLARATION.
#
# The type names are collected from the tree rather than listed, plus the C
# keywords, so a type added tomorrow is covered without editing this rule. A row
# is that type's declaration when the cited line is `typedef … name;` or when a
# `} name;` closes the block it opens. `oe_err (*reset)(…)` satisfies neither,
# and neither does `void (*fini)(…)`.
if [ -f docs/BOUNDARY.md ]; then
    bad=$(awk '
        BEGIN {
            split("void int long char float double unsigned signed short " \
                  "size_t bool const static struct enum union", kw, " ")
            for (k in kw) { TYPE[kw[k]] = 1 }
        }
        FILENAME == "docs/BOUNDARY.md" {
            if ($0 !~ /^\| `[^`]+` \| `[^`]+:[0-9]+`/) { next }
            s = $0; sub(/^\| `/, "", s); sub(/`.*$/, "", s)
            w = $0; sub(/^\| `[^`]+` \| `/, "", w); sub(/`.*$/, "", w)
            f = w; sub(/:[0-9]+$/, "", f)
            l = w; sub(/^.*:/, "", l)
            # `+ 0` is load-bearing: without it the line number stays a STRING
            # and the forward scan below compares "78" against 494 as text,
            # which is false, so the scan never runs and every block-form
            # typedef reports as undeclared.
            n++; RSYM[n] = s; RF[n] = f; RL[n] = l + 0
            next
        }
        {
            SRC[FILENAME "\t" FNR] = $0; LAST[FILENAME] = FNR
            # Every type this tree declares, in both spellings.
            if (match($0, /^\}[ \t]*[A-Za-z_][A-Za-z0-9_]*[ \t]*;/)) {
                t = $0; sub(/^\}[ \t]*/, "", t); sub(/[ \t]*;.*$/, "", t)
                TYPE[t] = 1
            }
            if ($0 ~ /^typedef[ \t]/ \
                && match($0, /[A-Za-z_][A-Za-z0-9_]*[ \t]*;/)) {
                t = substr($0, RSTART, RLENGTH); sub(/[ \t]*;$/, "", t)
                TYPE[t] = 1
            }
        }
        END {
            for (i = 1; i <= n; i++) {
                if (!(RSYM[i] in TYPE)) { continue }   # not a type: not our business
                if (!(RF[i] in LAST)) { continue }     # a file outside the set
                found = 0
                # The one-line form, within the doc comment the tag may have
                # opened: `typedef struct oe_session oe_session;`.
                for (j = RL[i]; j <= LAST[RF[i]] && j < RL[i] + 40; j++) {
                    if (SRC[RF[i] "\t" j] ~ /^typedef[ \t]/ \
                        && SRC[RF[i] "\t" j] ~ ("[^A-Za-z0-9_]" RSYM[i] "[ \t]*;")) {
                        found = 1; break
                    }
                }
                # The block form: the name is on the closing brace.
                for (j = RL[i]; !found && j <= LAST[RF[i]] && j < RL[i] + 200; j++) {
                    if (SRC[RF[i] "\t" j] ~ ("^\\}[ \t]*" RSYM[i] "[ \t]*;")) {
                        found = 1; break
                    }
                }
                if (!found) {
                    printf "%s:%s is indexed under the type name `%s`, and does not declare that type\n", \
                        RF[i], RL[i], RSYM[i]
                }
            }
        }
    ' docs/BOUNDARY.md $(find include src envs tour examples -type f \
        \( -name '*.c' -o -name '*.h' \) 2>/dev/null | sort))
    if [ -n "$bad" ]; then
        fail 'no generated tag row is indexed under a type it does not declare' \
             'the symbol extractor took a return type instead of a declarator; fix tools/gendocs.sh and run make docs' \
             "$bad"
    else
        ok 'no generated tag row is indexed under a type it does not declare'
    fi
else
    skip 'no generated tag row is indexed under a type it does not declare' 'no docs/BOUNDARY.md'
fi

# =============================================================================
# 20c. The `READ:n` markers in the tree are exactly the steps in docs/TOUR.md.
#
# ARCHITECTURE §3 defines the convention — "`READ:` marks the guided reading
# path; the number is the step" — and §8.4 describes the tour as "marked
# `READ:n` in the tree". `grep -rn READ: src` returned nothing at all for three
# milestones, so the mapping existed only inside a document a reader may never
# have opened, and the mechanism chosen precisely so the path survives in the
# tree did not exist.
#
# What makes the markers worth placing is this rule: the set of numbers in the
# source and the set of numbered rows in the table must be equal, so neither can
# be edited without the other. Step 1 is README.md and is not source, so it is
# the one row with nothing to mark.
# =============================================================================
if [ -f docs/TOUR.md ]; then
    in_tree=$(grep -rhoE 'READ:[0-9]+[a-z]?' $ALL_SRC 2>/dev/null \
              | sed 's/^READ://' | sort -u)
    in_doc=$(grep -oE '^\| [0-9]+[a-z]? \|' docs/TOUR.md \
             | sed 's/^| //; s/ |$//' | grep -v '^1$' | sort -u)
    if [ -z "$in_tree" ]; then
        fail 'the READ: markers are the steps in docs/TOUR.md' \
             'ARCHITECTURE 3 puts the reading path in the tree so it survives being read from an editor' \
             'no READ: marker anywhere in the source'
    elif [ "$in_tree" != "$in_doc" ]; then
        fail 'the READ: markers are the steps in docs/TOUR.md' \
             'the tour and the tree disagree about which files are on the path' \
             "in the tree: $(printf '%s' "$in_tree" | tr '\n' ' ')
in the doc:  $(printf '%s' "$in_doc" | tr '\n' ' ')"
    else
        ok "the READ: markers are the steps in docs/TOUR.md ($(printf '%s\n' "$in_tree" | wc -l | tr -d ' ') of them)"
    fi
else
    skip 'the READ: markers are the steps in docs/TOUR.md' 'no docs/TOUR.md'
fi

# =============================================================================
# 21b. The Dockerfile says one port number, in three places.
#
# EXPOSE, CMD and HEALTHCHECK each carry it, because Docker does not expand a
# build argument inside an exec-form array and a scratch image has no /bin/sh to
# use shell form with. Three literals is the only shape available; three
# literals that disagree is a server reported dead by the daemon while it answers
# 200 from outside, which was MEASURED before this rule existed. So the three are
# compared here instead of trusted.
# =============================================================================
# BOTH images carry the three literals: the repo's own, and examples/starter/'s
# vendoring image (item 22), which fetches the library at a pin instead of
# COPYing a checkout. They are checked in one pass and one rule, so a port moved
# in either one fails here — statically, before any docker build — and the
# starter case in tools/embed.sh never reaches a container the daemon would call
# dead.
port_seen=''
port_bad=''
for D in Dockerfile examples/starter/Dockerfile; do
    [ -f "$D" ] || continue
    port_seen="$port_seen $D"
    p_expose=$(sed -n 's/^EXPOSE  *\([0-9]*\).*/\1/p' "$D" | head -1)
    p_health=$(sed -n 's/.*"healthcheck", *"--port", *"\([0-9]*\)".*/\1/p' "$D" | head -1)
    p_cmd=$(sed -n 's/^CMD \["--port", *"\([0-9]*\)"\].*/\1/p' "$D" | head -1)
    # EXPOSE takes the build argument, so its literal is the ARG default.
    [ -n "$p_expose" ] || p_expose=$(sed -n 's/^ARG OE_PORT=\([0-9]*\).*/\1/p' "$D" | head -1)
    if [ -z "$p_expose" ] || [ -z "$p_health" ] || [ -z "$p_cmd" ]; then
        port_bad="$port_bad$D: one of the three could not be read at all — EXPOSE/ARG=[$p_expose] HEALTHCHECK=[$p_health] CMD=[$p_cmd]
"
    elif [ "$p_expose" != "$p_health" ] || [ "$p_health" != "$p_cmd" ]; then
        port_bad="$port_bad$D: the daemon would probe a port the server is not on, and report a working container unhealthy — EXPOSE/ARG=$p_expose HEALTHCHECK=$p_health CMD=$p_cmd
"
    fi
done
if [ -z "$port_seen" ]; then
    skip 'the Dockerfile states one port, three times' 'no Dockerfile'
elif [ -n "$port_bad" ]; then
    fail 'the Dockerfile states one port, three times' \
         'a Dockerfile states its port more than one way' \
         "$port_bad"
else
    ok "the Dockerfile states one port, three times ($(printf '%s' "$port_seen" | sed 's/^ //; s/ /, /g'))"
fi

# =============================================================================
# 21. One version, in two places, and they may not drift.
#
# The Makefile's VERSION fills in openenv.pc, which is what pkg-config and every
# distribution package built from it will report. oe_version() in
# src/proto/value.c is what a C caller gets. A library that answers one number
# to its packager and another to its callers is worse than a library with no
# version at all: the two disagree exactly when somebody is trying to find out
# which build they have.
#
# The alternative — deriving one from the other — was rejected because both
# derivations are worse than this check. Generating a header at build time gives
# the project a generated file to explain; sed'ing the number out of a .c file
# makes the Makefile depend on that file's formatting.
# =============================================================================
if [ ! -f Makefile ] || [ ! -f src/proto/value.c ]; then
    skip 'the version is the same in the Makefile and in oe_version()' \
         'no Makefile or no src/proto/value.c'
else
    mk_ver=$(sed -n 's/^VERSION[ 	]*=[ 	]*\([0-9][0-9A-Za-z.+-]*\).*/\1/p' \
             Makefile | head -1)
    c_ver=$(sed -n 's/.*return "\([0-9][0-9A-Za-z.+-]*\)";.*/\1/p' \
            src/proto/value.c | head -1)
    if [ -z "$mk_ver" ] || [ -z "$c_ver" ]; then
        fail 'the version is the same in the Makefile and in oe_version()' \
             'one of the two could not be read at all' \
             "Makefile VERSION=[$mk_ver]  oe_version()=[$c_ver]"
    elif [ "$mk_ver" != "$c_ver" ]; then
        fail 'the version is the same in the Makefile and in oe_version()' \
             'openenv.pc would report one number and a C caller another' \
             "Makefile VERSION=$mk_ver  oe_version()=$c_ver"
    else
        ok "the version is the same in the Makefile and in oe_version() ($mk_ver)"
    fi
fi

# =============================================================================
# 21d. THE DETERMINISTIC FUZZ REPLAY — the property oracles and every committed
#      regression seed, run once with zero mutation, on every gate.
#
# THE BLIND SPOT THIS CLOSES. Every other rule in this file, and the whole
# replay in tests/t_replay.c, watches bytes WITHIN an exchange: given this
# request, is that response the one the reference emitted. The fuzz targets
# carry the invariants a byte-diff cannot state — a parser that returns the
# right bytes with the wrong length, a writer that emits a document we would
# refuse from a peer, a reader whose answer depends on how the peer chopped its
# writes (docs/FUZZING.md section 1 names them). Until this rule they ran only
# under `make fuzz-run`, which no gate obliges anyone to type, so every
# committed regression seed — including the two real library bugs among them —
# could rot unnoticed between campaigns. Now the oracles fire and the seeds
# replay on every `make check`.
#
# IT IS THE REPLAY THAT JOINS THE GATE, NOT THE CAMPAIGN. `tools/fuzz.sh run 0`
# builds the six targets and pushes the derived seed corpus and every committed
# seed through each entry point ONCE, then exits: SECONDS=0 is zero mutation
# (standalone_main.c's mutation loop is `if (secs > 0)`; libFuzzer is handed the
# files rather than the directory, which runs each once and returns). A gate
# whose cost is a tunable parameter is a gate contributors learn to skip — which
# is why the mutation runs and `make autobahn` stay out — and this replay has no
# such knob to turn.
#
# LOUD SKIP, NOT SILENT PASS, when the build cannot be produced: no compiler at
# all, or a toolchain that cannot compile the sanitizer build. Same discipline
# as the nm, c++ and clang-format rules above. The three outcomes are kept
# apart: a target that dies is a FAIL, a build that never ran is a SKIP, and the
# discriminator is fuzz.sh's own `A TARGET DIED` line, printed only when one did.
# =============================================================================
if ! command -v "$CC_PROG" >/dev/null 2>&1; then
    skip 'the fuzz oracles and committed seeds replay with no crash' \
         "no compiler ($CC)"
elif [ ! -f tools/fuzz.sh ]; then
    skip 'the fuzz oracles and committed seeds replay with no crash' \
         'tools/fuzz.sh does not exist yet'
else
    if CC="$CC" sh tools/fuzz.sh run 0 > "$TMPD/fuzz.log" 2>&1; then
        fz_summary=$(sed -n \
            's/.*engine=\([^ ]*\).*[^0-9]\([0-9][0-9]*\) committed.*/\1 engine, \2 committed seeds/p' \
            "$TMPD/fuzz.log" | head -1)
        # THE SEED COUNTS IN PROSE, pinned to the log the replay just wrote.
        # docs/TOUR.md states the sum and both halves, docs/FUZZING.md states
        # each half — and both sat unguarded at 595/487 while the corpus grew
        # to 103 cases and the real counts moved to 631/523. Same producer,
        # same run, no second opinion.
        fz_der=$(sed -n 's/^fuzz: .*corpus=\([0-9][0-9]*\) in .*/\1/p' \
                 "$TMPD/fuzz.log" | head -1)
        fz_com=$(sed -n 's/^fuzz: .* \([0-9][0-9]*\) committed$/\1/p' \
                 "$TMPD/fuzz.log" | head -1)
        derive 'tools/fuzz.sh run 0: the seed corpus' \
               "${fz_der:-?} derived + ${fz_com:-?} committed = $((${fz_der:-0} + ${fz_com:-0})) seed inputs"
        pin_begin "the fuzz oracles and committed seeds replay with no crash (${fz_summary:-replayed})"
        if [ -n "$fz_der" ] && [ -n "$fz_com" ]; then
            pin "$((fz_der + fz_com))" "$NUM seed inputs" docs/TOUR.md
            pin "$fz_der" "$NUM derived from the captured corpus" docs/TOUR.md
            pin "$fz_com" "$NUM committed regression inputs" docs/TOUR.md
            pin "$fz_der" "writes $NUM files" docs/FUZZING.md
            pin "$fz_com" "$NUM files a recording cannot contain" docs/FUZZING.md
        else
            pin_note 'fuzz.sh printed no clean "corpus=N ... M committed" summary, so the seed counts in prose compare against nothing'
        fi
        pin_end 'the seed counts in prose are read off the same replay log that proves no seed crashes'
    elif grep -q 'A TARGET DIED' "$TMPD/fuzz.log"; then
        fail 'the fuzz oracles and committed seeds replay with no crash' \
             'a committed seed crashed a target or tripped a property oracle' \
             "$(cat "$TMPD/fuzz.log")"
    else
        skip 'the fuzz oracles and committed seeds replay with no crash' \
             'the sanitizer fuzz build did not complete (no working C99 sanitizer toolchain?)'
    fi
fi

# =============================================================================
# 22. THE DERIVED NUMBERS, EACH PAIRED WITH THE COMMAND THAT PRODUCES IT.
#
# The apparatus is at the top of this file, under "derived numbers: the
# machinery", and so is the incident. What follows is the list of claims: one
# rule per KIND of number, each naming its producer, then the files that state
# it. `make check` prints the whole set as a block at the end, so an author
# editing a sentence can read the truth off the same run.
#
# THE RULE THAT DECIDES WHETHER A NUMBER MAY BE WRITTEN DOWN AT ALL: a derived
# count lives in prose only where a rule below can see it. If you want to state
# one that is not here, add it here in the same change. `captured 87, grown to
# 91` is still tellable — a number that is HISTORY has no live producer and
# nothing to drift from; it is the present tense that needs a pair.
#
# WHAT THESE RULES ARE NOT. They do not decide that a sentence is TRUE. They
# decide that a number in it is the number its producer prints today, which is
# a smaller claim and the only one a grep can make. Rule 15 says the same thing
# about paths, for the same reason.
#
# THE ONE COUNT LEFT UNPAIRED, NAMED SO IT IS A DECISION AND NOT AN OVERSIGHT:
# Autobahn's 517, in docs/FUZZING.md, docs/SECURITY.md, docs/TOUR.md and
# README.md. Its producer is the specification's own suite, which runs in
# Docker under `make autobahn` and is not in this gate — pinning it here would
# mean pinning one document to another, which is the shape of the bug rather
# than the fix. It is also why the corpus rules below name their files: `216 of
# 517 Autobahn cases` and `91 byte-exact captured cases` are two counts that
# read alike and mean different things.
# =============================================================================

CORPUS=tests/fixtures/reference-corpus.json

# --- 22a. the corpus case count ----------------------------------------------
#
# THE COUNT THAT HAS GONE STALE MORE OFTEN THAN ANY OTHER NUMBER HERE — four
# times, in docs/TOUR.md, tests/README.md, src/proto/README.md,
# docs/PROVENANCE.md, README.md and site/index.html, every one of them a
# sentence whose whole job is to tell a reader how much evidence there is. The
# producer is `grep -c` over the corpus, which needs no Python and no jq: one
# `"kind":` per case, one `"request":` per HTTP case and per WebSocket frame,
# and both keys are written by interop/recapture.py and by nothing else.
if [ ! -f "$CORPUS" ]; then
    skip 'the corpus case count in prose is the count in the corpus' \
         'no reference-corpus.json'
    skip 'the corpus per-kind split in prose is the split in the corpus' \
         'no reference-corpus.json'
    skip 'every launcher and pin the corpus manifest names is in the tree' 'no reference-corpus.json'
else
    n_cases=$(grep -c '"kind":' "$CORPUS")
    n_http=$(grep -c '"kind": *"http"' "$CORPUS")
    n_ws=$(grep -c '"kind": *"ws"' "$CORPUS")
    n_exch=$(grep -c '"request":' "$CORPUS")
    derive "grep -c '\"kind\":' $CORPUS" "$n_cases cases"
    derive "  of which \"http\" / \"ws\"" "$n_http http, $n_ws ws"
    derive "grep -c '\"request\":' $CORPUS" "$n_exch exchanges"

    # `91-case corpus` and `ninety-one captured reference cases` are the same
    # claim; `the six corpus cases captured on port 8903` and `216 of 517
    # Autobahn cases` are not, and neither matches, because the adjectives this
    # shape tolerates are listed rather than wildcarded.
    #
    # THE SINGULAR NEEDS THE HYPHEN, and that is not pedantry: `one case is
    # split` and `one documented case` are English, they are not counts of the
    # corpus, and a shape that read them as counts would fire on two files that
    # are correct — which is how a rule gets switched off. `91-case corpus` is
    # the only singular spelling that means the whole of it.
    CASE_ADJ='(byte-exact |captured |reference |whole )*'
    CASE_SHAPE="($NUM $CASE_ADJ""cases|$NUM-$CASE_ADJ""case)"
    pin_begin 'the corpus case count in prose is the count in the corpus'
    pin "$n_cases" "$CASE_SHAPE" \
        README.md docs/PROVENANCE.md site/index.html tests/README.md \
        src/proto/README.md docs/TOUR.md docs/PORTING.md \
        docs/evidence/OBSERVED-WIRE.md
    pin_end 'a stale evidence count tells a reader the wrong thing about how much was checked'

    # --- 22b. the per-kind split ---------------------------------------------
    #
    # The header census in README.md and docs/NOT-THE-PROTOCOL.md — the
    # strongest single piece of evidence either of them offers — is stated as a
    # denominator: `seven header names across all 66 captured HTTP responses`.
    # A denominator that is not the size of the population is not evidence.
    pin_begin 'the corpus per-kind split in prose is the split in the corpus'
    pin "$n_http" "$NUM (captured )?HTTP (exchanges|responses|cases)" \
        README.md docs/PROVENANCE.md docs/NOT-THE-PROTOCOL.md src/wire/http.h
    pin "$n_http" "http cases: $NUM" docs/NOT-THE-PROTOCOL.md
    pin "$n_ws" "$NUM WebSocket (sessions|cases|exchanges)" docs/PROVENANCE.md
    pin_end 'the denominator of the header census is the number of HTTP cases in the corpus'

    # --- 22c. every launcher and pin the manifest names ----------------------------------
    #
    # `captured_with.servers` names the five launchers the corpus was recorded
    # against and `captured_with.packages` names the peer it was recorded from.
    # A launcher that moved is a corpus nobody can re-capture, and a pin that is
    # in the fossil and not in interop/requirements.txt is a peer the oracles
    # would grade against by accident. Rule 11 makes the same argument about
    # citations: the reader who cannot follow one is the cloner, so `resolves`
    # asks the index and not the disk.
    pin_begin 'every launcher and pin the corpus manifest names is in the tree'
    manifest_paths=$(sed -n '/"servers"/,/}/p' "$CORPUS" \
                     | sed -n 's/^.*": *"\([^"]*\)".*$/\1/p' \
                     | awk '{ print $1 }')
    seen=0
    for p in $manifest_paths; do
        case "$p" in
        */*|*.py) ;;                      # a path of ours
        *) continue ;;                    # `reference envs/echo_env` — not ours
        esac
        seen=$((seen + 1))
        resolves "$p" || pin_note "captured_with.servers names $p, which a cloner does not get"
    done
    [ "$seen" -gt 0 ] || pin_note 'captured_with.servers named no launcher at all'
    PIN_SITES=$((PIN_SITES + seen))
    if [ -f interop/requirements.txt ]; then
        pins=$(sed -n '/"packages"/,/}/p' "$CORPUS" \
               | sed -n 's/^ *"\([a-z0-9_-]*\)": *"\([0-9][0-9A-Za-z.+-]*\)".*$/\1==\2/p')
        [ -n "$pins" ] || pin_note 'captured_with.packages could not be read out of the corpus'
        for p in $pins; do
            PIN_SITES=$((PIN_SITES + 1))
            grep -qxF "$p" interop/requirements.txt \
                || pin_note "the corpus was captured against $p and interop/requirements.txt does not pin it"
        done
    fi
    pin_end 'a manifest entry that names nothing is a corpus nobody can re-capture or re-grade'
fi

# --- 22d. the replay verdict -------------------------------------------------
#
# THE PRODUCER IS THE BINARY ITSELF, and it costs a millisecond: t_replay
# replays the corpus through the pure functions with no socket and no clock, so
# `make check` can afford to ask it rather than trust a transcript.
#
# Two different things are checked, because the documents make two different
# kinds of claim. The transcript blocks are compared LINE FOR LINE against what
# the binary prints — those are quoted output and nothing about them is
# approximate. The prose around them ("the fourteen that do not replay", "a
# hundred and six exchanges") is checked against the SET of counts the binary
# produced, because no regex can tell which bucket a sentence means; see
# `pin_one_of` for what that does and does not buy.
T_REPLAY=$(find build -type f -name t_replay 2>/dev/null | sort | head -1)
if [ -z "${T_REPLAY:-}" ] || [ ! -x "$T_REPLAY" ]; then
    skip 'the replay verdict in prose is the verdict t_replay prints' \
         'no t_replay built yet — run make first'
else
    "$T_REPLAY" > "$TMPD/replay" 2>&1
    r_rep=$(sed -n 's/^ *REPLAYED  *\([0-9][0-9]*\) .*$/\1/p' "$TMPD/replay" | head -1)
    r_div=$(sed -n 's/^ *EXPECTED-DIVERGENT  *\([0-9][0-9]*\) .*$/\1/p' "$TMPD/replay" | head -1)
    r_oos=$(sed -n 's/^ *OUT-OF-SCOPE  *\([0-9][0-9]*\) .*$/\1/p' "$TMPD/replay" | head -1)
    r_exc=$(sed -n 's/^ *[0-9][0-9]* cases -> \([0-9][0-9]*\) exchanges.*$/\1/p' "$TMPD/replay" | head -1)
    # The divergent total split three ways: the boundary this project is about.
    # A document that quotes a subtotal line is verified against these by the
    # QUOTED block below, exactly as the three verdict lines above it are.
    r_ref=$(sed -n 's/^ *REFUSED  *\([0-9][0-9]*\) .*$/\1/p' "$TMPD/replay" | head -1)
    r_unr=$(sed -n 's/^ *UNREPRODUCIBLE  *\([0-9][0-9]*\) .*$/\1/p' "$TMPD/replay" | head -1)
    r_ny=$(sed -n 's/^ *NOT-YET  *\([0-9][0-9]*\) .*$/\1/p' "$TMPD/replay" | head -1)
    derive "$T_REPLAY" \
           "$r_rep replayed, $r_div divergent, $r_oos out-of-scope, $r_exc exchanges"
    derive "  the divergent, by verdict" \
           "$r_ref refused, $r_unr unreproducible, $r_ny not-yet"

    # Every line of t_replay's own that a document quotes, squeezed so the
    # column alignment of a transcript is not a review topic.
    QUOTED='^[[:space:]]*(REPLAYED|EXPECTED-DIVERGENT|REFUSED|UNREPRODUCIBLE|NOT-YET|OUT-OF-SCOPE|ok +t_replay:|[0-9]+ cases (->|from) )'
    squeeze() { sed -e 's/^[[:space:]]*//' -e 's/[[:space:]][[:space:]]*/ /g' \
                    -e 's/[[:space:]]*$//'; }
    grep -hE "$QUOTED" "$TMPD/replay" | squeeze | sort -u > "$TMPD/replay.said"

    pin_begin 'the replay verdict in prose is the verdict t_replay prints'
    case "$r_rep$r_div$r_oos$r_exc$r_ref$r_unr$r_ny" in
    ''|*[!0-9]*) pin_note 't_replay did not print the counts this rule reads' ;;
    esac
    for f in README.md docs/PROVENANCE.md tests/README.md; do
        [ -f "$f" ] || { pin_note "$f: this rule names it and it is not in the tree"; continue; }
        n=0
        grep -nE "$QUOTED" "$f" > "$TMPD/quoted" 2>/dev/null
        while IFS= read -r hit; do
            [ -n "$hit" ] || continue
            ln=${hit%%:*}
            txt=$(printf '%s' "${hit#*:}" | squeeze)
            n=$((n + 1)); PIN_SITES=$((PIN_SITES + 1))
            grep -qxF "$txt" "$TMPD/replay.said" \
                || pin_note "$f:$ln: \"$txt\" is not a line t_replay prints"
        done < "$TMPD/quoted"
        [ "$n" -gt 0 ] \
            || pin_note "$f: quotes no line of t_replay at all, so this rule is guarding nothing there"
    done
    pin_one_of "$r_rep $r_div $r_oos $r_exc" "$NUM exchanges" \
        README.md docs/PROVENANCE.md tests/README.md docs/NOT-THE-PROTOCOL.md
    pin_one_of "$r_rep $r_div $r_oos $r_exc" "$NUM reference-corpus exchanges" \
        tests/README.md
    pin "$r_div" "$NUM divergences?" docs/PROVENANCE.md interop/requirements.txt
    pin "$r_div" "$NUM (that do not replay|are named individually)" \
        docs/PROVENANCE.md tests/README.md
    # The tour restates the per-CASE split in words — `Eighty-eight replay
    # whole and one is split; the other fourteen are deliberate divergences` —
    # and said seventy-seven/thirteen from the 91-case era until v1.0.0's
    # audit, because a spelled-out number is still this number. The producer
    # is the same `cases ->` line the QUOTED block above verifies verbatim.
    r_whole=$(sed -n 's/.*exchanges: \([0-9][0-9]*\) replay whole.*/\1/p' \
              "$TMPD/replay" | head -1)
    r_nwhole=$(sed -n 's/.*replay whole, \([0-9][0-9]*\) do not.*/\1/p' \
               "$TMPD/replay" | head -1)
    pin "$r_whole" "$NUM replay whole" docs/TOUR.md
    pin "$r_nwhole" "other $NUM are deliberate divergences" docs/TOUR.md
    pin_end 'the counts are printed by the binary on every run; a document that quotes them differently is quoting nothing'
fi

# --- 22d-ii. the conformance ledger reports every exchange -------------------
#
# item 20. t_replay writes build/conformance/expectations.json — one entry per
# exchange, the machine-readable grading sheet docs/CONFORMANCE.md hands a
# second-language implementer instead of this C — when OE_CONFORMANCE_LEDGER
# names the file. The failure this guards is that sheet silently UNDER-REPORTING:
# an entry dropped from the array while the corpus and the assertions still say a
# hundred and six would let a Go author grade themselves complete against a sheet
# that omits the very cases they fail. So three producers must agree to the one —
# the entries actually written, the `totals.exchanges` the file states about
# itself, and the count tests/t_replay.c asserts — and any daylight between them
# fails BY NAME. Reuses 22d's $T_REPLAY and skips exactly as it does when the
# binary is unbuilt; build/ is gitignored, so the artifact is derived here, never
# committed.
if [ -z "${T_REPLAY:-}" ] || [ ! -x "$T_REPLAY" ]; then
    skip 'the conformance ledger reports every exchange' \
         'no t_replay built yet — run make first'
else
    mkdir -p build/conformance
    OE_CONFORMANCE_LEDGER=build/conformance/expectations.json "$T_REPLAY" \
        > /dev/null 2>&1
    LEDGER=build/conformance/expectations.json
    n_entries=$(grep -o '"verdict":' "$LEDGER" 2>/dev/null | wc -l | tr -d ' ')
    n_total=$(sed -n 's/.*"exchanges":\([0-9][0-9]*\).*/\1/p' "$LEDGER" 2>/dev/null | head -1)
    n_assert=$(sed -n 's/.*T_EQ_INT(n_exchanges, \([0-9][0-9]*\)).*/\1/p' tests/t_replay.c 2>/dev/null | head -1)
    if [ ! -s "$LEDGER" ] || [ -z "$n_total" ] || [ -z "$n_assert" ] || [ "$n_entries" = 0 ]; then
        fail 'the conformance ledger reports every exchange' \
             'the ledger, or a count read from it, is missing' \
             "$LEDGER  entries=[$n_entries]  totals.exchanges=[$n_total]  T_EQ_INT=[$n_assert]"
    elif [ "$n_entries" != "$n_total" ] || [ "$n_total" != "$n_assert" ]; then
        fail 'the conformance ledger reports every exchange' \
             'the entries written, the totals block, and the test assertion disagree — the ledger under-reports' \
             "entries=$n_entries  totals.exchanges=$n_total  T_EQ_INT=$n_assert"
    else
        ok "the conformance ledger reports every exchange ($n_entries written == totals == asserted)"
    fi
fi

# --- 22e. the test suite's own numbers ---------------------------------------
#
# THE CHECK SUM IS THE ONE NUMBER IN THIS FILE WHOSE PRODUCER IS NOT HERE, and
# saying so is the point. Adding up 10,936 assertions means running 23 binaries,
# two of which fork a server; that is fourteen seconds, and `make check` runs
# the suite immediately afterwards anyway. So the Makefile's `test-run` owns
# that comparison — it sums what the binaries printed and refuses when a
# document says something else — and what THIS rule owns is the half the
# Makefile cannot see: WHICH documents are covered.
#
# That distinction is not academic. `make test` guarded README.md alone, so
# tests/README.md — the file whose whole subject is the test suite — sat at
# 10,884 against a run of 10,936 with every gate green. A number stated in a
# file the producer does not read is exactly the class this section exists to
# close, so the file list lives in the Makefile as CHECKS_STATED_IN, every file
# on it must state the number, and no file off it may.
n_tbin=$(find tests -maxdepth 1 -name 't_*.c' 2>/dev/null | wc -l | tr -d ' ')
# The same set the Makefile's `all` links, arcade/ included: `programs=40` is
# printed by the build and stated in README.md, and a program the counter cannot
# see is a program the README can miscount.
n_prog=$( { find envs arcade tour examples -maxdepth 1 -name '*.c' 2>/dev/null
            find tests -maxdepth 1 -name 't_*.c' 2>/dev/null; } | wc -l | tr -d ' ')
SUM_SHAPE="$NUM checks, run twice"
DOCSET=$(ls README.md CONVENTIONS.md tests/README.md envs/README.md \
            tour/README.md examples/README.md site/index.html \
            interop/requirements.txt docs/*.md docs/evidence/*.md \
            src/*/README.md 2>/dev/null)
if [ ! -f Makefile ]; then
    skip 'the check sum is stated only where make test asserts it' 'no Makefile'
else
    stated_in=$(sed -n 's/^CHECKS_STATED_IN[ 	]*=[ 	]*//p' Makefile | head -1)
    pin_begin 'the check sum is stated only where make test asserts it'
    if [ -z "$stated_in" ]; then
        pin_note 'the Makefile has no CHECKS_STATED_IN, so nothing compares the sum to a run'
    else
        # Every file that states it is on the list, and every file on the list
        # states it. `sum` is whatever README.md says; `make test` is what makes
        # that the truth, and this only spreads it.
        sum=$(grep -ohEi "$SUM_SHAPE" README.md 2>/dev/null | grep -oEi "$NUM" \
              | head -1 | tr -d ',')
        [ -n "$sum" ] || pin_note 'README.md no longer states "<N> checks, run twice"'
        derive "make test (Makefile CHECKS_STATED_IN)" \
               "$sum checks, stated in: $stated_in"
        for f in $DOCSET; do
            grep -qEi "$SUM_SHAPE" "$f" 2>/dev/null || continue
            case " $stated_in " in
            *" $f "*) ;;
            *) pin_note "$f states the check sum and is not in the Makefile's CHECKS_STATED_IN, so nothing compares it to a run" ;;
            esac
        done
        [ -z "$sum" ] || pin "$sum" "$SUM_SHAPE" $stated_in
    fi
    derive "find tests -name 't_*.c'" "$n_tbin test binaries"
    derive "envs+arcade+tour+examples+tests sources" "$n_prog programs"
    pin "$n_tbin" "$NUM binaries" tests/README.md
    pin "$n_prog" "$NUM programs" README.md
    pin_end 'a count of the tests that the tests do not produce is a count nobody re-checks'
fi

# --- 22f. the oracles --------------------------------------------------------
#
# `make interop` is the strongest claim this repository makes — ten live checks
# whose judge is somebody else's code — and the count of them is stated in eight
# documents. The producer is the set of labels tools/interop.sh actually reports
# under, which is the only definition that cannot be padded.
#
# ELEVEN IS TEN PLUS THE CORPUS, and the off-by-one is real rather than a
# rounding: README.md and site/index.html open with the total, `Eleven oracles
# grade this implementation: one recorded corpus and ten live checks`. So the
# same producer pins both numbers, one of them plus one, and the two files that
# say `eleven` are named separately from the seven that say `ten`.
if [ ! -f tools/interop.sh ]; then
    skip 'the oracle count in prose is the number of oracles interop.sh reports' \
         'no tools/interop.sh'
else
    n_oracle=$(grep -ohE "^[[:space:]]*(ok|fail) +.?oracle [0-9]+[a-z]?:" \
                    tools/interop.sh | sed 's/.*oracle /oracle /' | sort -u \
               | wc -l | tr -d ' ')
    derive "tools/interop.sh: distinct 'oracle N:' labels" "$n_oracle live, +1 corpus = $((n_oracle + 1))"
    pin_begin 'the oracle count in prose is the number of oracles interop.sh reports'
    # site/index.html is in the first list because the door page compresses
    # the same claims into its own sentences — `fourteen live checks` in the
    # opening, `fourteen live oracles` under the mutation table, `the other
    # fourteen ask live` beside the transcript — and those said `ten` and
    # `eight` for two growth spurts while the pinned phrases around them
    # stayed green. A compression is still a count.
    pin "$n_oracle" "$NUM live (oracles|checks)" README.md site/index.html
    pin "$n_oracle" "other $NUM ask live" site/index.html
    pin "$n_oracle" "$NUM (live |more )?oracles" \
        docs/PROVENANCE.md docs/TOUR.md docs/PROTOCOL.md tests/README.md \
        examples/README.md docs/evidence/OBSERVED-WIRE.md \
        docs/evidence/REFERENCE-NOTES.md interop/requirements.txt
    pin "$((n_oracle + 1))" "$NUM oracles grade" README.md site/index.html
    pin_end 'the number of live oracles is the number of labels interop.sh reports under'
fi

# --- 22f2. the counted client protocol ---------------------------------------
#
# tour/03_client.c is the client half of the protocol — docs/PROTOCOL.md's
# twenty 8.B MUSTs — hand-written with src/wire/ and fenced into a protocol
# region and a socket region exactly as tour/01_minimal.c is, so `make
# lines-tour` counts them. The headline "N statements of client protocol" is a
# derived number that a stranger reads as the measure of the client boundary, so
# it lives in prose only where this rule can see it, and the producer is the same
# fence grep the Makefile target runs. The socket half is pinned too, because it
# is the number a reader compares against 01_minimal's 177 — the price of no
# WebSocket library, from the chair that initiates rather than answers.
if [ ! -f tour/03_client.c ]; then
    skip 'the counted client protocol size in prose is the size the fences produce' \
         'no tour/03_client.c'
else
    cl_f=tour/03_client.c
    cl_a=$(grep -n 'THE PROTOCOL BEGINS' "$cl_f" | head -1 | cut -d: -f1)
    cl_b=$(grep -n 'END OF THE PROTOCOL' "$cl_f" | head -1 | cut -d: -f1)
    cl_n=$(wc -l < "$cl_f" | tr -d ' ')
    pin_begin 'the counted client protocol size in prose is the size the fences produce'
    if [ -z "$cl_a" ] || [ -z "$cl_b" ]; then
        pin_note 'tour/03_client.c has lost one of its ==== fences, so the halves cannot be counted'
    else
        cl_proto=$(sed -n "${cl_a},${cl_b}p" "$cl_f" | grep -vcE '^[[:space:]]*(/\*|\*|//|$)')
        cl_sock=$(sed -n "${cl_b},${cl_n}p" "$cl_f" | grep -vcE '^[[:space:]]*(/\*|\*|//|$)')
        derive "tour/03_client.c fences (make lines-tour)" \
               "$cl_proto client protocol, $cl_sock socket"
        pin "$cl_proto" "$NUM statements of client protocol" \
            README.md docs/TOUR.md docs/PROTOCOL.md tour/README.md
        pin "$cl_sock" "$NUM statements of socket" tour/README.md
    fi
    pin_end 'a counted artifact whose count drifts from its prose is the drift the fences exist to end'
fi

# --- 22g. the cleanroom audit ------------------------------------------------
#
# docs/PROVENANCE.md opens by counting the Python in this tree, because "no
# upstream code is vendored" is the claim everything else rests on and an
# audit that summarised a directory would be the slogan again. It said SIX
# while `git ls-files '*.py'` returned twelve. The producer is that command.
#
# WHAT THIS RULE DELIBERATELY DOES NOT DECIDE is the 8 + 1 + 3 split, and the
# reason is worth the sentence: no single grep decides it. `interop_specmcp.py`
# imports the official SDK inside a function and `mcp_minimal_server.py` imports
# the reference inside the half that DRIVES the server it is proving minimal, so
# a column-0 classifier and an anywhere-classifier give two different answers
# and both disagree with the audit's reading. The rule checks what it can: the
# population, where it lives, that every file in it is named in the table, and
# that the three parts of the sentence add up to the whole.
if [ -z "$GIT_TREE" ]; then
    skip 'the cleanroom audit counts what git ls-files returns' 'not a git tree'
else
    py_all=$(git ls-files '*.py' | wc -l | tr -d ' ')
    py_interop=$(git ls-files 'interop/*.py' | wc -l | tr -d ' ')
    derive "git ls-files '*.py'" "$py_all total, $py_interop under interop/"
    pin_begin 'the cleanroom audit counts what git ls-files returns'
    pin "$py_all" "returns \*\*$NUM\*\*" docs/PROVENANCE.md
    pin "$py_all" "the $NUM \`?\.py\`? in the tree" README.md
    pin "$py_interop" "$NUM under \`interop/\`" docs/PROVENANCE.md
    pin "$py_interop" "the $NUM \`?\.py\`? files under" README.md
    for p in $(git ls-files '*.py'); do
        PIN_SITES=$((PIN_SITES + 1))
        grep -qF "$(basename "$p")" docs/PROVENANCE.md \
            || pin_note "$p is in the population and the audit table does not name it"
    done
    # `That is the whole population: 8 + 1 + 3 = 12.` — the addends are a
    # reading no grep can reproduce, so what is checked is that they add up and
    # that the total is the one git printed.
    eq=$(grep -ohE '[0-9]+ \+ [0-9]+ \+ [0-9]+ = [0-9]+' docs/PROVENANCE.md | head -1)
    if [ -z "$eq" ]; then
        pin_note 'docs/PROVENANCE.md no longer adds the audit up, so the parts are unchecked'
    else
        PIN_SITES=$((PIN_SITES + 1))
        awk -v e="$eq" -v t="$py_all" 'BEGIN {
                split(e, p, /[^0-9]+/)
                if (p[1] + p[2] + p[3] != p[4]) { print "does not add up" }
                else if (p[4] != t + 0) { print "sums to " p[4] }
            }' > "$TMPD/eq"
        [ ! -s "$TMPD/eq" ] \
            || pin_note "docs/PROVENANCE.md: \"$eq\" $(cat "$TMPD/eq"), and git ls-files returns $py_all"
    fi
    pin_end 'the audit behind "no upstream code is vendored" must count the tree it is auditing'
fi

# --- 22h. the two measured constants -----------------------------------------
#
# 128.23 bytes of arena per byte of source, and the 403,316-byte observation
# that made the client's cap what it is. Neither is reproducible by a command —
# both were measured by bisection over a real socket, once — so the source of
# truth is src/wire/limits.h, where the measurement became a constant, and this
# rule is the shape rule 21 has for the version: ONE number, restated in seven
# files, and they may not drift apart.
#
# THE ARITHMETIC IS CHECKED TOO, and that is the half a copy-comparison would
# miss. The cap exists BECAUSE of the measurement: 256 is the next power of two
# above 128.23 (and the old 128 was below it, which is the whole story at
# OE_JSON_ARENA_PER_BYTE), and the 23% margin every document quotes is what
# 403,316 leaves in 512 KiB. A constant that stops standing in that relation to
# the caps is a measurement that no longer explains them.
if [ ! -f src/wire/limits.h ]; then
    skip 'the measured constants agree with limits.h and with the caps they set' \
         'no src/wire/limits.h'
else
    per_byte=$(sed -n 's/^.*d=62[[:space:]][[:space:]]*\([0-9][0-9.]*\).*<- the maximum.*$/\1/p' \
               src/wire/limits.h | head -1)
    big=$(sed -n 's/^.*works, at \([0-9][0-9,]*\) bytes of the.*$/\1/p' \
          src/wire/limits.h | head -1)
    big_n=$(printf '%s' "$big" | tr -d ',')
    cap_cli=$(sed -n 's/^#define OE_WS_MAX_FRAME_CLIENT[^0-9]*\([0-9][0-9]*\).*/\1/p' \
              src/wire/limits.h | head -1)
    cap_srv=$(sed -n 's/^#define OE_WS_MAX_FRAME  *[^0-9]*\([0-9][0-9]*\).*/\1/p' \
              src/wire/limits.h | head -1)
    per_cap=$(sed -n 's/^#define OE_JSON_ARENA_PER_BYTE[^0-9]*\([0-9][0-9]*\).*/\1/p' \
              src/wire/limits.h | head -1)
    pin_begin 'the measured constants agree with limits.h and with the caps they set'
    case "${per_byte:-}${big_n:-}${cap_cli:-}${cap_srv:-}${per_cap:-}" in
    ''|*[!0-9.]*) pin_note 'the sweep row or a cap could not be read out of src/wire/limits.h' ;;
    esac
    margin=''
    if [ -n "$big_n" ] && [ -n "$cap_cli" ] && [ "$cap_cli" -gt 0 ]; then
        margin=$(awk -v b="$big_n" -v c="$cap_cli" 'BEGIN { printf "%d", (c - b) * 100 / c }')
    fi
    derive "src/wire/limits.h sweep, d=62" "$per_byte bytes of arena per source byte"
    derive "src/wire/limits.h, the motivating observation" \
           "$big bytes; $margin% of $cap_cli spare"
    # The relations the two numbers exist to justify.
    awk -v p="$per_byte" -v pc="$per_cap" -v b="$big_n" -v cc="$cap_cli" -v cs="$cap_srv" 'BEGIN {
            if (p + 0 >= pc + 0) {
                printf "the sweep measured %s and OE_JSON_ARENA_PER_BYTE is %s: the cap no longer covers the worst shape\n", p, pc
            }
            if (p + 0 <= 128) {
                printf "the sweep measured %s, which no longer exceeds the 128 that OE_JSON_ARENA_PER_BYTE used to be — the finding the constant was raised for is gone\n", p
            }
            if (b + 0 >= cc + 0) {
                printf "the motivating observation is %s bytes and OE_WS_MAX_FRAME_CLIENT is %s: a real deployment no longer fits\n", b, cc
            }
            if (b + 0 <= cs + 0) {
                printf "the motivating observation is %s bytes and fits the server cap %s, so the client cap needs a new argument\n", b, cs
            }
        }' > "$TMPD/rel"
    while IFS= read -r line; do
        [ -n "$line" ] && pin_note "$line"
    done < "$TMPD/rel"
    PIN_SITES=$((PIN_SITES + 4))          # the four relations are four sites
    # $NUM already accepts a decimal, which is why these two constants can be
    # pinned by the same machinery as a case count: the comparison is textual,
    # and `sh` never has to do floating-point arithmetic.
    pin "$per_byte" "$NUM bytes of arena per byte of (source|input)" \
        README.md src/client/README.md docs/MEMORY.md docs/NOT-THE-PROTOCOL.md
    pin "$per_byte" "\*\*$NUM at (d=62|depth 62)\*\*" docs/SECURITY.md
    pin "$per_byte" "$NUM \(d=62\)" tests/t_client.c
    pin "$big_n" "$NUM bytes (in one unfragmented frame|in a single)" \
        src/wire/ws.c src/client/README.md
    pin "$big_n" "\($NUM bytes, measured\)" docs/NOT-THE-PROTOCOL.md docs/SECURITY.md
    pin "$big_n" "\*\*$NUM bytes\*\* on the wire" docs/evidence/REFERENCE-NOTES.md
    [ -z "$margin" ] || pin "$margin" "a $NUM% margin" README.md src/wire/limits.h
    [ -z "$margin" ] || pin "$margin" "clears it by $NUM%" docs/evidence/REFERENCE-NOTES.md
    pin_end 'a measurement restated in seven files is seven chances for six of them to go stale'
fi

# --- variable-length arrays --------------------------------------------------
# Not grepped: a VLA is a property of a declaration's type, not of its spelling,
# and -Wvla in the Makefile decides it correctly. Noted here so a reader looking
# for the rule finds where it lives.

# =============================================================================
# 23. THE RULE COUNT — AND IT RUNS LAST, WHICH IS THE WHOLE TRICK.
#
# README.md says `37 structural rules`, CONVENTIONS.md quotes the tally line
# this file prints, and site/index.html says `thirty-seven` in words. All three
# were wrong at once, because the number they quote is produced HERE and nothing
# read it back. It is the most self-referential number in the repository and it
# was the least checked.
#
# THE OFF-BY-ONE, STATED SO NOBODY HAS TO REDERIVE IT: `ok` and `fail` have not
# counted THIS rule yet — it has not reported. So the complement is
# PASSED + FAILED + SKIPPED + 1, and the `+ 1` is this rule counting itself.
# Being last is what makes that arithmetic constant rather than a function of
# where in the file the rule sits.
#
# SKIPS ARE IN THE COMPLEMENT AND OUT OF THE TALLY, ON PURPOSE. The tally at the
# bottom prints rules that RAN (`36 rules, 1 skipped`), because "all rules hold"
# must not be able to mean "there were none". Prose says how many rules this
# file HAS, which does not change when somebody's machine has no `nm`. On a
# machine where nothing skips — the one in the Dockerfile, and every one this
# has ever been released from — the two are the same number.
RULES=$((PASSED + FAILED + SKIPPED + 1))
derive "tools/check.sh (this run, counting this rule)" "$RULES rules"
#
# EACH OF THE THREE HAS ITS OWN SHAPE, because `two rules in this document stop
# being rules and start being results` is a sentence in CONVENTIONS.md that is
# not a count of anything, and a rule that fired on it would be teaching its
# reader to distrust it.
pin_begin 'the rule count in prose is the number of rules this file has'
pin "$RULES" "$NUM structural rules" README.md
pin "$RULES" "all $NUM rules hold" CONVENTIONS.md
pin "$RULES" "$NUM rules," site/index.html
pin_end 'the number is produced here and quoted in three documents; nothing else can check it'

printf '\nderived numbers — every one below is produced, not typed:\n\n%s' "$DERIVED"

# =============================================================================
#
# THE DENOMINATOR IS COMPUTED ONCE, AND THAT IS A FIX AND NOT A STYLE CHOICE.
# It used to be `$PASSED`, which is every rule EXCEPT the ones being counted in
# the numerator — so a clean run printed "all 32 rules hold" and a run with two
# failures printed "2 of 30 rules violated". Two documents and one program, three
# different totals, in the one place a reader is paying most attention. The
# comment at the top of this file says a number nobody re-checks is a number a
# document gets wrong; the failure path was that number.
printf '\n'
TOTAL=$((PASSED + FAILED))
if [ "$SKIPPED" -eq 0 ]; then
    TALLY="$TOTAL rules"
else
    TALLY="$TOTAL rules, $SKIPPED skipped"
fi
if [ "$FAILED" -eq 0 ]; then
    printf 'check.sh: all %s hold\n' "$TALLY"
    exit 0
fi
printf 'check.sh: %d of %s violated\n' "$FAILED" "$TALLY"
exit 1
