# Training a small model on the arcade, three ways

This page shows how to train a small language model on the arcade's environments
jointly, with rewards the environments themselves compute. The same recipe is
walked through three times — in TRL, in prime-rl, and against the Tinker API via
SkyRL.

The arcade is fourteen environment servers built on the OpenEnv protocol, indexed
in [`arcade/README.md`](../arcade/README.md). Ten are games and four are task
generators, and every one of them speaks the same JSON over the same socket. No
framework below is asked to learn a new protocol: each already speaks OpenEnv,
and these servers answer it.

## One policy, several servers

Joint training here means one model, several environments, and one update. A
batch of episodes is drawn from all five servers at once, each episode is scored
by the server that minted it, and the model is updated from the mixed batch.

Four terms, defined once. An *episode* is one run of the loop: a reset, then
steps, until `done`. A *rollout* is one episode played by the model being
trained. A *verifiable reward* is a number a program computed from the answer,
rather than a judge's opinion of it. The four task servers compare the answer
they are handed against the one they computed at reset, and pay 1 or 0. *GRPO*
is group-relative policy optimisation: sample several rollouts of the same task,
score them all, and push the model toward the ones that beat the group's own
mean. All three walkthroughs below run GRPO or a close relative.

The reason a language model fits at all is that the interface is text. The four
task servers print the whole problem into one observation field, `input_text`,
and read the answer back out of a one-field action, `{"answer": "..."}`. Wordle
reads `{"guess": "crane"}`. So the model needs no action head, no image encoder
and no tokenizer surgery — it needs to emit a string, which is what a chat model
already does.

## Verified here, and illustrative here

**Verified: everything on the environment side.** The servers, the recorded
episodes and the reward channel are
[`arcade/recordings.txt`](../arcade/recordings.txt), quoted.
`make record-arcade` writes that file by running the real binaries, and
`make site` refuses any transcript line the arcade page cannot find in it. The
wire has
already trained a learner from the outside, too. `make interop`'s eighth oracle
runs epsilon-greedy inside upstream's own `EnvClient`
([`interop/train_bandit.py`](../interop/train_bandit.py)) against
[`arcade/bandit.c`](../arcade/bandit.c), and fails the suite unless the run
improved. An *oracle* here is an independent judge, usually upstream's own code.

Three smaller facts below were measured the same way, by reading a running
arcade binary rather than trusting a schema by eye. Which action field each
server names. Which of them declare that field `required`. And what a server
does with a reset key it was not expecting. Where the text says the binaries
were read, they were.

**Illustrative: every training config and code block below.** Each is written
from the named files of the frameworks' own sources, cloned under `reference/`
at pinned revisions: trl `c285dc1`, prime-rl `f50ec5c`, verifiers `8233c84`,
SkyRL `b5fdfd0`, tinker-cookbook `4973dc0`. The reference is pinned too, at
`60ecc7b7` — the TRL walkthrough builds on its `openenv.core.harness`. None of
them was executed as a training run in this repository. No GPU ran here. There
is no learning curve to show, and no training-performance figure appears
anywhere on this page.

That is the whole hedge. The walkthroughs below are written in the indicative,
and nothing after this section claims a run that did not happen.

## The task set

The worked subset is five servers: the synth lab's four task generators, and
wordle. They were chosen because their actions are strings, their rewards are
computed by the server, and their tasks are minted fresh from the reset seed. A
training run therefore never sees the same problem twice, and never needs a
dataset file.

| Server | Port | Action | The skill it pays for | Reward |
|---|---|---|---|---|
| `wordle` | 8805 | `{"guess": "crane"}` | deduction under feedback | shaped: partial credit per guess, a bonus for solving and for solving early |
| `dyna` | 8821 | `{"answer": "B"}` | state tracking | 1 or 0 per query, three queries per task |
| `inducto` | 8822 | `{"answer": "A B C"}` | rule induction | 1 or 0, exact match |
| `logic` | 8823 | `{"answer": "1"}` | circuit evaluation | 1 or 0, exact match |
| `filtro` | 8824 | `{"answer": "alpha"}` | source separation | 1 or 0, exact match |

The four task servers take a difficulty preset as well as a seed:
`{"seed": N, "difficulty": 1|2|3}`, and the knob moves the real generator
parameters. Their episodes are one step long, except dyna's, which asks three
questions of one arrangement and grades each on its own step.

The ten games are still there, and they are still worth training against — but
their actions are small integers and their learners are the classical ones in
[`arcade/train.c`](../arcade/train.c). Bandit is the smoke test to run first
against any new harness, because oracle 8 already trains it: if a harness cannot
learn the bandit, the harness is what is broken.

## The environment side, once

Build the arcade, then start the five servers on the ports the recordings pin
them to. This is the same launch every walkthrough below assumes, and these lines
are quoted from [`arcade/recordings.txt`](../arcade/recordings.txt) rather than
retyped:

```console
$ make arcade
arcade: 16 binaries in build/rel/bin — bandit blackjack cartpole connect4 dyna filtro g2048 inducto kuhn logic maze pong snake synthlab train wordle
        plus oe_probe for poking them by hand
        try: make train-bandit   (or run one by hand: build/rel/bin/bandit --port 8801 &)

$ build/rel/bin/wordle --host 127.0.0.1 --port 8805 &
$ build/rel/bin/dyna --host 127.0.0.1 --port 8821 &
$ build/rel/bin/inducto --host 127.0.0.1 --port 8822 &
$ build/rel/bin/logic --host 127.0.0.1 --port 8823 &
$ build/rel/bin/filtro --host 127.0.0.1 --port 8824 &
```

Four things about that launch decide how the rest goes.

- **Concurrency is a flag.** Each server accepts eight WebSocket sessions at
  once by default, and `--max-sessions N` moves it. Size it at or above the
  number of rollouts a trainer keeps in flight, or the surplus clients are
  refused with a `CAPACITY_REACHED` frame that says the limit out loud.
- **The seed is the dataset.** `reset {"seed": N}` mints a task no file has ever
  held, and the same seed twice comes back byte-identical. Give each rollout a
  seed and the batch is the sample.
- **The episode is the unit.** Reset, step until `done`, then reset again. After
  `done` a server returns the terminal observation unchanged with reward `null`,
  so a trainer bug shows up as a flat line rather than a haunted curve.
- **Drive the WebSocket.** Every client below opens `/ws` and stays on it for the
  episode, which is what dyna's three steps and wordle's six guesses need.

Everything above this line is verified. Everything below it is written from
sources and was not run here.

## TRL

TRL is Hugging Face's post-training library, and it ships a real OpenEnv
integration rather than an example that has to be maintained by hand.

**Prerequisites.** One CUDA GPU upward — two is more comfortable, one for vLLM
and one for the trainer. `trl` with its vLLM extras, `openenv-core`, and a small
instruction-tuned model in the Qwen3 class. The five servers must be reachable
from the trainer host. Nothing here is CPU-viable except a dry run with a tiny
model.

### TRL: the adapter

TRL's OpenEnv harness lives in `trl/experimental/async_grpo/openenv_harness.py`.
It drives an OpenEnv `ResourceSessionFactory`: one isolated session per rollout,
the session exposes MCP-style tools, and the reward the trainer uses is the one
the session's `verify()` hands back. OpenEnv ships the bridge from a step/reset
server to that interface, `openenv.core.harness.StepEnvSessionAdapter`, so the
adapter here is a table and a factory.

```python
# arcade_harness.py
from functools import partial
from typing import Any

from openenv import GenericEnvClient
from openenv.core.env_server.mcp_types import Tool
from openenv.core.harness import (
    ResourceSessionFactory,
    StepEnvSessionAdapter,
    ToolResult,
    VerifyResult,
)

# One row per server: the port the recordings pin it to, the field its action
# schema requires, and the sentence the model reads as the tool description.
ARCADE = {
    "wordle": (8805, "guess", "Guess a five-letter word."),
    "dyna": (8821, "answer", "Answer the query about the final arrangement."),
    "inducto": (8822, "answer", "Apply the hidden rule to the query sequence."),
    "logic": (8823, "answer", "Evaluate the circuit; answer 0 or 1."),
    "filtro": (8824, "answer", "Walk stream A only; name the node you land on."),
}

WORDLE_RULES = (
    "Play Wordle. Guess a five-letter word each turn. The reply scores your "
    "guess letter by letter: G right letter in the right place, Y right letter "
    "in the wrong place, X not in the word."
)


def arcade_tool(task: str) -> Tool:
    """The one tool a session exposes: the environment's own action, as MCP."""
    _, field, what = ARCADE[task]
    return Tool(
        name=field,
        description=what,
        input_schema={
            "type": "object",
            "properties": {field: {"type": "string"}},
            "required": [field],
        },
    )


def _action(field: str, name: str, arguments: dict[str, Any]) -> dict[str, Any]:
    return {field: str(arguments.get(field, ""))}


def _prompt(result, task: str) -> list[dict[str, Any]]:
    """The first user turn: the task server's own text, or wordle's rules."""
    text = result.observation.get("input_text") or WORDLE_RULES
    return [{"role": "user", "content": text}]


class EpisodeReturn:
    """Sums the environment's per-step rewards for one session.

    The default `verify` forwards the LAST step's reward. Dyna scores three
    queries and wordle pays per guess, so the number that should train is the
    episode's return. No reward is synthesized here: the only arithmetic is a
    sum over rewards the server computed.
    """

    def __init__(self) -> None:
        self.total = 0.0

    def tool_result(self, name, arguments, result, state) -> ToolResult:
        self.total += float(result.reward or 0.0)
        return ToolResult(
            data={"observation": result.observation, "reward": result.reward},
            done=bool(result.done),
            metadata={"reward": result.reward},
        )

    def verify(self, transcript, final_state, last_result, state) -> VerifyResult:
        return VerifyResult(
            env_reward=self.total,
            done=bool(last_result is not None and last_result.done),
        )


class ArcadeSessionFactory(ResourceSessionFactory):
    """One session per rollout; the seed picks which server it plays.

    `_HarnessRolloutLoop._run_session` passes the GRPO group id as the seed, so
    every generation in a group meets the same task at the same seed, which is
    what makes a group's rewards comparable. Across groups the seed rotates
    through the task list, and that rotation is the joint training.
    """

    def __init__(self, tasks: list[str], host: str = "127.0.0.1",
                 difficulty: int = 2) -> None:
        self.tasks = list(tasks)
        self.host = host
        self.difficulty = difficulty

    def create(self, task: Any, seed: int | None = None,
               episode_id: str | None = None) -> StepEnvSessionAdapter:
        name = self.tasks[(seed or 0) % len(self.tasks)]
        port, field, _ = ARCADE[name]
        totals = EpisodeReturn()
        return StepEnvSessionAdapter(
            GenericEnvClient(base_url="http://%s:%d" % (self.host, port)),
            task=name,
            seed=seed,
            episode_id=episode_id,
            tool_specs=[arcade_tool(name)],
            action_builder=partial(_action, field),
            initial_messages_builder=_prompt,
            tool_result_builder=totals.tool_result,
            verify_builder=totals.verify,
            # Wordle takes a seed only; the four task servers take a preset too.
            reset_kwargs={} if name == "wordle" else {"difficulty": self.difficulty},
        )
```

The factory is picklable, which is not decoration: `AsyncRolloutWorker` forwards
every constructor argument to a spawned child process and raises a `TypeError`
up front if any of them is a lambda or a closure. The factory holds three plain
fields, and the per-session callables are built inside `create`.

Two details make that adapter work, and both were checked against the running
binaries rather than assumed. `StepEnvSessionAdapter` folds `seed` and
`episode_id` into the reset payload, so the arcade sees
`{"seed": N, "difficulty": D, "episode_id": "…"}` — one key more than its schema
names. The servers accept the surplus key and return the same observation
without it, so the rollout is unaffected. And summing in `verify` is safe on
*this* path because TRL calls `session.verify()` itself and reads `env_reward`
straight off the result. OpenEnv's own collection helpers take a different
route: they call `_resolve_env_reward`, which raises if `verify.env_reward`
disagrees with the last tool result's reward. A summing `verify` is for the
trainer that reads it directly.

### TRL: the run

`HarnessRolloutWorker` is the rollout worker, and `AsyncGRPOTrainer` takes it
through `rollout_worker=`. Passing an adapter selects the white-box path: TRL
samples every turn itself, executes the tool call against the arcade server, and
feeds the observation back as a tool message. `MCPHarnessAdapter` is that
adapter, and it is the right path here, because the environment *is* the loop.
The alternative, `harness_adapter=None`, is for an agent that owns its own loop
and hands TRL a proxy trace afterwards.

```python
# train_arcade.py
from datasets import Dataset
from transformers import AutoTokenizer

from openenv.core.harness import MCPHarnessAdapter

from arcade_harness import ArcadeSessionFactory
from trl.experimental.async_grpo import AsyncGRPOConfig, AsyncGRPOTrainer
from trl.experimental.async_grpo.openenv_harness import HarnessRolloutWorker

MODEL = "Qwen/Qwen3-1.7B"
VLLM_URL = "http://localhost:8000"
TASKS = ["wordle", "dyna", "inducto", "logic", "filtro"]

tokenizer = AutoTokenizer.from_pretrained(MODEL)

# The prompt column is unused — the session builds the prompt from the
# environment's own observation — so the dataset only has to supply rows.
dataset = Dataset.from_dict({"prompt": [[{"role": "user", "content": ""}]] * 4096})

config = AsyncGRPOConfig(
    output_dir="runs/arcade",
    save_strategy="no",
    per_device_train_batch_size=4,
    num_generations=8,
    max_completion_length=256,
    learning_rate=1e-6,
    temperature=1.0,
    max_staleness=1,
    vllm_server_base_url=VLLM_URL,
    max_steps=500,
    log_completions=True,
)

worker = HarnessRolloutWorker(
    harness_session_factory=ArcadeSessionFactory(TASKS),
    harness_adapter=MCPHarnessAdapter(),  # white-box: TRL samples every turn
    model_name=MODEL,
    dataset=dataset,
    reward_funcs=[],  # the reward is the environment's, through verify()
    processing_class=tokenizer,
    num_generations=8,
    max_inflight_tasks=8,
    vllm_server_url=VLLM_URL,
    max_tokens=256,
    temperature=1.0,
    max_tool_calling_iterations=6,  # wordle's six guesses; the rest end in one
    log_completions=True,
)

trainer = AsyncGRPOTrainer(
    model=MODEL,
    args=config,
    train_dataset=dataset,
    processing_class=tokenizer,
    rollout_worker=worker,
)
trainer.train()
```

`max_inflight_tasks` is the number of sessions open at once, so it is the number
to match with `--max-sessions` on each server. `reward_funcs=[]` is deliberate:
the only reward is the environment's. `rollout_reward_fn`, the hook that turns
a finished rollout into a scalar, is left unset so the raw `env_reward` trains.

```sh
# terminal 1 — the arcade, as above, then vLLM
trl vllm-serve --model Qwen/Qwen3-1.7B --port 8000

# terminal 2 — the trainer
python train_arcade.py
```

**The simpler wiring.** If rollouts do not need to leave the trainer process,
`trl.GRPOTrainer` takes an `environment_factory` instead. It has two forms, and
they are worth telling apart. Pass a **dict** of factories and every example must
carry an `environment` field naming one of them; only that environment's tools
are exposed in its prompt. Pass a **single** factory and every example uses it,
one instance per rollout. Either way the environment class defines a `reset`
method and its tool methods. If it also defines `get_reward`, the trainer's own
docstring says that "the environment owns the reward", and `reward_funcs` "then
becomes optional".

`examples/scripts/openenv/multi_env.py` mixes two environments in one run, and
it takes the second route rather than the first. One `MultiEnv` class holds both
clients, the dataset carries an `"env"` column, and `MultiEnv.reset` reads that
column to choose which client to open. It also passes a reward function per
environment rather than leaning on `get_reward`. It is worth reading as the
worked mixture; it is not an example of the dict form. Either route would serve
the arcade. The harness above is the deeper cut, for when the sessions have to be
isolated processes.

**What to expect.** Nothing until vLLM is up: the trainer's child process holds
the rollout loop and blocks on the first generation. Then completions in the
log, and one reward column named for the harness. A GRPO group in which every
rollout scored the same produces no gradient, and early on that is most of
them.

## prime-rl

prime-rl is Prime Intellect's RL trainer, and its environments are verifiers
environments. That is the useful fact here: verifiers already ships an OpenEnv
taskset, so the arcade needs a config rather than an adapter.

**Prerequisites.** The prime-rl uv workspace, a trainer GPU and an inference GPU
(its own basic configs assume two), `verifiers` with its openenv extra, and the
five servers reachable from the orchestrator host.

### prime-rl: the taskset

`verifiers/v1/tasksets/openenv/taskset.py` defines `OpenEnvTaskset`,
`OpenEnvConfig` and `OpenEnvEnv`. The config takes either an OpenEnv environment
id to launch, or a `base_url` of a server already running. The arcade wants the
second. Its `resets` field is a list of keyword sets, one finite task per entry,
passed straight to the environment's `reset`. So a difficulty sweep over seeds
is a list literal:

```toml
# arcade-logic.toml — one task family
[env.taskset]
id = "openenv"
base_url = "http://127.0.0.1:8823"
resets = [
  { seed = 1, difficulty = 1 },
  { seed = 2, difficulty = 2 },
  { seed = 3, difficulty = 3 },
]
```

`OpenEnvEnv.run` is the loop, and it is worth reading before trusting it. It
fetches `GET /schema` over HTTP, then opens the player's interaction and sends
the observation and that action schema as JSON. It parses each reply with
`parse_action`, which takes bare JSON, fenced JSON, or — only when the schema
names exactly one `required` field — a raw value with no JSON around it. It then
steps the client and sums the per-step rewards onto the trace as
`openenv_reward`.

**The bare-value fallback covers one arcade server, not five.** The schemas were
read off the running binaries here. Wordle declares `required: ["guess"]`; dyna,
inducto, logic and filtro declare no `required` key at all, because their one
field carries a default. So `parse_action` accepts a bare `crane` for wordle,
and for the other four it raises `non-object actions require exactly one
required field` unless the reply is a JSON object. Prompt for `{"answer": "…"}`
and the question does not arise. Prompt for the bare answer and four servers out
of five fail — as a raised exception, not as a zero reward.

One more thing that schema decides. `run` switches to an MCP `list_tools` path
when the action schema's `title` is `Action`, `CallToolAction` or
`ListToolsAction`. The arcade's titles are `WordleAction`, `DynaAction`,
`InductoAction`, `LogicAction` and `FiltroAction`, so that branch is not taken
and the ordinary step path runs.

### prime-rl: the run

Joint training is several `[[orchestrator.train.env]]` blocks in one run config.
Each block names its own taskset, gets its own sampling and group size, and
carries a `ratio` that weights how often the buffer draws from it. The shape
below follows `configs/basic/wordle/rl.toml`, which is prime-rl's own two-GPU
example, extended to five environments:

```toml
# arcade-rl.toml
max_steps = 500
seq_len = 4096

[deployment]
num_train_gpus = 1
num_infer_gpus = 1

[model]
name = "Qwen/Qwen3-1.7B"

[orchestrator]
batch_size = 128
group_size = 8

[orchestrator.algo]
type = "grpo"

[orchestrator.train.sampling]
max_completion_tokens = 256

[[orchestrator.train.env]]
name = "wordle"
env.taskset = { id = "openenv", base_url = "http://127.0.0.1:8805" }
env.player.harness = { id = "null" }
env.player.runtime = { type = "subprocess" }

[[orchestrator.train.env]]
name = "dyna"
env.taskset = { id = "openenv", base_url = "http://127.0.0.1:8821" }
env.player.harness = { id = "null" }
env.player.runtime = { type = "subprocess" }

[[orchestrator.train.env]]
name = "logic"
env.taskset = { id = "openenv", base_url = "http://127.0.0.1:8823" }
env.player.harness = { id = "null" }
env.player.runtime = { type = "subprocess" }

[trainer]

[inference]
```

Two blocks are elided for length; inducto on 8822 and filtro on 8824 are the same
four lines with their own name and port. The `null` harness is the one to use:
the arcade needs no agent scaffolding, only a model that answers. Every env name
must be unique — the orchestrator raises on a duplicate, and reserves the name
`agg` for its cross-environment metric rollup.

```sh
uv run rl @ arcade-rl.toml
```

That entry point is `prime_rl.entrypoints.rl:main`, and it launches the trainer,
the orchestrator and the inference server together. Under the hood
`prime_rl/orchestrator/envs.py` builds a `TrainEnv` per block and spawns a
verifiers env server for each. The orchestrator owns the taskset: tasks are
loaded on its side, once, and each dispatched rollout ships its task's data on
the request. In that file's own words, "The server answers one `Episode` per
env-rollout". `Envs.shutdown` terminates them all on exit.

**What to expect.** One log line per environment at startup, giving each one's
task count. Per-environment reward metrics from then on, keyed by the `name` in
each block. That is the point of naming them: a mixture whose metrics are pooled
tells you the average moved, not which task moved it. A finite `resets` list is
a finite taskset, so bound the run by `max_steps` or supply enough seeds.

## Tinker, via SkyRL

Tinker is Thinking Machines' training API: the loop runs on your machine, and
sampling, forward-backward and the optimizer step are calls. SkyRL implements the
same API on your own GPUs, so the same script runs against either — one
`base_url` apart.

**Prerequisites.** Either a Tinker API key, or SkyRL installed with its tinker
and fsdp extras on a machine with GPUs. `tinker-cookbook` for the RL loop and the
renderers. The five arcade servers must be reachable from wherever the loop runs,
which is the local machine, not the service.

### Tinker: the environment

tinker-cookbook's RL types are in `tinker_cookbook/rl/types.py`. There are
three: an `Env` with async `initial_observation` and `step`, an
`EnvGroupBuilder` that makes the group GRPO centres rewards across, and an
`RLDataset` that hands the training loop a batch of those builders. One `Env`
is one episode against one arcade server.

```python
# arcade_tinker.py
from collections.abc import Sequence

import chz
import numpy as np
import tinker
from openenv import GenericEnvClient

from tinker_cookbook import renderers
from tinker_cookbook.completers import StopCondition
from tinker_cookbook.rl.types import (
    Action, ActionExtra, Env, EnvGroupBuilder, Observation, RLDataset,
    RLDatasetBuilder, StepResult,
)
from tinker_cookbook.tokenizer_utils import get_tokenizer

ARCADE = {
    "wordle": (8805, "guess"),
    "dyna": (8821, "answer"),
    "inducto": (8822, "answer"),
    "logic": (8823, "answer"),
    "filtro": (8824, "answer"),
}

WORDLE_RULES = (
    "Play Wordle. Guess a five-letter word. The reply scores your guess letter "
    "by letter: G right letter in the right place, Y right letter in the wrong "
    "place, X not in the word."
)


class ArcadeEnv(Env):
    """One episode against one arcade server. Single-use, as `Env` requires."""

    def __init__(self, task: str, seed: int, renderer: renderers.Renderer,
                 difficulty: int = 2, host: str = "127.0.0.1"):
        port, self.field = ARCADE[task]
        self.task, self.seed, self.difficulty = task, seed, difficulty
        self.base_url = "http://%s:%d" % (host, port)
        self.renderer = renderer
        self.client: GenericEnvClient | None = None
        self.messages: list[renderers.Message] = []

    @property
    def stop_condition(self) -> StopCondition:
        return self.renderer.get_stop_sequences()

    def _question(self, result) -> str:
        """The user turn: the server's own task text, or wordle's feedback."""
        obs = result.observation
        if self.task != "wordle":
            return obs["input_text"]
        if not obs.get("history"):
            return WORDLE_RULES
        return "Scored: %s. Guess again." % obs["history"].splitlines()[-1]

    async def initial_observation(self) -> tuple[Observation, StopCondition]:
        self.client = GenericEnvClient(base_url=self.base_url)
        reset = {"seed": self.seed}
        if self.task != "wordle":
            reset["difficulty"] = self.difficulty
        result = await self.client.reset(**reset)
        self.messages = [{"role": "user", "content": self._question(result)}]
        return self.renderer.build_generation_prompt(self.messages), self.stop_condition

    async def step(self, action: Action, *, extra: ActionExtra | None = None) -> StepResult:
        message, _termination = self.renderer.parse_response(action)
        reply = renderers.get_text_content(message).strip()
        result = await self.client.step({self.field: reply})
        reward = float(result.reward or 0.0)
        if result.done:
            await self.client.close()
            return StepResult(
                reward=reward,
                episode_done=True,
                next_observation=tinker.ModelInput.empty(),
                next_stop_condition=self.stop_condition,
                # Wordle publishes `solved`; the task servers pay 1 on a match.
                metrics={"solved": float(result.observation.get("solved", reward > 0.0))},
            )
        self.messages += [message, {"role": "user", "content": self._question(result)}]
        return StepResult(
            reward=reward,
            episode_done=False,
            next_observation=self.renderer.build_generation_prompt(self.messages),
            next_stop_condition=self.stop_condition,
        )


class ArcadeGroupBuilder(EnvGroupBuilder):
    """`group_size` rollouts of ONE task at ONE seed — the group GRPO centres.

    Every member meets the same problem, so the spread inside the group is the
    model's and not the sampler's. Builders are pickled out to rollout workers,
    so this holds strings and builds clients in `make_envs`.
    """

    def __init__(self, task: str, seed: int, difficulty: int, group_size: int,
                 renderer_name: str, model_name: str):
        self.task, self.seed, self.difficulty = task, seed, difficulty
        self.group_size = group_size
        self.renderer_name, self.model_name = renderer_name, model_name

    async def make_envs(self) -> Sequence[Env]:
        renderer = renderers.get_renderer(
            self.renderer_name, tokenizer=get_tokenizer(self.model_name)
        )
        return [
            ArcadeEnv(self.task, self.seed, renderer, self.difficulty)
            for _ in range(self.group_size)
        ]

    def logging_tags(self) -> list[str]:
        return [self.task, "arcade"]


class ArcadeDataset(RLDataset):
    """A batch is `batch_size` groups, their tasks drawn from the mixture."""

    def __init__(self, tasks: list[str], batch_size: int, group_size: int,
                 renderer_name: str, model_name: str, n_batches: int = 500):
        self.tasks, self.batch_size, self.group_size = tasks, batch_size, group_size
        self.renderer_name, self.model_name = renderer_name, model_name
        self.n_batches = n_batches
        self._rng = np.random.RandomState(None)

    def get_batch(self, index: int) -> Sequence[EnvGroupBuilder]:
        self._rng.seed(index)
        out = []
        for i in range(self.batch_size):
            task = self.tasks[self._rng.randint(len(self.tasks))]
            out.append(ArcadeGroupBuilder(
                task=task,
                seed=int(self._rng.randint(1 << 30)),
                difficulty=int(self._rng.randint(1, 4)),
                group_size=self.group_size,
                renderer_name=self.renderer_name,
                model_name=self.model_name,
            ))
        return out

    def __len__(self) -> int:
        return self.n_batches


@chz.chz
class ArcadeDatasetBuilder(RLDatasetBuilder):
    batch_size: int
    group_size: int
    renderer_name: str
    model_name_for_tokenizer: str
    tasks: list[str]

    async def __call__(self) -> tuple[ArcadeDataset, None]:
        return ArcadeDataset(
            tasks=self.tasks,
            batch_size=self.batch_size,
            group_size=self.group_size,
            renderer_name=self.renderer_name,
            model_name=self.model_name_for_tokenizer,
        ), None
```

The seed and the difficulty are drawn per group, so a batch is a mixture over
five tasks and three presets at once. Both are reseeded from the batch index,
which makes a run replayable.

### Tinker: the run

`tinker_cookbook/rl/train.py` holds the training loop and its `Config`. Point it
at the dataset builder and give it a `base_url`. `lora_rank` selects LoRA, which
trains a small set of extra weights instead of all of them; `lora_rank=0` asks
for full fine-tuning instead.

```python
# train_arcade_tinker.py
import asyncio
import sys

import chz

from arcade_tinker import ArcadeDatasetBuilder
from tinker_cookbook import cli_utils, model_info
from tinker_cookbook.rl import train

MODEL = "Qwen/Qwen3-1.7B"
TASKS = ["wordle", "dyna", "inducto", "logic", "filtro"]


def build() -> chz.Blueprint[train.Config]:
    renderer_name = model_info.get_recommended_renderer_name(MODEL)
    builder = ArcadeDatasetBuilder(
        batch_size=64,
        group_size=8,
        renderer_name=renderer_name,
        model_name_for_tokenizer=MODEL,
        tasks=TASKS,
    )
    return chz.Blueprint(train.Config).apply({
        "model_name": MODEL,
        "recipe_name": "arcade_joint",
        "renderer_name": renderer_name,
        "log_path": "/tmp/tinker-arcade",
        "dataset_builder": builder,
        "learning_rate": 4e-5,
        "max_tokens": 256,
        "lora_rank": 32,
        "eval_every": 0,
    })


if __name__ == "__main__":
    blueprint = build()
    blueprint.make_from_argv(sys.argv[1:])  # base_url=... and friends
    config = blueprint.make()
    cli_utils.check_log_dir(config.log_path, behavior_if_exists="ask")
    asyncio.run(train.main(config))
```

Against Thinking Machines' hosted service, set `TINKER_API_KEY` and leave
`base_url` unset. Against SkyRL, start its Tinker API server first and point the
script at it — SkyRL's own quickstart says no code changes are needed beyond the
URL:

```sh
# terminal 1 — SkyRL serving the Tinker API on your GPUs
uv run --extra tinker --extra fsdp -m skyrl.tinker.api \
    --base-model "Qwen/Qwen3-1.7B" --backend fsdp

# terminal 2 — the loop, the arcade servers, and the model
TINKER_API_KEY=tml-dummy python train_arcade_tinker.py base_url=http://localhost:8000
```

SkyRL's `skyrl/tinker/api.py` is a FastAPI server that records each request and
returns a future. A background engine batches those requests onto the backend in
`skyrl/backends/`, which is where `forward_backward`, `forward` and `optim_step`
become real work on Ray workers. `--backend-config` takes a JSON dictionary of
dotted overrides for the underlying trainer config, and the GPU counts and the
inference engine settings live there.

**What to expect.** The rollouts run locally and the model does not, so watch
the gap between them. A batch spends most of its wall clock in sampling, and the
arcade servers are not the queue. If the loop looks idle, check the Tinker
service, not the environments.

## What to expect

The environments answer faster than any learner will ask them to. The recorded
runs of the five servers here span 27832 steps/s for logic to 49723 steps/s for
wordle, on one core with no GPU — measured by `make record-arcade` and printed
into [`arcade/recordings.txt`](../arcade/recordings.txt). A model that generates
a few hundred tokens per action is several orders of magnitude slower than that.
The environment will not be the bottleneck, and if a run stalls the environment
is not the first place to look.

Four of the five rewards are an integer, 1 or 0, on exact match. That is a
narrow, honest signal with no partial credit to drift on: a rollout either
answered the question the server asked or it did not. It also means early
batches are mostly zeros, and a GRPO group in which every member scored zero
contributes no gradient at all. Expect the first visible change to be format
compliance: the model learning to emit the bare answer the schema wants, and
nothing else. Expect difficulty 1 to move before difficulty 3. Difficulty 1 is a
shorter circuit, a smaller graph, more examples of the hidden rule; difficulty 3
is the same task with the slack taken out.

One last line, repeated because it is the only hedge on this page. The
environment side of every walkthrough above is verified and re-runnable here;
the training side is written from named files in pinned sources. Nothing here
claims a run that did not happen.
