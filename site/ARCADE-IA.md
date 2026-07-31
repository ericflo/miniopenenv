# ARCADE-IA.md — the arcade page overhaul and the training doc, specified

Working spec. Not in the nav, not rendered. It binds the builders of two
deliverables: the restructured `site/arcade.html` and the new `docs/TRAINING.md`.
`site/BRIEF.md` (amended alongside this file) is the design authority; where
this spec and the brief disagree, fix the brief first. `site/COPY-RULES.md`
binds every sentence written under this spec.

The owner's charge, compressed: the page is too hard to navigate, the synth-lab
plates must stand on their own — no commission quote, no owner framing, no
dataset links — and the page must convey the underlying concepts and survive
growth. Nothing in this spec invents a transcript: every `<pre>` stays a
verbatim slice of `arcade/recordings.txt` or `arcade/math-recordings.txt`, and
`make site` remains the judge.

---

## 1. The page, restructured

### 1.1 Order of sections

| # | kicker | h2 (anchor) | content |
|---|---|---|---|
| 1 | — | h1 `The arcade` (`#the-arcade`) | standfirst (unchanged), byline, the two intro paragraphs, the quotation-discipline paragraph ("Nothing below is a diagram…") |
| 2 | `INDEX` | The plates, one click each (`#index`) | the map — §1.3 |
| 3 | `RUN ONE` | Three commands (`#run-one`) | unchanged figure; absorbs the "What follows is one plate per server…" how-to-read paragraph; the ports table is deleted — §1.4 |
| 4 | `THE GAMES · PLATES 1-10` | Ten games, one trainer (`#games`) | one intro paragraph — §1.5 — then plates 1–10 unchanged in recording order |
| 5 | `THE SYNTH LAB · PLATES 11-14` | Four tasks that are not games (`#synth-lab`) | rewritten intro — §2.2 — then plates 11–14, captions reframed per §2.4 |
| 6 | `THE MATH ROOM · PLATES 15-22` | Eight kinds of mathematical work (`#math-room`) | a shared contract, then eight compact verifier plates from `arcade/math-recordings.txt` — §1.9 |
| 7 | `GRADED BY SOMEBODY ELSE` | Judges that are not ours (`#graded`) | validate figure, exploit-battery figure (reframed §2.5), price-tag figure; the parity figure is deleted — §2.6 |
| 8 | `THE BOUNDARY` | Which side of the line this is (`#the-boundary`) | moved here from the top, compressed to two paragraphs plus the CHARTER blockquote — §1.6 |
| 9 | `BRING A REAL LEARNER` | What these are for (`#bring-a-real-learner`) | names all three clients and links `docs/TRAINING.md` — §3.5 |

Existing plate anchors (`#bandit` … `#filtro`) and section anchors keep their
ids. The math wing adds `#measure` through `#reason`; nothing outside the page
links to `#wave-2`, which is deleted (§1.5).
`arcade/CHARTER.md` §5 describes the plate anatomy, not the section order, so
this reordering does not contradict it; if a builder finds a sentence there
that the new order falsifies, the charter gets the one-line correction.

Why the boundary moves: the screenshots at 390px show three full screens of
`envs/`-vs-`arcade/` doctrine between the standfirst and the first transcript.
That essay answers a maintainer's question, not a visitor's; the byline
("built on the protocol · not part of the teaching core") already carries its
conclusion at the top. Content is kept whole minus the "move it aside"
experiment's inventory, which compresses to its verdict.

### 1.2 Plates stay open — no `details/summary`

Decision: all twenty-two plates render open, and the index does the navigating.
Collapsing a transcript turns a quotation into a claim — the page's whole
argument is that the evidence is *on* the page — and a closed `details` breaks
in-page find and anchor targeting inconsistently across browsers, which
zero-JS leaves us no way to repair.

### 1.3 The map (`#index`)

The map is the page's contents block, in the idiom the generated pages already
own (`.contents`, mono 0.8125rem, `--ink-2`, hairline below) — extended, not
invented. Markup shape:

```html
<div class="kicker"><span class="k">INDEX</span><i></i></div>
<h2 id="index">The plates, one click each</h2>
<nav class="contents map" aria-label="every plate">
  <span class="lbl">The games · plates 1-10</span>
  <ul>
    <li><a href="#bandit">bandit</a> — the smallest complete learning loop</li>
    …
  </ul>
  <span class="lbl">The synth lab · plates 11-14</span>
  <ul>
    <li><a href="#dyna">dyna</a> — state tracking: replay the ops, or no answer exists</li>
    …
  </ul>
  <span class="lbl">The math room · plates 15-22</span>
  <ul>
    <li><a href="#measure">measure</a> — quantities keep their units</li>
    …
  </ul>
  <p class="also">and: <a href="#run-one">three commands</a> ·
     <a href="#graded">judges that are not ours</a> ·
     <a href="#the-boundary">the boundary</a> ·
     <a href="#bring-a-real-learner">what these are for</a> ·
     <a href="docs/TRAINING.html">training walkthroughs</a></p>
</nav>
```

One column, twenty-two rows plus three group labels plus the `also` line. New
CSS in `site.css`, ~6 rule lines inside the existing contents block (comments free):
`.map ul` (list-style none, zero padding, 1.125rem bottom margin), `.map li`
(`padding-left: 1.25rem; text-indent: -1.25rem` — a hanging indent so a row
that wraps at 390px keeps its name on the margin), `.map .also` (margin 0).
Plate links stay `--tx`; the em-dash hooks inherit the block's `--ink-2`.

The twenty-two hooks, exactly (write them into the map verbatim):

| plate | row text after the link |
|---|---|
| bandit | — the smallest complete learning loop |
| cartpole | — a table of boxes learns to balance a pole |
| snake | — features read out of a text grid |
| g2048 | — the state that could not see a direction |
| wordle | — a string action, and a curve worth a tenth |
| blackjack | — a curve that climbs and stops below zero |
| maze | — the world is carved from the seed |
| pong | — the metric is the game itself |
| connect4 | — the opponent lives inside the env |
| kuhn | — regret matching, winning downward |
| dyna | — state tracking: replay the ops, or no answer exists |
| inducto | — rule induction: when examples tie, only a bet answers |
| logic | — circuit evaluation: one queried gate, one bit |
| filtro | — source separation: walk one graph, ignore the other |
| measure | — quantities keep their units |
| algebra | — solve for the whole set |
| change | — read how a function varies |
| space | — coordinates replace the sketch |
| discrete | — advance one exact state at a time |
| chance | — begin with the sample space |
| evidence | — aggregate before comparing |
| reason | — prove the claim or build a counterexample |

No digit of ten or more appears in a hook, so the map adds nothing for the
figure rule to catch. The plate ranges reuse numbers the recordings already
print, so the prose-figure gate continues to cover the map and kickers.

### 1.4 What the ports table's data becomes

The `server / port / action / what its plate shows` table is deleted. Its
columns survive where they are already true: the port in each plate's own
`$ build/rel/bin/<name> --host 127.0.0.1 --port NNNN &` line, the action shape
in each plate's contract table, the one-liner in the map. The full table a
builder wants stays one click away in `arcade/README.md`; the paragraph above
the old table ("Fourteen servers, fourteen ports…") is deleted with it. The
standfirst keeps the page's one guarded count phrase, "Fourteen small
environment servers", untouched — `tools/site.py` reads it there and in the
`HAND_WRITTEN` description, which must continue to quote the standfirst.

### 1.5 The games group (`#games`)

One kicker, `THE GAMES · PLATES 1-10`, one intro paragraph, then plates 1–10
exactly as they are. The `WAVE 2` interstitial ("Five more, and not five more
of the same") is deleted as a section — waves are build history, and build
history is the kind of provenance this overhaul retires. Its teaching folds
into the group intro, compressed to one paragraph in this shape: ten games,
one trainer binary, every feature over the wire; among them an opponent living
inside the environment, a world carved from the reset seed, a reward that can
only be sampled, a metric that is the game itself, and one chart that wins by
falling. No sentence of it may carry a figure the recording does not print.

### 1.6 The boundary, compressed

Keep: the two-directories paragraph, the CHARTER blockquote, the "useful half
of the marking" paragraph. Compress: the "move `arcade/` aside" paragraph to
two sentences — the experiment has been run, what fails is citation and count,
what does not move is every corpus case, oracle verdict and conformance figure
— keeping the `make interop` eighth-oracle sentence, which §3 leans on.

### 1.7 Per-plate header pattern (all twenty-two)

```
<div class="kicker"><span class="k">PLATE N · NAME</span><i></i>
     <a class="up" href="#index">index</a></div>
<h2 id="<name>">the hook headline</h2>
<p>first sentence names the game or the skill in plain words …</p>
```

- The kicker label keeps the exact `PLATE N · NAME` shape — `tools/site.py`'s
  roster check (`ARCADE_PLATE`) parses it; the four synth-lab kickers append
  the skill after a second `·` (`PLATE 11 · DYNA · STATE TRACKING`), which the
  regex still matches and which puts the skill in the landmark a scroller sees.
- `a.up` is the return path: mono 0.75rem uppercase `--ink-2`, underline in
  `--rule`, sitting after the dashed rule at the row's right edge (~2 rule
  lines of CSS on `.kicker .up`). Every plate can be left the way it was
  entered, from anywhere on the page. Group and section kickers get the same
  link; the `INDEX` kicker itself does not.
- h2 ids are unchanged; first paragraphs already open plain (COPY-RULES
  Rule 1) — touch only the four synth-lab openers per §2.3.

At 390px the map rows wrap on the hanging indent and transcript plates scroll
or wrap where marked. Kicker labels stay short enough to leave room for the
five-character return link. Screenshot both widths, light and dark, before
shipping — §5.

### 1.8 Scale beyond twenty-two plates

Adding a server is: record it in the recording for its wing, add one plate, and
add one map row. The roster rule already refuses a recorded environment
without a plate and a plate without either recording. The map grows one line
per plate and each group absorbs new members without new structure.

### 1.9 The math room

The math room is the third group, not a detached advertisement. It opens with
the shared one-step contract, then gives `measure`, `algebra`, `change`,
`space`, `discrete`, `chance`, `evidence`, and `reason` one plate each. Every
plate names the mathematical object, explains how difficulty changes the
reasoning structure, and quotes a compact `mathlab` run.

The compact run is the right evidence for these plates. The complete prompt
grammar and a worked task already live in `arcade/MATH.md`; repeating them
eight times would bury the comparison. The verifier rows show the two facts a
training reader needs: an independent parser solved every sampled prompt, and
the wrong controls earned nothing. Oversized input, deterministic resets, and
frozen terminal state are part of the same recorded run.

---

## 2. The synth lab, standing alone

### 2.1 What is removed, exactly

From the current `#synth-lab` intro (site/arcade.html lines 1005–1048) and the
four plate captions:

- the commission sentence ("I don't like the idea that it's a dataset …") and
  every mention of a commission;
- every "this repository's owner" framing;
- the four `huggingface.co/datasets/ericflo/*-50M` links and the
  `github.com/ericflo/synthlm` link;
- the dataset-turned-distribution origin story: "environment versions of four
  synthetic-pretraining datasets", "fifty million rows apiece", "what is
  rebuilt here is the grammar, not the files", "no seed reproduces a dataset
  row", "these four are not faithful copies … re-cut rather than reproduced",
  and every caption sentence whose subject is the published datasets ("the
  -50M training rows …", "the published rows draw …", "the datasets'
  inventory is twenty-six rules …", "in the -50M rows each stream prints in
  walk order …").

Transcripts are untouched. The battery recording prints columns for a
population it calls `real rows`; the page may keep quoting those blocks and
may name that population in the recording's own words (§2.5). What goes is
ownership, commission, links, and "what we fixed relative to the datasets" as
a frame.

### 2.2 The new section intro (three paragraphs, this content)

1. **What they are.** The four plates that follow are not games. Each server
   mints a problem as text, computes its own answer in the same call, and pays
   `reward` 1 for an exact match and 0 for anything else. Four tasks, four
   skills: dyna is state tracking, inducto is rule induction, logic is circuit
   evaluation, filtro is source separation.
2. **Reset is a generator.** Every reset mints a fresh task from its seed; the
   runs below open with the measurement — a thousand seeds, a thousand
   distinct tasks, no repeats, at tens of thousands of tasks a second over the
   wire — and the same seed twice is byte-identical. Difficulty is a knob on
   reset (1, 2 or 3), and each plate's sweep table prints what its knob moves.
3. **What they resist, and what they are for.** A prompt, an answer and a
   reward the environment can defend is the verifiable-reward shape a
   GRPO-style trainer consumes (GRPO: sample several answers per prompt, score
   each, push toward the ones the reward preferred — TRL's `GRPOTrainer` link
   may stay). Each generator was measured against a battery of cheap readers —
   answer by position, by output length, by one token, by the previous answer —
   and cut until those shortcuts price at chance; each caption below names what
   its task resists, and [the battery](#graded) prints the ledger. To train
   something real against them, start at `docs/TRAINING.md` (§3).

Keep, after these: the current "Three of the four runs print `learns nothing`"
paragraph, with its one origin clause rewritten — "because these tasks were
built to pretrain a language model" becomes "because these are text-in,
text-out tasks for a language model, not value-table games".

The h2 becomes **Four tasks that are not games** (the current headline's
second half, "a dataset, turned back into its distribution", is the origin
story and goes). "Four … tasks" never matches the guarded count-noun pattern,
which rides "servers" only.

### 2.3 The four plates' first paragraphs

Each keeps its concrete description and gains the skill in its first sentence.
New h2 headlines:

- Plate 11 dyna — **State tracking: the answer exists only after the replay**
- Plate 12 inducto — **Rule induction: the filter is programmed; only the bet
  is learned** (skill prefixed, rest unchanged)
- Plate 13 logic — **Circuit evaluation: two implementations of one
  specification, agreeing** (skill prefixed, rest unchanged)
- Plate 14 filtro — **Source separation: half the context is there to be
  ignored** (skill prefixed, rest unchanged)

### 2.4 The four captions, reframed

The rule for all four: the lesson and every figure about *this* population
stay; sentences whose subject is the published datasets go; the resistance
claims are restated absolutely, in a "what this task resists, priced" frame.
Every figure below is already printed by `arcade/recordings.txt` (they are on
the page today); a builder who moves a figure must let `make site` re-check it.

- **Plate 11 (dyna).** Keep: the `demo` lines reading, the three-questions
  episode anatomy, `4500` vs `514`. Replace the "Two deltas" tail with:
  copying the previous answer scores 0.0% here — no two of the three queries
  name the same place in the final arrangement — and the inverted guesser that
  crosses previous answers off is priced beside it (`uniform-minus-previous`,
  +0.9 points at difficulty 1); a reader that sums the rotations and ignores
  `SWAP` and `REVERSE` outright is inside half a point of chance at every
  level (16.4%, 9.8%, 6.3% against 17.0%, 10.2%, 6.2%); short runs of
  permutations do not mix, which is why the presets draw 20-30, 25-40 and
  40-60 operations.
- **Plate 12 (inducto).** Keep: the ties curve reading, the three tie oracles,
  the Bayes-ceiling sentence, bucket-size caution. Replace the delta tail
  with: naming the rule by output length alone is what this task resists — the
  inventory declares fifty-two rules, placed so every output length in every
  pool has at least two producers (the tightest class holds exactly two), so
  length alone identifies the rule on 0.0% of tasks; what the closure does not
  buy is said in the same breath (5.7 bits; length plus end letters names
  79.9% of difficulty-3 tasks; letters without order, 10.2%) — the shortcut is
  closed, the evidence a solver should use is not. Keep the one-shot/tie-source
  sentences and the "pre-registered and then declined in writing" sentence,
  attributing the decision to `arcade/CHARTER.md`, not to a specification of
  the datasets.
- **Plate 13 (logic).** Keep: the two-implementations-agree lesson,
  `1500/1500`, the coin at 717. Replace the deltas with: answering from the
  queried operator's bias is what this task resists — the answer bit is a fair
  coin flipped before the circuit exists, inputs drawn last from the
  assignments that produce it, so the one-token reader of the queried gate's
  operator is paid 51.4%, 49.9% and 48.7%, every other reader in the battery
  inside two points of even, and a gate no input can move (which no coin can
  be forced on) occurs on 0.0% of tasks; padding is bounded — the cone is
  drawn first and padded outward, the printed circuit is at least 70% cone at
  every difficulty, and difficulty buys depth and XOR density (cone 5.027 to
  13.991 gates while the print goes 6.549 to 18.973).
- **Plate 14 (filtro).** Keep: read-the-edge-list-first instruction, the
  two-baselines explanation (16.8% against 18.4%, honest floor 8.9%,
  `uniform-minus-start`), the sweep-not-curve close, "suppression is a
  difficulty for attention, not for a parser". Replace the delta sentences
  with: reading by position is what this task resists — stream A's edges print
  in an order that has nothing to do with the walk, so `hops=k` never
  collapses into "read k edges further down the list", the A-list chains
  end-to-start on 9.4% of tasks at the hardest preset (what a shuffled list
  does by arithmetic), and `hops` is drawn uniform on 1..n-1 so no fixed
  offset and no floor beats a uniform draw over the nodes the walk can reach.

### 2.5 The battery, reframed (`#graded`)

The exploit-battery figure stays whole — it is the heuristic-resistance
evidence. The prose around it changes subject: from "our tasks vs the datasets
we fixed" to "these tasks resist cheap readers, and here is the control that
shows the resistance is real". The battery's own header names its two
populations (`2000 of ours per family per difficulty` and `100 real rows per
family`); the page describes the second in the recording's own words — a
frozen sample of rows in the same grammar, held as the control population —
with no link, no owner, and no account of where the rows came from. The
caption keeps its cross-population reads (they are the measurement) under one
governing frame sentence: a fixed file rewards position, padding and
repetition; a generator that shuffles emission, draws the answer before the
circuit, and re-mints per seed does not — the pairs across are that sentence,
measured. Keep the `oracle` line's licence sentence and the charter's red-run
bars sentence.

The lead-in paragraph to `#graded` drops "the datasets it replicates" and
introduces three judges, not four: `openenv validate`, the battery, the
price-tag twin.

### 2.6 The parity figure is deleted

The `synthlab_parity.py` figure ("The difficulty column, and the difficulty
knob") is removed from the page. Its caption is unreframeable — every sentence
is a rows-vs-env comparison, which is the origin story in table form — and its
two survivable lessons already live elsewhere: seeded determinism in every
plate's `demo` lines, the difficulty knob in every plate's sweep table and
contract row. The recording keeps the block; site-check only requires that
page lines exist in the recording, not the converse. Delete the "skip, in
writing" sentence that referred to it and the battery together only if the
battery's own skip line does not need it; the battery transcript is the judge.

---

## 3. docs/TRAINING.md — a small model on the arcade, three ways

### 3.1 Identity

- Path `docs/TRAINING.md`; h1: **Training a small model on the arcade, three
  ways** (docs h1s are sentences, not filenames).
- Opening two sentences, exactly this content (the first carries the index
  blurb): "This page shows how to train a small language model on the
  arcade's environments jointly, with rewards the environments themselves
  compute. The same recipe is walked through three times — in TRL, in
  prime-rl, and against the Tinker API via SkyRL."
- `tools/site.py` INDEX gains one row in the "Shipping it, and breaking it"
  group: `("docs/TRAINING.md", "how to train a small language model on the
  arcade's environments jointly, with rewards the environments themselves
  compute")` — contiguous words of the opening sentence, per the quotation
  rule.
- README "Going deeper" gains one row after the arcade row: `| training a
  small model against them | docs/TRAINING.md — three walkthroughs: TRL,
  prime-rl, Tinker |`.
- Linked from arcade.html twice: §2.2 paragraph 3 and one closing sentence in
  `#bring-a-real-learner` ("Three walkthroughs for training a small language
  model on these servers jointly — TRL, prime-rl, and the Tinker API — are in
  docs/TRAINING.md."). Source links written `.md`, rewritten to `.html` by the
  generator. Not in the masthead.

### 3.2 The honesty frame — stated once, then trusted

Section 2 of the doc, under an h2 named "Verified here, and illustrative
here", says it once:

- **Verified**: everything on the environment side. The servers, the recorded
  episodes, the reward channel and the throughput figures are
  `arcade/recordings.txt`, quoted; and the wire has already trained a learner
  from the outside — `make interop`'s eighth oracle runs epsilon-greedy inside
  upstream's own `EnvClient` (`interop/train_bandit.py`) against
  `arcade/bandit.c` and asserts improvement.
- **Illustrative**: every training config and code block below. Each is
  written from the named files of the frameworks' own sources, cloned under
  `reference/` at pinned revisions (trl `c285dc1`, prime-rl `f50ec5c`,
  verifiers `8233c84`, SkyRL `b5fdfd0`, tinker-cookbook `4973dc0`), and none
  was executed in this repository: no GPU run happened here, and no training
  curve exists to show. The walkthroughs then speak in the indicative without
  per-line hedging; nothing after this section may imply a run that did not
  happen, and no training-performance figure may appear anywhere in the doc.

### 3.3 Shared sections (before the walkthroughs)

- **The task set.** Joint multi-task RL with verifiable rewards. The worked
  subset: the synth-lab four plus wordle — five servers whose actions are
  strings a language model can emit (`{"answer": …}`, `{"guess": …}`) and
  whose rewards the servers compute (integer 1/0 exact match; wordle's shaped
  tenths). The ten games remain available to classical learners
  (`arcade/train.c`); bandit is the smoke test for any new harness, because
  oracle 8 already trains it.
  (Superseded by wave 4: all fourteen servers publish `input_text` and all
  fourteen are playable by the shipped adapters, integer actions included —
  a digit is a string a model can emit. The worked subset in
  `docs/TRAINING.md` is still these five, which is a choice about how much
  one page should carry and no longer a statement about what can be trained.) Sampling over N servers at once is the "jointly"
  in the title: one policy, tasks interleaved per batch.
- **The environment side, once.** `make arcade`; start the five servers on
  their pinned ports (8805, 8821–8824) exactly as the plates do; eight
  sessions per server by default, so eight rollout workers share one process;
  seeded resets (`{"seed": N, "difficulty": 1|2|3}`); dyna's episode is three
  steps and needs the WebSocket. One `console` block, its lines quoted from
  `arcade/recordings.txt` (the `make arcade` banner and the server starts) —
  never retyped. This section ends the verified half.

### 3.4 The three walkthroughs — one shape, real names

Each walkthrough is: honest prerequisites (one paragraph — hardware, installs,
what must already be true), the framework-specific env adapter, the config,
and a plain "what to expect" close. Class and function names come from the
pinned clones, cited by file path; fences are `python`, `toml` or `sh` (BRIEF
§3.4 as amended renders both plain).

1. **TRL.** The adapter is upstream's own client surface:
   `openenv.core.env_client.EnvClient`, subclassed per task exactly as
   `interop/train_bandit.py` already does against bandit. Stable path:
   `trl.GRPOTrainer` + `GRPOConfig` with `environment_factory` — a dict of
   factories plus a dataset `env` column routes each sample to its task, which
   is the joint-training mechanism (`examples/scripts/openenv/multi_env.py`);
   the environment owns the reward via `get_reward()` (the trainer docstring:
   "when present, the environment owns the reward"), so `reward_funcs` stays
   empty and the number that trains is the env's. Model the config on
   `examples/scripts/openenv/wordle.py` (`use_vllm=True`, `vllm_mode=
   "colocate"`, `num_generations`, small `Qwen3`-class model). Then name the
   deeper cut: `trl/experimental/async_grpo/openenv_harness.py` —
   `HarnessRolloutWorker`, driving an OpenEnv `ResourceSessionFactory` through
   `openenv.core.harness.HarnessAdapter`, injected via
   `AsyncGRPOTrainer(rollout_worker=…)` — TRL's real OpenEnv harness, for when
   rollouts must leave the trainer process. Prerequisites: one CUDA GPU
   upward, `trl` with vLLM extras, the five servers reachable.
2. **prime-rl.** Environments are verifiers environments: per task a
   `vf.SingleTurnEnv` (multi-turn for dyna and wordle: `vf.MultiTurnEnv`)
   whose dataset rows are minted by resetting the arcade server over the wire
   and whose rubric returns the env's reward; joint training is either
   `vf.EnvGroup` (`verifiers/envs/env_group.py`) or several
   `[[orchestrator.train.env]]` blocks in the run config — prime-rl's config
   is an rl.toml with `[model]`, `[orchestrator]` (`batch_size`,
   `group_size`), `[trainer]`, `[inference]`, modeled on
   `examples/basic/wordle/rl.toml`; the entrypoint is `uv run rl @ <config>`
   (`prime_rl.entrypoints.rl:main`), which launches trainer, orchestrator and
   inference together. Prerequisites: the prime-rl uv workspace, a trainer GPU
   and an inference GPU, the env package importable.
3. **Tinker, via SkyRL.** The loop is written against the Tinker training API
   — `import tinker`, a `ServiceClient`, LoRA on a small base model — in
   tinker-cookbook's shapes: `tinker_cookbook.rl.types.Env` (async
   `initial_observation`/`step`, the step forwarding the sampled string to the
   arcade server and returning the env's reward), `EnvGroupBuilder` and
   `RLDatasetBuilder` for the joint mix, and either the minimal loop of
   `recipes/rl_loop.py` or the full `tinker_cookbook/rl/train.py`. The service
   behind the API is either Thinking Machines' hosted Tinker or SkyRL's
   self-hosted Tinker-compatible server (`skyrl/tinker/`,
   `examples/tinker/ppo/run_tinker_server.sh`) — same client code, one
   `base_url`. Prerequisites: a Tinker API key or a SkyRL deployment; the
   sampling client is remote, so the env servers must be reachable from where
   the loop runs.

### 3.5 The close, and the doc's voice

Final section, "What to expect", in the indicative: the environments answer
faster than any learner will ask (cite the recorded steps/s span, quoting the
recording's own figures); exact-match integer rewards leave no partial credit
to drift on; a small model's first visible change is format compliance, then
the easy presets; and the page repeats its one hedge in one line — the
environment side of every walkthrough is verified, the training side is
written from sources, and nothing here claims a run that did not happen.
COPY-RULES throughout: plain first two sentences per section, sentences under
25 words where they can be, GRPO / rollout / LoRA defined at first use, no
figure that is neither quoted from the recording nor a name in a pinned
source.

---

## 4. BRIEF.md amendments (made alongside this spec)

1. §2 arcade.html row and body paragraph: twenty-two plates, the index, three
   groups, plates open, boundary at the tail, synth-lab presented by skill,
   and the math room presented by mathematical object and recorded verifier.
2. §2 docs list: fifteen rendered docs, TRAINING added; a line stating
   TRAINING.md's verified/illustrative rule.
3. §3.3: the kicker row may end in one mono `--ink-2` link on hand-written
   pages (the `index` return).
4. §3.4: `python` and `toml` join the fence languages (`tools/site.py`
   must accept them; they are tokenized like `c`).

## 5. The gates, per phase

After the page edit and after the doc: `make site` (transcript + figure +
roster + count + blurb checks), `make check`, `make test`; screenshots of
arcade.html and the rendered TRAINING.html at 1280 and 390, light and dark,
looked at. Known baseline failure not owned by this work: `make check`
currently fails one pre-existing rule — docs/PROVENANCE.md's Python-file
census (21 stated, 22 tracked) — which predates this spec and must be fixed by
whoever owns that ledger before any phase can call itself green.
