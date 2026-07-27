"""Drive an OpenEnv server with the REAL upstream Python client.

Usage: interop_client.py [base_url]
Points at 127.0.0.1:8901 by default. Later this gets pointed at the C server
to prove byte-level interoperability.
"""
import sys
from typing import Any, Dict
from openenv.core.client_types import StepResult
from openenv.core.env_client import EnvClient
from openenv.core.env_server.types import Action, Observation, State


class CounterAction(Action):
    amount: int = 1
    note: str = ""


class CounterObservation(Observation):
    total: int = 0
    last_note: str = ""


class CounterState(State):
    total: int = 0


class CounterEnv(EnvClient[CounterAction, CounterObservation, CounterState]):
    def _step_payload(self, action: CounterAction) -> Dict[str, Any]:
        return {"amount": action.amount, "note": action.note}

    def _parse_result(self, payload: Dict[str, Any]) -> StepResult[CounterObservation]:
        obs = payload.get("observation", {})
        return StepResult(
            observation=CounterObservation(
                total=obs.get("total", 0),
                last_note=obs.get("last_note", ""),
                done=payload.get("done", False),
                reward=payload.get("reward"),
                metadata=obs.get("metadata", {}),
            ),
            reward=payload.get("reward"),
            done=payload.get("done", False),
            metadata=payload.get("metadata"),
        )

    def _parse_state(self, payload: Dict[str, Any]) -> CounterState:
        return CounterState(**payload)


url = sys.argv[1] if len(sys.argv) > 1 else "http://127.0.0.1:8901"
with CounterEnv(base_url=url).sync() as env:
    r = env.reset()
    print(f"reset  -> total={r.observation.total} reward={r.reward} done={r.done}")
    for i in range(3):
        r = env.step(CounterAction(amount=2, note=f"s{i}"))
        print(f"step{i}  -> total={r.observation.total} reward={r.reward} done={r.done} meta={r.metadata}")
    s = env.state()
    print(f"state  -> episode_id={s.episode_id} step_count={s.step_count} total={s.total}")
print("INTEROP OK")
