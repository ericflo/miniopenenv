"""An environment whose reward is bool / int / float / None by turn.

Exists solely to capture the HTTP-vs-WS reward divergence as OBSERVED BYTES.
The counter env used for the main corpus always returns float(total), so it can
never exhibit the int/bool passthrough that PROTOCOL.md 4.3 documents.
"""
from typing import Optional
from openenv.core.env_server.interfaces import Environment
from openenv.core.env_server.types import Action, Observation, State


class RewardAction(Action):
    kind: str = "null"


class RewardObservation(Observation):
    kind: str = ""


class RewardState(State):
    pass


REWARDS = {"null": None, "bool_true": True, "bool_false": False,
           "int": 3, "int_zero": 0, "float": 1.5, "float_int": 2.0}


class RewardEnvironment(Environment):
    SUPPORTS_CONCURRENT_SESSIONS = True

    def __init__(self):
        super().__init__()
        self._n = 0

    def reset(self, seed=None, episode_id=None, **kw):
        self._n = 0
        return RewardObservation(kind="reset", reward=None, done=False)

    def step(self, action):
        self._n += 1
        return RewardObservation(kind=action.kind,
                                 reward=REWARDS.get(action.kind),
                                 done=False)

    @property
    def state(self):
        return RewardState(episode_id="rw", step_count=self._n)


from openenv.core.env_server.http_server import create_app  # noqa: E402

app = create_app(RewardEnvironment, RewardAction, RewardObservation,
                 env_name="reward_env")
