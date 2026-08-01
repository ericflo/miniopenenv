#!/usr/bin/env python3
# =============================================================================
# tools/site.py — the site generator.
#
# WHAT THIS IS      The whole static site: a Markdown reader for exactly the
#                   Markdown this repository writes, a link rewriter, one
#                   template, and a dead-link check over the output. Python 3
#                   standard library only — no pip, no venv, no lockfile. The
#                   generator for a dependency-free C project may not itself
#                   drag in a dependency tree, and site/BRIEF.md §5 binds it.
#
# WHAT THIS IS NOT  A Markdown implementation. It reads the subset the repo
#                   uses and REFUSES the rest by name, file and line. A
#                   converter that guesses is a converter that silently mangles
#                   somebody's evidence, and every transcript in docs/ is
#                   evidence. When this program does not understand a line it
#                   stops and says which line and what it saw.
#
# REQUIRES          Python 3.8+. Run from the repository root.
#
#   python3 tools/site.py build [--out build/site]   render the site
#   python3 tools/site.py check [--out build/site]   dead links, exit 1 on any
#   python3 tools/site.py render FILE.md             one file to stdout
#
# `make site` runs build then check. See site/BRIEF.md for what the output has
# to look like and why.
# =============================================================================

import argparse
import json
import os
import posixpath
import re
import shutil
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BLOB = "https://github.com/ericflo/miniopenenv/blob/main/"
TREE = "https://github.com/ericflo/miniopenenv/tree/main/"

# The captured reference corpus. It is a repository file like any other, and it
# is the source of one whole page (corpus.html, see corpus_page) exactly the way
# a docs/*.md is the source of its own — nothing on that page is written here,
# only typeset from this. It is also the authority the doc renderer holds every
# `corpus case N` prose citation against: a number the corpus does not contain
# fails the build (see the corpus branch of inline).
CORPUS_JSON = "tests/fixtures/reference-corpus.json"

_CORPUS = None


def corpus():
    """The parsed corpus, loaded once. stdlib json only — BRIEF §5."""
    global _CORPUS
    if _CORPUS is None:
        with open(os.path.join(REPO, CORPUS_JSON), encoding="utf-8") as fh:
            _CORPUS = json.load(fh)
    return _CORPUS

# --- the page inventory ------------------------------------------------------
# site/BRIEF.md §2 is the authority. Every entry is a repo file; there is no
# page here whose content this repository does not already contain, except
# index.html, which is assembled from README material by hand.
#
# The generator does not glob docs/*.md. It lists them, so that a new document
# arriving without a line here is a decision somebody made rather than a page
# that quietly appeared. `check` reconciles the list against the tree and fails
# if a docs/*.md is missing from it.

# The contents page, docs/index.html, is this table. It is both the grouping
# and the list: `check` fails if a docs/*.md is missing from it, so the index
# cannot quietly stop describing the tree.
#
# EVERY DESCRIPTION BELOW IS A QUOTATION. `check` fails unless each one appears,
# word for word, in README.md, in docs/TOUR.md, or in the document it describes
# — the same discipline the door page's transcripts are held to. The site does
# not get to describe this repository in words the repository does not use; a
# blurb nobody can hold against a file is marketing with a smaller font.
#
# The grouping is the tour's, and only the last two groups are new: docs/TOUR.md
# already indexes the documentation under "The models, once each" and "What the
# instruments found", and re-sorting somebody's own index is how two indexes
# start disagreeing.

INDEX = [
    ("The protocol", [
        ("docs/PROTOCOL.md",
         "our statement of the protocol. The sixteen routes, the five and four "
         "message types, the envelope, the seven error strings"),
        ("docs/NOT-THE-PROTOCOL.md",
         "what a conforming OpenEnv implementation does *not* have to do, "
         "with the reference's own captured bytes beside each claim"),
        ("docs/WARTS.md",
         "every `WART-nn` with its four lines verbatim, plus the `CONF-nn` "
         "citations — twenty-five of them, covering the twenty-three numbered "
         "server requirements"),
        ("docs/GAPS.md",
         "every `GAP-nn` with its three lines verbatim — the places where the "
         "protocol turns out not to exist"),
        ("docs/BOUNDARY.md",
         "every `[WIRE]`/`[SDK]`/`[POLICY]` tag with its symbol and site, then "
         "every `SAFETY:` line. Two boundaries, one index"),
    ]),
    ("The models, once each", [
        ("docs/MEMORY.md",
         "the arena model, the one rule an author carries, and the three "
         "antidotes to the hazard it creates"),
        ("docs/ERRORS.md",
         "one flat enum, why none of its names ever reaches a peer, and the "
         "collapse onto what one does"),
        ("docs/SECURITY.md",
         "the threat model, every cap and why that number, and two limits that "
         "were wrong"),
        ("docs/PORTING.md",
         "the one file with platform conditionals in it, and what a port has "
         "to keep true"),
    ]),
    ("Shipping it, and breaking it", [
        ("docs/CLI.md",
         "the human door into an OpenEnv environment"),
        ("docs/PACKAGING.md",
         "install, pkg-config, vendoring, embedding, and the container"),
        ("docs/FUZZING.md",
         "the six fuzz targets, their invariant oracles, and Autobahn case by "
         "case"),
        ("docs/TRAINING.md",
         "how to train a small language model on the arcade's environments "
         "jointly, with rewards the environments themselves compute"),
        ("arcade/MATH.md",
         "Eight small environments turn mathematics into ordinary text, then "
         "grade the answer with ordinary code."),
    ]),
    ("The evidence", [
        ("docs/PROVENANCE.md",
         "No upstream code is vendored in this repository. Not a line. That "
         "is the first thing to establish, because it is the thing that makes "
         "everything else here worth reading"),
        ("docs/evidence/OBSERVED-WIRE.md",
         "captured traffic, byte for byte"),
        ("docs/evidence/REFERENCE-NOTES.md",
         "where each measured constant came from"),
        ("docs/CONFORMANCE.md",
         "the machine-readable verdict for every exchange in the captured "
         "reference corpus"),
    ]),
]

# docs/TOUR.md is not in a group. It is the lead of the contents page and door
# one of the front page, because it is the only document that orders the others
# — every other document here answers a question, and this one says which
# question to have. Its standfirst is quoted whole, and held to the same rule as
# every other description on the page.
TOUR = ("docs/TOUR.md", "sixteen steps, about an hour")
TOUR_LEAD = (
    "Sixteen numbered steps — twenty-two stops, counting 6b, 7b, 7c, 8b, 8c and "
    "13b — about an hour. Steps 1–7 are the complete answer to \"what *is* "
    "OpenEnv\"; everything after them is how a server that has to survive "
    "strangers is built underneath it."
)

DOCS = [TOUR[0]] + [path for _, items in INDEX for path, _ in items]

# The protocol cluster — five documents that answer five different questions
# about one subject, and a reader who has finished any of them is usually after
# another. Each label is that document's own definition of itself, compressed:
#
#   PROTOCOL.md         "our statement of the protocol"
#   NOT-THE-PROTOCOL.md "what a conforming implementation does not have to do"
#   WARTS.md            "something no designer would have chosen ... a
#                        compatible server therefore has to do it too"
#   GAPS.md             "a question the protocol does not answer"
#   BOUNDARY.md         "which of these names is *the protocol*, and which is
#                        *us*?"
CLUSTER = [
    ("docs/PROTOCOL.md", "what it is"),
    ("docs/NOT-THE-PROTOCOL.md", "what it is not"),
    ("docs/WARTS.md", "where the reference is an accident"),
    ("docs/GAPS.md", "where the protocol is silent"),
    ("docs/BOUNDARY.md", "which names are protocol, and which are ours"),
]

# The sub-READMEs. Each becomes <dir>/index.html, because a README is what a
# directory says about itself and a directory index is where a reader looks.
READMES = [
    "src/README.md",
    "src/wire/README.md",
    "src/proto/README.md",
    "src/server/README.md",
    "src/client/README.md",
    "envs/README.md",
    "arcade/README.md",
    "examples/README.md",
    "tests/README.md",
    "tests/embed/README.md",
    "tour/README.md",
]

# --- the hand-written pages --------------------------------------------------
# Three pages on this site are not a rendered repository file: the door page,
# the wire page and the arcade page. All three are assembled by hand, and all
# three are held to the same bar the rest of the tree is held to — every
# transcript line on them has to be a line of a file this repository already
# contains.
#
#   fragment        the source in site/, wrapped by the same template
#   out             where it lands in build/site/
#   quotes          the file, or tuple of files, whose lines its <pre> blocks
#                   must be drawn from
#   ours            whether `~` annotation lines are the page's to write. On
#                   index.html they are (the site's grammar says a `~` line is
#                   never a byte). On wire.html they are NOT: every `~` there
#                   was printed by examples/oe_probe.c, so it is checked like
#                   any other line and the page cannot put words in the
#                   probe's mouth.
#   desc            the <meta name="description">: what a search result and a
#                   link preview show, which is otherwise whatever a crawler
#                   decides to excerpt. Both of these are the page's own
#                   standfirst — the door page's is README.md's, word for word
#                   — so the sentence a stranger meets first is the sentence
#                   the page opens with.

HAND_WRITTEN = [
    ("site/index.html", "index.html", "README.md", True,
     "The OpenEnv protocol, rebuilt from observed bytes in dependency-free "
     "C99 — small enough to read in an afternoon, faithful enough that Hugging "
     "Face's own client cannot tell it from the reference."),
    ("site/wire.html", "wire.html", "site/wire.txt", False,
     "One recorded session with an OpenEnv server, explained line by line. "
     "First the handshake that opens the connection, then one complete "
     "episode frame by frame, then the close."),
    ("site/arcade.html", "arcade.html",
     ("arcade/recordings.txt", "arcade/math-recordings.txt"), False,
     "The original recorded arcade gallery: fourteen small environment "
     "servers built on the OpenEnv protocol, including ten games and four task "
     "generators. A text-first wing adds eight math environments with "
     "their own recording and independent verifier."),
]


def quote_files(quotes):
    """Normalise one transcript source or a tuple of transcript sources."""
    return (quotes,) if isinstance(quotes, str) else quotes


def quote_label(quotes):
    """Human-readable transcript source list for provenance and failures."""
    return " or ".join(quote_files(quotes))


def page_map():
    """repo-relative markdown path -> site-relative html path."""
    pages = {"README.md": "README.html"}
    for d in DOCS:
        pages[d] = d[: -len(".md")] + ".html"
    for r in READMES:
        pages[r] = posixpath.dirname(r) + "/index.html"
    return pages


# --- failure -----------------------------------------------------------------
# One exception type, one message shape: FILE:LINE: what was seen. A build that
# fails without naming the line is a build that gets ignored.


class SiteError(Exception):
    pass


def die(where, line, what):
    raise SiteError("%s:%d: %s" % (where, line, what))


# =============================================================================
# Slugs.
#
# GitHub's algorithm, because docs/*.md already contains anchors written for
# GitHub (`#the-other-boundary--safety` — the double hyphen is the em dash
# being deleted from between two spaces) and the site has to honour them or
# every cross-reference in the tree breaks on the web.
#
# lowercase, drop everything that is not a letter, digit, underscore, hyphen or
# space, then spaces to hyphens. Markdown markup is removed first: `code`,
# [link](target) and the emphasis runs are not part of the visible text.
# =============================================================================

_SLUG_STRIP = re.compile(r"[^\w\- ]", re.UNICODE)


def strip_markup(text):
    """The visible text of a heading: no backticks, no link syntax, no stars."""
    t = re.sub(r"`+([^`]*)`+", r"\1", text)
    t = re.sub(r"\[([^\]]*)\]\([^)]*\)", r"\1", t)
    return t.replace("**", "").replace("*", "")


def slugify(text):
    t = _SLUG_STRIP.sub("", strip_markup(text).strip().lower())
    return t.replace(" ", "-")


# =============================================================================
# Inline.
#
# One left-to-right scanner, no regex passes layered over each other. That
# ordering is the whole correctness argument: docs/BOUNDARY.md writes
# `{"session_id":"<id>"}` as prose and `<openenv/embed.h>` inside a code span,
# and only a scanner that decides what a character IS before deciding what it
# MEANS gets both right.
#
# Supported: code spans (any backtick run, may cross a line), links, **strong**,
# *em*, backslash escapes, and <br>. Everything else — every other angle
# bracket, every ampersand — is text and is escaped as text. There is no raw
# inline HTML in this repository and the converter does not invent a way to
# smuggle some in.
# =============================================================================

ESCAPABLE = "\\`*_{}[]()#+-.!|<>&~\"'"
BR = re.compile(r"<br\s*/?>", re.IGNORECASE)


def esc(s):
    return s.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;")


def esc_attr(s):
    return esc(s).replace('"', "&quot;")


def _close_run(text, start, run):
    """Index of the next backtick run of exactly len(run), at or after start."""
    n = len(text)
    i = start
    while i < n:
        if text[i] == "`":
            j = i
            while j < n and text[j] == "`":
                j += 1
            if j - i == len(run):
                return i
            i = j
        else:
            i += 1
    return -1


def _emph_close(text, start, mark):
    """Index of a closing emphasis run: not preceded by space, not opening."""
    n = len(text)
    k = len(mark)
    i = start
    while i < n:
        if text[i] == "\\":
            i += 2
            continue
        if text[i] == "`":  # a code span is opaque to emphasis
            j = i
            while j < n and text[j] == "`":
                j += 1
            c = _close_run(text, j, text[i:j])
            i = j if c < 0 else c + (j - i)
            continue
        if text.startswith(mark, i) and not text[i - 1].isspace():
            # `**` must not be read as the close of a `*` run.
            if k == 1 and i + 1 < n and text[i + 1] == "*":
                i += 2
                continue
            return i
        i += 1
    return -1


def _link_text_end(text, start):
    """Index of the `]` matching the `[` at start-1, honouring code spans."""
    n = len(text)
    depth = 1
    i = start
    while i < n:
        c = text[i]
        if c == "\\":
            i += 2
            continue
        if c == "`":
            j = i
            while j < n and text[j] == "`":
                j += 1
            close = _close_run(text, j, text[i:j])
            i = j if close < 0 else close + (j - i)
            continue
        if c == "[":
            depth += 1
        elif c == "]":
            depth -= 1
            if depth == 0:
                return i
        i += 1
    return -1


# =============================================================================
# Corpus-case citations.
#
# The documentation cites the captured corpus by number — `corpus case 74`,
# `Corpus cases 43, 44 and 45`, `20–24`. Those numbers are the array indices of
# tests/fixtures/reference-corpus.json (0-based: tests/t_http.c cites *corpus
# case 0* for the first case), and corpus.html gives each one an `id="case-N"`.
# So the renderer turns the number in every such prose citation into a link into
# that page, and — the point of doing it in code rather than by hand — refuses a
# number the corpus does not contain, naming the file and line. A citation that
# outlives the case it names is a dead cross-reference the build now catches.
#
# Only PROSE is touched. A citation inside a code span (`corpus case 30`) or a
# ``` fence (the verbatim WART/GAP evidence blocks) is bytes, not a reference,
# and inline() reaches this branch only for text that is neither.
CORPUS_START = re.compile(r"([Cc]orpus cases?)(\s+)(\d+)")
CORPUS_SEP = re.compile(r"(\s*(?:,|and|[–—-])\s*)(\d+)")


def corpus_link(num, ctx):
    """One case number -> a link to corpus.html#case-N, range-checked."""
    v = int(num)
    total = len(corpus()["cases"])
    if v >= total:
        die(ctx["path"], ctx["line"],
            "corpus case %d is out of range — %s has %d cases (0..%d)"
            % (v, CORPUS_JSON, total, total - 1))
    href = posixpath.relpath("corpus.html", posixpath.dirname(ctx["out"]) or ".")
    return '<a href="%s#case-%d">%s</a>' % (esc_attr(href), v, esc(num))


def inline(text, ctx, allow_link=True):
    out = []
    i = 0
    n = len(text)
    while i < n:
        c = text[i]

        if c == "\\" and i + 1 < n and text[i + 1] in ESCAPABLE:
            out.append(esc(text[i + 1]))
            i += 2
            continue

        if c == "`":
            j = i
            while j < n and text[j] == "`":
                j += 1
            run = text[i:j]
            close = _close_run(text, j, run)
            if close < 0:
                out.append(esc(run))
                i = j
                continue
            body = text[j:close].replace("\n", " ")
            if len(body) > 1 and body[0] == " " and body[-1] == " " and body.strip():
                body = body[1:-1]
            out.append("<code>%s</code>" % esc(body))
            i = close + len(run)
            continue

        if c == "*":
            mark = "**" if text.startswith("**", i) else "*"
            after = i + len(mark)
            if after < n and not text[after].isspace():
                close = _emph_close(text, after, mark)
                if close > 0:
                    tag = "strong" if mark == "**" else "em"
                    out.append(
                        "<%s>%s</%s>"
                        % (tag, inline(text[after:close], ctx, allow_link), tag)
                    )
                    i = close + len(mark)
                    continue
            out.append(esc(mark))
            i += len(mark)
            continue

        if c == "!" and text.startswith("![", i):
            die(ctx["path"], ctx["line"], "image — the site has no images: %s"
                % text[i:i + 40])

        if c == "~" and text.startswith("~~", i):
            die(ctx["path"], ctx["line"], "strikethrough (~~), which this "
                "reader does not render: %s" % text[i:i + 40])

        if c == "[" and text.startswith("[^", i):
            die(ctx["path"], ctx["line"], "footnote reference: %s"
                % text[i:i + 40])

        if c == "[" and allow_link:
            end = _link_text_end(text, i + 1)
            if end > 0 and end + 1 < n and text[end + 1] == "[":
                die(ctx["path"], ctx["line"],
                    "reference link — write the target inline: %s"
                    % text[i:end + 12])
            if end > 0 and end + 1 < n and text[end + 1] == "(":
                depth = 1
                k = end + 2
                while k < n and depth:
                    if text[k] == "(":
                        depth += 1
                    elif text[k] == ")":
                        depth -= 1
                    k += 1
                if depth == 0:
                    target = text[end + 2 : k - 1]
                    label = text[i + 1 : end]
                    if " " in target or "\n" in target:
                        die(
                            ctx["path"],
                            ctx["line"],
                            "link target contains whitespace (link titles are "
                            "not supported): [%s](%s)" % (label, target),
                        )
                    href, external = rewrite(target, ctx)
                    body = inline(label, ctx, allow_link=False)
                    if external:
                        body += "\u202f\u2197"
                    out.append('<a href="%s">%s</a>' % (esc_attr(href), body))
                    i = k
                    continue
            out.append("[")
            i += 1
            continue

        if c == "<":
            m = BR.match(text, i)
            if m:
                out.append("<br>")
                i = m.end()
                continue
            if re.match(r"<(https?|mailto):", text[i:]):
                die(ctx["path"], ctx["line"],
                    "autolink — write it as [text](url): %s" % text[i:i + 40])
            out.append("&lt;")
            i += 1
            continue

        # `corpus case N` (and comma/and/dash lists of them) -> links into
        # corpus.html, each number range-checked. Never inside a link label
        # (allow_link is False there), so no anchor is ever nested in another.
        if allow_link and (c == "c" or c == "C"):
            m = CORPUS_START.match(text, i)
            if m and (i == 0 or not (text[i - 1].isalnum() or text[i - 1] == "_")):
                out.append(esc(m.group(1)) + esc(m.group(2)))
                out.append(corpus_link(m.group(3), ctx))
                i = m.end()
                while True:
                    s = CORPUS_SEP.match(text, i)
                    if not s:
                        break
                    out.append(esc(s.group(1)))
                    out.append(corpus_link(s.group(2), ctx))
                    i = s.end()
                continue

        out.append(esc(c))
        i += 1

    return "".join(out)


# =============================================================================
# Link rewriting.
#
# Three destinations and no fourth:
#   #anchor          stays, and `check` proves the anchor exists
#   a rendered .md   becomes the .html, relative to THIS page's directory, so
#                    the site works from file:// and from /miniopenenv/ alike
#   any other repo
#   path             becomes github.com/…/blob/main/<path> (tree/ for a
#                    directory), fragment kept — `#L67` is a line number and
#                    GitHub honours it
# A relative target that resolves to nothing in the tree is a dead link in the
# SOURCE, and this program says so rather than emitting it.
# =============================================================================


def rewrite(target, ctx):
    """-> (href, is_external)"""
    if target.startswith("#"):
        return target, False

    if re.match(r"^[a-zA-Z][a-zA-Z0-9+.-]*:", target):
        if not target.startswith(("http://", "https://")):
            die(ctx["path"], ctx["line"], "non-http(s) URL scheme: %s" % target)
        return target, True

    if target.startswith("/"):
        die(ctx["path"], ctx["line"], "absolute site path (use a relative one): %s" % target)

    path, _, frag = target.partition("#")
    frag = ("#" + frag) if frag else ""
    if not path:
        return target, False

    src_dir = posixpath.dirname(ctx["path"])
    repo_path = posixpath.normpath(posixpath.join(src_dir, path))
    if repo_path.startswith(".."):
        die(ctx["path"], ctx["line"], "link escapes the repository: %s" % target)

    pages = ctx["pages"]
    if repo_path in pages:
        here = posixpath.dirname(ctx["out"])
        return posixpath.relpath(pages[repo_path], here or ".") + frag, False

    on_disk = os.path.join(ctx["root"], repo_path)
    if os.path.isdir(on_disk):
        return TREE + repo_path + "/" + frag, True
    if os.path.isfile(on_disk):
        return BLOB + repo_path + frag, True

    die(ctx["path"], ctx["line"], "link target does not exist in the tree: %s" % target)


# =============================================================================
# Transcripts and syntax highlighting — site/BRIEF.md §3.4.
#
# Two systems, one rule: colour stays muted and always means something.
#
#   console   The five-class grammar examples/oe_probe.c already prints: `>>`
#             is a byte the client sent, `<<` is a byte the server sent, `~`
#             is annotation and never a byte, `ok`/`FAIL` are verdicts. Inside
#             a transcript colour is byte direction and verdict, nothing else.
#   code      c, sh, json, jsonc, make, dockerfile, python and toml fences are
#             set by a hand-written lexer per language (below): keywords,
#             strings, numbers, comments, types and keys, variables, calls,
#             directives. The palette is the site's own — five muted hues,
#             weight and italic, no rainbow. A transcript never holds code and
#             a code fence never holds bytes, so the two meanings of colour
#             never share a block.
#
# Every lexer is a scanner that TAGS text without touching it: the tokens,
# concatenated, are byte-for-byte the input, and highlight() refuses the block
# otherwise. A lexer that cannot place a character emits it uncoloured —
# highlighting may degrade, it may never alter a byte of somebody's code.
# =============================================================================

FENCE_LANGS = ("", "text", "console", "sh", "c", "json", "jsonc", "make",
               "dockerfile", "python", "toml")


def console_line(raw):
    pad = len(raw) - len(raw.lstrip(" "))
    lead, body = raw[:pad], raw[pad:]
    if not body:
        return esc(raw)
    if body.startswith("$ "):
        return '%s<span class="cmd"><span class="sig">$</span>%s</span>' % (
            lead,
            esc(body[1:]),
        )
    for prefix, cls in ((">>", "tx"), ("<<", "rx"), ("~", "note")):
        if body.startswith(prefix):
            return '%s<span class="%s">%s</span>' % (lead, cls, esc(body))
    head = body.split(" ", 1)[0]
    for token, cls in (("ok", "ok"), ("FAIL", "fail")):
        if head == token:
            return '%s<span class="%s">%s</span>%s' % (
                lead,
                cls,
                esc(token),
                esc(body[len(token) :]),
            )
    return esc(raw)


# --- the token machinery ---------------------------------------------------
#
# A lexer is a generator of (class, text) pairs, class a single letter or
# None for uncoloured. The letters are terse because they appear hundreds of
# times below; the CSS classes say the full words:
#
#   k  keyword        t  type / builtin / key      s  string     n  number
#   c  comment        v  variable                 f  call / command / target
#   p  preprocessor / decorator / directive

_IDENT = re.compile(r"[A-Za-z_][A-Za-z0-9_]*")


def highlight(lang, text):
    """text -> HTML, every token wrapped in its tok-* span.

    The one invariant, checked on every block: the lexer's tokens concatenate
    to exactly the input. A highlighter that altered a byte would be a
    converter that silently mangles somebody's code, which is the failure
    this program exists to refuse."""
    toks = list(LEXERS[lang](text))
    if "".join(t for _, t in toks) != text:
        raise SiteError("the %s lexer dropped or altered a byte" % lang)
    out = []
    for cls, t in toks:
        for j, part in enumerate(t.split("\n")):
            if j:
                out.append("\n")
            if part:
                out.append('<span class="tok-%s">%s</span>' % (cls, esc(part))
                           if cls else esc(part))
    return "".join(out)


# --- C -----------------------------------------------------------------------

C_KW = frozenset(
    "auto break case char const continue default do double else enum extern "
    "float for goto if inline int long register restrict return short signed "
    "sizeof static struct switch typedef union unsigned void volatile while "
    "_Bool _Complex _Generic _Imaginary _Noreturn _Static_assert "
    "_Thread_local NULL true false bool".split())

C_TY = frozenset(
    "size_t ssize_t ptrdiff_t intptr_t uintptr_t int8_t int16_t int32_t "
    "int64_t uint8_t uint16_t uint32_t uint64_t FILE va_list".split())

_C_NUM = re.compile(
    r"0[xX][0-9a-fA-F]+[uUlL]*|0[bB][01]+[uUlL]*"
    r"|\d[\d']*(?:\.\d[\d']*)?(?:[eE][+-]?\d+)?[uUlLfF]*")
_C_STR = re.compile(r'"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'')


def lex_c(text):
    i, n = 0, len(text)
    bol = True        # nothing but whitespace since the last newline
    directive = None  # the current preprocessor word, if any
    while i < n:
        c = text[i]
        if c == "\n":
            yield None, c
            i += 1
            bol, directive = True, None
            continue
        if c in " \t":
            j = i + 1
            while j < n and text[j] in " \t":
                j += 1
            yield None, text[i:j]
            i = j
            continue
        if bol and c == "#":
            m = _IDENT.match(text, i + 1)
            if m:
                yield "p", text[i:m.end()]
                directive = m.group(0)
                i = m.end()
                bol = False
                continue
        bol = False
        if text.startswith("//", i):
            j = text.find("\n", i)
            j = n if j < 0 else j
            yield "c", text[i:j]
            i = j
            continue
        if text.startswith("/*", i):
            j = text.find("*/", i + 2)
            j = n if j < 0 else j + 2
            yield "c", text[i:j]
            i = j
            continue
        if directive == "include" and c == "<":
            j = text.find(">", i + 1)
            if 0 < j and "\n" not in text[i:j]:
                yield "s", text[i:j + 1]
                i = j + 1
                continue
        m = _C_STR.match(text, i)
        if m:
            yield "s", m.group(0)
            i = m.end()
            continue
        m = _C_NUM.match(text, i)
        if m:
            yield "n", m.group(0)
            i = m.end()
            continue
        m = _IDENT.match(text, i)
        if m:
            w = m.group(0)
            j = m.end()
            while j < n and text[j] in " \t":
                j += 1
            if w in C_KW:
                yield "k", w
            elif w in C_TY or w.startswith(("oe_", "OE_")):
                # oe_/OE_ is this repository's own namespace — set apart so
                # the docs' examples show library API against reader code.
                yield "t", w
            elif j < n and text[j] == "(":
                yield "f", w
            else:
                yield None, w
            i = m.end()
            continue
        yield None, c
        i += 1


# --- Python --------------------------------------------------------------------

PY_KW = frozenset(
    "False None True and as assert async await break class continue def del "
    "elif else except finally for from global if import in is lambda "
    "nonlocal not or pass raise return try while with yield match case".split())

PY_TY = frozenset(
    "abs all any bin bool bytearray bytes callable chr classmethod complex "
    "dict divmod enumerate filter float format frozenset getattr hasattr "
    "hash hex id input int isinstance issubclass iter len list locals map "
    "max min next object oct open ord pow print property range repr "
    "reversed round set setattr slice sorted staticmethod str sum super "
    "tuple type vars zip Exception ValueError TypeError RuntimeError "
    "KeyError IndexError AttributeError StopIteration NotImplementedError "
    "Any Optional Union List Dict Tuple Callable Iterable Sequence "
    "Mapping".split())

_PY_NUM = re.compile(
    r"0[xX][0-9a-fA-F_]+|0[oO][0-7_]+|0[bB][01_]+"
    r"|\d[\d_]*(?:\.\d[\d_]*)?(?:[eE][+-]?\d+)?[jJ]?")
_PY_STR_OPEN = re.compile(r"(?i)[rbf]{0,2}(\"\"\"|'''|\"|')")
_PY_DECOR = re.compile(r"@[A-Za-z_][A-Za-z0-9_.]*")


def _py_string(text, i):
    """End index of the string opening at i, or -1. Prefixes r/b/f count;
    triple quotes cross lines; an unterminated quote colours to the line end
    and no further."""
    m = _PY_STR_OPEN.match(text, i)
    if not m:
        return -1
    q = m.group(1)
    j, n = m.end(), len(text)
    while j < n:
        if text[j] == "\\":
            j += 2
            continue
        if text.startswith(q, j):
            return j + len(q)
        if len(q) == 1 and text[j] == "\n":
            return j
        j += 1
    return n


def lex_py(text):
    i, n = 0, len(text)
    bol = True
    while i < n:
        c = text[i]
        if c == "\n":
            yield None, c
            i += 1
            bol = True
            continue
        if c in " \t":
            j = i + 1
            while j < n and text[j] in " \t":
                j += 1
            yield None, text[i:j]
            i = j
            continue
        bol = False
        if c == "#":
            j = text.find("\n", i)
            j = n if j < 0 else j
            yield "c", text[i:j]
            i = j
            continue
        if c == "@":
            m = _PY_DECOR.match(text, i)
            if m:
                yield "p", m.group(0)
                i = m.end()
                continue
        end = _py_string(text, i)
        if end > 0:
            yield "s", text[i:end]
            i = end
            continue
        m = _PY_NUM.match(text, i)
        if m:
            yield "n", m.group(0)
            i = m.end()
            continue
        m = _IDENT.match(text, i)
        if m:
            w = m.group(0)
            j = m.end()
            while j < n and text[j] in " \t":
                j += 1
            if w in PY_KW:
                yield "k", w
            elif w in PY_TY:
                yield "t", w
            elif j < n and text[j] == "(":
                yield "f", w
            else:
                yield None, w
            i = m.end()
            continue
        yield None, c
        i += 1


# --- sh ------------------------------------------------------------------------

SH_KW = frozenset(
    "if then else elif fi for while until do done case esac in select "
    "function time coproc".split())
_SH_VAR = re.compile(
    r"\$\([^)\n]*\)"           # $(command)
    r"|\$\{[^}\n]*\}"          # ${NAME}
    r"|\$[A-Za-z_][A-Za-z0-9_]*"  # $NAME
    r"|\$[0-9@*?#$!-]")        # $1 $@ $? $# ...
_SH_NUM = re.compile(r"\d+(?:\.\d+)*")
# A word that begins a command follows these, or a newline, or nothing.
_SH_SEP = " \t;&|()\n`"


def _sh_dquote(text, i):
    """(tokens, end) for the double-quoted string at i: the string with any
    $variables inside it set apart."""
    toks = []
    j, n, cur = i + 1, len(text), i
    while j < n:
        ch = text[j]
        if ch == "\\":
            j += 2
            continue
        if ch == '"':
            j += 1
            break
        if ch == "\n":
            break  # unterminated: colour to the line end, no further
        if ch == "$":
            m = _SH_VAR.match(text, j)
            if m:
                if cur < j:
                    toks.append(("s", text[cur:j]))
                toks.append(("v", m.group(0)))
                j, cur = m.end(), m.end()
                continue
        j += 1
    if cur < j:
        toks.append(("s", text[cur:j]))
    return toks, j


def lex_sh(text):
    i, n = 0, len(text)
    cmd = True  # the next word is a command name
    while i < n:
        c = text[i]
        if c == "\n":
            yield None, c
            i += 1
            cmd = True
            continue
        if c in " \t":
            j = i + 1
            while j < n and text[j] in " \t":
                j += 1
            yield None, text[i:j]
            i = j
            continue
        if c == "#" and (i == 0 or text[i - 1] in _SH_SEP):
            j = text.find("\n", i)
            j = n if j < 0 else j
            yield "c", text[i:j]
            i = j
            continue
        if c == "'":
            j = text.find("'", i + 1)
            j = n if j < 0 else j + 1
            yield "s", text[i:j]
            i = j
            cmd = False
            continue
        if c == '"':
            toks, i = _sh_dquote(text, i)
            for tok in toks:
                yield tok
            cmd = False
            continue
        if c == "$":
            m = _SH_VAR.match(text, i)
            if m:
                yield "v", m.group(0)
                i = m.end()
                cmd = False
                continue
        if c in ";|&()`":
            yield None, c
            i += 1
            cmd = True
            continue
        m = _IDENT.match(text, i)
        if m:
            w = m.group(0)
            j = m.end()
            if j < n and text[j] == "=" and not text.startswith("==", j):
                # VAR=value: an assignment, and command position survives it
                # (`PREFIX=/usr make install` — make is still the command).
                yield "v", w
                i = j
                continue
            if w in SH_KW:
                yield "k", w
                cmd = w in ("if", "then", "do", "else", "elif", "while",
                            "until")
                i = j
                continue
            elif cmd and (i == 0 or text[i - 1] in _SH_SEP):
                # The command name: a word command-position still points at
                # AND standing alone — not glued to a `-` (a flag), a `=`
                # (a value) or a `/` (a path).
                yield "f", w
            else:
                yield None, w
            cmd = False
            i = j
            continue
        m = _SH_NUM.match(text, i)
        if m and (i == 0 or not (text[i - 1].isalnum() or
                                 text[i - 1] in "_-")):
            yield "n", m.group(0)
            i = m.end()
            cmd = False
            continue
        yield None, c
        i += 1


# --- JSON, and JSON with comments -----------------------------------------------

_JSON_STR = re.compile(r'"(?:\\.|[^"\\\n])*"')
_JSON_NUM = re.compile(r"-?\d+(?:\.\d+)?(?:[eE][+-]?\d+)?")


def lex_json(text, comments=False):
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        if comments and text.startswith("//", i):
            j = text.find("\n", i)
            j = n if j < 0 else j
            yield "c", text[i:j]
            i = j
            continue
        if comments and text.startswith("/*", i):
            j = text.find("*/", i + 2)
            j = n if j < 0 else j + 2
            yield "c", text[i:j]
            i = j
            continue
        m = _JSON_STR.match(text, i)
        if m:
            j = m.end()
            k = j
            while k < n and text[k] in " \t":
                k += 1
            # A string followed by a colon is a key, not a value.
            yield ("t" if k < n and text[k] == ":" else "s"), m.group(0)
            i = j
            continue
        m = _JSON_NUM.match(text, i)
        if m and (i == 0 or not (text[i - 1].isdigit() or text[i - 1] == ".")):
            yield "n", m.group(0)
            i = m.end()
            continue
        placed = False
        for lit in ("true", "false", "null"):
            if text.startswith(lit, i):
                after = i + len(lit)
                if after >= n or not (text[after].isalnum() or
                                      text[after] == "_"):
                    yield "k", lit
                    i = after
                    placed = True
                    break
        if placed:
            continue
        yield None, c
        i += 1


def lex_jsonc(text):
    return lex_json(text, comments=True)


# --- make ------------------------------------------------------------------------

_MK_DIR = re.compile(
    r"(-?include|ifeq|ifneq|ifdef|ifndef|else|endif|define|endef|export|"
    r"override|unexport|vpath)\b")
_MK_VAR = re.compile(
    r"\$\((?:[^()\n]|\([^()]*\))*\)|\$\{[^}\n]*\}|\$[A-Za-z_@^<+?*]|\$\$")
_MK_ASSIGN = re.compile(r"([A-Za-z_][A-Za-z0-9_]*)[ \t]*[:?+]?=")
_MK_TARGET = re.compile(r"([A-Za-z0-9_%.][A-Za-z0-9_%. /-]*?)[ \t]*:(?![=])")


def lex_make(text):
    first = True
    for line in text.split("\n"):
        if not first:
            yield None, "\n"
        first = False
        if line.startswith("\t"):
            # A recipe line is shell; the shell lexer already knows it.
            for tok in lex_sh(line):
                yield tok
            continue
        i, n = 0, len(line)
        m = _MK_DIR.match(line)
        if m:
            yield "k", m.group(0)
            i = m.end()
        else:
            m = _MK_ASSIGN.match(line)
            if m:
                yield "v", m.group(1)
                i = len(m.group(1))
            else:
                m = _MK_TARGET.match(line)
                if m:
                    yield "f", m.group(1)
                    yield None, line[len(m.group(1)):m.end()]
                    i = m.end()
        while i < n:
            if line[i] == "#":
                yield "c", line[i:]
                i = n
                continue
            m = _MK_VAR.match(line, i)
            if m:
                yield "v", m.group(0)
                i = m.end()
                continue
            yield None, line[i]
            i += 1


# --- dockerfile --------------------------------------------------------------------

DK_KW = frozenset(
    "ADD ARG AS CMD COPY ENTRYPOINT ENV EXPOSE FROM HEALTHCHECK LABEL "
    "ONBUILD RUN SHELL STOPSIGNAL USER VOLUME WORKDIR".split())
_DK_FLAG = re.compile(r"--[A-Za-z][A-Za-z0-9-]*")
_DK_NUM = re.compile(r"\d+(?:\.\d+)*")


def lex_dockerfile(text):
    first = True
    for line in text.split("\n"):
        if not first:
            yield None, "\n"
        first = False
        if not line.strip():
            yield None, line
            continue
        if line.lstrip(" \t").startswith("#"):
            yield "c", line
            continue
        i, n = 0, len(line)
        m = re.match(r"([ \t]*)([A-Za-z]+)", line)
        if m and m.group(2).isupper() and m.group(2) in DK_KW:
            if m.group(1):
                yield None, m.group(1)
            yield "k", m.group(2)
            i = m.end(2)
        while i < n:
            if line[i] in "'\"":
                q = line[i]
                j = i + 1
                while j < n and line[j] != q:
                    j += 2 if line[j] == "\\" else 1
                j = min(j + 1, n)
                yield "s", line[i:j]
                i = j
                continue
            m = _DK_FLAG.match(line, i)
            if m:
                yield "t", m.group(0)
                i = m.end()
                continue
            m = _SH_VAR.match(line, i)
            if m:
                yield "v", m.group(0)
                i = m.end()
                continue
            m = _DK_NUM.match(line, i)
            if m and (i == 0 or not (line[i - 1].isalnum() or
                                     line[i - 1] in "_.-")):
                yield "n", m.group(0)
                i = m.end()
                continue
            yield None, line[i]
            i += 1


# --- TOML --------------------------------------------------------------------------

_TOML_KEY = re.compile(r"[A-Za-z_][A-Za-z0-9_-]*(?:\.[A-Za-z0-9_-]+)*")
_TOML_NUM = re.compile(
    r"\d{4}-\d{2}-\d{2}(?:[Tt ][\d:.]+(?:[Zz]|[+-][\d:]+)?)?"  # a date
    r"|[+-]?\d[\d_]*(?:\.\d[\d_]*)?(?:[eE][+-]?\d+)?")


def _toml_string(text, i):
    """End index of the string at i, or -1. Triple quotes cross lines."""
    for q in ('"""', "'''", '"', "'"):
        if text.startswith(q, i):
            j, n = i + len(q), len(text)
            while j < n:
                if q[0] == '"' and text[j] == "\\":
                    j += 2
                    continue
                if text.startswith(q, j):
                    return j + len(q)
                if len(q) == 1 and text[j] == "\n":
                    return j
                j += 1
            return n
    return -1


def lex_toml(text):
    i, n = 0, len(text)
    bol = True
    while i < n:
        c = text[i]
        if c == "\n":
            yield None, c
            i += 1
            bol = True
            continue
        if c in " \t":
            j = i + 1
            while j < n and text[j] in " \t":
                j += 1
            yield None, text[i:j]
            i = j
            continue
        if c == "#":
            j = text.find("\n", i)
            j = n if j < 0 else j
            yield "c", text[i:j]
            i = j
            continue
        if bol and c == "[":
            j = text.find("]", i)
            if j > 0:
                if text.startswith("]]", j):
                    j += 1
                yield "t", text[i:j + 1]
                i = j + 1
                bol = False
                continue
        end = _toml_string(text, i)
        if end > 0:
            yield "s", text[i:end]
            i = end
            bol = False
            continue
        m = _TOML_NUM.match(text, i)
        if m:
            yield "n", m.group(0)
            i = m.end()
            bol = False
            continue
        m = _TOML_KEY.match(text, i)
        if m:
            w = m.group(0)
            j = m.end()
            k = j
            while k < n and text[k] in " \t":
                k += 1
            if k < n and text[k] == "=":
                yield "t", w      # a key: it is followed by =
            elif w in ("true", "false"):
                yield "k", w
            else:
                yield None, w
            i = j
            bol = False
            continue
        yield None, c
        i += 1
        bol = False


LEXERS = {
    "c": lex_c,
    "python": lex_py,
    "sh": lex_sh,
    "json": lex_json,
    "jsonc": lex_jsonc,
    "make": lex_make,
    "dockerfile": lex_dockerfile,
    "toml": lex_toml,
}


# The hand-written pages hold their transcripts as RAW TEXT inside
# <pre class="console"> — unescaped, unmarked-up, exactly as the terminal
# printed them — and this turns them into the same markup a ``` fence gets.
# One grammar, one implementation, and site/index.html stays a file you can
# diff against `make demo-stateless` without reading past any HTML.
#
# One modifier is allowed after the language: `wrap`, which soft-wraps long
# lines instead of scrolling them. It is for GET /schema's 1,468-byte reply,
# which no phone is going to scroll sideways. Wrapping changes where the eye
# goes and not one byte of what it reads, which is the only reason it is here.
RAW_PRE = re.compile(r'<pre class="([a-z]+)(?: (wrap))?">\n?(.*?)</pre>', re.S)


def hand_written_pres(frag, where):
    def one(m):
        lang, mod, body = m.group(1), m.group(2), m.group(3)
        if lang not in FENCE_LANGS:
            raise SiteError('%s: <pre class="%s"> — unknown transcript language'
                            % (where, lang))
        return code_block(lang, body[:-1].split("\n") if body.endswith("\n")
                          else body.split("\n"), mod)
    return RAW_PRE.sub(one, frag)


# How many characters of mono 0.8125rem fit the 42rem text measure. Measured,
# not guessed: 42rem is 672px, the padding is 32px, and DejaVu Sans Mono at 13px
# advances 7.8px, so 640/7.8 = 82. It is the one number that decides which
# blocks are PLATES — wide enough to be worth floating into the margins — and
# which are a line of shell that would look absurd stretched to 56rem. BRIEF
# §3.3 gives plates the wider measure; this is the test for being one.
COLUMN = 82


def is_plate(lines):
    return any(len(l) > COLUMN for l in lines)


def code_block(lang, lines, mod=None):
    if lang == "console":
        body = "\n".join(console_line(l) for l in lines)
    elif lang in LEXERS:
        body = highlight(lang, "\n".join(lines))
    else:
        body = "\n".join(esc(l) for l in lines)
    names = [x for x in (("lang-%s" % lang) if lang else "", mod or "",
                         "plate" if is_plate(lines) else "") if x]
    cls = (' class="%s"' % " ".join(names)) if names else ""
    return "<pre%s><code>%s</code></pre>" % (cls, body)


# =============================================================================
# Blocks.
#
# A hand-written recursive descent over lines, which is the same shape as
# src/wire/json_parse.c and for the same reason: the failure message can name
# the construct, and a reader can follow the control flow without a debugger.
# =============================================================================

FENCE = re.compile(r"^(\s*)(`{3,})\s*([A-Za-z0-9_+-]*)\s*$")
HEADING = re.compile(r"^(#{1,6})\s+(.*?)\s*#*\s*$")
HRULE = re.compile(r"^ {0,3}(-{3,}|\*{3,}|_{3,})\s*$")
BULLET = re.compile(r"^(\s*)([-*+])(\s+)(.*)$")
ORDERED = re.compile(r"^(\s*)(\d{1,9})([.)])(\s+)(.*)$")
TABLE_DELIM = re.compile(r"^\s*\|?(\s*:?-{1,}:?\s*\|)+(\s*:?-{1,}:?\s*)\|?\s*$")
SETEXT_EQ = re.compile(r"^ {0,3}={3,}\s*$")
SETEXT_DASH = re.compile(r"^ {0,3}-{3,}\s*$")
LINKDEF = re.compile(r"^ {0,3}\[[^\]]+\]:\s+\S")

# Block-level raw HTML is passed through only for these tags. Nothing in this
# repository uses any of them today; the allowlist exists so that a document
# that starts to is a decision, and a document that reaches for <script> is a
# build failure.
HTML_BLOCK_OK = ("details", "summary", "figure", "figcaption", "div", "table", "p")
HTML_OPEN = re.compile(r"^<(/?)([a-zA-Z][a-zA-Z0-9]*)")


def is_block_start(raw):
    """Does this line end the paragraph above it?

    CommonMark's rule for ordered lists is load-bearing here and not a detail:
    a numbered list interrupts a paragraph only when it starts at 1. Without
    it, docs/NOT-THE-PROTOCOL.md's wrapped line `45) while leaving ...` — the
    tail of "corpus cases 43, 44, 45)" — becomes an ordered list beginning at
    forty-five, which is precisely the silent mangling this reader refuses to
    do."""
    if not raw.strip():
        return True
    if FENCE.match(raw) or HEADING.match(raw) or HRULE.match(raw):
        return True
    s = raw.lstrip(" ")
    if s.startswith(">") or s.startswith("|"):
        return True
    if s.startswith("<") and HTML_OPEN.match(s):
        return True
    if BULLET.match(raw):
        return True
    m = ORDERED.match(raw)
    return bool(m) and m.group(2) == "1"


def split_row(raw, ctx):
    """A table row into cells. `\\|` is a literal pipe and is not a separator."""
    cells, cur, i = [], [], 0
    while i < len(raw):
        c = raw[i]
        if c == "\\" and i + 1 < len(raw) and raw[i + 1] == "|":
            cur.append("|")
            i += 2
            continue
        if c == "|":
            cells.append("".join(cur))
            cur = []
            i += 1
            continue
        cur.append(c)
        i += 1
    cells.append("".join(cur))
    if cells and not cells[0].strip():
        cells.pop(0)
    if cells and not cells[-1].strip():
        cells.pop()
    return [c.strip() for c in cells]


NUMERIC = re.compile(r"^[+-]?[0-9][0-9,]*(\.[0-9]+)?%?$")


def render(lines, ctx, tight=False, depth=0):
    """lines is a list of (lineno, text). Returns HTML."""
    out = []
    i = 0
    while i < len(lines):
        no, raw = lines[i]
        ctx["line"] = no

        if not raw.strip():
            i += 1
            continue

        m = FENCE.match(raw)
        if m:
            indent, ticks, lang = m.group(1), m.group(2), m.group(3)
            if lang not in FENCE_LANGS:
                die(ctx["path"], no, "unknown fence language `%s` (known: %s)"
                    % (lang, ", ".join(x or "<none>" for x in FENCE_LANGS)))
            body, j = [], i + 1
            while j < len(lines):
                t = lines[j][1]
                if t.strip().startswith(ticks) and not t.strip().rstrip("`"):
                    break
                body.append(t[len(indent):] if t.startswith(indent) else t.lstrip(" "))
                j += 1
            if j >= len(lines):
                die(ctx["path"], no, "unterminated ``` fence")
            out.append(code_block(lang, body))
            i = j + 1
            continue

        m = HEADING.match(raw)
        if m:
            level, text = len(m.group(1)), m.group(2)
            if depth:
                die(ctx["path"], no, "heading inside a list or quote: %s" % raw.strip())
            out.append(heading(level, text, ctx))
            i += 1
            continue

        if HRULE.match(raw):
            out.append("<hr>")
            i += 1
            continue

        if raw.lstrip(" ").startswith(">"):
            body, j = [], i
            while j < len(lines) and lines[j][1].lstrip(" ").startswith(">"):
                t = lines[j][1].lstrip(" ")[1:]
                body.append((lines[j][0], t[1:] if t.startswith(" ") else t))
                j += 1
            out.append("<blockquote>%s</blockquote>" % render(body, ctx, depth=depth + 1))
            i = j
            continue

        if BULLET.match(raw) or ORDERED.match(raw):
            html, i = list_block(lines, i, ctx, depth)
            out.append(html)
            continue

        if raw.lstrip(" ").startswith("|"):
            if i + 1 < len(lines) and TABLE_DELIM.match(lines[i + 1][1]):
                html, i = table_block(lines, i, ctx)
                out.append(html)
                continue
            die(ctx["path"], no, "table without a delimiter row: %s" % raw.strip())

        if TABLE_DELIM.match(raw) and "|" in raw:
            die(ctx["path"], no, "table delimiter row with no header above it")

        if raw.startswith("<"):
            html, i = html_block(lines, i, ctx)
            out.append(html)
            continue

        if not depth and raw.startswith("    "):
            die(ctx["path"], no,
                "indented code block (four spaces) — use a ``` fence so the "
                "language is named: %s" % raw.strip()[:48])

        if SETEXT_EQ.match(raw):
            die(ctx["path"], no, "setext heading (===) — use `# `")

        if LINKDEF.match(raw):
            die(ctx["path"], no,
                "link reference definition — write the target inline: %s"
                % raw.strip()[:48])

        # Paragraph. Lines are joined with a newline and handed to the inline
        # scanner whole, because docs/PORTING.md wraps a code span across a
        # line break and a per-line scanner would split it in half.
        body, j = [], i
        while j < len(lines) and lines[j][1].strip():
            # `text` then `---` with no blank line between them is a setext
            # heading in CommonMark and a paragraph-then-rule here. The two
            # readings are not close, so both underlines are refused rather
            # than chosen between.
            if j > i and (SETEXT_DASH.match(lines[j][1])
                          or SETEXT_EQ.match(lines[j][1])):
                die(ctx["path"], lines[j][0],
                    "setext heading (an underline under a paragraph) — use "
                    "`# `, or leave a blank line if a rule was meant")
            if j > i and is_block_start(lines[j][1]):
                break
            body.append(lines[j][1].strip())
            j += 1
        ctx["line"] = no
        text = inline("\n".join(body), ctx)
        out.append(text if tight else "<p>%s</p>" % text)
        i = j

    return "\n".join(out)


def heading(level, text, ctx):
    slug = slugify(text)
    if slug in ctx["slugs"]:
        n = ctx["slugs"][slug] = ctx["slugs"][slug] + 1
        slug = "%s-%d" % (slug, n)
    else:
        ctx["slugs"][slug] = 0
    body = inline(text, ctx)
    ctx["headings"].append((level, slug, body))

    if level == 1:
        return '<h1 id="%s">%s</h1>' % (slug, body)

    kick = ""
    if level == 2 and ctx["numbered"]:
        ctx["section"] += 1
        label = text
        # A heading that numbers itself keeps that number in the h2 below and
        # loses it from the kicker, whatever the number is. Not only when it
        # agrees with the running count: docs/evidence/REFERENCE-NOTES.md
        # numbers its sections 2..9 to preserve upstream citations, and a
        # kicker reading `§ 1 · 2. THE PROTOCOL LINE` carries two competing
        # numbers and looks like a typo.
        lead = re.match(r"^(\d+)\.\s+", label)
        if lead:
            label = label[lead.end():]
        kick = (
            '<div class="kicker"><span class="k">§ %d · %s</span><i></i></div>\n'
            % (ctx["section"], esc(strip_markup(label)))
        )
    return '%s<h%d id="%s">%s</h%d>' % (kick, level, slug, body, level)


def list_block(lines, i, ctx, depth):
    first = lines[i][1]
    ordered = bool(ORDERED.match(first))
    m = ORDERED.match(first) if ordered else BULLET.match(first)
    indent = len(m.group(1))
    items, loose = [], False

    while i < len(lines):
        raw = lines[i][1]
        if not raw.strip():
            # A blank line ends the list unless the next line continues it.
            j = i + 1
            while j < len(lines) and not lines[j][1].strip():
                j += 1
            if j >= len(lines):
                break
            nxt = lines[j][1]
            nm = ORDERED.match(nxt) if ORDERED.match(nxt) else BULLET.match(nxt)
            if nm and len(nm.group(1)) == indent:
                loose = True
                i = j
                continue
            if len(nxt) - len(nxt.lstrip(" ")) > indent:
                loose = True
                items[-1].append((lines[i][0], ""))
                i += 1
                continue
            break

        m = ORDERED.match(raw) if ordered else BULLET.match(raw)
        other = BULLET.match(raw) if ordered else ORDERED.match(raw)
        if m and len(m.group(1)) == indent:
            rest = m.group(5) if ordered else m.group(4)
            width = len(m.group(1)) + len(m.group(2)) + (1 if ordered else 0) + len(
                m.group(4) if ordered else m.group(3)
            )
            items.append([(lines[i][0], " " * width + rest)])
            i += 1
            continue
        if other and len(other.group(1)) == indent:
            die(ctx["path"], lines[i][0],
                "list changes from %s to %s mid-list"
                % ("ordered" if ordered else "bulleted",
                   "bulleted" if ordered else "ordered"))
        cur_indent = len(raw) - len(raw.lstrip(" "))
        if cur_indent > indent and items:
            items[-1].append((lines[i][0], raw))
            i += 1
            continue
        if items and not is_block_start(raw):
            items[-1].append((lines[i][0], raw))  # lazy continuation
            i += 1
            continue
        break

    html = []
    for item in items:
        body = dedent(item)
        html.append("<li>%s</li>" % render(body, ctx, tight=not loose, depth=depth + 1))
    tag = "ol" if ordered else "ul"
    return "<%s>\n%s\n</%s>" % (tag, "\n".join(html), tag), i


def dedent(item):
    widths = [len(t) - len(t.lstrip(" ")) for _, t in item if t.strip()]
    cut = min(widths) if widths else 0
    return [(n, t[cut:] if len(t) >= cut else t.lstrip(" ")) for n, t in item]


def table_block(lines, i, ctx):
    head = split_row(lines[i][1].strip(), ctx)
    spec = split_row(lines[i + 1][1].strip(), ctx)
    align = []
    for s in spec:
        left, right = s.startswith(":"), s.endswith(":")
        align.append("center" if left and right else "right" if right else "")
    if len(align) != len(head):
        die(ctx["path"], lines[i][0],
            "table header has %d cells, delimiter has %d" % (len(head), len(align)))

    rows, j = [], i + 2
    while j < len(lines) and lines[j][1].strip().startswith("|"):
        cells = split_row(lines[j][1].strip(), ctx)
        if len(cells) != len(head):
            die(ctx["path"], lines[j][0],
                "table row has %d cells, header has %d: %s"
                % (len(cells), len(head), lines[j][1].strip()[:60]))
        rows.append((lines[j][0], cells))
        j += 1

    # A column whose every filled body cell is a number is set right-aligned
    # with tabular figures — BRIEF §3.5. Detected, because no table in the tree
    # spells its alignment out.
    for c in range(len(head)):
        if align[c]:
            continue
        vals = [r[1][c] for r in rows if r[1][c]]
        if vals and all(NUMERIC.match(v) for v in vals):
            align[c] = "num"

    def cell(tag, text, c):
        # A cell of six characters or fewer never wraps: "4–7" broken across
        # two lines after the en dash is not a narrower table, it is a wrong
        # one. Anything longer wraps as usual, and .scroll catches the rest.
        cls = [x for x in (align[c], "nowrap" if len(text) <= 6 else "") if x]
        a = (' class="%s"' % " ".join(cls)) if cls else ""
        return "<%s%s>%s</%s>" % (tag, a, inline(text, ctx), tag)

    # A table is a plate when its widest row would not fit the text measure —
    # the same test a transcript gets, run over the row rendered as text.
    widths = [sum(len(strip_markup(c)) for c in cells) + 3 * (len(cells) - 1)
              for cells in [head] + [r[1] for r in rows]]
    out = ['<div class="scroll%s"><table>'
           % (" plate" if max(widths) > COLUMN else "")]
    if any(h for h in head):
        ctx["line"] = lines[i][0]
        out.append("<thead><tr>%s</tr></thead>"
                   % "".join(cell("th", h, c) for c, h in enumerate(head)))
    out.append("<tbody>")
    for no, cells in rows:
        ctx["line"] = no
        out.append("<tr>%s</tr>" % "".join(cell("td", t, c) for c, t in enumerate(cells)))
    out.append("</tbody></table></div>")
    return "\n".join(out), j


def html_block(lines, i, ctx):
    m = HTML_OPEN.match(lines[i][1])
    if not m or m.group(2).lower() not in HTML_BLOCK_OK:
        die(ctx["path"], lines[i][0],
            "raw HTML block, and %s is not on the allowlist (%s): %s"
            % (("`%s`" % m.group(2)) if m else "this",
               ", ".join(HTML_BLOCK_OK), lines[i][1].strip()[:48]))
    body, j = [], i
    while j < len(lines) and lines[j][1].strip():
        body.append(lines[j][1])
        j += 1
    return "\n".join(body), j


# =============================================================================
# Pages.
# =============================================================================


def convert(path, out_rel, pages, numbered=True, root=REPO):
    """Render one markdown file. Returns (html, ctx)."""
    with open(os.path.join(root, path), "r", encoding="utf-8") as fh:
        text = fh.read()
    # A tab outside a fence is an indentation this reader would have to guess
    # at; inside one it is a Makefile recipe, and docs/PACKAGING.md prints a
    # real Makefile. So the rule is scoped rather than absolute.
    lines = [(n, l.rstrip("\n")) for n, l in enumerate(text.split("\n"), 1)]
    fenced = False
    for no, raw in lines:
        if FENCE.match(raw):
            fenced = not fenced
        elif "\t" in raw and not fenced:
            die(path, no, "tab character outside a code fence")
    ctx = {
        "path": path,
        "root": root,
        "out": out_rel,
        "pages": pages,
        "line": 1,
        "slugs": {},
        "headings": [],
        "section": 0,
        "numbered": numbered,
    }
    return render(lines, ctx), ctx


def contents(ctx):
    """BRIEF §5: five or more headings gets a contents line, in the README's
    own idiom — one mono run, separated by `·`, h3 dimmed."""
    hs = [h for h in ctx["headings"] if h[0] in (2, 3)]
    if len(hs) < 5:
        return ""
    items = [
        '<a href="#%s"%s>%s</a>' % (slug, ' class="sub"' if lv == 3 else "", body)
        for lv, slug, body in hs
    ]
    return ('<nav class="contents"><span class="lbl">Contents</span>%s</nav>'
            % " · ".join(items))


H1_END = re.compile(r"</h1>")


def page_body(html, head, tail):
    """Assemble a rendered document: `head` goes after the h1 (BRIEF §5 puts
    the contents under the title, where a book puts it), `tail` after
    everything. A document with no h1 has nothing to go under, and gets its
    head first — which no document in this tree does, and it should not be a
    crash if one arrives."""
    m = H1_END.search(html)
    if head:
        at = m.end() if m else 0
        html = html[:at] + "\n" + head + html[at:]
    return html + ("\n" + tail if tail else "")


# =============================================================================
# The protocol cluster rail, and the contents page.
#
# Navigation is the one thing on this site that is not a repository file, and
# it is allowed to exist for one reason: the tree's own cross-references are
# written for a reader with the whole directory in front of them, and a
# stranger with one tab does not have that. The rail says nothing about the
# documents it lists that they do not say about themselves — see CLUSTER — and
# the contents page quotes rather than describes. Neither is prose.
# =============================================================================


def tail_nav(src, pages, out_rel):
    """What is under every rendered document: a way back to the contents page,
    and — on the five documents of the protocol cluster — the other four.

    The masthead is thirty screens away by the time somebody finishes
    docs/WARTS.md, and a document that ends in nothing is a document that ends
    in the back button.
    """
    here = posixpath.dirname(out_rel)
    back = ('<p class="back"><a href="%s">every document, described one line '
            'each</a></p>' % esc_attr(posixpath.relpath("docs/index.html",
                                                        here or ".")))
    if src not in dict(CLUSTER):
        return '<nav class="rail">%s</nav>' % back
    rows = []
    for path, label in CLUSTER:
        cell = "<code>%s</code>" % esc(path)
        if path == src:
            rows.append('<tr class="here"><td>%s</td><td>%s</td>'
                        '<td class="you">you are here</td></tr>' % (esc(label), cell))
        else:
            href = posixpath.relpath(pages[path], here or ".")
            rows.append('<tr><td>%s</td><td><a href="%s">%s</a></td><td></td></tr>'
                        % (esc(label), esc_attr(href), cell))
    return (
        '<nav class="rail">'
        '<div class="kicker"><span class="k">The protocol, from five sides</span>'
        '<i></i></div>\n'
        '<div class="scroll"><table><tbody>\n%s\n</tbody></table></div>\n%s'
        '</nav>' % ("\n".join(rows), back))


def h1_text(path, root=REPO):
    """A file's own title, for the contents page. The sub-READMEs all open
    `# <dir>/ — <the claim>`, so the tail after the dash is the description
    they wrote for themselves and there is nothing here to invent."""
    with open(os.path.join(root, path), encoding="utf-8") as fh:
        for line in fh:
            m = HEADING.match(line.rstrip("\n"))
            if m and len(m.group(1)) == 1:
                return m.group(2)
    raise SiteError("%s: no `# ` heading — the contents page has no title for it"
                    % path)


def is_generated(path, root=REPO):
    """Generated documents say so in their own second paragraph, in the words
    tools/gendocs.sh writes. The label on the contents page is read out of the
    file rather than kept in a list, so it cannot be right about a document
    that stopped being generated."""
    with open(os.path.join(root, path), encoding="utf-8") as fh:
        return "**GENERATED by `tools/gendocs.sh`" in fh.read(600)


def entry(path, blurb, pages, out_rel):
    href = posixpath.relpath(pages[path], posixpath.dirname(out_rel) or ".")
    tag = (' <span class="gen">generated</span>' if is_generated(path) else "")
    ctx = {"path": "tools/site.py", "root": REPO, "out": out_rel,
           "pages": pages, "line": 0, "slugs": {}, "headings": [],
           "section": 0, "numbered": False}
    return ('<tr><td class="what"><a href="%s"><code>%s</code></a>%s</td>'
            '<td>%s</td></tr>' % (esc_attr(href), esc(path), tag,
                                  inline(blurb, ctx)))


def contents_page(pages):
    """docs/index.html — the whole documentation, grouped, one line each.

    The one page on this site that exists because of the web rather than
    because of the repository: `docs/` on GitHub is a file listing with no
    order in it, and the orders that do exist are inside README.md and
    docs/TOUR.md, which a reader has to already be in to use. This is that
    order, standing on its own, and every word of it is theirs.
    """
    out_rel = "docs/index.html"
    ctx = {"path": "tools/site.py", "root": REPO, "out": out_rel,
           "pages": pages, "line": 0, "slugs": {}, "headings": [],
           "section": 0, "numbered": False}
    gen = sum(1 for p in DOCS if is_generated(p))
    parts = [
        '<h1 id="the-documentation">The documentation</h1>',
        '<p class="standfirst">Every document in the repository, rendered from '
        'the file of the same name. Three of them are <strong>generated from '
        'the source</strong> by <code>make docs</code>, and <code>make '
        'check</code> fails the build when they go stale — so those three '
        'cannot drift from the code they index.</p>',
        '<p class="byline">%d documents · %d directory notes · %d generated '
        'by <code>make docs</code></p>' % (len(DOCS), len(READMES), gen),
        # The lead. docs/TOUR.md gets the width of the column and its own
        # standfirst, because it is the document that orders the others and a
        # contents page that files it alphabetically has hidden its own map.
        '<div class="lead">\n'
        '<p class="what"><a href="TOUR.html"><code>docs/TOUR.md</code></a>'
        ' — %s</p>\n<p>%s</p>\n'
        '<p class="next">Step one of the tour is this repository\'s README, '
        'and the whole of it is <a href="../README.html">here</a>.</p>\n'
        '</div>' % (esc(TOUR[1]), inline(TOUR_LEAD, ctx)),
    ]
    n = 0
    for group, items in INDEX:
        n += 1
        parts.append('<div class="kicker"><span class="k">§ %d · %s</span>'
                     '<i></i></div>\n<h2 id="%s">%s</h2>'
                     % (n, esc(group.upper()), slugify(group), esc(group)))
        parts.append('<div class="scroll plate"><table><tbody>\n%s\n</tbody>'
                     '</table></div>'
                     % "\n".join(entry(p, b, pages, out_rel) for p, b in items))
        if group == "The protocol":
            parts.append(
                '<p>Those five are one subject from five sides, and every one '
                'of them carries a rail to the other four: what it is, what it '
                'is not, where the reference is an accident, where the protocol '
                'is silent, and which names are protocol and which are '
                'ours.</p>')
    n += 1
    parts.append('<div class="kicker"><span class="k">§ %d · THE DIRECTORIES</span>'
                 '<i></i></div>\n<h2 id="the-directories">The directories</h2>' % n)
    parts.append(
        '<p>Each of these is a directory\'s own README, and each opens with a '
        'claim you can check with one command.</p>')
    rows = []
    for r in READMES:
        title = h1_text(r)
        tail = title.split(" — ", 1)
        rows.append(entry(r, tail[1] if len(tail) == 2 else title, pages, out_rel))
    parts.append('<div class="scroll plate"><table><tbody>\n%s\n</tbody></table>'
                 '</div>' % "\n".join(rows))
    return "\n".join(parts)


# =============================================================================
# corpus.html — the captured corpus, typeset.
#
# One plate per case, in the JSON's own order, each `id="case-N"` on its kicker
# so the `corpus case N` citations across the docs land on it. Generated from
# tests/fixtures/reference-corpus.json and from nothing else: a case's label and
# note fields and its captured bytes are the whole plate, set in the site's
# `>>` (client) / `<<` (server) / `~` (never a byte) grammar — the same grammar
# examples/oe_probe.c prints and the same one every other transcript here uses.
# No sentence on the page is written here; the standfirst is the fixture's own
# `captured_with.note` and every count is len() of the thing it counts.
# =============================================================================

OPCODE = {0: "continuation", 1: "text", 2: "binary",
          8: "close", 9: "ping", 10: "pong"}


def wire_lines(raw, mark):
    """Raw HTTP/frame bytes -> transcript lines, each tagged with its direction.

    Split on CRLF, drop the one empty tail the terminating CRLF leaves, and
    prefix every line with `>>` or `<<`. The blank line between headers and body
    is kept, marked, exactly as examples/oe_probe.c and site/wire.txt keep it —
    it is the CRLFCRLF, and it is a byte the peer sent."""
    parts = raw.split("\r\n")
    if raw.endswith("\r\n") and parts and parts[-1] == "":
        parts = parts[:-1]
    return [("%s %s" % (mark, p)) if p else mark for p in parts]


def corpus_console(lines):
    """A wrapping console plate, marked up by the §3.4 grammar like any other."""
    body = "\n".join(console_line(l) for l in lines)
    return '<pre class="lang-console wrap"><code>%s</code></pre>' % body


def corpus_case_lines(c):
    """The whole exchange of one case as transcript lines."""
    if c["kind"] == "http":
        return wire_lines(c["request"], ">>") + wire_lines(c["response"], "<<")
    lines = (wire_lines(c["handshake_request"], ">>")
             + wire_lines(c["handshake_response"], "<<"))
    for fi, fr in enumerate(c["frames"], 1):
        op = OPCODE.get(fr["opcode"], "opcode %d" % fr["opcode"])
        lines.append("~ frame %d · %s" % (fi, op))
        lines += wire_lines(fr["request"], ">>")
        lines += wire_lines(fr["response"], "<<")
    return lines


def corpus_page():
    """docs' `corpus case N` citations point here; the fixture writes it."""
    doc = corpus()
    cases = doc["cases"]
    cap = doc["captured_with"]
    n_http = sum(1 for c in cases if c["kind"] == "http")
    n_ws = sum(1 for c in cases if c["kind"] == "ws")
    parts = [
        '<h1 id="the-corpus">The corpus</h1>',
        '<p class="standfirst">%s</p>' % esc(cap["note"]),
        '<p class="byline">%s · %d byte-exact cases · %d HTTP · %d WebSocket · '
        'reference revision %s</p>'
        % (esc(CORPUS_JSON), len(cases), n_http, n_ws,
           esc(cap["reference_revision"][:8])),
        # The grammar, once, the way the wire page states it.
        '<dl class="legend">'
        '<dt class="tx">&gt;&gt;</dt><dd>bytes the client sent</dd>'
        '<dt class="rx">&lt;&lt;</dt><dd>bytes the server sent</dd>'
        '<dt class="note">~</dt><dd>a WebSocket frame boundary — never a byte'
        '</dd></dl>',
        # A jump index: every case number, in the mono contents idiom.
        '<nav class="contents"><span class="lbl">Cases</span>%s</nav>'
        % " · ".join('<a href="#case-%d">%d</a>' % (i, i)
                     for i in range(len(cases))),
    ]
    for i, c in enumerate(cases):
        if c["kind"] == "http":
            kicker = "CASE %d · HTTP · :%d" % (i, c["port"])
        else:
            kicker = "CASE %d · WS · :%d %s" % (i, c["port"], c["path"])
        parts.append('<div class="kicker" id="case-%d"><span class="k">%s</span>'
                     '<i></i></div>' % (i, esc(kicker)))
        parts.append("<h2>%s</h2>" % esc(c["label"]))
        note = c.get("note") or ""
        pre = corpus_console(corpus_case_lines(c))
        if note:
            parts.append('<figure>%s<figcaption><span class="lead">Case %d.'
                         '</span> %s</figcaption></figure>' % (pre, i, esc(note)))
        else:
            parts.append("<figure>%s</figure>" % pre)
    return "\n".join(parts)


def rel_root(out_rel):
    d = posixpath.dirname(out_rel)
    return "../" * len(d.split("/")) if d else ""


def fill(template, values):
    out = template
    for k, v in values.items():
        out = out.replace("{{%s}}" % k, v)
    left = re.search(r"\{\{([a-z_]+)\}\}", out)
    if left:
        raise SiteError("site/template.html: no value for {{%s}}" % left.group(1))
    return out


def write(outdir, rel, html):
    dest = os.path.join(outdir, rel)
    os.makedirs(os.path.dirname(dest), exist_ok=True)
    with open(dest, "w", encoding="utf-8") as fh:
        fh.write(html)


def build(outdir):
    with open(os.path.join(REPO, "site/template.html"), encoding="utf-8") as fh:
        template = fh.read()

    on_disk = sorted(
        posixpath.join(root[len(REPO) + 1:].replace(os.sep, "/"), f)
        for root, _, files in os.walk(os.path.join(REPO, "docs"))
        for f in files if f.endswith(".md")
    )
    missing = [d for d in on_disk if d not in DOCS]
    if missing:
        raise SiteError(
            "docs/ contains %s, which tools/site.py does not list. Add it to "
            "DOCS (and to the masthead if it belongs there)." % ", ".join(missing))

    pages = page_map()
    # The output directory is wiped, so it had better be one of ours: every
    # site this program writes ends with a .nojekyll in its root, and an
    # existing directory without one is somebody's real files.
    if os.path.isdir(outdir):
        if os.listdir(outdir) and not os.path.exists(os.path.join(outdir, ".nojekyll")):
            raise SiteError(
                "%s is not empty and has no .nojekyll — refusing to erase a "
                "directory this program did not write" % outdir)
        shutil.rmtree(outdir)
    os.makedirs(outdir)

    n = 0
    for src, rel in sorted(pages.items(), key=lambda kv: kv[1]):
        html, ctx = convert(src, rel, pages)
        write(outdir, rel, fill(template, {
            "title": esc(src) + " — miniopenenv",
            "desc": esc_attr("%s, rendered from the miniopenenv repository."
                             % src),
            "root": rel_root(rel),
            "url": posixpath.basename(rel),
            "breadcrumb": '<p class="crumb">%s → html</p>' % esc(src),
            "content": page_body(html, contents(ctx), tail_nav(src, pages, rel)),
            "provenance": "rendered from %s by tools/site.py<br>" % esc(src),
        }))
        n += 1

    # docs/index.html — the contents page. Not a repository file, and the only
    # page the generator writes out of its own tables; see contents_page().
    write(outdir, "docs/index.html", fill(template, {
        "title": "The documentation — miniopenenv",
        "desc": "Every document in the miniopenenv repository, described one "
                "line each.",
        "root": "../",
        "url": "index.html",
        "breadcrumb": '<p class="crumb">docs/ → index</p>',
        "content": contents_page(pages),
        "provenance": "every description quoted from README.md, docs/TOUR.md, "
                      "or the document it describes<br>",
    }))
    n += 1

    # corpus.html — the captured corpus, typeset. Generated from the fixture
    # alone (see corpus_page); the `corpus case N` citations across the docs
    # deep-link into its `id="case-N"` plates. Sits at the site root beside
    # index.html and wire.html, and — like docs/index.html — carries no sentence
    # the repository does not already contain.
    write(outdir, "corpus.html", fill(template, {
        "title": "The corpus — miniopenenv",
        "desc": esc_attr(corpus()["captured_with"]["note"]),
        "root": "",
        "url": "corpus.html",
        "breadcrumb": '<p class="crumb">%s → html</p>' % esc(CORPUS_JSON),
        "content": corpus_page(),
        "provenance": "typeset from %s by tools/site.py<br>" % esc(CORPUS_JSON),
    }))
    n += 1

    # The hand-written pages — the two that are not a repo file. Each is a
    # fragment in site/, wrapped by the same template, so the masthead and
    # footer cannot drift between the door and everything behind it.
    for src, rel, quotes, _ours, desc in HAND_WRITTEN:
        with open(os.path.join(REPO, src), encoding="utf-8") as fh:
            frag = fh.read()
        m = re.match(r"\s*<!--\s*title:\s*(.*?)\s*-->\s*", frag)
        if not m:
            raise SiteError(
                "%s: first line must be `<!-- title: … -->` "
                "(the page's <title>)" % src)
        # Comments in the fragment are notes to whoever edits it, not to the
        # reader, and they are dropped before anything else looks at the text —
        # a comment that discusses <pre class="console"> must not be mistaken
        # for one.
        body = re.sub(r"<!--.*?-->", "", frag[m.end():], flags=re.S)
        write(outdir, rel, fill(template, {
            "title": m.group(1),
            "desc": esc_attr(desc),
            "root": rel_root(rel),
            "url": posixpath.basename(rel),
            "breadcrumb": "",
            "content": hand_written_pres(body, src),
            "provenance": "every transcript line quoted from %s<br>"
                          % esc(quote_label(quotes)),
        }))
        n += 1

    shutil.copyfile(os.path.join(REPO, "site/site.css"), os.path.join(outdir, "site.css"))
    open(os.path.join(outdir, ".nojekyll"), "w").close()
    print("site: %d pages -> %s" % (n, os.path.relpath(outdir, REPO)))
    return 0


# =============================================================================
# The dead-link check.
#
# Over the OUTPUT, not the input, because the output is what a stranger clicks.
# Every href is resolved on disk; every #fragment is resolved against the ids
# the target page actually emitted. Exits 1 on the first page that has any, and
# prints all of them, because a check that reports one dead link per run is a
# check somebody runs once.
# =============================================================================

HREF = re.compile(r'(?:href|src)="([^"]+)"')
ID = re.compile(r'id="([^"]+)"')


# The one line a page may put in a <pre> that its source never printed: an
# explicit cut. It is deliberately ugly and deliberately visible — a reader sees
# that something was left out, which is the only honest way to abridge a
# transcript. See _ordered_runs below for what it buys.
ELISION = "..."


def _fits(segs, hay, at):
    """True when each segment sits in `hay` as a contiguous run, in order.

    Segments come from splitting one <pre> at its ELISION lines. Every candidate
    start is tried rather than the first, because a recording repeats itself: the
    bandit curve appears twice in arcade/recordings.txt, once per server, and a
    greedy walk would anchor on the wrong copy and then report a phantom defect.
    """
    if not segs:
        return True
    seg, rest, n = segs[0], segs[1:], len(segs[0])
    for i in range(at, len(hay) - n + 1):
        if hay[i:i + n] == seg and _fits(rest, hay, i + n):
            return True
    return False


def _break_point(seg, hay):
    """The longest prefix of `seg` that matches anywhere, and what follows it.

    Only for the error message, and the message is the point: "line 9 of this
    block is X where the recording has Y" is a defect somebody can fix, and
    "this block is not a contiguous run" is a defect somebody argues with.
    """
    best = (0, None, None)
    for i in range(len(hay)):
        k = 0
        while k < len(seg) and i + k < len(hay) and hay[i + k] == seg[k]:
            k += 1
        if k > best[0]:
            best = (k, seg[k] if k < len(seg) else None,
                    hay[i + k] if i + k < len(hay) else "(end of file)")
    return best


def quoted_transcripts():
    """A hand-written page may only print bytes this repository already prints.

    Every line of every <pre> on site/index.html has to appear, verbatim, as a
    line of README.md — which `make check` in turn holds against `make lines`,
    `make demo-stateless` and the corpus. Annotation is exempt there, and the
    site's own grammar is what says which is which: a `~` line is annotation
    and never a byte, so it is the page's to write.

    site/wire.html quotes site/wire.txt, one recorded session, and gets no
    exemption at all: its `~` lines were printed by examples/oe_probe.c, so a
    page that reworded one would be putting words in the probe's mouth. That
    is the whole reason the wire page is allowed to exist as a page rather
    than as prose about a transcript — it cannot say anything the transcript
    did not.

    MEMBERSHIP WAS NOT ENOUGH, AND THE ARCADE PAGE IS WHY. A set test is blind
    to a truncation: all five plates on site/arcade.html once showed a
    three-step episode with the middle steps cut out and the closing `state`
    frame — which reports `step_count: 3` — left in, so the page printed
    exchanges that contradicted themselves. Cart-pole showed an observation
    ending at theta -0.04641485888443257 and then a state door answering
    -0.06296002116486296, the value after a step the page never showed. Every
    line was in the recording. The order was not.

    So for a page registered `ours=False` — one that may not put a word in its
    source's mouth — each <pre> also has to be a CONTIGUOUS, ORDERED run of the
    file it quotes, and a page that means to abridge says so with an ELISION
    line inside the block rather than by quietly closing the gap. Blank lines
    are ignored on both sides: they are HTML formatting as much as content, and
    a rule that fired on one would be teaching its reader to distrust it.

    Returns a list of (page, complaint) pairs.
    """
    bad = []
    for src, _rel, quotes, ours, _desc in HAND_WRITTEN:
        hays = []
        for quote in quote_files(quotes):
            with open(os.path.join(REPO, quote), encoding="utf-8") as fh:
                hays.append([l.rstrip() for l in fh if l.rstrip()])
        known = set(line for hay in hays for line in hay)
        label = quote_label(quotes)
        with open(os.path.join(REPO, src), encoding="utf-8") as fh:
            frag = re.sub(r"<!--.*?-->", "", fh.read(), flags=re.S)
        for m in RAW_PRE.finditer(frag):
            block = []
            unknown = False
            for line in m.group(3).split("\n"):
                t = line.rstrip()
                if not t:
                    continue
                if ours and t.lstrip().startswith("~"):
                    continue
                if t == ELISION:
                    block.append(t)
                    continue
                if t not in known:
                    bad.append((src, "%s — not a line of %s" % (t, label)))
                    unknown = True
                    continue
                block.append(t)
            if ours or not block or unknown:
                continue
            segs = [s for s in
                    [list(g) for g in _split_on(block, ELISION)] if s]
            if any(_fits(segs, hay, 0) for hay in hays):
                continue
            breaks = [_break_point(segs[0], hay) for hay in hays]
            k, want, got = max(breaks, key=lambda b: b[0])
            bad.append((src, "this <pre> leaves %s's order: after %d matching "
                             "line(s) it prints %r where the file has %r. Paste "
                             "the missing lines, or cut at a boundary and write "
                             "a %r line so the abridgement is visible."
                        % (label, k, want, got, ELISION)))
    return bad


def _split_on(items, sep):
    """[a, sep, b] -> [[a], [b]]. One helper so the split reads as a split."""
    out, cur = [], []
    for it in items:
        if it == sep:
            out.append(cur)
            cur = []
        else:
            cur.append(it)
    out.append(cur)
    return out


# =============================================================================
# The arcade page's numbers.
#
# tools/check.sh rule 22 states the discipline this repository lives by: a
# derived number lives in prose only where a producer can be made to contradict
# it. The arcade page is the one page whose numbers come from a RUN rather than
# from the tree — NNNNN steps/s, 288 states, NNN.NN average return — and the run
# is `make record-arcade` or `make record-math`, which write the two arcade
# recordings. So the pairing for that page is here, in the same program that
# already refuses a transcript line the recordings do not contain.
#
# Three claims, and each one has a way to be wrong:
#
#   the count   "fourteen environment servers" is a count of the blocks in the
#               recording. Record a fifteenth and every file that says
#               `fourteen` fails until it says `fifteen`. The <meta
#               description> is checked too, because a link preview is prose a
#               reader meets before the page.
#               (Wave 2 moved this number from five to ten by recording five
#               more games, which is the only way it is allowed to move.
#               Wave 3 moved it to fourteen and moved the NOUN as well: four of
#               the servers are not games, so a page still saying "fourteen
#               game servers" would have been miscounting in a way no arithmetic
#               could see.)
#   the roster  every environment in either recording has a plate on the page,
#               and every plate is in one recording. A server published
#               without a recording is a claim with no run behind it; a server
#               recorded and not published is a page that has quietly gone
#               stale.
#   the figures every number of ten or more in the PAGE'S PROSE — outside every
#               <pre>, which is quoted verbatim and checked separately — has to
#               be a number the recording prints. This is the rule that stops
#               "about 90,000 steps a second" from appearing in a caption over a
#               transcript that says NNNNN. Nine and below are English (five
#               games, three commands, one trainer) and are left alone.
# =============================================================================

ARCADE_RECORDING = "arcade/recordings.txt"
ARCADE_RECORDINGS = (ARCADE_RECORDING, "arcade/math-recordings.txt")
ARCADE_PAGE = "site/arcade.html"

# `--- snake ------...`, the separator tools/arcade.sh writes before each game.
ARCADE_BLOCK = re.compile(r"^--- ([a-z][a-z0-9_]*) -+\s*$", re.M)

# The kicker the page puts over each plate: `PLATE 3 · SNAKE`.
ARCADE_PLATE = re.compile(r"PLATE\s+\d+\s+·\s+([A-Z][A-Z0-9_]*)")

# The one shape that carries the count, in every file that carries it.
#
# `environment` JOINED `game` IN WAVE 3 AND `task` DELIBERATELY DID NOT. Four
# of the fourteen are task generators rather than games, so the total can only
# be stated over a noun that covers both — but "the four task servers" is a
# TRUE sentence about a subset, and a pattern that matched it would read `four`
# as the total and fail a correct page. So the rule rides the whole-set noun
# and leaves the subset noun alone.
ARCADE_COUNT = re.compile(
    r"\b([A-Za-z]+|\d+)\s+(?:small\s+)?(?:game|environment)\s+servers?\b")

# Files whose prose states how many games there are. Each must state it at
# least once — a file that stops saying it is a file this rule has stopped
# guarding, which is the failure mode `pin` in tools/check.sh is named for.
ARCADE_COUNTED = ["site/arcade.html", "arcade/README.md", "README.md"]

COUNT_WORD = {1: "one", 2: "two", 3: "three", 4: "four", 5: "five",
              6: "six", 7: "seven", 8: "eight", 9: "nine", 10: "ten",
              11: "eleven", 12: "twelve", 13: "thirteen", 14: "fourteen",
              15: "fifteen", 16: "sixteen"}

# A run of digits, optionally with one decimal point, not glued to another
# digit on either side: `NNNNN`, `NN.N`, `N.N`. The examples here are spelled
# with Ns on purpose: three of them used to be real figures off an older run,
# they went stale the next time anybody recorded, and comments are stripped
# before the page is assembled so no rule could ever have caught it. Bare
# `2048` in prose is a number like any other and has to be in the recording
# too, which it is — every trainer prints what it does not do.
FIGURE = re.compile(r"(?<![\d.])(\d+(?:\.\d+)?)(?![\d.])")


def _prose_of(fragment):
    """A hand-written page with its transcripts, tags and comments removed.

    Entities go too, and that is not cosmetic: `&#8239;&#8599;` is the narrow
    space and the arrow this site puts after an external link, and a rule that
    read those four digits as a figure would demand the recording print 8239.
    """
    text = re.sub(r"<!--.*?-->", "", fragment, flags=re.S)
    text = RAW_PRE.sub(" ", text)
    text = re.sub(r"<[^>]*>", " ", text)
    return re.sub(r"&#?\w+;", " ", text)


def arcade_numbers():
    """Returns a list of complaints, one string each; empty when all is well."""
    bad = []
    recordings = []
    for path in ARCADE_RECORDINGS:
        rec_path = os.path.join(REPO, path)
        if not os.path.exists(rec_path):
            return ["%s does not exist — regenerate the arcade recordings"
                    % path]
        with open(rec_path, encoding="utf-8") as fh:
            recordings.append(fh.read())
    recording = "\n".join(recordings)

    games = ARCADE_BLOCK.findall(recordings[0])
    roster = ARCADE_BLOCK.findall(recording)
    if not games:
        return ["%s contains no `--- <game> ---` block, so the arcade page is "
                "quoting a recording of nothing" % ARCADE_RECORDING]
    if len(roster) == len(games):
        return ["%s contains no additional math environment blocks"
                % ARCADE_RECORDINGS[1]]

    # --- the count -----------------------------------------------------------
    want = {COUNT_WORD.get(len(games), ""), str(len(games))}
    desc = dict((h[0], h[4]) for h in HAND_WRITTEN)[ARCADE_PAGE]
    sources = [(p, open(os.path.join(REPO, p), encoding="utf-8").read())
               for p in ARCADE_COUNTED]
    sources.append(("tools/site.py (the arcade <meta description>)", desc))
    for path, text in sources:
        hits = ARCADE_COUNT.findall(text)
        if not hits:
            bad.append("%s: never says how many environment servers there are, "
                       "so this rule is guarding nothing there (the shape it "
                       "looked for: `<number> game servers` or `<number> "
                       "environment servers`)" % path)
        for hit in hits:
            if hit.lower() not in want:
                bad.append("%s: says `%s ... servers`; %s records %d"
                           % (path, hit, ARCADE_RECORDING, len(games)))

    # --- the roster ----------------------------------------------------------
    with open(os.path.join(REPO, ARCADE_PAGE), encoding="utf-8") as fh:
        page = fh.read()
    plates = [p.lower() for p in ARCADE_PLATE.findall(page)]
    for game in roster:
        if game not in plates:
            bad.append("the arcade recordings contain %s and %s has no plate "
                       "for it" % (game, ARCADE_PAGE))
    for plate in plates:
        if plate not in roster:
            bad.append("%s has a plate for %s and neither arcade recording "
                       "contains it" % (ARCADE_PAGE, plate))

    # --- the figures ---------------------------------------------------------
    for figure in sorted(set(FIGURE.findall(_prose_of(page))), key=float):
        if float(figure) < 10:
            continue
        if not re.search(r"(?<![\d.])%s(?![\d.])" % re.escape(figure), recording):
            bad.append("%s: the prose says %s and neither arcade recording "
                       "prints it — quote a recorded figure or re-record"
                       % (ARCADE_PAGE, figure))
    return bad


def _words(text):
    """Text with its markdown removed and its line breaks closed up, so that a
    quotation can be recognised across the wrap it was written at."""
    return re.sub(r"\s+", " ", text.replace("*", "").replace("`", "")).strip()


def quoted_blurbs():
    """Every description on the contents page is somebody else's sentence.

    A blurb has to appear, word for word, in README.md, in docs/TOUR.md, or in
    the document it describes. That is what keeps docs/index.html a contents
    page rather than an opinion about the documentation: it cannot say anything
    about a file that the repository does not already say, and a document that
    is rewritten out from under a blurb fails the build instead of being
    quietly misdescribed.
    """
    haystacks = {}
    for path in ("README.md", "docs/TOUR.md"):
        with open(os.path.join(REPO, path), encoding="utf-8") as fh:
            haystacks[path] = _words(fh.read())
    bad = []
    for path, blurb in ([TOUR, (TOUR[0], TOUR_LEAD)]
                        + [e for _, items in INDEX for e in items]):
        if path not in haystacks:
            with open(os.path.join(REPO, path), encoding="utf-8") as fh:
                haystacks[path] = _words(fh.read())
        where = ("README.md", "docs/TOUR.md", path)
        if not any(_words(blurb) in haystacks[w] for w in where):
            bad.append((path, blurb))
    return bad


def orphans(outdir, files, linked):
    """A page nothing links to is a page nobody reaches.

    Every .html in the output has to be the target of a link from some other
    page. index.html is the door and is exempt: it is what the domain resolves
    to, and nothing on the site is above it.
    """
    return [rel for rel in files if rel != "index.html" and rel not in linked]


def check(outdir):
    if not os.path.isdir(outdir):
        print("site-check: %s does not exist — run `make site` first"
              % os.path.relpath(outdir, REPO), file=sys.stderr)
        return 1

    files = sorted(
        os.path.join(r, f)[len(outdir) + 1:].replace(os.sep, "/")
        for r, _, fs in os.walk(outdir) for f in fs if f.endswith(".html")
    )
    ids = {}
    for rel in files:
        with open(os.path.join(outdir, rel), encoding="utf-8") as fh:
            ids[rel] = set(ID.findall(fh.read()))

    bad, checked, linked = [], 0, set()
    for rel in files:
        with open(os.path.join(outdir, rel), encoding="utf-8") as fh:
            text = fh.read()
        here = posixpath.dirname(rel)
        for href in HREF.findall(text):
            checked += 1
            # data: is the whole resource inline (the favicon) — nothing to
            # resolve on disk, and never an external request.
            if href.startswith(("http://", "https://", "mailto:", "data:")):
                continue
            if href.startswith("/"):
                bad.append((rel, href, "absolute path — breaks under /miniopenenv/"))
                continue
            path, _, frag = href.partition("#")
            target = rel if not path else posixpath.normpath(posixpath.join(here, path))
            if target != rel and target.endswith(".html"):
                linked.add(target)
            if path and not os.path.exists(os.path.join(outdir, target)):
                bad.append((rel, href, "no such file in the output"))
                continue
            if frag:
                if target not in ids:
                    bad.append((rel, href, "fragment into a non-page"))
                elif frag not in ids[target]:
                    bad.append((rel, href, "no id=\"%s\" on %s" % (frag, target)))

    for rel, href, why in bad:
        print("site-check: %s -> %s: %s" % (rel, href, why), file=sys.stderr)

    unquoted = quoted_transcripts()
    for src, why in unquoted:
        print("site-check: %s: %s" % (src, why), file=sys.stderr)

    loose = orphans(outdir, files, linked)
    for rel in loose:
        print("site-check: %s: no page links to it — an orphan is a 404 with a "
              "file behind it" % rel, file=sys.stderr)

    misquoted = quoted_blurbs()
    for path, blurb in misquoted:
        print("site-check: docs/index.html describes %s in words neither "
              "README.md, docs/TOUR.md nor %s uses: %s"
              % (path, path, blurb), file=sys.stderr)

    unrecorded = arcade_numbers()
    for complaint in unrecorded:
        print("site-check: %s" % complaint, file=sys.stderr)

    if bad or unquoted or loose or misquoted or unrecorded:
        print("site-check: %d dead of %d links, %d unquoted transcript lines, "
              "%d orphans, %d unquoted descriptions, %d unrecorded arcade "
              "numbers, %d pages"
              % (len(bad), checked, len(unquoted), len(loose), len(misquoted),
                 len(unrecorded), len(files)), file=sys.stderr)
        return 1
    print("site-check: %d links across %d pages, none dead and none orphaned; "
          "every transcript line on %s is a line of the file it quotes, every "
          "description on docs/index.html is a sentence from the tree, and "
          "every figure in the arcade page's prose appears in %s"
          % (checked, len(files), " and ".join(h[0] for h in HAND_WRITTEN),
             quote_label(ARCADE_RECORDINGS)))
    return 0


def main(argv):
    ap = argparse.ArgumentParser(description="the miniopenenv site")
    sub = ap.add_subparsers(dest="cmd")
    for name in ("build", "check"):
        p = sub.add_parser(name)
        p.add_argument("--out", default=os.path.join(REPO, "build/site"))
    r = sub.add_parser("render")
    r.add_argument("file")
    args = ap.parse_args(argv)

    try:
        if args.cmd == "build":
            return build(os.path.abspath(args.out))
        if args.cmd == "check":
            return check(os.path.abspath(args.out))
        if args.cmd == "render":
            # `render` is the smoke test: one markdown file to stdout, or one
            # named failure to stderr. A file outside the tree resolves its
            # links against its own directory, so a scratch page can be tried
            # without being committed anywhere.
            full = os.path.abspath(args.file)
            rel = os.path.relpath(full, REPO).replace(os.sep, "/")
            root = REPO
            if rel.startswith(".."):
                root, rel = os.path.dirname(full), os.path.basename(full)
            html, _ = convert(rel, "render.html", page_map(),
                              numbered=False, root=root)
            print(html)
            return 0
    except SiteError as e:
        print("site.py: %s" % e, file=sys.stderr)
        return 1
    ap.print_help()
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
