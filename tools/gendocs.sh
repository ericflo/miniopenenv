#!/bin/sh
# =============================================================================
# tools/gendocs.sh — the three indexes the source tree claims to have.
#
# WHAT THIS IS      A generator. It reads the tree and writes docs/BOUNDARY.md,
#                   docs/WARTS.md and docs/GAPS.md, which are the indexes
#                   include/openenv/openenv.h, README.md and src/*/README.md
#                   tell a reader exist.
# WHAT THIS IS NOT  A parser of C. It matches the annotation shapes this
#                   project's conventions define (CONVENTIONS.md sections 5 and
#                   6) and nothing else; a tag or a marker written some other
#                   way is not indexed, and --check is what turns that into a
#                   build failure rather than a silent omission.
#
# WHY IT EXISTS AT ALL. An index maintained by hand is an index that has already
# drifted. This one cannot: `make docs` writes it from the code and
# `tools/check.sh` rule 17 runs the same script with --check, so a marker that
# moved, a tag that changed and a document somebody edited by hand are all the
# same build failure.
#
# THREE DOCUMENTS, WHERE THE DESIGN SAID FIVE, AND THE MERGE WAS DELIBERATE.
# ARCHITECTURE.md names five outputs: WARTS, GAPS, CONFORMANCE, BOUNDARY and a
# generated half of SECURITY. Two of them folded, and the reason is the same
# both times: a marker index is worth a file only when somebody would open that
# file on its own.
#
#   CONFORMANCE  ->  the `CONF-` table at the end of docs/WARTS.md. There are
#                    twenty-five citations covering twenty-three requirements,
#                    every one of them one line long, and a reader who wants
#                    them wants them beside the warts they sit among.
#   SECURITY     ->  the `SAFETY:` index at the end of docs/BOUNDARY.md. Both
#                    documents answer "where does this line sit relative to a
#                    boundary"; one asks it about names and the other about
#                    bytes. docs/SECURITY.md is the ARGUMENT and links to the
#                    index rather than restating it.
#
# The merge is recorded here, and in docs/TOUR.md's table, so that a reader
# comparing the design to the tree finds a decision rather than two missing
# files.
#
# THE SECOND REASON, which is the one worth reading. A number that is missing
# has to be an ANSWER. A reader who greps `GAP-` and finds 01..14 and 16..20
# cannot tell whether 15 was closed, was never issued, or is a marker somebody
# deleted by accident. So the ledgers below print one row per number from 1 to
# the highest in use and label the empty ones, and closures are listed with
# their reason in `retired()`.
#
# POSIX sh only, same as tools/check.sh, and for the same reason: running it
# unchanged on another machine — a macOS one — is what keeps that honest.
#
#   sh tools/gendocs.sh           write the three documents
#   sh tools/gendocs.sh --check   fail if writing them would change anything,
#                                 or if any marker is malformed
# =============================================================================

set -u

cd "$(dirname "$0")/.." || exit 1

CHECK=0
[ $# -gt 0 ] && [ "$1" = "--check" ] && CHECK=1

TMPD=$(mktemp -d "${TMPDIR:-/tmp}/oedocs.XXXXXX") || exit 1
trap 'rm -rf "$TMPD"' EXIT HUP INT TERM

SRC=$(find include src envs tour examples -type f \( -name '*.c' -o -name '*.h' \) \
      2>/dev/null | sort)

TAB=$(printf '\t')

# =============================================================================
# THE SCAN. One awk pass over the tree produces every record the three
# documents are built from, so the rules for "what is a marker" live in one
# place and cannot disagree between a document and the check that gates it.
#
# Records, tab separated:
#
#   D  KIND  NN  FILE  LINE  <one line of the marker's body>
#   C  KIND  NN  FILE  LINE                       (a mention, not a declaration)
#   S  -     -   FILE  LINE  <the text after SAFETY:>
#
# A DECLARATION is a marker id, followed by a colon, at the start of a comment
# line — `/* WART-04: …` or ` * GAP-11: …`. That is the shape CONVENTIONS.md
# section 6 shows, and requiring it is what separates a marker from the same
# token written in prose, in a string literal, or in a diagram, each of which
# would otherwise index itself as a site that honours something.
#
# A body runs from the declaration line to the end of its comment, or to the
# next declaration in the same comment — session.c carries CONF-15, GAP-01 and
# GAP-02 in one block, and a body that swallowed the next marker would report
# the wrong text for both.
# =============================================================================

scan() {
    for f in $SRC; do
        awk -v F="$f" -v TAB="$TAB" '
            function is_decl(s) {
                return (s ~ /^[ \t]*(\/\*)?[ \t]*\*?[ \t]*(WART|GAP|CONF)-[0-9][0-9]:/)
            }
            # The comment furniture removed, so a body line reads as prose.
            # The CLOSER goes first: a line that is only ` */` would otherwise
            # have its `*` eaten as a left margin and leave a stray slash.
            function undecorate(s) {
                sub(/[ \t]*\*\/[ \t]*$/, "", s)
                sub(/^[ \t]*\/\*[ \t]?/, "", s)
                sub(/^[ \t]*\*[ \t]?/, "", s)
                sub(/[ \t]+$/, "", s)
                return s
            }
            { L[FNR] = $0; last = FNR }
            END {
                for (i = 1; i <= last; i++) {
                    line = L[i]

                    if (match(line, /SAFETY:/)) {
                        note = undecorate(substr(line, RSTART + 7))
                        sub(/^[ \t]+/, "", note)
                        print "S" TAB "-" TAB "-" TAB F TAB i TAB note
                        # A SAFETY: is one sentence, and a sentence wraps. Keep
                        # reading to the end of its PARAGRAPH — the comment
                        # ends, a blank comment line arrives, or another marker
                        # starts — so the index prints a whole claim rather than
                        # its first ninety columns, and prints the claim rather
                        # than the essay that may follow it.
                        if (line !~ /\*\//) {
                            for (j = i + 1; j <= last; j++) {
                                if (is_decl(L[j]) || index(L[j], "SAFETY:") > 0) { break }
                                if (undecorate(L[j]) == "") { break }
                                print "S" TAB "-" TAB "-" TAB F TAB i TAB undecorate(L[j])
                                if (L[j] ~ /\*\//) { break }
                            }
                        }
                    }

                    if (is_decl(line)) {
                        match(line, /(WART|GAP|CONF)-[0-9][0-9]/)
                        id   = substr(line, RSTART, RLENGTH)
                        kind = substr(id, 1, index(id, "-") - 1)
                        nn   = substr(id, index(id, "-") + 1)
                        decl[i] = 1
                        for (j = i; j <= last; j++) {
                            if (j > i && is_decl(L[j])) { break }
                            text = undecorate(L[j])
                            print "D" TAB kind TAB nn TAB F TAB i TAB text
                            if (L[j] ~ /\*\//) { break }
                        }
                    }
                }
                # Every remaining mention, so that a number nobody placed can
                # still say where it is being talked about.
                for (i = 1; i <= last; i++) {
                    if (decl[i]) { continue }
                    s = L[i]
                    while (match(s, /(WART|GAP|CONF)-[0-9][0-9]/)) {
                        id   = substr(s, RSTART, RLENGTH)
                        kind = substr(id, 1, index(id, "-") - 1)
                        nn   = substr(id, index(id, "-") + 1)
                        print "C" TAB kind TAB nn TAB F TAB i
                        s = substr(s, RSTART + RLENGTH)
                    }
                }
            }
        ' "$f"
    done
}

scan > "$TMPD/records" || exit 1

decls_of() { awk -F"$TAB" -v k="$1" '$1 == "D" && $2 == k' "$TMPD/records"; }
cites_of() { awk -F"$TAB" -v k="$1" '$1 == "C" && $2 == k' "$TMPD/records"; }

# =============================================================================
# RETIRED markers. A number that was closed is not the same fact as a number
# that was never used, and a ledger that cannot tell them apart is back to being
# a grep. One line per closure, with the reason, because "why is GAP-15 gone" is
# exactly the question a reader arrives with.
# =============================================================================
retired() {
    cat <<'EOF'
GAP-15|a `type` that is not a string is now named the way Python's `str()` names it — src/proto/pyrepr.c, src/proto/decode.c
GAP-17|`id` is validated as the two-arm union it is declared as, and coerced the way pydantic coerces it — src/proto/jsonrpc.c
GAP-20|the exact spelling of a 501 body is captured now — corpus cases 91-95, the five task 501s against the registered `counter_env`, confirm the chosen method names byte for byte — src/server/http_const.c
EOF
}

# =============================================================================
# The ledger for one marker kind: one section per number, the declaration's own
# words verbatim, and every other mention listed under it.
#
# `bodies` decides whether the four lines are printed. A WART or a GAP is an
# argument and is worth reading here; a CONF- is a one-line citation and the
# table of sites IS the document.
# =============================================================================
# A marker's own words, trimmed. The banner rule a file uses to close a section
# comment (`==========…`) is furniture rather than text, so it is dropped: a
# marker that happens to be the last thing in a banner should not publish its
# neighbour's punctuation as part of its claim.
body_of() {                               # body_of NN FILE LINE
    awk -F"$TAB" -v nn="$1" -v f="$2" -v l="$3" '
        $1 == "D" && $3 == nn && $4 == f && $5 == l { print $6 }
    ' "$TMPD/records" | awk '
        /^[ \t]*[=-][=-][=-][=-]*[ \t]*$/ { next }
        { buf[n++] = $0 }
        END {
            while (n > 0 && buf[n-1] ~ /^[ \t]*$/) { n-- }
            for (i = 0; i < n; i++) { print buf[i] }
        }'
}

# The numbers in use, and the highest of them, so a hole can be recognised.
top_of() {
    cat "$TMPD/d" "$TMPD/c" | awk -F"$TAB" '{ print $3 + 0 }' | sort -n | tail -1
}

ledger() {                                # ledger KIND BODIES
    kind=$1; bodies=$2

    decls_of "$kind" > "$TMPD/d"
    cites_of "$kind" > "$TMPD/c"

    top=$(top_of)
    [ -z "${top:-}" ] && top=0

    [ "$bodies" = "no" ] && printf '| # | Where | The citation |\n|---|---|---|\n'

    n=1
    while [ "$n" -le "$top" ]; do
        nn=$(printf '%02d' "$n")
        id="$kind-$nn"

        sites=$(awk -F"$TAB" -v nn="$nn" '$3 == nn { print $4 ":" $5 }' "$TMPD/d" \
                | sort -u)
        also=$(awk -F"$TAB" -v nn="$nn" '$3 == nn { print $4 ":" $5 }' "$TMPD/c" \
               | sort -u)
        gone=$(retired | awk -F'|' -v id="$id" '$1 == id { print $2 }')

        # --- the compact form: one row per site, the citation as its note ----
        if [ "$bodies" = "no" ]; then
            if [ -n "$sites" ]; then
                for s in $sites; do
                    note=$(body_of "$nn" "${s%:*}" "${s##*:}" \
                           | sed -e "s/^$id:[ ]*//" | tr '\n' ' ' \
                           | sed -e 's/  */ /g' -e 's/|/\\|/g' -e 's/ *$//')
                    printf '| `%s` | `%s` | %s |\n' "$id" "$s" "$note"
                done
            elif [ -n "$gone" ]; then
                printf '| `%s` | — | *RETIRED — %s* |\n' "$id" "$gone"
            elif [ -n "$also" ]; then
                printf '| `%s` | — | *RESERVED — cited but not placed:*' "$id"
                for s in $also; do printf ' `%s`' "$s"; done
                printf ' |\n'
            else
                printf '| `%s` | — | *RESERVED — not yet placed* |\n' "$id"
            fi
            n=$((n + 1))
            continue
        fi

        # --- the full form: the marker's own words, verbatim -----------------
        printf '### `%s`\n\n' "$id"
        if [ -z "$sites" ]; then
            if [ -n "$gone" ]; then
                printf '**RETIRED** — %s\n\n' "$gone"
            elif [ -n "$also" ]; then
                printf '**RESERVED — cited but not placed.** Mentioned at:\n\n'
                for s in $also; do printf -- '- `%s`\n' "$s"; done
                printf '\n'
            else
                printf '**RESERVED — not yet placed.**\n\n'
            fi
            n=$((n + 1))
            continue
        fi

        for s in $sites; do
            file=${s%:*}
            ln=${s##*:}
            printf 'Declared at [`%s:%s`](../%s#L%s):\n\n' "$file" "$ln" "$file" "$ln"
            printf '```text\n'
            body_of "$nn" "$file" "$ln"
            printf '```\n\n'
        done
        if [ -n "$also" ]; then
            printf 'Also referred to from:'
            for s in $also; do printf ' `%s`' "$s"; done
            printf '\n\n'
        fi
        n=$((n + 1))
    done

    [ "$bodies" = "no" ] && printf '\n'
    return 0
}

# =============================================================================
# docs/WARTS.md — what the reference does that nobody would design, and where
# each one is reproduced. Plus the conformance citations, because they are the
# same kind of fact seen from the other side: a WART is behaviour we reproduce
# because it is observable, a CONF is behaviour we reproduce because a checker
# looks for it.
# =============================================================================
warts() {
    cat <<'HDR'
# The warts, and the conformance citations

**GENERATED by `tools/gendocs.sh`. Do not edit this file; edit the markers in
the source and run `make docs`.**

A **wart** is a place where the reference implementation does something no
designer would have chosen, it is visible on the wire, and a compatible server
therefore has to do it too. Each one is annotated at the line of ours that
reproduces it, in a fixed four-line form:

| Line | Says |
|---|---|
| `claim:` | what a reasonable implementer would assume, stated so it can be contradicted |
| `reference:` | where in the reference the behaviour comes from |
| `observed:` | the bytes. Not an argument — a recording |
| `honoured-by:` | the code below the marker, and its twin if it has one |

**A wart states a fact and never a judgement.** The `observed:` line supplies
the justification implicitly: a real client sees these bytes, therefore we emit
them. That is how twenty-eight of them avoid reading as twenty-eight apologies.

A **conformance citation** (`CONF-nn`) is one line naming the numbered server
requirement a piece of code satisfies. The numbering is not ours: `CONF-nn` is
requirement *n* of the twenty-three in the server conformance checklist
reproduced in [`PROTOCOL.md`](PROTOCOL.md#the-twenty-three-server-requirements).
`tests/t_conform.c` re-implements six of them as the official validator does,
and prints where the official suite stops.

**A HOLE IN THE NUMBERING IS AN ANSWER, NOT A QUESTION.** Every number from 1
to the highest in use has a section below; one with no site says whether it was
retired and why, or was never placed. A reader who wonders what happened to a
number gets told.

Related: [`GAPS.md`](GAPS.md) is the opposite category — places where the
protocol turns out not to exist. [`NOT-THE-PROTOCOL.md`](NOT-THE-PROTOCOL.md)
is what we refuse to implement at all.

## `WART-` — the reference does this odd thing and we reproduce it

HDR
    ledger WART yes
    cat <<'MID'
## `CONF-` — this line satisfies numbered server requirement *n*

MID
    ledger CONF no
}

# =============================================================================
# docs/GAPS.md — kept apart from the warts on purpose, and §6.7 of the
# architecture says why: a gap is a place where "the protocol" turns out not to
# exist, which is the most instructive category in the repository and the one a
# reader implementing OpenEnv in another language most needs.
# =============================================================================
gaps() {
    cat <<'HDR'
# The gaps — where the protocol turns out not to exist

**GENERATED by `tools/gendocs.sh`. Do not edit this file; edit the markers in
the source and run `make docs`.**

A **gap** is a question the protocol does not answer. Not an oversight we are
reporting — a place where two implementations can both be right, behave
differently, and have no way to discover that about each other. Every one is
annotated at the line that had to choose, in a fixed three-line form:

| Line | Says |
|---|---|
| `unspecified:` | the question, and the evidence that nothing answers it |
| `we chose:` | what this implementation does |
| `a different implementer might:` | a defensible other answer, and what it would cost |

The third line is the one that makes a gap different from a design note. If
nothing plausible could go in it, the question was not open.

**This file is separate from [`WARTS.md`](WARTS.md) deliberately.** A wart is a
fact about the reference that a compatible server must reproduce. A gap is a
fact about the specification: there is nothing to reproduce, and two conforming
servers may differ. Merging them would teach a reader that those are the same
kind of thing, and they are the two most different things in this repository.

**A HOLE IN THE NUMBERING IS AN ANSWER, NOT A QUESTION.** Every number from 1
to the highest in use has a section below, and an empty one says whether it was
retired and why.

## `GAP-`

HDR
    ledger GAP yes
}

# =============================================================================
# docs/BOUNDARY.md — the two boundaries this repository is about.
#
# The first is the one it was commissioned to draw: which of these names is THE
# PROTOCOL and which is US. A tag may be written two ways (CONVENTIONS.md
# section 5): trailing in a right-hand column on the declaration itself, or as
# the first token of the declaration's doc comment. Both are matched; the
# SYMBOL is taken from the tag line when it carries one and from the next
# declaration line otherwise.
#
# The second is the trust boundary, and it is in the same document because it
# is the same question asked about bytes instead of names: which of these lines
# is standing between a stranger's input and the program.
# =============================================================================

boundary() {
    cat <<'HDR'
# The boundary

**GENERATED by `tools/gendocs.sh`. Do not edit this file; edit the tags and run
`make docs`.**

Two boundaries, one index.

The first is the one this project was commissioned to draw. Every declaration
in the public headers and in `src/proto/` carries exactly one tag, and it
answers the question the reference implementation makes hard to answer: which
of these names is *the protocol*, and which is *us*?

| Tag | Means | The test |
|---|---|---|
| `[WIRE]` | bytes a non-C client sees, or a name that appears in them | change it and a Python client notices |
| `[SDK]` | our ergonomics, zero wire footprint | change it and only C callers notice |
| `[POLICY]` | our free choice, and yours to change | a different implementer could legitimately differ |

`tools/check.sh` rule 16 fails the build if an aggregate is tagged at the type
level *and* at some of its members but not all of them, because a half-tagged
struct is where a wrong tag hides. `oe_field` is the reason that rule exists:
it was once tagged `[SDK]` under the sentence "None of it is on the wire" while
three of its four members were copied onto the wire verbatim.

The extraction rule, stated so that a row which looks odd is explained by the
rule rather than by a bug:

- A tag is either the first token of a declaration's doc comment or a trailing
  column on the declaration itself.
- The **Symbol** is the nearest thing being declared — the name inside
  `(*name)(` for a function-pointer member, a function name before its `(`, the
  name in the closing `} name;` of a tagged aggregate, or the declarator
  otherwise. A member name may repeat across types: there are two `port` rows
  because two different structs have one.
- The **Note** is the first SENTENCE of the tag's comment, followed across
  continuation lines and cut at its full stop. A blank Note means the tag was
  written as a trailing column with nothing beside it — the row still answers
  the question this table exists for, which is the tag.

Files under `src/wire/` carry no tags, and that is not an oversight: the tags
classify the protocol surface, and by construction nothing in that directory is
on it (`tools/check.sh` rule 5). The exception is `oe_err`, which is `[SDK]`
because it is also declared in an installed header.

HDR

    for tag in WIRE SDK POLICY; do
        printf '## `[%s]`\n\n' "$tag"
        printf '| Symbol | Where | Note |\n|---|---|---|\n'
        for f in $SRC; do
        awk -v want="[$tag]" -v open="/* [$tag]" -v F="$f" '
            function strip_comment(t) {
                gsub(/\/\*[^*]*\*+([^\/*][^*]*\*+)*\//, " ", t)
                sub(/\/\*.*$/, "", t)
                sub(/^[ \t]*\*.*$/, "", t)
                return t
            }
            # Where the first SENTENCE ends, or 0. A dot inside an ellipsis or a
            # file name does not end a sentence: it has to be followed by a
            # space or by the end of the text, and not sit in a run of dots.
            # Without that, `"VALIDATION_ERROR", ... the bytes themselves.` cut
            # itself off after the ellipsis.
            function stop_at(s,   p, q, nx, pv) {
                p = 0
                while (1) {
                    if (!match(substr(s, p + 1), /\./)) { return 0 }
                    q  = p + RSTART
                    nx = substr(s, q + 1, 1)
                    pv = (q > 1) ? substr(s, q - 1, 1) : ""
                    if (nx != "." && pv != "." \
                        && (nx == "" || nx == " " || nx == "\t")) { return q }
                    p = q
                }
            }
            # The declarator on one line of code, or "" if there is none.
            function declarator(t,   c) {
                c = strip_comment(t)
                # A FUNCTION POINTER MEMBER IS TESTED FIRST, and this ordering
                # is the whole of the fix for the worst rows this file ever
                # produced. `oe_err (*step)(void *self, ...);` matches the plain
                # function pattern below at `oe_err (`, so the four `oe_env`
                # callbacks — init, reset, step, state, the entire authoring
                # contract — indexed themselves as four rows all named `oe_err`,
                # and `fini` indexed itself as `void`. A reader who came to
                # BOUNDARY.md to ask "is `reset` [WIRE] or [SDK]?" found three
                # identical rows and no answer.
                if (match(c, /\([ \t]*\*[ \t]*[A-Za-z_][A-Za-z0-9_]*[ \t]*\)[ \t]*\(/)) {
                    c = substr(c, RSTART, RLENGTH)
                    gsub(/[ \t]/, "", c)
                    sub(/^\([ \t]*\*/, "", c)
                    sub(/\)\($/, "", c)
                    return c
                }
                if (match(c, /[A-Za-z_][A-Za-z0-9_]*[ \t]*\(/)) {
                    c = substr(c, RSTART, RLENGTH)
                    sub(/[ \t]*\($/, "", c)
                    return c
                }
                if (match(c, /[A-Za-z_][A-Za-z0-9_]*[ \t]*(\[[^]]*\])?[ \t]*;/)) {
                    c = substr(c, RSTART, RLENGTH)
                    sub(/[ \t]*(\[[^]]*\])?[ \t]*;$/, "", c)
                    return c
                }
                return ""
            }
            { L[FNR] = $0; last = FNR }
            END {
                for (i = 1; i <= last; i++) {
                    # A TAG IS THE FIRST THING IN ITS COMMENT, always. Both
                    # spellings the conventions allow put it there — trailing
                    # after a declaration, or opening the doc comment above one
                    # — so requiring `/*` in front of it is what separates a tag
                    # from the word "[WIRE]" written in prose, which is how a
                    # legend or an argument about tags would otherwise index
                    # itself as one.
                    if (index(L[i], open) == 0) { continue }

                    # THE NOTE IS A SENTENCE, NOT A LINE.
                    #
                    # It used to be whatever else sat on the same line as the
                    # tag, which is an accident of where the wrap fell:
                    # of 331 rows, 94 had nothing at all and 127 stopped mid
                    # clause — `oe_session_frame` read "One inbound text frame
                    # in; zero or one". A note truncated at a wrap reads as a
                    # claim rather than as a fragment, which is worse than no
                    # note.
                    #
                    # So the comment is followed to its first full stop, across
                    # continuation lines, and cut there. If the comment has no
                    # full stop before it closes, what there is stands as
                    # written.
                    note = L[i]
                    sub(/.*\[(WIRE|SDK|POLICY)\][ \t]*/, "", note)
                    closed = (index(note, "*/") > 0)
                    sub(/\*\/.*$/, "", note)
                    for (j = i + 1; !closed && stop_at(note) == 0 \
                                    && j <= last && j < i + 12; j++) {
                        cont = L[j]
                        if (index(cont, "*/") > 0) { closed = 1 }
                        sub(/\*\/.*$/, "", cont)
                        sub(/^[ \t]*\*[ \t]*/, "", cont)
                        sub(/^[ \t]+/, " ", cont)
                        if (cont ~ /^[ \t]*$/) { break }
                        note = note " " cont
                    }
                    cut = stop_at(note)
                    if (cut > 0) { note = substr(note, 1, cut) }
                    gsub(/[ \t]+/, " ", note)
                    sub(/^[ \t]+/, "", note)
                    sub(/[ \t]+$/, "", note)
                    gsub(/\|/, "\\|", note)

                    sym = ""
                    # (a) a tagged aggregate: the name is on the closing brace.
                    #
                    # THE BRACE IS PART OF THE TEST, and leaving it out was a
                    # bug with a long reach: `typedef struct oe_arena oe_arena;`
                    # is a forward declaration, not an aggregate, and it matched
                    # here — so the scan ran forward to the next `} name;` in
                    # the file and labelled the arena and the buffer `oe_kind`,
                    # a type declared forty lines further down.
                    if ((L[i] ~ /typedef[ \t]+(struct|enum)/ \
                         || L[i] ~ /^[ \t]*(typedef[ \t]+)?(struct|enum)[ \t]*\{/) \
                        && L[i] ~ /\{/) {
                        for (j = i; j <= last && j < i + 200; j++) {
                            if (match(L[j], /^\}[ \t]*[A-Za-z_][A-Za-z0-9_]*[ \t]*;/)) {
                                sym = L[j]
                                sub(/^\}[ \t]*/, "", sym)
                                sub(/[ \t]*;.*$/, "", sym)
                                break
                            }
                        }
                    }
                    # (b) the declaration is on the tag line itself.
                    if (sym == "") { sym = declarator(L[i]) }
                    # (c) the tag opened a doc comment: look past its close.
                    if (sym == "") {
                        for (j = i; j <= last && j < i + 40; j++) {
                            if (index(L[j], "*/") > 0) { break }
                        }
                        for (j = j + 1; j <= last && j < i + 60; j++) {
                            if (L[j] ~ /^[ \t]*$/ || L[j] ~ /^[ \t]*[\/*]/) { continue }
                            # THE BRACE IS PART OF THIS TEST TOO, for the reason
                            # spelled out at (a): `typedef struct oe_tool
                            # oe_tool;` is a FORWARD declaration, so without the
                            # guard the scan ran on to the next `} name;` in the
                            # file and indexed the tool typedef under `oe_env`,
                            # a type declared sixty lines further down. Rule 20b
                            # cannot catch that one — the name it lands on
                            # really is declared below it — so the guard is the
                            # only thing that does.
                            if (L[j] ~ /typedef[ \t]+(struct|enum)/ && L[j] ~ /\{/) {
                                for (k = j; k <= last && k < j + 200; k++) {
                                    if (match(L[k], /^\}[ \t]*[A-Za-z_][A-Za-z0-9_]*[ \t]*;/)) {
                                        sym = L[k]
                                        sub(/^\}[ \t]*/, "", sym)
                                        sub(/[ \t]*;.*$/, "", sym)
                                        break
                                    }
                                }
                            }
                            if (sym == "") { sym = declarator(L[j]) }
                            break
                        }
                    }
                    if (sym == "") { continue }
                    printf "| `%s` | `%s:%d` | %s |\n", sym, F, i, note
                }
            }
        ' "$f"
        done
        printf '\n'
    done

    cat <<'SAFETY_HDR'
## The other boundary — `SAFETY:`

The threat model is one sentence: **every byte from the socket is hostile.**
There is no authentication, no CORS and no TLS anywhere in OpenEnv, so anyone
who can reach the port can reach the parser. Isolation is the container's job;
refusing to crash is ours.

A `SAFETY:` marker is one line at a check that exists *because the input is
hostile*, as opposed to because the format requires it. Below is every one of
them. [`SECURITY.md`](SECURITY.md) is the argument these are the conclusion of.

| Where | The check |
|---|---|
SAFETY_HDR
    awk -F"$TAB" '
        $1 != "S" { next }
        {
            k = $4 "\t" $5
            if (!(k in seen)) { seen[k] = 1; order[++m] = k }
            note[k] = (note[k] == "") ? $6 : note[k] " " $6
        }
        END {
            for (i = 1; i <= m; i++) {
                split(order[i], p, "\t")
                t = note[order[i]]
                gsub(/\|/, "\\|", t)
                gsub(/  +/, " ", t)
                sub(/ +$/, "", t)
                printf "| `%s:%s` | %s |\n", p[1], p[2], t
            }
        }' "$TMPD/records"
    printf '\n'
}

# =============================================================================
# The malformed-marker check. A WART with three lines instead of four is a
# marker that has stopped being a claim you can check, so it is a build failure
# and not a formatting note.
#
# A marker may be a DECLARATION, which carries its whole body, or a
# CROSS-REFERENCE, which carries none of it ("see the twin marker in ..."). A
# marker carrying SOME of a body and not the rest is neither, and that is the
# thing worth failing a build over: it is a claim that has stopped being
# checkable while still looking like one.
# =============================================================================
malformed() {
    awk -F"$TAB" '
        $1 != "D" { next }
        { body[$2 "-" $3 "-" $4 "-" $5] = body[$2 "-" $3 "-" $4 "-" $5] "\n" $6
          kind[$2 "-" $3 "-" $4 "-" $5] = $2
          file[$2 "-" $3 "-" $4 "-" $5] = $4
          line[$2 "-" $3 "-" $4 "-" $5] = $5 }
        END {
            for (k in body) {
                if (kind[k] == "CONF") { continue }
                if (kind[k] == "WART") {
                    n = 4
                    want[1] = "claim:";    want[2] = "reference:"
                    want[3] = "observed:"; want[4] = "honoured-by:"
                } else {
                    n = 3
                    want[1] = "unspecified:"; want[2] = "we chose:"
                    want[3] = "a different implementer might:"
                }
                nl = split(body[k], L, "\n")
                i = 1
                seen = 0
                for (j = 1; j <= nl; j++) {
                    if (i <= n && index(L[j], want[i]) > 0) { i++; seen++ }
                }
                if (i > n) { continue }
                if (seen == 0) { continue }  # a cross-reference: no body owed
                printf "%s:%s: %s marker body is missing `%s`\n",
                       file[k], line[k], kind[k], want[i]
            }
        }
    ' "$TMPD/records" | sort
}

# =============================================================================

emit() {                                  # emit PATH GENERATOR
    path=$1; gen=$2
    $gen > "$TMPD/out.md" || exit 1
    if [ "$CHECK" -eq 1 ]; then
        if [ ! -f "$path" ] || ! cmp -s "$TMPD/out.md" "$path"; then
            printf 'gendocs: %s is stale — run `make docs`\n' "$path"
            return 1
        fi
        return 0
    fi
    cp "$TMPD/out.md" "$path"
    printf 'gendocs: wrote %s\n' "$path"
    return 0
}

rc=0
emit docs/BOUNDARY.md boundary || rc=1
emit docs/WARTS.md warts || rc=1
emit docs/GAPS.md gaps || rc=1

bad=$(malformed)
if [ -n "$bad" ]; then
    printf 'gendocs: malformed marker(s):\n%s\n' "$bad"
    rc=1
fi

exit $rc
