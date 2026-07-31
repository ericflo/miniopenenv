"""Write prime-rl's run config for a manifest of text-profiled OpenEnv servers.

prime-rl is the framework in docs/TRAINING.md that needs no adapter from us.
`verifiers`' `openenv` taskset already fetches `GET /schema`, ships the
observation and that schema to the model on every turn, parses the reply and
sums the per-step rewards onto the trace as `openenv_reward`
(`reference/verifiers/verifiers/v1/tasksets/openenv/taskset.py:86-134`). What is
left over is a run config — and a run config typed by hand is a table of ports
that goes stale in a document. This writes one from the manifest and the wire.

Nothing here is arcade-specific. The manifest is a name-to-base-URL object, and
every other fact in the output is read off that server's own `GET /schema` at
generation time.

TWO ROUTES UPSTREAM OFFERS, AND WHICH ONE THIS TAKES.

`OpenEnvConfig` takes either an OpenEnv environment id it launches through a
provider, or the `base_url` of a server that is already running
(`taskset.py:27-36`). This emits `base_url`. A manifest names servers that are
already up — `make arcade-up` started this one's — and `env` would instead send
upstream's UV or Docker provider looking for a package that does not exist.

An agent's harness defaults to the taskset's own, and the `openenv` taskset
exports no `Harness`, so `default_harness_id` falls back to `bash`
(`verifiers/v1/loaders.py:156-166`). This pins `null` on every block. The seat
has to answer with one JSON object; a `bash` agent would provision a box to do
it. The seat is named `player` because that is the role field `OpenEnvEnvConfig`
declares (`taskset.py:69-70`), and a role plays under its field name.

WHAT A HAND-WRITTEN CONFIG CANNOT PROMISE, AND THIS CAN.

It cannot be wrong about the environment. Every entry is described from its own
schema, and one whose observation declares no `input_text`, or whose action
field is a declared type there is no coercion rule for, gets no block. What was
dropped is named on stderr.

WHAT THIS ROUTE CANNOT PROMISE, AND THE OTHER TWO CAN. `interop/train_trl.py`
and `interop/train_tinker.py` score a completion the episode cannot go on from
as a zero and end the rollout, because a bad completion should cost one rollout
and not the batch. This route runs no code of ours at rollout time, so it cannot
do that, and pretending otherwise in a config comment would be worse than saying
so. On this route `parse_action` raises on a bare reply the action schema has no
single required field for, and an action the environment refuses comes back as
an error frame upstream's client raises on. Both end the run rather than the
episode. It is named here, and in the generated config's header, rather than
patched — the same position `docs/TRAINING.md` takes about that parser.

It ships the `resets` list. `OpenEnvConfig.resets` defaults to `[{}]`
(`taskset.py:37`), which is one task at the environment's own default seed,
forever. A finite `resets` list is what bounds the taskset, so this emits seeds
crossed with difficulties, per environment.

Usage:

    make arcade-up
    python interop/train_prime.py --manifest build/rel/arcade.json \\
        --model Qwen/Qwen3-1.7B --seeds 64 --difficulties 1,2,3 > arcade-rl.toml
    uv run rl @ arcade-rl.toml

Exit status 0 when at least one environment survived, 1 otherwise.
"""
import argparse
import sys

import openenv_text

# The taskset id `verifiers.v1.tasksets.openenv` resolves to. The same package
# exports `OpenEnvEnv`, so the `[env]` block needs no `id` of its own:
# `environment_class` takes the taskset's own when none is named
# (verifiers/v1/loaders.py:172-185).
TASKSET_ID = "openenv"

# prime-rl keeps this name for the cross-environment metric rollup and raises on
# an env that claims it (prime_rl/configs/orchestrator.py:186-189). A manifest
# key is a name a stranger chose, so it is checked rather than assumed.
RESERVED_NAME = "agg"

# The action-schema titles that send `OpenEnvEnv.run` down its MCP branch: it
# discards the schema and asks the server for a tool list instead
# (taskset.py:96-105). Not a refusal — an MCP server is a conformant server —
# but the block below would then describe a schema the run does not read, and a
# reader deserves to be told.
MCP_TITLES = ("Action", "CallToolAction", "ListToolsAction")

# A hard stop, not an episode length. No conformant environment publishes how
# long an episode is, so this cannot be discovered and is not in the manifest.
# It has to exist: an environment may score an unusable reply without ending the
# episode, and then a model that never sends a usable one never reaches `done`.
# Measured on build/rel/bin/wordle — an off-list guess is scored -0.2 and costs
# no attempt, so six of them leave `guesses` at 0 and `done` false.
TURN_CAP = 12

# The separator in a generated comment, and the reason it is not an em dash: the
# whole config is written to stdout in ASCII, and a redirect under a C locale
# must not be the thing that fails a training run.
DASH = " - "


def _toml_str(value):
    """One TOML basic string. The name and the URL come from a file we did not write."""
    out = []
    for ch in value:
        if ch in ('"', "\\"):
            out.append("\\" + ch)
        elif ch == "\n":
            out.append("\\n")
        elif ord(ch) > 0xFFFF:
            out.append("\\U%08X" % ord(ch))
        elif ord(ch) < 0x20 or ord(ch) >= 0x7F:
            out.append("\\u%04X" % ord(ch))
        else:
            out.append(ch)
    return '"' + "".join(out) + '"'


def _refusals(spec):
    """Why this environment gets no block, or an empty list.

    The first two clauses are `openenv_text.playable` read out one at a time, so
    that a reader is told which half failed. They are asked separately here and
    together there; the rule is the map, and this function does not carry a
    second copy of it.
    """
    why = []
    if not spec.text:
        why.append("its observation schema declares no input_text")
    if spec.field_type not in openenv_text.COERCIONS:
        why.append(
            "its action field %s is %s, and there is no rule for coercing a "
            "reply onto that (%s)"
            % (spec.field, spec.field_type, ", ".join(sorted(openenv_text.COERCIONS)))
        )
    if spec.name == RESERVED_NAME:
        why.append("prime-rl reserves the env name %s" % RESERVED_NAME)
    return why


def _block(spec, seeds, difficulties):
    """One `[[orchestrator.train.env]]`, resets and all.

    One row per seed, the difficulties across it. `resets` is a finite list of
    keyword sets and it is what bounds the run, so a reader has to be able to
    count it; a thousand one-entry rows is a list nobody counts.
    """
    rows = [
        "  "
        + " ".join(
            "{ seed = %d, difficulty = %d }," % (seed, difficulty)
            for difficulty in difficulties
        )
        for seed in range(seeds)
    ]
    lines = [
        "# %s%s%s.%s, a %s. %d tasks: %d seeds by %d difficult%s."
        % (
            spec.name,
            DASH,
            spec.title,
            spec.field,
            spec.field_type,
            seeds * len(difficulties),
            seeds,
            len(difficulties),
            "y" if len(difficulties) == 1 else "ies",
        ),
        "[[orchestrator.train.env]]",
        "name = %s" % _toml_str(spec.name),
        "env.taskset.id = %s" % _toml_str(TASKSET_ID),
        "env.taskset.base_url = %s" % _toml_str(spec.base_url),
        "env.taskset.resets = [",
    ]
    lines.extend(rows)
    lines.extend(
        [
            "]",
            'env.player.harness.id = "null"',
            'env.player.runtime.type = "subprocess"',
            "env.player.max_turns = %d" % TURN_CAP,
        ]
    )
    return "\n".join(lines)


def blocks(manifest, seeds, difficulties):
    """One `[[orchestrator.train.env]]` per surviving manifest entry.

    Every entry is described over the wire, in manifest order. A refusal is
    printed to stderr and named; a server that does not answer at all is fatal,
    because a manifest exists only when every server in it answered once.
    """
    out = []
    for name, base_url in manifest.items():
        try:
            spec = openenv_text.describe(name, base_url)
        except OSError as exc:
            raise SystemExit(
                "train_prime: %s at %s did not answer GET /schema (%s)\n"
                "train_prime: a manifest is written only once every server in it has\n"
                "train_prime: answered, so this one has gone away since."
                % (name, base_url, exc)
            )
        why = _refusals(spec)
        if why:
            print("train_prime: dropped %s: %s" % (name, "; ".join(why)),
                  file=sys.stderr)
            continue
        if spec.title in MCP_TITLES:
            print(
                "train_prime: %s publishes the action title %s, so the taskset will "
                "ask it for a tool list and ignore this schema" % (name, spec.title),
                file=sys.stderr,
            )
        out.append(_block(spec, seeds, difficulties))
    return "\n\n".join(out)


def config(manifest, model, seeds, difficulties, max_steps, group_size, batch_size):
    """The whole run config: the shared blocks, then one env block per server.

    The shape follows `reference/prime-rl/configs/basic/wordle/rl.toml`, which is
    prime-rl's own two-GPU example, extended to every environment the manifest
    describes.
    """
    envs = blocks(manifest, seeds, difficulties)
    if not envs:
        raise SystemExit(
            "train_prime: every entry in the manifest was dropped, each one named "
            "above, so there is no run to write"
        )
    header = [
        "# Written by interop/train_prime.py. Regenerate it rather than edit it:",
        "# every line below that names an environment was read off that server's",
        "# own GET /schema, not typed from a table.",
        "#",
        "# WHAT THE MODEL SEES, and why no prompt is written here. The openenv",
        "# taskset sends the observation and the action schema as JSON on every",
        "# turn (verifiers/v1/tasksets/openenv/taskset.py:108-118). The observation",
        "# carries input_text, which is the whole decision as text, and the schema",
        "# names the one field an action needs.",
        "#",
        "# ANSWER WITH A JSON OBJECT. parse_action json.loads() the reply and keeps",
        "# the raw string only on a decode error (taskset.py:51-66). It then wraps a",
        "# reply that is not an object only when the action schema names exactly one",
        "# required field, and raises otherwise. So a bare answer is refused outright",
        "# on a schema whose field carries a default, and where it is accepted it",
        "# keeps whatever JSON type it parsed as: a bare 1 arrives as an integer, and",
        "# a string field answers that with a 422. One JSON object naming the field,",
        "# with the value typed the way the schema types the field, works on every",
        "# environment below.",
        "#",
        "# A REPLY THIS ROUTE CANNOT PLACE ENDS THE RUN, NOT THE EPISODE. The two",
        "# adapters this repository ships as code -- interop/train_trl.py and",
        "# interop/train_tinker.py -- score such a completion zero and end that one",
        "# rollout, so a bad completion costs a rollout and not a batch. prime-rl",
        "# needs no adapter from us and therefore runs none of our code here, so",
        "# nothing of ours is in the loop to do it. parse_action raises on a bare",
        "# reply where the schema names no single required field, and an action an",
        "# environment refuses comes back as an error frame the client raises on.",
        "# This is upstream's parser and upstream's client, so it is named here",
        "# rather than patched.",
        "#",
        "# TURN CAP. env.player.max_turns is a hard stop, not an episode length: no",
        "# conformant environment publishes how long an episode is. It has to be",
        "# there, because an environment may score an unusable reply without ending",
        "# the episode. It is a number to edit.",
        "#",
        "# CONCURRENCY. An OpenEnv server caps concurrent WebSocket sessions, and",
        "# one rollout holds one for a whole episode. This implementation's servers",
        "# default to eight (--max-sessions), so keep the orchestrator's in-flight",
        "# rollouts per environment under the cap or start the servers with more.",
        "#",
        "# YOURS, NOT THE MANIFEST'S: the GPU counts and seq_len below. No",
        "# environment publishes them and no manifest can supply them.",
        "",
        "max_steps = %d" % max_steps,
        "seq_len = 4096",
        "",
        "[model]",
        "name = %s" % _toml_str(model),
        "",
        "[deployment]",
        "num_train_gpus = 1",
        "num_infer_gpus = 1",
        "",
        "[orchestrator]",
        "batch_size = %d" % batch_size,
        "group_size = %d" % group_size,
        "",
        "[orchestrator.algo]",
        'type = "grpo"',
        "",
        "# A reply is one JSON object, so this is a ceiling and not a target.",
        "[orchestrator.train.sampling]",
        "max_completion_tokens = 256",
        "",
        "",
    ]
    tail = [
        "",
        "# Both default, and both are load-bearing empty: RLConfig requires a",
        "# trainer, and leaving the inference table out means no inference server",
        "# is started at all (prime_rl/configs/rl.py:219-224).",
        "[trainer]",
        "",
        "[inference]",
        "",
    ]
    return "\n".join(header) + envs + "\n" + "\n".join(tail)


def _difficulties(text):
    """`1,2,3` as a list of ints. What a difficulty means is the environment's business."""
    out = []
    for part in text.split(","):
        part = part.strip()
        if not part:
            continue
        try:
            out.append(int(part))
        except ValueError:
            raise SystemExit("train_prime: --difficulties takes whole numbers: %r" % part)
    if not out:
        raise SystemExit("train_prime: --difficulties needs at least one number")
    return out


def main():
    ap = argparse.ArgumentParser(
        description="write a prime-rl run config from an OpenEnv manifest"
    )
    ap.add_argument("--manifest", default=openenv_text.DEFAULT_MANIFEST,
                    help="the name-to-base-URL object make arcade-up writes")
    ap.add_argument("--model", default="Qwen/Qwen3-1.7B",
                    help="the model being trained")
    ap.add_argument("--seeds", type=int, default=64,
                    help="seeds per environment, 0..N-1")
    ap.add_argument("--difficulties", default="1,2,3",
                    help="comma-separated, crossed with the seeds")
    ap.add_argument("--max-steps", type=int, default=500,
                    help="training steps, the run's bound")
    ap.add_argument("--group-size", type=int, default=8,
                    help="rollouts per task, the GRPO group")
    ap.add_argument("--batch-size", type=int, default=128,
                    help="rollouts per training step")
    args = ap.parse_args()

    if args.seeds < 1:
        raise SystemExit("train_prime: --seeds needs at least one seed")
    try:
        manifest = openenv_text.load_manifest(args.manifest)
    except OSError as exc:
        raise SystemExit(
            "train_prime: cannot read the manifest %s (%s)\n"
            "train_prime: make arcade-up writes it, and make arcade-down takes it away"
            % (args.manifest, exc)
        )
    text = config(
        manifest,
        args.model,
        args.seeds,
        _difficulties(args.difficulties),
        args.max_steps,
        args.group_size,
        args.batch_size,
    )
    sys.stdout.write(text)
    print(
        "train_prime: %d of %d entries in %s"
        % (text.count("[[orchestrator.train.env]]"), len(manifest), args.manifest),
        file=sys.stderr,
    )


if __name__ == "__main__":
    main()
