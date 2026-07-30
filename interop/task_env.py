"""A reference environment WITH a task provider, for capturing the Task API.

Exists solely to record the Task API's SUCCESS shapes as observed bytes. Every
environment this project ships answers the six Task API routes with 501 (a
conforming answer — the route is registered, the provider is absent), and the
corpus already holds that 501 from `interop/probe_env.py` on 8901. What it could
never hold is what the reference emits when a provider IS present, because none
of our launchers declares one. This module is that provider.

It is the reference's own `TaskProvider` protocol (interfaces.py:80-112), the
five optional methods a dataset-backed environment defines, served by the
reference's own `create_app`. The bytes it produces are therefore OpenEnv's own
Task API end to end — no third-party library shapes them — which is why the
divergence they pin (we DECLINE to implement providers; see NEXT item 24) is a
REFUSED and not an UNREPRODUCIBLE.

Two facts are captured here that the reference source states but no shipped env
emits:

  * `_normalize_split` (http_server.py:1070-1080). `list_splits` returns bare
    strings; the SERVER wraps each as `{"name","type"}`, and a split whose name
    is not one of {train, validation, test} is silently typed "validation". So
    `holdout` below comes back `{"name":"holdout","type":"validation"}` — the
    wart, as bytes.
  * the undocumented 400 "Invalid task index" (http_server.py:1094-1098). A
    provider that raises `IndexError` for an out-of-range index is turned into a
    400 by `_call_task_method`; without a provider that path is unreachable (the
    501 wins first), so only a provider env can produce it.

The task specs are tiny dicts, deterministic, and side-effect-free — the
provider contract requires the methods be callable on a freshly constructed
instance, because the HTTP route builds a short-lived one per call.
"""
from typing import Any, List, Optional

from openenv.core.env_server.interfaces import Environment
from openenv.core.env_server.types import Action, Observation, State


class TaskAction(Action):
    answer: str = ""


class TaskObservation(Observation):
    prompt: str = ""


class TaskState(State):
    pass


# Deterministic, tiny task specs. Keyed by split. "holdout" is present ONLY to
# drive _normalize_split's fallback branch — it has one task so the range and
# index routes have something to return there too.
_TASKS = {
    "train": [
        {"id": 0, "prompt": "1 + 1", "answer": "2"},
        {"id": 1, "prompt": "2 + 2", "answer": "4"},
        {"id": 2, "prompt": "3 + 3", "answer": "6"},
    ],
    "test": [
        {"id": 0, "prompt": "10 + 10", "answer": "20"},
        {"id": 1, "prompt": "20 + 20", "answer": "40"},
    ],
    "holdout": [
        {"id": 0, "prompt": "hidden", "answer": "?"},
    ],
}


class TaskEnvironment(Environment):
    SUPPORTS_CONCURRENT_SESSIONS = True

    def __init__(self):
        super().__init__()
        self._prompt = ""

    def reset(self, seed=None, episode_id=None, **kwargs):
        self._prompt = _TASKS["train"][0]["prompt"]
        return TaskObservation(prompt=self._prompt, reward=None, done=False)

    def step(self, action):
        return TaskObservation(prompt=self._prompt, reward=0.0, done=True)

    @property
    def state(self):
        return TaskState(episode_id="task", step_count=0)

    # --- the TaskProvider protocol (interfaces.py:80-112) -------------------
    #
    # list_splits returns BARE STRINGS on purpose: the server's _normalize_split
    # is what turns them into {"name","type"} objects, and typing "holdout" as
    # "validation" is the wart this env exists to capture.
    def list_splits(self) -> List[str]:
        return ["train", "test", "holdout"]

    def list_tasks(self, split: str) -> List[Any]:
        return list(_TASKS[split])

    def num_tasks(self, split: str) -> int:
        return len(_TASKS[split])

    def get_task(self, split: str, index: int) -> Any:
        # An out-of-range index raises IndexError, which _call_task_method
        # (http_server.py:1094-1098) turns into 400 "Invalid task index". A
        # negative index is Python-legal (wraps), so only the high end is a 400.
        tasks = _TASKS[split]
        if index < 0 or index >= len(tasks):
            raise IndexError(index)
        return tasks[index]

    def get_task_range(
        self,
        split: str,
        start: Optional[int] = None,
        stop: Optional[int] = None,
    ) -> List[Any]:
        return _TASKS[split][start:stop]


from openenv.core.env_server.http_server import create_app  # noqa: E402

app = create_app(TaskEnvironment, TaskAction, TaskObservation, env_name="task_env")
