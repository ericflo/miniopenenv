"""Train a language model against text-profiled OpenEnv environments, with TRL.

WHAT THIS IS. One session factory and one `main()`. Start the servers, point
this at the manifest, train:

    make arcade-up
    trl vllm-serve --model Qwen/Qwen3-1.7B --port 8000
    python interop/train_trl.py --manifest build/rel/arcade.json \\
        --model Qwen/Qwen3-1.7B --vllm-url http://localhost:8000

WHAT IT REPLACES. `docs/TRAINING.md` used to make a reader hand-write a table of
ports and action fields, a Wordle prompt, an action builder, a prompt builder
and an episode-return class. None of that is protocol, and none of it is here.
The manifest carries a name and a base URL. `GET /schema` carries the action
field, its declared type and its description — the description this repository
emits at `src/proto/schema.c:516`. The observation carries the prompt, in
`input_text`. Everything else is derived.

NO BRANCH HERE NAMES AN ENVIRONMENT, AND NO CONSTANT HERE HOLDS A PORT. Any
conformant OpenEnv server whose observation publishes `input_text`, and whose
action field is a declared type `openenv_text.COERCIONS` has a rule for, can be
trained here. That is every one of the fourteen arcade servers: the four task
servers and wordle answer with a string, and the ten games answer with a small
integer the coercion takes out of the reply. The environments named in the
comments below are worked examples, not cases the code tests for; the arcade is
what this was measured against, not what it is for. `interop/openenv_text.py`
holds the discovery, the prompt and the action coercion, and this file is the
TRL half alone.

A COMPLETION THE EPISODE CANNOT GO ON FROM SCORES ZERO AND ENDS THE ROLLOUT. It
never leaves this file as an exception. `_ForfeitingSession` below is the whole
of it, and `openenv_text.Forfeit` is why.

THE FIRST OF TWO UPSTREAM ROUTES: the harness, not `environment_factory`.
`trl.GRPOTrainer(environment_factory=...)` runs rollouts inside the trainer
process and is the shorter path. This file takes the other one —
`HarnessRolloutWorker` driving an OpenEnv `ResourceSessionFactory`, injected
through `AsyncGRPOTrainer(rollout_worker=...)` — for three reasons. It is the
route `docs/TRAINING.md` leads with. It gives every rollout an isolated session,
which is what a server's `--max-sessions` cap is counting. And its session half
runs with no GPU and no model, so `make adapters` can drive this file against
real servers — the only claim about it a machine without a GPU can check.

THE SECOND: white-box, not loop-owning. `MCPHarnessAdapter` makes TRL sample
every turn itself and execute the tool call against the server. The alternative,
`harness_adapter=None`, reads a proxy trace back from an agent that ran its own
loop. There is no agent here. The environment is the loop, so the white-box path
is the only one that describes what happens.

Usage: train_trl.py --model NAME [--manifest PATH] [--vllm-url URL] [--envs A,B]
Exit status 0 when the run finishes, non-zero when it does not.
"""
import argparse
import json
import sys
from typing import Any

from openenv import GenericEnvClient
from openenv.core.env_server.mcp_types import Tool
from openenv.core.harness import (
    MCPHarnessAdapter,
    ResourceSessionFactory,
    StepEnvSessionAdapter,
    ToolResult,
    VerifyResult,
)

import openenv_text

# THE TOOL IS CALLED `act`, NOT THE FIELD IT FILLS. Two reasons, and the first
# is a crash. `RESERVED_TOOL_NAMES` is `{"reset", "step", "state", "close"}` in
# `openenv/core/harness/__init__.py`, and `StepEnvSessionAdapter` raises on a
# tool that collides with one, so an environment whose action field were named
# `step` would break a field-named tool. The second is that the model should not
# have to be told a field name the adapter already knows: it puts its answer in
# `value`, and `action_of` moves it onto whatever `GET /schema` said the field
# was. The description is the schema's own, so the how-to-answer prose is the
# environment's too.
TOOL_NAME = "act"
TOOL_ARG = "value"

# The rows are empty and load-bearing. `Trainer` derives its step count from the
# dataset unless `max_steps` is set, and the rollout loop re-opens the iterator
# when it runs out, so this number decides nothing about the run. The prompt
# column is never read: the session builds the prompt from the environment's own
# observation.
DATASET_ROWS = 4096

# Nothing is written here — `save_strategy="no"` — but the config wants a path.
OUTPUT_DIR = "runs/openenv-text"


class _Episode:
    """One rollout's builders, and the running total of what the server paid.

    A new one per session, built inside `create`. It is never pickled: only the
    FACTORY crosses to the child process, and it crosses before any of these
    exist.
    """

    def __init__(self, spec: "openenv_text.Spec") -> None:
        self.spec = spec
        self.total = 0.0
        self.steps = 0
        self.forfeited = ""               # why the rollout ended, if it forfeited

    def action(self, name: str, arguments: dict) -> dict:
        """The tool call, as the environment's own action object."""
        reply = arguments.get(TOOL_ARG, "")
        # The tool schema says string and a model may still send a number.
        # `logic`'s whole answer alphabet is 0 and 1, so a bare `1` here is an
        # answer to be scored, not a malformed call to be raised on.
        if not isinstance(reply, str):
            reply = json.dumps(reply)
        return openenv_text.action_of(self.spec, reply)

    def forfeit(self, exc: Exception) -> ToolResult:
        """A completion the episode cannot go on from: zero, and the end of it.

        Reached two ways, and neither is the trainer's problem to catch.
        `openenv_text.action_of` raises `Unparsed` on a reply with nothing in it
        this can put on the action field, before anything reaches the socket.
        And the server refuses an action it ran and would not take — a full
        connect4 column, a snake turn outside 0..2 — which upstream's client
        raises on.

        THE REWARD IS ZERO AND IT IS NOT NOTHING. `metadata["reward"]` is where
        `_tool_result_reward` looks, and a missing key there is not the same
        claim as a zero. Nothing is substituted for the model's own reply: the
        field's declared default would be a legal move that could score by luck,
        and a reward the reply did not earn is worse than no rollout at all.

        `done` ends the harness loop on this turn, so the text below is the last
        thing in the transcript and is never a prompt anything is sampled from.
        """
        self.forfeited = str(exc)
        return ToolResult(
            data=str(exc),
            done=True,
            metadata={"reward": 0.0},
            error=str(exc),
        )

    def prompt(self, result: Any, task: Any) -> list:
        """The first user turn: the environment's own text, and nothing added.

        `prompt_of` raises `LookupError` on an observation with no `input_text`.
        That cannot happen to a session this factory built — `describe_all`
        filtered on the schema before the session existed — so if it ever does,
        it is a bug and it should be loud.
        """
        return [{"role": "user", "content": openenv_text.prompt_of(result.observation)}]

    def result(self, name: str, arguments: dict, result: Any, state: Any) -> ToolResult:
        """What the model reads next, and what the trainer counts.

        The model reads `data`, which `MCPHarnessAdapter` puts in the tool
        message verbatim because it is a string. It is the next `input_text`:
        the situation, the legal moves and how to answer, which after `done` is
        the outcome instead. The reward is NOT in it. It rides in `metadata`,
        which is where `_tool_result_reward` looks, and a score in the prompt
        would teach the model to read a number that is not there at evaluation.
        """
        self.total += float(result.reward or 0.0)
        self.steps += 1
        return ToolResult(
            data=openenv_text.prompt_of(result.observation),
            done=bool(result.done),
            metadata={"reward": result.reward},
        )

    def verify(self, transcript: list, final_state: Any, last_result: Any,
               state: Any) -> VerifyResult:
        """The episode's return: the sum of the rewards the SERVER computed.

        The default `verify` forwards the LAST step's reward. Wordle pays per
        guess and dyna grades three queries, so the number that should train is
        the sum. No reward is synthesized here; a sum over rewards the server
        paid is the only arithmetic in this file.

        SUMMING IS SAFE ON THIS PATH AND NOT ON EVERY PATH, so read this before
        copying the class. TRL's `_HarnessRolloutLoop._run_session` calls
        `session.verify(completion)` and reads `env_reward` straight off it
        (`openenv_harness.py:222-223` in the pinned trl). OpenEnv's own
        `build_harness_rollout_func` goes through `_resolve_env_reward` instead,
        which RAISES when `verify.env_reward` disagrees with the last tool
        result's reward (`harness/__init__.py:209-240`). Against that helper a
        summing `verify` is an exception, not a reward.

        A FORFEITED ROLLOUT IS DONE. `last_result` is the last step the SERVER
        graded, and a forfeit never reached one, so it would report the turn
        before. The flag below is what makes the two agree.
        """
        return VerifyResult(
            env_reward=self.total,
            done=bool(self.forfeited)
            or bool(last_result is not None and last_result.done),
            metrics={"env": self.spec.name, "steps": self.steps,
                     "forfeited": self.forfeited},
        )


class _ForfeitingSession(StepEnvSessionAdapter):
    """Upstream's session adapter, with a bad completion scored instead of raised.

    THE ONE THING IT CHANGES, AND WHY IT HAS TO BE HERE. Upstream's `call_tool`
    is two statements — build the action, then step the client
    (`harness/__init__.py:361-372`) — and `MCPHarnessAdapter.run_white_box`
    calls it with no `except` of its own. So an action that cannot be built, or
    one the server refuses, leaves the harness as an exception and takes the
    trainer's rollout with it. That is the behaviour `interop/openenv_text.py`
    names upstream's `verifiers` parser for, and shipping it here would be the
    same fault with our name on it.

    IT DOES NOT MOVE THE SOCKET. `super().call_tool` is called unchanged and the
    catch is around it, so the reset, the tool lookup, the step and the result
    builder are all still upstream's. `openenv_text.Session` does the same for
    the Tinker adapter and for anyone driving the core directly; this file
    cannot reuse it, because the whole point of this path is that the client and
    the session adapter are upstream's own.

    WHAT IT DOES NOT CATCH is everything that is not one bad completion.
    `CAPACITY_REACHED` means the trainer asked for more concurrent sessions than
    `--max-sessions` allows, and a run that scored it zero would train on a flat
    line rather than say so. `openenv_text.is_refusal` is the whole of the test,
    and it names the one error code an environment answers with when it ran and
    refused the action.
    """

    def __init__(self, *args: Any, episode: _Episode, **kwargs: Any) -> None:
        self._episode = episode
        super().__init__(*args, **kwargs)

    def call_tool(self, name: str, arguments: dict) -> ToolResult:
        try:
            return super().call_tool(name, dict(arguments))
        except openenv_text.Forfeit as exc:
            # Ours: `action_of` refused to invent an action. Nothing was sent.
            return self._episode.forfeit(exc)
        except RuntimeError as exc:
            # Upstream's: the server answered an error frame. `is_refusal` says
            # whether it was this action's fault, and anything else re-raises.
            if not openenv_text.is_refusal(exc):
                raise
            return self._episode.forfeit(exc)


class ManifestSessionFactory(ResourceSessionFactory):
    """One isolated session per rollout; the seed picks which server it plays.

    Constructed in one line from the manifest `make arcade-up` writes:

        ManifestSessionFactory("build/rel/arcade.json")

    `__init__` reads `GET /schema` from every entry once, in the parent, and
    keeps what it learned. `create` then opens a client, builds the tool from
    the schema and hands both to `_ForfeitingSession`, which is OpenEnv's own
    `StepEnvSessionAdapter` — its bridge from a reset/step server to a harness
    session — with one bad completion scored instead of raised.

    THE SEED IS THE TASK. `_HarnessRolloutLoop._run_session` passes the GRPO
    group id as the seed, so every generation in a group meets the same server
    at the same seed, which is what makes a group's rewards comparable. Across
    groups the seed rotates through the surviving servers, and that rotation is
    the joint training.

    EVERY ARGUMENT IS A STRING OR AN INT, AND THAT IS A REQUIREMENT.
    `AsyncRolloutWorker.start()` pickles every forwarded kwarg to a spawned
    child and raises `TypeError` up front on a lambda or a closure
    (`async_rollout_worker.py:922-925, 979-984` in the pinned trl). `envs` is
    comma-joined rather than a list for the same reason it is a flag: what
    crosses the process boundary is the state, not the callables. The
    per-session callables are built inside `create`, which runs in the child.
    """

    def __init__(self, manifest_path: str, envs: str = "", difficulty: int = 2) -> None:
        manifest = openenv_text.load_manifest(manifest_path)
        wanted = [name.strip() for name in envs.split(",") if name.strip()]
        missing = [name for name in wanted if name not in manifest]
        if missing:
            raise ValueError("envs names %s, and %s does not"
                             % (", ".join(missing), manifest_path))
        if wanted:
            # Manifest order, not the order they were typed: one ordering rule,
            # whatever the flag says, so a seed means the same server twice.
            manifest = {n: u for n, u in manifest.items() if n in wanted}

        self.manifest_path = manifest_path
        self.envs = envs
        self.difficulty = int(difficulty)
        # `text_only` keeps the environments a language model can actually
        # play: an observation that publishes `input_text`, so there is a prompt
        # to send, and an action field of a declared type `action_of` has a
        # coercion rule for, so there is somewhere to put the answer. The drop
        # is deliberate and it is not silent — `describe_all` returns the
        # survivors and the caller says what it dropped, which is this.
        self.specs = openenv_text.describe_all(manifest, text_only=True)
        dropped = [name for name in manifest if name not in self.specs]
        if dropped:
            print("train_trl: dropped %s: no %s in the observation schema, or "
                  "an action field of a type there is no coercion rule for (%s)"
                  % (" ".join(dropped), openenv_text.TEXT_KEY,
                     ", ".join(sorted(openenv_text.COERCIONS))), file=sys.stderr)
        if not self.specs:
            raise RuntimeError(
                "%s: no entry publishes %s with an action field of a type there "
                "is a coercion rule for" % (manifest_path, openenv_text.TEXT_KEY))
        self.names = list(self.specs)

    def create(self, task: Any, seed: int | None = None,
               episode_id: str | None = None) -> _ForfeitingSession:
        """Open one episode against the server the seed selects.

        `task` is TRL's dataset row and it is ignored: the prompt is the
        environment's, so the row has nothing to say. What travels on as the
        session's `task` is the server's name, which is what a reader debugging
        a transcript wants to find there.
        """
        seed = 0 if seed is None else int(seed)
        name = openenv_text.pick(self.names, seed)
        spec = self.specs[name]
        episode = _Episode(spec)
        return _ForfeitingSession(
            GenericEnvClient(base_url=spec.base_url),
            episode=episode,
            task=name,
            seed=seed,
            episode_id=episode_id,
            tool_specs=[Tool(
                name=TOOL_NAME,
                description=spec.field_doc,
                input_schema={
                    "type": "object",
                    "properties": {TOOL_ARG: {"type": "string"}},
                    "required": [TOOL_ARG],
                },
            )],
            action_builder=episode.action,
            initial_messages_builder=episode.prompt,
            tool_result_builder=episode.result,
            verify_builder=episode.verify,
            # BOTH KEYS, TO EVERY SERVER, WHICH IS WHY THERE IS NO TABLE HERE.
            # `StepEnvSessionAdapter` folds `episode_id` in on top, so the wire
            # carries three keys where a schema names one. Measured against all
            # fourteen arcade servers: every one accepts the surplus, and the
            # ones difficulty means nothing to return the observation they
            # return for the seed alone.
            reset_kwargs=openenv_text.reset_of(seed, self.difficulty),
        )


def main() -> None:
    parser = argparse.ArgumentParser(
        description="Train a model against every text-profiled server in an "
                    "OpenEnv manifest, with TRL's async GRPO.")
    parser.add_argument("--manifest", default=openenv_text.DEFAULT_MANIFEST,
                        help="the manifest `make arcade-up` writes "
                             "(default: %(default)s)")
    parser.add_argument("--model", required=True,
                        help="the model to train, and the tokenizer to render "
                             "its prompts with")
    parser.add_argument("--vllm-url", default="http://localhost:8000",
                        help="where `trl vllm-serve` is listening "
                             "(default: %(default)s)")
    parser.add_argument("--envs", default="",
                        help="comma-joined manifest names to train on. Empty "
                             "means every text-profiled entry")
    parser.add_argument("--difficulty", type=int, default=2,
                        help="the preset sent with every reset. Servers that "
                             "have no difficulty ignore it (default: %(default)s)")
    parser.add_argument("--steps", type=int, default=500,
                        help="training steps (default: %(default)s)")
    parser.add_argument("--generations", type=int, default=8,
                        help="rollouts per GRPO group, which all meet the same "
                             "seed (default: %(default)s)")
    parser.add_argument("--inflight", type=int, default=8,
                        help="sessions open at once. Match it with "
                             "`--max-sessions N` on every server, or the "
                             "surplus clients are refused with CAPACITY_REACHED "
                             "(default: %(default)s)")
    parser.add_argument("--max-turns", type=int, default=6,
                        help="model turns per episode. Wordle wants six; a "
                             "one-step task server ends before it "
                             "(default: %(default)s)")
    args = parser.parse_args()

    # IMPORTED HERE, NOT AT THE TOP, AND THAT IS LOAD-BEARING. `tools/adapters.sh`
    # imports `ManifestSessionFactory` on a machine that has `openenv` and no
    # `trl`, and drives it against real servers through upstream's own harness.
    # That is the one leg of the smoke test which exercises code we did not
    # write. A column-0 `import trl` would turn it into a skip, silently and on
    # most machines, so another leg asserts these three stay inside `main`.
    from datasets import Dataset
    from transformers import AutoTokenizer
    from trl.experimental.async_grpo import AsyncGRPOConfig, AsyncGRPOTrainer
    from trl.experimental.async_grpo.openenv_harness import HarnessRolloutWorker

    factory = ManifestSessionFactory(args.manifest, envs=args.envs,
                                     difficulty=args.difficulty)
    print("train_trl: %s" % " ".join(
        "%s -> %s" % (n, factory.specs[n].base_url) for n in factory.names))

    tokenizer = AutoTokenizer.from_pretrained(args.model)
    dataset = Dataset.from_dict(
        {"prompt": [[{"role": "user", "content": ""}]] * DATASET_ROWS})

    config = AsyncGRPOConfig(
        output_dir=OUTPUT_DIR,
        save_strategy="no",
        per_device_train_batch_size=4,
        num_generations=args.generations,
        max_completion_length=256,
        learning_rate=1e-6,
        temperature=1.0,
        max_staleness=1,
        vllm_server_base_url=args.vllm_url,
        max_steps=args.steps,
        log_completions=True,
    )

    worker = HarnessRolloutWorker(
        harness_session_factory=factory,
        harness_adapter=MCPHarnessAdapter(),  # white-box: TRL samples every turn
        model_name=args.model,
        dataset=dataset,
        reward_funcs=[],  # the reward is the environment's, through verify()
        processing_class=tokenizer,
        num_generations=args.generations,
        max_inflight_tasks=args.inflight,
        vllm_server_url=args.vllm_url,
        max_tokens=256,
        temperature=1.0,
        max_tool_calling_iterations=args.max_turns,
        log_completions=True,
    )

    # `rollout_reward_fn` is left unset, so the raw `env_reward` off `verify`
    # is what trains.
    trainer = AsyncGRPOTrainer(
        model=args.model,
        args=config,
        train_dataset=dataset,
        processing_class=tokenizer,
        rollout_worker=worker,
    )
    trainer.train()


if __name__ == "__main__":
    main()
