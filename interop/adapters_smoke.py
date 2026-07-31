"""The shipped training adapters, driven with no GPU and no model weights.

WHAT THIS IS. Four legs of assertions about `interop/openenv_text.py`,
`interop/train_trl.py`, `interop/train_prime.py` and `interop/train_tinker.py`.
A scripted answerer stands in for the model everywhere: it types six real Wordle
words, a bare `1`, or a sentence with a column number in it, and it never sees a
token. `tools/adapters.sh` decides which legs this machine can run and says in
writing what it skipped. `make adapters` is the target.

TWO THINGS THE LEGS BELOW ARE PARTICULARLY FOR. An integer-action game played
end to end, because an action field the schema calls `integer` is still a
decision written in text and the adapters have to be able to answer one. And a
completion the episode cannot go on from, which must score zero and must not
raise — a training batch has thousands of rollouts in it, and one shrug should
cost one of them.

WHAT IT IS NOT. An oracle. Every leg but A tests code we wrote against
environments we wrote, which is a smoke test and not an independent judge. So
these legs deliberately do not wear `tools/interop.sh`'s `oracle N:` label, and
the live oracle count that eleven documents restate does not move. Leg A is the
one that drives production code we did not write.

THE LEGS, AND WHAT EACH ONE NEEDS.

    S   the source shape             nothing. It runs on every machine
    0   the core against the arcade  the binaries and a manifest
    A   TRL's session half           the interop venv, for `openenv`
    D   Tinker's builder pickles     `chz` and `tinker_cookbook`

WHY THE SPLIT IS BY DEPENDENCY, AND WHY THE LEGS ARE UNEQUAL. What is testable
differs per framework, and pretending otherwise is how a suite comes to claim
more than it checked. TRL's session half runs with no trainer, so leg A drives
it end to end through upstream's own harness. prime-rl needs no adapter from us
at all — its `verifiers` taskset reads `GET /schema` itself — so what we ship
for it writes a config, and leg S is the whole of what a CPU can say about a
file that writes text. Tinker's loop needs a tokenizer and a service, so leg D
asserts the one property a CPU can check, and the one the cookbook itself ships
a test for: that the dataset builder survives being pickled to a rollout worker.

Usage: adapters_smoke.py {s,0,a,d} [--manifest PATH]

Exit status 0 when the leg's assertions all hold, 1 otherwise. Each leg prints
one line per assertion and ends with `ADAPTERS <leg> OK`, which is the sentinel
`tools/adapters.sh` greps for. An exit status alone cannot tell a leg that
passed from a leg that died before it asserted anything.
"""
import argparse
import ast
import os
import pickle
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
if HERE not in sys.path:
    sys.path.insert(0, HERE)

import openenv_text  # noqa: E402  — the sibling core, once sys.path names it

# The five files this target is about. `adapters_smoke.py` audits itself, which
# is not vanity: leg S is a syntax gate, and a smoke test that cannot parse is
# the failure most likely to be reported as a pass.
SHIPPED = [
    "openenv_text.py",
    "train_trl.py",
    "train_prime.py",
    "train_tinker.py",
    "adapters_smoke.py",
]

# The three `interop/train_trl.py` may not import at column 0. Leg A imports
# `ManifestSessionFactory` on a machine that has `openenv` and no `trl`, so a
# module-level import of any of these turns the only leg that drives upstream's
# real adapter code into a skip — silently, and on most machines.
LAZY_IN_TRL = ("trl", "datasets", "transformers")

# The two files whose whole dependency list is the standard library, which is
# what `docs/PROVENANCE.md`'s audit says of them. A sibling under `interop/` is
# not a third-party import, so it is allowed here by name.
STDLIB_ONLY = ("openenv_text.py", "train_prime.py")
OURS = ("openenv_text",)

# Six words on `arcade/words.h`'s list, so the scripted answerer is a player and
# not a fuzzer. An off-list guess is scored -0.2 and costs no attempt, so a list
# that drifted off the dictionary would quietly turn leg 0's live-signal
# assertion into a test of the penalty path. Every guess is asserted `valid`.
WORDLE_WORDS = ["crane", "slate", "audio", "point", "mulch", "brisk"]

# How many manifest entries these adapters can play: an observation that
# publishes `input_text`, AND an action field of a declared type
# `openenv_text.COERCIONS` has a rule for. All fourteen arcade servers publish
# the text, five answer with a string and the ten games with a small integer, so
# all fourteen survive. It is pinned rather than reported because it is the gate
# that makes the text profile stick — a server that stopped publishing its text
# would otherwise be dropped in silence.
PLAYABLE = 14

# The integer-action environment the legs below play end to end, and the one
# they forfeit on. connect4 is the real case: the observation renders a board
# and names the columns with room, and the reply is one digit. It is named
# rather than searched for, because the script below is written to its geometry
# — seven columns — and a leg that guessed at another game's action range would
# be testing the refusal path while claiming to test the game.
INTEGER_ENV = "connect4"
INTEGER_SEED = 5

# A player, not a fuzzer: a sentence a model would write, with the column in
# it. `action_of` takes the first run of digits, which is what makes it an
# action. The columns cycle, so the answerer never fills its own column and
# asks for a drop the game refuses — a refused move is a forfeit, it has its
# own assertions below, and it must not be what "played to the end" rests on.
INTEGER_REPLY = "I will drop my disc into column %d."
INTEGER_COLUMNS = 7

# Long enough for connect4 to finish from any seed. The board holds 42 discs
# and the environment answers inside each step, so an episode this poor a
# player survives is a short one: measured, the two seeds used below take 9
# steps and 4. A script that ran out before `done` would prove a truncation,
# not a game.
INTEGER_TURNS = 24

# The two completions an episode cannot go on from. The first has no digits in
# it at all, so `action_of` refuses to invent one and nothing reaches the socket.
# The second is a number the JSON type accepts and the game does not, so the
# server runs, refuses it, and answers an EXECUTION_ERROR frame. Both must score
# zero, end the episode, and raise nothing at a trainer.
UNPARSEABLE_REPLY = "hmm, let me think about this one for a while"
OUT_OF_RANGE_REPLY = "column 99"

# `logic` draws its answer bit as a fair coin, so a constant `1` scores about
# half. The window is wide because 64 seeds is a small sample and this is a
# liveness check: a channel that pays nothing, or pays everything, is broken.
LOGIC_SEEDS = 64
LOGIC_LOW = 0.3
LOGIC_HIGH = 0.7

# Enough replies to reach the end of any episode the arcade runs, and more than
# enough to prove a shorter one stopped on its own.
LONG_EPISODE = 8


class Failed(Exception):
    """One assertion that did not hold. The leg stops at the first."""


def check(condition, message):
    """Assert, and print what was asserted whether or not anyone is reading.

    A passing line is the record of what this target covered. The alternative —
    print only on failure — leaves `make adapters` saying `ok` with no way to
    tell a leg that checked five things from one that checked none.
    """
    if not condition:
        raise Failed(message)
    print("  ok   %s" % message)


def note(message):
    """A measurement the leg reports and does not judge."""
    print("  ..   %s" % message)


# ---------------------------------------------------------------------------
# Leg S — the source shape. Always runs, needs nothing.
# ---------------------------------------------------------------------------


def _roots(tree):
    """Every module name a file imports, with the column its statement began at."""
    out = []
    for node in ast.walk(tree):
        if isinstance(node, ast.Import):
            for alias in node.names:
                out.append((alias.name.split(".")[0], node.col_offset))
        elif isinstance(node, ast.ImportFrom) and node.level == 0 and node.module:
            out.append((node.module.split(".")[0], node.col_offset))
    return out


def leg_s():
    trees = {}
    broken = []
    for name in SHIPPED:
        path = os.path.join(HERE, name)
        if not os.path.exists(path):
            broken.append("%s is missing" % name)
            continue
        with open(path) as fh:
            source = fh.read()
        try:
            trees[name] = ast.parse(source, filename=path)
        except SyntaxError as exc:
            broken.append("%s does not parse: %s" % (name, exc))
    # The gate is this line and not the loop, so a failure names every file that
    # is wrong rather than the first one.
    check(not broken,
          "all %d shipped adapters parse: %s%s"
          % (len(SHIPPED), " ".join(SHIPPED),
             "" if not broken else " — %s" % "; ".join(broken)))

    eager = sorted({root for root, col in _roots(trees["train_trl.py"])
                    if col == 0 and root in LAZY_IN_TRL})
    check(not eager,
          "train_trl.py imports %s inside main() and not at column 0%s"
          % (", ".join(LAZY_IN_TRL),
             "" if not eager else " — but %s is at column 0" % ", ".join(eager)))

    for name in STDLIB_ONLY:
        outside = sorted({root for root, _col in _roots(trees[name])
                          if root not in sys.stdlib_module_names and root not in OURS})
        check(not outside,
              "%s imports nothing from outside the standard library and interop/%s"
              % (name,
                 "" if not outside else " — but it imports %s" % ", ".join(outside)))
    return "%d files parse, TRL's three imports are lazy, %d are stdlib-only" % (
        len(SHIPPED), len(STDLIB_ONLY))


# ---------------------------------------------------------------------------
# Leg 0 — the core against the real binaries.
# ---------------------------------------------------------------------------


def _play(spec, seed, replies, difficulty=2):
    """One scripted episode. Returns the rewards, the observations and the totals."""
    session = openenv_text.Session(spec, seed, difficulty)
    rewards = []
    observations = []
    try:
        observations.append(session.reset())
        for reply in replies:
            observation, reward, done = session.step(reply)
            rewards.append(reward)
            observations.append(observation)
            if done:
                break
        return rewards, observations, session.total, session.steps
    finally:
        session.close()


def _first_observation(spec, seed=1, difficulty=2, episode_id=None):
    session = openenv_text.Session(spec, seed, difficulty, episode_id)
    try:
        return session.reset()
    finally:
        session.close()


def _forfeited(spec, seed, reply):
    """One reset and one reply the episode cannot go on from.

    NOTHING IS CAUGHT HERE, AND THAT IS THE ASSERTION. If the reply raises
    instead of scoring, the exception comes out of this function and the caller
    turns it into a named failure. A test that swallowed it could not tell a
    forfeit from a crash.
    """
    session = openenv_text.Session(spec, seed)
    try:
        session.reset()
        _observation, reward, done = session.step(reply)
        return session, reward, done
    finally:
        session.close()


def _integer_spec(specs):
    """`INTEGER_ENV`'s spec if this manifest kept it with an integer field.

    `None` otherwise, and the caller says so rather than substituting another
    game: the script is written to this one's board, and a manifest that is not
    the arcade is not a manifest this leg can play blind.
    """
    spec = specs.get(INTEGER_ENV)
    return spec if spec is not None and spec.field_type == "integer" else None


def _integer_script(turns=INTEGER_TURNS):
    """The scripted answerer for the integer game: one sentence per turn."""
    return [INTEGER_REPLY % (turn % INTEGER_COLUMNS) for turn in range(turns)]


def leg_0(manifest_path):
    manifest = openenv_text.load_manifest(manifest_path)
    check(bool(manifest), "%s names %d server%s"
          % (manifest_path, len(manifest), "" if len(manifest) == 1 else "s"))

    # 1. Discovery. One non-metadata action property each, with a declared type.
    specs = openenv_text.describe_all(manifest, text_only=False)
    check(len(specs) == len(manifest),
          "every entry yields exactly one non-%s action property with a declared "
          "type (%d of %d)" % (openenv_text.META_KEY, len(specs), len(manifest)))
    note(" ".join("%s:%s/%s" % (s.name, s.field, s.field_type)
                  for s in specs.values()))

    # 2. Task text. What survives the filter, and that it really arrives.
    kept = openenv_text.describe_all(manifest, text_only=True)
    check(len(kept) == PLAYABLE,
          "%d entries publish %s with an action field of a type there is a rule "
          "for (%s): %s" % (PLAYABLE, openenv_text.TEXT_KEY,
                            ", ".join(sorted(openenv_text.COERCIONS)),
                            " ".join(kept)))
    declared = [s for s in specs.values() if s.text]
    missing = []
    for spec in declared:
        try:
            openenv_text.prompt_of(_first_observation(spec))
        except LookupError:
            missing.append(spec.name)
    check(not missing,
          "every entry whose schema declares %s returns a non-empty one on its "
          "first observation (%d of %d)%s"
          % (openenv_text.TEXT_KEY, len(declared) - len(missing), len(declared),
             "" if not missing else " — %s does not" % " ".join(missing)))

    # 3. Reset tolerance. Guarantee (d), turned into a measurement. `reset_of`
    #    sends both keys to every server, which is the whole of boilerplate
    #    item 4, and it is only safe because a server ignores what it does not
    #    declare. Two presets at one seed measure both halves at once: an
    #    environment difficulty means nothing to answers them identically, and
    #    an environment it means something to answers with another task.
    ignores, reads, refused = [], [], []
    for spec in specs.values():
        try:
            low = _first_observation(spec, 7, 1, "smoke-0")
            high = _first_observation(spec, 7, 3, "smoke-0")
        except (RuntimeError, OSError) as exc:
            refused.append("%s (%s)" % (spec.name, exc))
            continue
        (ignores if low == high else reads).append(spec.name)
    check(not refused,
          "every entry accepts {seed, difficulty, episode_id} on reset (%d of %d)%s"
          % (len(specs) - len(refused), len(specs),
             "" if not refused else " — %s did not" % "; ".join(refused)))
    check(bool(ignores) and bool(reads),
          "difficulty is read where it means something and ignored where it does "
          "not: %d answer two presets alike, %d answer with another task"
          % (len(ignores), len(reads)))
    note("difficulty ignored: %s" % " ".join(ignores))
    note("difficulty read:    %s" % " ".join(reads))

    # 4. The return. The sum a caller can see equals the one `Session` kept.
    #    It is also where a bare `1` being an illegal move would show up: a
    #    forfeited step scores zero without advancing `Session.steps`, so the
    #    two counts below stop agreeing. A bare `1` is a legal action on all
    #    fourteen — a column, a turn, a direction, an arm, a guess.
    drift = []
    for name, spec in kept.items():
        rewards, _obs, total, steps = _play(spec, 5, ["1"] * LONG_EPISODE)
        if abs(sum(rewards) - total) > 1e-9 or steps != len(rewards):
            drift.append(name)
    check(not drift,
          "Session.total is the sum of the rewards the server reported, on all "
          "%d (%s)%s" % (len(kept), " ".join(kept),
                         "" if not drift else " — %s drifted" % " ".join(drift)))
    if "dyna" in kept:
        _r, _o, _t, steps = _play(kept["dyna"], 1, ["0"] * LONG_EPISODE)
        check(steps == 3,
              "dyna grades exactly three queries and ends (%d steps)" % steps)
    if "wordle" in kept:
        _r, _o, _t, steps = _play(kept["wordle"], 1, WORDLE_WORDS + ["extra"])
        check(steps <= 6, "wordle ends inside six guesses (%d steps)" % steps)

    # 5. Live signal. A run in which every reward is zero cannot tell a working
    #    reward channel from a dead one.
    if "wordle" in kept:
        _r, observations, total, _s = _play(kept["wordle"], 0, WORDLE_WORDS)
        offlist = [word for word, obs in zip(WORDLE_WORDS, observations[1:])
                   if not obs.get("valid")]
        check(not offlist,
              "the scripted answerer's six words are all on wordle's list%s"
              % ("" if not offlist else " — %s is not" % " ".join(offlist)))
        check(total > 0.0,
              "wordle answered with six real list words returns %.2f, above zero"
              % total)
    mean = None
    if "logic" in kept:
        paid = 0.0
        for seed in range(LOGIC_SEEDS):
            rewards, _o, _t, _s = _play(kept["logic"], seed, ["1"])
            paid += sum(rewards)
        mean = paid / LOGIC_SEEDS
        check(LOGIC_LOW <= mean <= LOGIC_HIGH,
              "logic answered 1 over %d seeds has mean %.3f, inside [%.1f, %.1f]"
              % (LOGIC_SEEDS, mean, LOGIC_LOW, LOGIC_HIGH))

    # 6. An integer-action game, played end to end by a scripted answerer that
    #    writes sentences. A board goes out as text and a column comes back in
    #    text; that the field it lands on is declared `integer` is the
    #    environment's business and not the model's.
    integer = _integer_spec(kept)
    if integer is None:
        note("%s names no playable %s, so the integer path is unexercised here"
             % (manifest_path, INTEGER_ENV))
    else:
        check(integer.field_type == "integer",
              "%s survives the filter with an %s action field, %s"
              % (integer.name, integer.field_type, integer.field))
        opening = openenv_text.prompt_of(_first_observation(integer, INTEGER_SEED))
        check(len(opening.splitlines()) > 1,
              "its first %s is %d lines: the situation, and how to answer"
              % (openenv_text.TEXT_KEY, len(opening.splitlines())))
        check(openenv_text.action_of(integer, INTEGER_REPLY % 3) == {integer.field: 3},
              "a sentence answering %r becomes {%r: 3} — the first run of digits, "
              "on the field the schema named" % (INTEGER_REPLY % 3, integer.field))
        rewards, _obs, total, steps = _play(integer, INTEGER_SEED, _integer_script())
        check(steps > 1 and steps == len(rewards),
              "%s played to the end with those sentences: %d steps, and none of "
              "them forfeited — a forfeit scores without advancing the server"
              % (integer.name, steps))
        check(abs(sum(rewards) - total) < 1e-9 and total != 0.0,
              "and it paid %.2f, which is the sum of what the server reported "
              "and is not zero" % total)
        note("%s rewards: %s" % (integer.name,
                                 " ".join("%.2f" % r for r in rewards)))

        # 7. The two completions an episode cannot go on from. Neither raises,
        #    both score zero, and neither moves the return the server paid. An
        #    exception here would end a whole rollout in a trainer, which is
        #    what this repository criticises upstream's parser for.
        for reply, kind, expect in (
                (UNPARSEABLE_REPLY, "no digits in it at all", openenv_text.Unparsed),
                (OUT_OF_RANGE_REPLY, "a number the game refuses", openenv_text.Refused)):
            try:
                session, reward, done = _forfeited(integer, INTEGER_SEED, reply)
            except Exception as exc:                        # noqa: BLE001
                raise Failed(
                    "%s answered %r (%s) by raising %s, which would end a whole "
                    "rollout: %s"
                    % (integer.name, reply, kind, type(exc).__name__, exc))
            check(reward == 0.0 and done,
                  "%r (%s) scores 0.0 and ends the episode, and does not raise"
                  % (reply, kind))
            check(isinstance(session.forfeit, expect),
                  "and it is recorded as %s, not hidden: %s"
                  % (expect.__name__, session.forfeit))
            check(session.steps == 0 and session.total == 0.0,
                  "and the environment did not advance: %d steps, %.1f paid"
                  % (session.steps, session.total))
        try:
            openenv_text.action_of(integer, UNPARSEABLE_REPLY)
            raised = False
        except openenv_text.Unparsed:
            raised = True
        check(raised,
              "action_of itself still raises on that reply — the score is the "
              "session's answer, not a number action_of invented")

    return ("%d of %d entries playable, wordle pays, logic's coin reads %s, %s"
            % (len(kept), len(manifest),
               "%.3f" % mean if mean is not None else "n/a",
               "no integer entry" if integer is None
               else "%s plays and forfeits at zero" % integer.name))


# ---------------------------------------------------------------------------
# Leg A — TRL's session half, with no TRL and no model.
# ---------------------------------------------------------------------------


def leg_a(manifest_path):
    """Upstream's own harness drives our session, and a script plays the model.

    This is the one leg that executes code we did not write, on the path
    `docs/TRAINING.md` recommends: `MCPHarnessAdapter.run_white_box` walking
    `StepEnvSessionAdapter` — both OpenEnv's — over a real WebSocket to a real
    server. Nothing else in this repository tests that path.

    THE MODEL IS A LIST OF WORDS. `run_white_box` asks for a `ModelStepResult`
    per turn and cares only that it carries tool calls, so a canned reply is a
    complete stand-in here. What is under test is the seam, not the speller.

    AND ONE OF THOSE WORDS IS A SHRUG. `run_white_box` calls `call_tool` with no
    `except` of its own (`harness/__init__.py:541`), so a completion the episode
    cannot go on from would leave upstream's loop as an exception and take a
    trainer's rollout with it. `train_trl._ForfeitingSession` is what stops
    that, and this is the only place it is exercised against the real thing.
    """
    from openenv.core.harness import (
        HarnessRunLimits,
        MCPHarnessAdapter,
        ModelStepResult,
    )
    from openenv.core.llm_client import LLMResponse, ToolCall

    import train_trl

    factory = train_trl.ManifestSessionFactory(manifest_path, difficulty=2)
    check(bool(factory.names),
          "ManifestSessionFactory imported with no trl installed, and kept %s"
          % " ".join(factory.names))

    def rollout(seed, replies, episode_id):
        """One episode: upstream's harness, our session, a canned model.

        Nothing here catches anything. A reply the session cannot place has to
        come back as a scored tool result, and if it comes back as an exception
        instead this leg dies at that line.
        """
        turns = {"n": 0}

        def scripted(messages, tools, sampling):
            """One sampling step, canned. It ignores the conversation on purpose."""
            del messages, sampling
            reply = replies[min(turns["n"], len(replies) - 1)]
            turns["n"] += 1
            return ModelStepResult(response=LLMResponse(
                content="",
                tool_calls=[ToolCall(id="call-%d" % turns["n"], name=tools[0].name,
                                     args={"value": reply})]))

        session = factory.create(task=None, seed=seed, episode_id=episode_id)
        try:
            result = MCPHarnessAdapter().run_white_box(
                model_step=scripted,
                session=session,
                limits=HarnessRunLimits(max_turns=len(replies)),
            )
            return result, session.verify(result.messages)
        finally:
            session.close()

    seed = 0
    name = openenv_text.pick(factory.names, seed)
    spec = factory.specs[name]
    replies = WORDLE_WORDS if name == "wordle" else ["1"] * 6
    note("seed %d plays %s at %s" % (seed, name, spec.base_url))

    result, verified = rollout(seed, replies, "smoke-a")

    check(len(result.tool_trace) > 0,
          "upstream's harness executed %d tool calls against %s"
          % (len(result.tool_trace), name))
    users = [m for m in result.messages if m.get("role") == "user"]
    expected = openenv_text.prompt_of(_first_observation(spec, seed))
    check(bool(users) and users[0].get("content") == expected,
          "the first user turn is the environment's own %s, pasted whole and "
          "with nothing added" % openenv_text.TEXT_KEY)

    rewards, _obs, total, _steps = _play(spec, seed, replies)
    check(abs(float(verified.env_reward) - total) < 1e-9,
          "verify().env_reward is the episode return: %.4f through upstream's "
          "harness, %.4f through the core" % (verified.env_reward, total))
    check(abs(sum(rewards) - total) < 1e-9,
          "and that number is the sum of what the server paid, not its last step")

    # An integer-action game, end to end on the same path, and then the two
    # completions it cannot go on from. A board goes out as text, a sentence
    # with a column in it comes back, and upstream's harness never learns that
    # the field it lands on is a number.
    integer = _integer_spec(factory.specs)
    if integer is None:
        note("this manifest names no playable %s, so the integer path and the "
             "forfeit are unexercised here" % INTEGER_ENV)
        forfeits = "no integer entry"
    else:
        # The seed picks the server by manifest position, so this is the first
        # seed that lands on the integer game rather than a number chosen for
        # what it pays.
        pick_seed = factory.names.index(integer.name)
        note("seed %d plays %s, the integer-action game" % (pick_seed, integer.name))
        played, scored = rollout(pick_seed, _integer_script(), "smoke-a-integer")
        core, _obs, core_total, _steps = _play(
            integer, pick_seed, _integer_script())
        last = played.tool_trace[-1].result
        check(len(played.tool_trace) > 1 and last.done and last.error is None,
              "%s played to the end through upstream's harness on sentences: %d "
              "tool calls, the last one done and none of them forfeited"
              % (integer.name, len(played.tool_trace)))
        check(abs(float(scored.env_reward) - core_total) < 1e-9,
              "verify().env_reward is that episode's return: %.4f through "
              "upstream's harness, %.4f through the core"
              % (scored.env_reward, core_total))
        check(core_total != 0.0 and abs(sum(core) - core_total) < 1e-9,
              "and it is %.2f rather than zero, so the reward channel on the "
              "integer path is live and not merely plumbed" % core_total)
        for reply, kind in ((UNPARSEABLE_REPLY, "no digits in it at all"),
                            (OUT_OF_RANGE_REPLY, "a number the game refuses")):
            try:
                bad, scored = rollout(pick_seed, [reply], "smoke-a-forfeit")
            except Exception as exc:                        # noqa: BLE001
                raise Failed(
                    "upstream's harness answered %r (%s) on %s by raising %s, "
                    "which is a dead rollout in a trainer: %s"
                    % (reply, kind, integer.name, type(exc).__name__, exc))
            trace = bad.tool_trace
            check(len(trace) == 1 and trace[0].result.done,
                  "%r (%s) comes back through upstream's harness as one finished "
                  "tool result, not an exception" % (reply, kind))
            check(trace[0].result.metadata.get("reward") == 0.0,
                  "and it carries reward 0.0 in the metadata `_tool_result_reward` "
                  "reads, which is not the same claim as no reward at all")
            check(float(scored.env_reward) == 0.0 and scored.done,
                  "and verify() scores the whole rollout %.1f and calls it done"
                  % scored.env_reward)
        forfeits = "%s plays for %.2f and forfeits at zero" % (
            integer.name, core_total)

    return "%s: %d turns, env_reward %.4f; %s" % (
        name, len(result.tool_trace), total, forfeits)


# ---------------------------------------------------------------------------
# Leg D — the Tinker builder pickles.
# ---------------------------------------------------------------------------

# Any renderer name will do here: nothing in this leg renders anything. The
# builder holds the NAME and constructs the renderer in `make_envs`, on the far
# side of the pickle boundary, which is the property being tested.
RENDERER = "role_colon"
MODEL = "Qwen/Qwen3-1.7B"


def leg_d(manifest_path):
    """The one assertion a CPU can make about `interop/train_tinker.py`.

    `tinker_cookbook/rl/types.py:322-328` states picklability as a requirement
    and not a preference, because a builder is serialized out to rollout
    workers. The cookbook ships `verifiers_pickle_test.py` as precedent for
    testing exactly this, and no more, of an adapter it cannot run.
    """
    import train_tinker

    builder = train_tinker.ManifestDatasetBuilder(
        model_name=MODEL, renderer_name=RENDERER, manifest=manifest_path)
    back = pickle.loads(pickle.dumps(builder))
    check(back.manifest == builder.manifest,
          "ManifestDatasetBuilder survives a pickle round trip")

    kept = openenv_text.describe_all(openenv_text.load_manifest(manifest_path))
    spec = kept[next(iter(kept))]
    group = train_tinker.ManifestGroupBuilder(
        spec=spec, seed=0, difficulty=2, group_size=2,
        renderer_name=RENDERER, model_name=MODEL, max_turns=6)
    restored = pickle.loads(pickle.dumps(group))
    check(restored.spec.base_url == spec.base_url,
          "ManifestGroupBuilder carries its Spec across the same boundary")
    return "both builders pickle; %s crossed with its base URL intact" % spec.name


# ---------------------------------------------------------------------------


LEGS = {
    "s": "the source shape",
    "0": "the shipped core against the arcade",
    "a": "upstream drives our session, with no TRL and no model",
    "d": "the Tinker builder pickles",
}
RUN = {"s": lambda _m: leg_s(), "0": leg_0, "a": leg_a, "d": leg_d}


def main():
    parser = argparse.ArgumentParser(
        description="the shipped training adapters, with no GPU and no model")
    parser.add_argument("leg", choices=sorted(LEGS),
                        help="which leg to run: %s" % ", ".join(sorted(LEGS)))
    parser.add_argument("--manifest",
                        default=os.path.join(ROOT, openenv_text.DEFAULT_MANIFEST),
                        help="the manifest make arcade-up writes")
    args = parser.parse_args()

    print("leg %s: %s" % (args.leg, LEGS[args.leg]))
    try:
        summary = RUN[args.leg](args.manifest)
    except Failed as exc:
        print("  FAIL %s" % exc)
        return 1
    print("summary: %s" % summary)
    print("ADAPTERS %s OK" % args.leg)
    return 0


if __name__ == "__main__":
    sys.exit(main())
