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

ok()   { printf 'ok    %s\n' "$1"; }
skip() { printf 'skip  %s  (%s)\n' "$1" "$2"; }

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
NONWIRE_SRC=$(sources src/proto src/server src/client include envs tour examples tests)
PUBLIC_HDR=$(find include -type f -name '*.h' 2>/dev/null | sort)

# Everything except the one translation unit allowed to own memory.
NOALLOC_SRC=$(sources src include envs tour examples tests | grep -v '^src/wire/arena\.c$')

printf 'check.sh — %s\n\n' "$(pwd)"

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
        out=$(c++ -x c++ -Wall -Wextra -Iinclude -fsyntax-only "$TMPD/hdr.cpp" 2>&1) || bad="$bad$h:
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
enum_body() {                             # normalised text of the oe_err enum
    sed -n '/OE_OK/,/oe_err;/p' "$1" \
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
# envs/echo.c is printed whole in the README as the answer to "what must an
# environment author write". If it ever needs to name an arena, take an error
# branch, or free anything, the claim is false and the README is lying.
# =============================================================================
if [ -f envs/echo.c ]; then
    check 'envs/echo.c has zero allocator and zero arena tokens' \
          'it is the proof, printed whole in the README, that authoring costs no memory management' \
          -nE '(oe_arena|malloc|free|oe_err_name)' \
          envs/echo.c
else
    skip 'envs/echo.c has zero arena tokens' 'envs/echo.c does not exist yet'
fi

# =============================================================================
# 11. Every docs/ citation resolves.
#
# ARCHITECTURE §8.5: "A citation that cannot be followed is worse than no
# citation." The orientation line of nearly every header in src/wire/ ends by
# pointing at docs/TOUR.md, so a missing file is not one dead link, it is the
# first sentence of twelve files in a row teaching the reader to stop following
# pointers.
# =============================================================================
CITED=$(grep -rhoE 'docs/[A-Za-z0-9/_-]*\.md' $ALL_SRC Makefile 2>/dev/null \
        | sort -u)
if [ -z "$CITED" ]; then
    skip 'every docs/ citation resolves' 'nothing cites docs/'
else
    bad=''
    for d in $CITED; do
        [ -f "$d" ] || bad="$bad$d
"
    done
    if [ -n "$bad" ]; then
        fail 'every docs/ citation resolves' \
             'a citation that cannot be followed is worse than no citation (ARCHITECTURE 8.5)' \
             "$bad"
    else
        ok 'every docs/ citation resolves'
    fi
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

# --- variable-length arrays --------------------------------------------------
# Not grepped: a VLA is a property of a declaration's type, not of its spelling,
# and -Wvla in the Makefile decides it correctly. Noted here so a reader looking
# for the rule finds where it lives.

# =============================================================================
printf '\n'
if [ "$FAILED" -eq 0 ]; then
    printf 'check.sh: all rules hold\n'
    exit 0
fi
printf 'check.sh: %d rule(s) violated\n' "$FAILED"
exit 1
