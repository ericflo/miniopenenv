"""Train a language model against text-profiled OpenEnv servers, on Tinker.

WHAT THIS IS. The three pieces tinker-cookbook asks an environment author for,
written once and generically: an `Env`, an `EnvGroupBuilder`, an `RLDataset`.
It holds no table of ports, no hand-written prompt and no list of action
fields. It reads a manifest of name to base URL, asks each server
`GET /schema`, and keeps the ones that publish `input_text`. Point it at
another manifest and it trains against other environments.

WHAT THIS IS NOT. A trainer. `tinker_cookbook.rl.train` is the loop and the
optimizer. This file supplies the dataset that loop pulls its batches from.
`interop/openenv_text.py` holds the discovery, the prompt and the action
coercion. This file is the Tinker half alone.

NO BRANCH HERE NAMES AN ENVIRONMENT, AND NO CONSTANT HERE HOLDS A PORT. Any
conformant server whose observation publishes `input_text`, and whose action
field is a declared type `openenv_text.COERCIONS` has a rule for, can be trained
here. That is all fourteen arcade servers: five answer with a string, and the
ten games answer with a small integer the coercion takes out of the reply. The
arcade is what this was measured against, not what it is for.

A COMPLETION THE EPISODE CANNOT GO ON FROM SCORES ZERO AND ENDS THE EPISODE.
`openenv_text.Session` does that, for this file and for anyone driving the core
directly, and `openenv_text.Forfeit` says why nothing is substituted for the
model's own reply. Nothing about it reaches this loop as an exception.

THE TWO BOUNDARIES. They are the whole reason this file has the shape it does.

  THE RENDERER. A Tinker observation is a `tinker.ModelInput`, not a string.
  Something has to turn the environment's text into tokens, and the sampled
  tokens back into a reply. That is `Seam`. It is the only class here that
  knows what a tokenizer is, and `ManifestGroupBuilder.make_seams` is the one
  method to override to replace it.

  THE NETWORK. The loop runs on your machine and the model does not. Sampling
  and forward-backward are calls to a service, while the environment sockets
  are opened in this process. So the servers must be reachable from the loop
  host, and not from wherever the service runs. `make arcade-up` beside the
  loop is the whole of that requirement, and 127.0.0.1 in the manifest is right.

THE ROUTE NOT TAKEN. `tinker_cookbook/recipes/verifiers_rl/train.py:130`
reaches the same training loop by rebinding `rollouts.do_group_rollout`. That
hands a whole group to a foreign rollout loop and converts its states back,
which is right when another library owns the rollout, as `verifiers` does.
Here nothing else owns it. So this file implements the protocol documented in
`tinker_cookbook/rl/types.py` instead, and the budgets, the stop reasons and
the logging in `rl/rollout_runner.py` keep working.

    make arcade-up
    TINKER_API_KEY=... python interop/train_tinker.py \
        manifest=build/rel/arcade.json model_name=Qwen/Qwen3-1.7B

Against SkyRL serving the same API on your own GPUs, add
`base_url=http://localhost:8000`. That is the only difference, and SkyRL's
quickstart makes the same claim from its side.
"""
import asyncio
import logging
from collections.abc import Sequence
from datetime import datetime

import chz
import tinker
from tinker_cookbook import cli_utils, model_info, renderers
from tinker_cookbook.completers import StopCondition
from tinker_cookbook.rl import train
from tinker_cookbook.rl.types import (
    STOP_METRIC_PREFIX,
    Action,
    ActionExtra,
    Env,
    EnvGroupBuilder,
    Metrics,
    Observation,
    RLDataset,
    RLDatasetBuilder,
    StepResult,
    StopReason,
)
from tinker_cookbook.tokenizer_utils import get_tokenizer

# The framework-free core, the sibling file. It speaks HTTP and the WebSocket
# with the standard library alone. So this import costs nothing, and every
# network call below is a blocking one handed to a thread.
import openenv_text

logger = logging.getLogger(__name__)


# ---------------------------------------------------------------------------
# 1. The seam between the environment's text and the model's tokens.
# ---------------------------------------------------------------------------


class Seam:
    """One conversation, in both directions. Text in, tokens out, a reply back.

    An `Env` observation is a `tinker.ModelInput`, so a renderer is
    unavoidable. Confining it here is what keeps the rest of the file clear of
    it: no other class builds a prompt, reads a reply, or names a message role.

    One instance per episode, because it accumulates the conversation.

    A `Seam` that kept only the latest turn would also be correct. A
    text-profiled observation is the whole decision by contract, so the turns
    this one keeps add the model's own replies and nothing the environment
    withheld. That is the kind of change `ManifestGroupBuilder.make_seams`
    exists to make.
    """

    def __init__(self, renderer: renderers.Renderer) -> None:
        self.renderer = renderer
        self.messages: list[renderers.Message] = []

    def say(self, text: str) -> None:
        """Record what the environment said. `text` is its `input_text`, whole."""
        self.messages.append({"role": "user", "content": text})

    def read(self, action: Action) -> str:
        """Record what the model said, and return it as the text of a reply."""
        message, _termination = self.renderer.parse_response(action)
        self.messages.append(message)
        return renderers.get_text_content(message)

    def prompt(self) -> Observation:
        """The conversation so far, as the tokens the model is asked to continue.

        `build_generation_prompt` returns a `ModelInput` and not a tuple. The
        example at `rl/types.py:213` unpacks two values and is stale; the
        signature at `renderers/base.py:1603` is the one that compiles.
        """
        return self.renderer.build_generation_prompt(self.messages)

    @property
    def stop(self) -> StopCondition:
        return self.renderer.get_stop_sequences()


# ---------------------------------------------------------------------------
# 2. One episode.
# ---------------------------------------------------------------------------


class ManifestEnv(Env):
    """One episode against one server. Single-use, as `Env` requires.

    The episode's whole prompt is the observation's `input_text`, so this class
    has no prose of its own to be wrong about. `openenv_text` coerces the reply
    onto whichever action field `GET /schema` named, which is why nothing here
    knows the field is called `guess`, `answer` or `col`, or that two of those
    take a string and the third takes a number.
    """

    def __init__(self, spec: openenv_text.Spec, seed: int, difficulty: int,
                 seam: Seam, max_turns: int) -> None:
        self.spec = spec
        self.seed = seed
        self.difficulty = difficulty
        self.seam = seam
        self.max_turns = max_turns
        self.session: openenv_text.Session | None = None
        self.turns = 0

    async def initial_observation(self) -> tuple[Observation, StopCondition]:
        # `Session` blocks, because the core it lives in is standard library
        # only. A batch runs hundreds of episodes at once, so every call it
        # makes goes to a thread. An arcade step takes microseconds; the queue
        # in this loop is the sampler, not the environment.
        self.session = openenv_text.Session(self.spec, self.seed, self.difficulty)
        observation = await asyncio.to_thread(self.session.reset)
        self.seam.say(openenv_text.prompt_of(observation))
        return self.seam.prompt(), self.seam.stop

    async def step(self, action: Action, *, extra: ActionExtra | None = None) -> StepResult:
        # `extra` carries why sampling stopped. A reply the token budget cut
        # short arrives here like any other and is sent as it stands. The
        # environment scores replies, and repairing one would be inventing the
        # reward that follows it.
        del extra
        reply = self.seam.read(action)
        # A rollout hook may clear a stop reason and keep stepping a finished
        # episode (`rollout_runner.py:437`). The socket is closed by then, so
        # the episode ends again instead of being reopened behind the server.
        if self.session is None or self.session.done:
            return self._over(0.0, StopReason.COMPLETED)
        observation, reward, done = await asyncio.to_thread(self.session.step, reply)
        if self.session.forfeit is not None:
            # A COMPLETION THE EPISODE CANNOT GO ON FROM. `Session.step` already
            # scored it zero and ended the episode, and no reward is synthesized
            # for it: the field's declared default would be a legal move that
            # could score by luck. Two of them exist — a reply with nothing in
            # it to put on the action field, and an action the environment ran
            # and refused — and the cookbook has one stop reason for the first
            # and none for the second. PARSE_ERROR is exact for `Unparsed`;
            # TOOL_STOPPED is the nearest true thing for `Refused`, since the
            # environment is the only tool this `Env` has and it stopped. The
            # log line below carries the exact reason either way.
            reason = (StopReason.PARSE_ERROR
                      if isinstance(self.session.forfeit, openenv_text.Unparsed)
                      else StopReason.TOOL_STOPPED)
            return self._over(reward, reason, reply)
        self.turns += 1
        if done:
            return self._over(reward, StopReason.COMPLETED, reply)
        if self.turns >= self.max_turns:
            return self._over(reward, StopReason.MAX_TURNS, reply)
        self.seam.say(openenv_text.prompt_of(observation))
        return StepResult(
            reward=reward,
            episode_done=False,
            next_observation=self.seam.prompt(),
            next_stop_condition=self.seam.stop,
            logs={"reply": reply},
        )

    def close(self) -> None:
        """Release the socket. Idempotent: `cleanup` calls it after `step` did."""
        if self.session is not None:
            self.session.close()
            self.session = None

    def _over(self, reward: float, reason: StopReason, reply: str = "") -> StepResult:
        """The last step of the episode, whoever ended it.

        The one-hot `stop/<reason>` metric is the loop's own convention
        (`rl/types.py:75`). `rollout_runner.py:265` reads it back off this
        transition and mirrors it onto the trajectory.

        Nothing sums here. `TrajectoryGroup.get_total_rewards`
        (`rl/types.py:429`) already adds the per-step rewards up, so the
        environment's own running total is a log line and never a reward.
        """
        total = self.session.total if self.session is not None else 0.0
        steps = self.session.steps if self.session is not None else 0
        forfeit = self.session.forfeit if self.session is not None else None
        self.close()
        metrics: Metrics = {STOP_METRIC_PREFIX + reason: 1.0, "turns": float(self.turns)}
        return StepResult(
            reward=reward,
            episode_done=True,
            next_observation=tinker.ModelInput.empty(),
            next_stop_condition=self.seam.stop,
            metrics=metrics,
            logs={"env": self.spec.name, "seed": self.seed,
                  "difficulty": self.difficulty, "reply": reply,
                  "env_steps": steps, "env_return": total,
                  "forfeit": "" if forfeit is None else str(forfeit)},
        )


# ---------------------------------------------------------------------------
# 3. The group GRPO centres rewards across.
# ---------------------------------------------------------------------------


class ManifestGroupBuilder(EnvGroupBuilder):
    """`group_size` rollouts of ONE server at ONE seed and difficulty.

    Every member of the group meets the same task, so the spread inside the
    group is the model's and not the sampler's. That is what makes centring
    the rewards across it mean anything.

    Picklable, which `rl/types.py:322-328` states as a requirement and not a
    preference. A builder is serialized out to rollout workers, so this one
    holds names, ints, and the `Spec` — six strings and two flags, read off
    `GET /schema` once at startup. The renderer, the tokenizer and every socket
    are built in `make_envs`, on the far side of that boundary.
    """

    def __init__(self, spec: openenv_text.Spec, seed: int, difficulty: int,
                 group_size: int, renderer_name: str, model_name: str,
                 max_turns: int) -> None:
        self.spec = spec
        self.seed = seed
        self.difficulty = difficulty
        self.group_size = group_size
        self.renderer_name = renderer_name
        self.model_name = model_name
        self.max_turns = max_turns
        self.envs: list[ManifestEnv] = []

    def make_seams(self, count: int) -> list[Seam]:
        """The renderer, once per group, shared by every member's `Seam`.

        THIS IS THE SWAP POINT. Override it to frame the environment's text
        some other way: a system turn, a few-shot prefix, a renderer of your
        own. Nothing that speaks to a server has to move. `get_tokenizer`
        caches, so the cost of the call below is paid once per process.
        """
        tokenizer = get_tokenizer(self.model_name)
        renderer = renderers.get_renderer(self.renderer_name, tokenizer)
        return [Seam(renderer) for _ in range(count)]

    async def make_envs(self) -> Sequence[Env]:
        seams = self.make_seams(self.group_size)
        self.envs = [
            ManifestEnv(self.spec, self.seed, self.difficulty, seam, self.max_turns)
            for seam in seams
        ]
        return self.envs

    async def cleanup(self) -> None:
        """Close what `make_envs` opened, including sockets no `step` reached.

        A rollout that timed out or raised leaves its episode mid-flight, and
        the server holds a session slot until the socket goes. `cleanup` runs
        either way, which is why the close lives here as well as in `step`.
        """
        for env in self.envs:
            env.close()
        self.envs = []

    def logging_tags(self) -> list[str]:
        return [self.spec.name]


# ---------------------------------------------------------------------------
# 4. The dataset the training loop pulls batches from.
# ---------------------------------------------------------------------------


class ManifestDataset(RLDataset):
    """A batch is `batch_size` groups, each one server at one seed.

    The mixture is a lattice and not a draw. Member `j` of batch `i` is slot
    `i * batch_size + j`, and the slot alone picks the server, the seed and the
    difficulty. Two things follow that a random generator would not give. Any
    batch index replays exactly, with no generator state to carry. And every
    (server, difficulty) pair comes up the same number of times, so the mixture
    is balanced by construction rather than in expectation.
    """

    def __init__(self, specs: dict[str, openenv_text.Spec], batch_size: int,
                 group_size: int, renderer_name: str, model_name: str,
                 difficulties: list[int], max_turns: int, n_batches: int) -> None:
        self.specs = specs
        # Manifest order, never the order a flag typed them, so a slot names
        # the same server on every run. `interop/train_trl.py` picks under the
        # same rule; two shipped adapters should not have two orderings.
        self.names = list(specs)
        self.batch_size = batch_size
        self.group_size = group_size
        self.renderer_name = renderer_name
        self.model_name = model_name
        self.difficulties = difficulties
        self.max_turns = max_turns
        self.n_batches = n_batches

    def get_batch(self, index: int) -> Sequence[EnvGroupBuilder]:
        out = []
        for member in range(self.batch_size):
            slot = index * self.batch_size + member
            name = openenv_text.pick(self.names, slot)
            preset = (slot // len(self.names)) % len(self.difficulties)
            out.append(ManifestGroupBuilder(
                spec=self.specs[name],
                seed=slot,
                difficulty=self.difficulties[preset],
                group_size=self.group_size,
                renderer_name=self.renderer_name,
                model_name=self.model_name,
                max_turns=self.max_turns,
            ))
        return out

    def __len__(self) -> int:
        return self.n_batches


@chz.chz
class ManifestDatasetBuilder(RLDatasetBuilder):
    """Reads the manifest, asks every server what it is, and builds the dataset.

    Everything this holds is a string or an int, so it pickles. The schemas are
    fetched in `__call__`, which the loop awaits once at startup, and after
    that no group builder has a question left to ask the network.
    """

    model_name: str
    renderer_name: str
    manifest: str = openenv_text.DEFAULT_MANIFEST
    envs: str = ""
    difficulties: str = "1,2,3"
    group_size: int = 8
    batch_size: int = 32
    max_turns: int = 6
    n_batches: int = 500

    async def __call__(self) -> tuple[ManifestDataset, None]:
        manifest = openenv_text.load_manifest(self.manifest)
        kept = openenv_text.describe_all(manifest, text_only=True)
        # The drop is deliberate and it is not silent. An environment that
        # declares no `input_text` has no prompt this file could write for it,
        # and one whose action field is a type `openenv_text.COERCIONS` has no
        # rule for has nowhere this file could put a reply.
        dropped = [name for name in manifest if name not in kept]
        if dropped:
            logger.info("dropped, no %s or no coercion rule for the action "
                        "field: %s", openenv_text.TEXT_KEY,
                        ", ".join(sorted(dropped)))
        wanted = [name for name in self.envs.split(",") if name]
        if wanted:
            missing = [name for name in wanted if name not in kept]
            if missing:
                raise ValueError(
                    "envs=%s names %s, which %s does not offer playable. "
                    "It offers: %s." % (self.envs, ", ".join(missing),
                                        self.manifest, ", ".join(sorted(kept)))
                )
            kept = {name: spec for name, spec in kept.items() if name in wanted}
        if not kept:
            raise ValueError("%s named no playable server" % self.manifest)
        logger.info("training on %s", ", ".join(sorted(kept)))
        difficulties = [int(d) for d in self.difficulties.split(",") if d]
        return ManifestDataset(
            specs=kept,
            batch_size=self.batch_size,
            group_size=self.group_size,
            renderer_name=self.renderer_name,
            model_name=self.model_name,
            difficulties=difficulties,
            max_turns=self.max_turns,
            n_batches=self.n_batches,
        ), None


# ---------------------------------------------------------------------------
# 5. The run.
# ---------------------------------------------------------------------------


@chz.chz
class CLIConfig:
    model_name: str = "Qwen/Qwen3-1.7B"
    manifest: str = openenv_text.DEFAULT_MANIFEST
    # Unset is Thinking Machines' hosted service. A URL is anything else
    # serving the same API, SkyRL's `skyrl.tinker.api` included.
    base_url: str | None = None
    renderer_name: str | None = None

    envs: str = ""
    difficulties: str = "1,2,3"
    # A conformant environment does not publish its episode length, so this is
    # the one number about the environments that has to be typed by hand.
    max_turns: int = 6

    group_size: int = 8
    # groups_per_batch * group_size episodes are in flight at once, and each one
    # holds a session on its server. It is the number to match `--max-sessions`
    # against, on every server in the manifest.
    groups_per_batch: int = 32
    n_batches: int = 500

    learning_rate: float = 4e-5
    max_tokens: int = 256
    lora_rank: int = 32
    max_steps: int | None = None

    log_path: str | None = None
    eval_every: int = 0
    save_every: int = 20
    wandb_project: str | None = None
    wandb_name: str | None = None
    behavior_if_log_dir_exists: cli_utils.LogdirBehavior = "ask"


async def cli_main(cli_config: CLIConfig) -> None:
    renderer_name = cli_config.renderer_name or model_info.get_recommended_renderer_name(
        cli_config.model_name
    )
    stamp = datetime.now().strftime("%Y-%m-%d-%H-%M")
    run_name = "openenv_%s_g%d_b%d_%s" % (
        cli_config.model_name.replace("/", "-"),
        cli_config.group_size,
        cli_config.groups_per_batch,
        stamp,
    )
    log_path = cli_config.log_path or "/tmp/tinker-examples/openenv_text/%s" % run_name
    cli_utils.check_log_dir(log_path,
                            behavior_if_exists=cli_config.behavior_if_log_dir_exists)

    dataset_builder = ManifestDatasetBuilder(
        model_name=cli_config.model_name,
        renderer_name=renderer_name,
        manifest=cli_config.manifest,
        envs=cli_config.envs,
        difficulties=cli_config.difficulties,
        group_size=cli_config.group_size,
        batch_size=cli_config.groups_per_batch,
        max_turns=cli_config.max_turns,
        n_batches=cli_config.n_batches,
    )

    config = train.Config(
        learning_rate=cli_config.learning_rate,
        dataset_builder=dataset_builder,
        model_name=cli_config.model_name,
        recipe_name="openenv_text",
        max_tokens=cli_config.max_tokens,
        log_path=log_path,
        renderer_name=renderer_name,
        lora_rank=cli_config.lora_rank,
        eval_every=cli_config.eval_every,
        save_every=cli_config.save_every,
        wandb_project=cli_config.wandb_project,
        wandb_name=cli_config.wandb_name or run_name,
        max_steps=cli_config.max_steps,
        base_url=cli_config.base_url,
    )
    await train.main(config)


if __name__ == "__main__":
    asyncio.run(cli_main(chz.entrypoint(CLIConfig)))
