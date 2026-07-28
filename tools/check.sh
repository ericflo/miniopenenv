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
# find/xargs: the macOS leg of CI is what keeps that honest.
#
# Exit status: 0 if every rule holds, 1 otherwise.
# =============================================================================

set -u

cd "$(dirname "$0")/.." || exit 1

CC=${CC:-cc}
# CC may carry flags ("gcc -m32"), which is how the 32-bit CI leg is spelled.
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

# --- file sets ---------------------------------------------------------------

ALL_SRC=$(sources src include envs tour examples tests)
WIRE_SRC=$(sources src/wire)
PROTO_SRC=$(sources src/proto)
NONWIRE_SRC=$(sources src/proto src/server src/client include envs tour examples tests)
PUBLIC_HDR=$(find include -type f -name '*.h' 2>/dev/null | sort)

# Everything except the one translation unit allowed to own memory.
NOALLOC_SRC=$(sources src include envs tour examples tests | grep -v '^src/wire/arena\.c$')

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
# heading") and that was never built. Rule 11 passes a citation whose PATH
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
# `envs/` and the corpus — have rules of their own (19b and 20d).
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
if [ -f Dockerfile ]; then
    p_expose=$(sed -n 's/^EXPOSE  *\([0-9]*\).*/\1/p' Dockerfile | head -1)
    p_health=$(sed -n 's/.*"healthcheck", *"--port", *"\([0-9]*\)".*/\1/p' Dockerfile | head -1)
    p_cmd=$(sed -n 's/^CMD \["--port", *"\([0-9]*\)"\].*/\1/p' Dockerfile | head -1)
    # EXPOSE takes the build argument, so its literal is the ARG default.
    [ -n "$p_expose" ] || p_expose=$(sed -n 's/^ARG OE_PORT=\([0-9]*\).*/\1/p' Dockerfile | head -1)
    if [ -z "$p_expose" ] || [ -z "$p_health" ] || [ -z "$p_cmd" ]; then
        fail 'the Dockerfile states one port, three times' \
             'one of the three could not be read at all' \
             "EXPOSE/ARG=[$p_expose]  HEALTHCHECK=[$p_health]  CMD=[$p_cmd]"
    elif [ "$p_expose" != "$p_health" ] || [ "$p_health" != "$p_cmd" ]; then
        fail 'the Dockerfile states one port, three times' \
             'the daemon would probe a port the server is not on, and report a working container unhealthy' \
             "EXPOSE/ARG=$p_expose  HEALTHCHECK=$p_health  CMD=$p_cmd"
    else
        ok "the Dockerfile states one port, three times ($p_expose)"
    fi
else
    skip 'the Dockerfile states one port, three times' 'no Dockerfile'
fi

# =============================================================================
# 20d. The corpus case count in prose is the corpus case count in the file.
#
# THE ABSENCE OF THIS RULE WAS ITSELF A FINDING. The case count has gone stale
# three separate times in docs/TOUR.md, tests/README.md, src/proto/README.md,
# docs/PROVENANCE.md and README.md — every one of them a sentence whose whole
# job is to tell a reader how much evidence there is. Rule 19 guards the `make
# lines` transcript for exactly this reason and nothing guarded this one.
#
# It matches the DIGITS ONLY, in the shapes the documents actually use: `N
# cases`, and `N cases -> M exchanges`. A document that spells the number as a
# word ("ninety-one") is out of scope and stays a human's problem — but a
# document that prints a transcript, which is the dangerous kind, is caught.
# Both counts are derived from the JSON with `grep -c`, so this rule needs no
# Python and no jq.
# =============================================================================
CORPUS=tests/fixtures/reference-corpus.json
if [ ! -f "$CORPUS" ]; then
    skip 'the corpus counts in prose match the corpus' 'no reference-corpus.json'
else
    # One `"kind":` per case; one `"request":` per HTTP case and per WS frame,
    # which is one per EXCHANGE. Both keys are written by interop/recapture.py
    # and by nothing else.
    n_cases=$(grep -c '"kind":' "$CORPUS")
    n_exch=$(grep -c '"request":' "$CORPUS")
    bad=''
    for f in README.md docs/TOUR.md docs/PROVENANCE.md tests/README.md \
             src/proto/README.md site/index.html; do
        [ -f "$f" ] || continue
        # Every "<digits> cases" in the file, deduplicated.
        for n in $(grep -oE '[0-9]+ cases' "$f" 2>/dev/null | awk '{print $1}' \
                   | sort -u); do
            [ "$n" = "$n_cases" ] || bad="$bad$f: says $n cases, the corpus has $n_cases
"
        done
        for n in $(grep -oE '[0-9]+ exchanges' "$f" 2>/dev/null | awk '{print $1}' \
                   | sort -u); do
            # An exchange count only has to match when it is the WHOLE corpus;
            # "14 exchanges" is a bucket and is asserted by t_replay instead.
            [ "$n" -gt "$n_exch" ] && bad="$bad$f: says $n exchanges, the corpus has $n_exch
"
        done
    done
    if [ -n "$bad" ]; then
        fail 'the corpus counts in prose match the corpus' \
             'a stale evidence count is a document telling a reader the wrong thing about how much was checked' \
             "$bad"
    else
        ok "the corpus counts in prose match the corpus ($n_cases cases, $n_exch exchanges)"
    fi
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

# --- variable-length arrays --------------------------------------------------
# Not grepped: a VLA is a property of a declaration's type, not of its spelling,
# and -Wvla in the Makefile decides it correctly. Noted here so a reader looking
# for the rule finds where it lives.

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
