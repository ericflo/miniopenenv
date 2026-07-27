"""Measure the frame cap a real upstream client actually meets.

WHY THIS EXISTS. src/wire/limits.h caps a single INBOUND frame at a server at
256 KiB, against the reference's 16 MiB. That divergence used to be documented
with a mitigation — "nothing loses a message over it, a large message simply
arrives as continuation fragments" — which is false: nothing in the protocol
asks a sender to fragment and neither `websockets` nor uvicorn ever does. So the
mitigation depended on a behaviour no real peer has, and a capture could not
have caught it, because a capture is a fossil and this is a question you have to
ask a live peer.

WHAT IT DOES. Steps the GENUINE upstream `EnvClient` with a `note` of a given
size and prints one line per size saying what happened. Run it against both
servers and the difference is the divergence, measured rather than asserted.

    interop_bigframe.py BASE_URL [size_kb ...]

Prints `SIZE ok` or `SIZE closed` per size, then `BIGFRAME DONE`.
Exit status is 0 whatever the servers do: this script MEASURES, and
tools/interop.sh decides whether the measurement is the expected one.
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
sizes = [int(a) for a in sys.argv[2:]] or [100, 300]

for kb in sizes:
    # One fresh session per size. The failure being measured CLOSES the socket,
    # so a shared session would report every size after the first as closed for
    # a reason that has nothing to do with its own size.
    note = "x" * (kb * 1000)
    try:
        with CounterEnv(base_url=url).sync() as env:
            env.reset()
            r = env.step(CounterAction(amount=1, note=note))
            got = len(r.observation.last_note)
            print(f"{kb}KB ok echoed={got}")
    except Exception as exc:  # noqa: BLE001 - the class of failure IS the result
        print(f"{kb}KB closed {type(exc).__name__}: {str(exc)[:120]}")

print("BIGFRAME DONE")
