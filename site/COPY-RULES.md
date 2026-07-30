# COPY-RULES.md — the readability rulebook

Binds every editor in the copywriting pass. Scope: `site/*.html`, `site/BRIEF.md`,
`docs/*.md`, the sub-directory `README.md`s, the root `README.md`, and
`tools/site.py` (descriptions and nav labels only). Nothing in `src/`, the corpus,
or the Makefile. The goal is one sentence long: **every page must be readable by a
stranger who found the repo five minutes ago, without one claim getting weaker.**

## Rule 0 — the gates (run after every file you touch)

1. `make site` and `make check` must both pass after each edited file. Not at the
   end of the day — after each file.
2. `docs/index.html` descriptions are quotations. `tools/site.py` (INDEX, ~line 86;
   TOUR_LEAD; HAND_WRITTEN descs) holds blurbs that must appear **word for word** in
   README.md, docs/TOUR.md, or the described document. If you rewrite a sentence a
   blurb quotes, update the blurb to contiguous words that exist in your new text —
   in the same edit, or the build fails.
3. `site/index.html` prose mirrors README.md sentences, and its `<pre>` lines must
   be real lines of README.md (site-check enforces the `<pre>` part). Rewrite the
   README sentence and the door-page copy of it together.
4. Rewording a heading changes its GitHub-style anchor. If you must reword one,
   grep the tree for the old `#anchor` and update every link.

## Rule 1 — open plain

The first two sentences of every page — and of every major section — say in plain
words **what this is and what it is for**. Aphorisms, verdicts, and terms of art
may stay, but only after that. Check: read only the first two sentences; a
stranger must be able to answer "what am I looking at?"

BEFORE (`docs/NOT-THE-PROTOCOL.md:3`):
> **Refusals are pedagogy.** This project exists to make visible where the OpenEnv
> protocol ends, and the sharpest way to do that is to say what a conforming
> implementation does *not* have to do — with the reference's own bytes beside
> each claim, so that "not protocol" is a measurement rather than an opinion.

AFTER:
> This page lists what a conforming OpenEnv implementation does *not* have to do.
> Each claim sits beside the reference's own captured bytes, so "not protocol" is
> a measurement rather than an opinion. That is the point of the list: the
> sharpest way to show where the protocol ends is to name what lies outside it.
> Refusals are pedagogy.

Same four claims, same aphorism — demoted from opener to conclusion. Paired edit
(Rule 0.2): the INDEX blurb for this file currently quotes the old sentence;
replace it with e.g. "what a conforming OpenEnv implementation does *not* have to
do", copied verbatim from the new opener.

## Rule 2 — sentence length

Target: most sentences under 25 words. Hard ceiling: rewrite any sentence over 35.
Checker (run per file; transcripts are stripped, so they never count):

    python3 -c "import re,sys;t=re.sub(r'\`\`\`.*?\`\`\`|~~~.*?~~~','',open(sys.argv[1]).read(),flags=re.S);[print(len(s.split()),'::',' '.join(s.split())[:90]) for s in re.split(r'(?<=[.!?])\s+',t) if len(s.split())>35]" docs/FILE.md

(Tables and heading runs can false-positive; judge sentences, not table rows.)

BEFORE (51 words, `README.md:18`):
> **This repository is that protocol, alone**: separated from the framework around
> it, reimplemented from captured wire traffic, with the separation *enforced*
> rather than described — `src/wire/` may not contain a single OpenEnv word,
> `src/proto/` may not contain a single system call, and `make check` fails the
> build if either stops being true.

AFTER (five sentences, longest 21 words, every claim intact):
> **This repository is that protocol, alone.** It was reimplemented from captured
> wire traffic, separated from the framework around it — and the separation is
> *enforced*, not described. `src/wire/` may not contain a single OpenEnv word.
> `src/proto/` may not contain a single system call. `make check` fails the build
> if either stops being true.

## Rule 3 — one idea per sentence

At most one dash or colon junction per sentence. Never a nested `— … —`
interpolation; never a colon and a dash stacking three clauses. A genuine
two-item list after a colon is fine; a third idea gets its own sentence.

BEFORE (`docs/MEMORY.md:64`):
> The message budget is the interesting one, and the interesting thing about it is
> that it is **a flat ceiling and not a function of the message** — which is a
> decision, taken against a measurement, and not a corner nobody turned.

AFTER:
> The message budget is the interesting one. It is **a flat ceiling, not a
> function of the message**. That was a decision, taken against a measurement,
> not a corner nobody turned.

## Rule 4 — define jargon at first use

Every term of art is defined in one clause, or linked to its definition, the first
time it appears **on each page**. Never assume the reader arrived through the front
door. House definitions (reuse these words):

- **the reference** — huggingface/OpenEnv, the Python implementation this repository was captured from
- **episode** — one run of the loop: a reset, then steps, until `done`
- **the wire** — the bytes actually exchanged on the socket
- **the corpus** — `tests/fixtures/reference-corpus.json`: 103 exchanges captured from real reference servers
- **oracle** — an independent judge, usually upstream's own code, that grades this implementation
- **the envelope** — the four-key JSON object every observation travels in: `observation`, `reward`, `done`, `metadata`
- **the protocol/library boundary** — what any conforming server must reproduce, versus what is this implementation's own choice; `docs/BOUNDARY.md` tags every symbol
- **REPLAYED / REFUSED / UNREPRODUCIBLE / NOT-YET** — the four replay verdicts; link `docs/CONFORMANCE.md` at first use
- **WART-nn / GAP-nn / CONF-nn** — numbered entries: a reference accident we reproduce; a question the protocol does not answer; a conformance requirement

BEFORE (`site/index.html`, route 16 — "episode" is never defined on the page):
> **the episode** — the only route where one can exist

AFTER (define at first mention, in the prose above the table):
> An *episode* is one run of the loop: a reset, then steps, until `done`.

## Rule 5 — self-describing nav and labels

A label must be parseable by someone who has read nothing else. Proposed masthead
(`site/template.html:40-47`), replacing `tour · the wire · protocol · gaps ·
warts · all docs · README · GitHub`:

    tour · annotated episode · protocol · spec gaps · reference warts · all docs · README · GitHub

`the wire` → **annotated episode** (that is what the page is); `gaps` → **spec
gaps** (gaps *in what* answered); `warts` → **reference warts** (whose warts
answered). When a label changes, change in-prose link text ("the wire") to match.
The CLUSTER rail labels in `tools/site.py` ("what it is", "what it is not", …)
already self-describe: keep them.

## Rule 6 — what is preserved, untouched

Plainer never means weaker. Compression may shorten a claim; it may never soften
one (BRIEF §4: "A rewrite may compress, never intensify" — and never dilute).

- **Transcripts are sacred.** Never edit any line inside a `<pre>` on the
  hand-written pages or inside any fenced block in the docs — console output,
  JSON, tables of captured bytes. If the prose around a block needs work, work
  on the prose. `git diff` on your edit must show no fence or `<pre>` content.
- **Numbers are exact.** Counts, sizes, case ids, status codes, WART/GAP/CONF
  numbers, versions, dates: copy them or leave them.
- **Strong claims stay verbatim-strength.** "byte for byte" never becomes "very
  compatible". "cannot tell it from the reference" never becomes "works with the
  official client". "the judge in every live one is somebody else's code" never
  becomes "tested against third-party tools". Refusals keep their evidence beside
  them.
- **The dry voice stays.** No marketing ("blazing", "battle-tested"), no
  exclamation marks, no "simply"/"just"/"easy". The fix for a showy sentence is a
  plain one, not an excited one.

## The per-page checklist (all seven, before you move on)

1. First two sentences say what the page is. 2. No sentence over 35 words
(run the Rule 2 checker). 3. One junction per sentence, no nested dashes.
4. Every term of art defined or linked at first use. 5. No fence or `<pre>`
content in the diff; no number changed. 6. Any quoted opening sentence you
rewrote has its `tools/site.py` blurb updated. 7. `make site` and `make check`
both green.
