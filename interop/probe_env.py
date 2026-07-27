"""Minimal OpenEnv environment used only to capture ground-truth wire traffic."""
from typing import Optional
from openenv.core.env_server.interfaces import Environment
from openenv.core.env_server.types import Action, Observation, State


class CounterAction(Action):
    amount: int = 1
    note: str = ""


class CounterObservation(Observation):
    total: int = 0
    last_note: str = ""


class CounterState(State):
    total: int = 0


class CounterEnvironment(Environment):
    SUPPORTS_CONCURRENT_SESSIONS = True

    def __init__(self):
        super().__init__()
        self._total = 0
        self._steps = 0
        self._episode_id: Optional[str] = None

    def reset(self, seed=None, episode_id=None, **kwargs):
        self._total = 0
        self._steps = 0
        self._episode_id = episode_id or "ep-fixed"
        return CounterObservation(total=0, last_note="reset", done=False, reward=None)

    def step(self, action):
        self._total += action.amount
        self._steps += 1
        done = self._total >= 3
        return CounterObservation(
            total=self._total,
            last_note=action.note,
            done=done,
            reward=float(self._total),
            metadata={"steps": self._steps},
        )

    @property
    def state(self):
        return CounterState(episode_id=self._episode_id, step_count=self._steps, total=self._total)


from openenv.core.env_server.http_server import create_app  # noqa: E402

app = create_app(CounterEnvironment, CounterAction, CounterObservation, env_name="counter_env")
