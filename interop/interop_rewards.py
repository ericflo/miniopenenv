"""Drive envs/rewards.c with the REAL upstream Python client, one reward kind
per step, and check the JSON *type* of each reward — not just its value.

Usage: interop_rewards.py [base_url]

WHY THIS EXISTS, and why it is not just interop_client.py with a different
action. `reward` is one wire field with four JSON types, and PROTOCOL.md 4.3
records that the two transports disagree about it: POST /step coerces the value
through `StepResponse.reward: Optional[float]`, while WS /ws passes
`Observation.reward: bool | int | float | None` through untouched. The counter
environment always returns float(total), so no run of interop_client.py can
ever exercise that. This one returns a reward of each type on request.

`EnvClient` speaks WebSocket, so this is the passthrough side of the
divergence: the client should receive `True`, `3` and `1.5` as a bool, an int
and a float respectively.

The type check is the entire point. In Python `True == 1` and `3 == 3.0`, so an
assertion written as `reward == 1` passes for all three of `True`, `1` and
`1.0` and proves nothing about what our server actually put on the wire. Every
row below therefore pins `type(reward)` as well, which is the only way to tell
`true` from `1` from `1.0` once JSON has been parsed. `StepResult` is a plain
dataclass, so nothing between the socket and this assertion re-coerces the
value -- what json.loads produced is what we compare.
"""
import sys
from typing import Any, Dict

from openenv.core.client_types import StepResult
from openenv.core.env_client import EnvClient
from openenv.core.env_server.types import Action, Observation, State


class RewardAction(Action):
    kind: str = "null"


class RewardObservation(Observation):
    kind: str = ""


class RewardState(State):
    pass


class RewardEnv(EnvClient[RewardAction, RewardObservation, RewardState]):
    def _step_payload(self, action: RewardAction) -> Dict[str, Any]:
        return {"kind": action.kind}

    def _parse_result(self, payload: Dict[str, Any]) -> StepResult[RewardObservation]:
        obs = payload.get("observation", {})
        return StepResult(
            # NOTE: the reward is read off the RAW payload, not out of the
            # RewardObservation we build beside it. `Observation.reward` is
            # declared `bool | int | float | None`, so pydantic would preserve
            # the type here too -- but StepResult is the value this script
            # asserts on, and taking it straight from the parsed JSON keeps the
            # assertion honest about which layer is being tested.
            observation=RewardObservation(
                kind=obs.get("kind", ""),
                done=payload.get("done", False),
                reward=payload.get("reward"),
                metadata=obs.get("metadata", {}),
            ),
            reward=payload.get("reward"),
            done=payload.get("done", False),
            metadata=payload.get("metadata"),
        )

    def _parse_state(self, payload: Dict[str, Any]) -> RewardState:
        return RewardState(**payload)


# kind -> (expected value, expected Python type). This is the WS column of the
# table in envs/rewards.c, which was itself captured from the live reference.
EXPECT = [
    ("null", None, type(None)),
    ("bool_true", True, bool),
    ("bool_false", False, bool),
    ("int", 3, int),
    ("int_zero", 0, int),
    ("float", 1.5, float),
    ("float_int", 2.0, float),
    ("unknown_kind", None, type(None)),  # REWARDS.get(...) -> None, not an error
]

url = sys.argv[1] if len(sys.argv) > 1 else "http://127.0.0.1:8905"
failures = []

with RewardEnv(base_url=url).sync() as env:
    r = env.reset()
    print(f"reset  -> kind={r.observation.kind!r} reward={r.reward!r} done={r.done}")

    for kind, want_value, want_type in EXPECT:
        r = env.step(RewardAction(kind=kind))
        got = r.reward
        ok = type(got) is want_type and got == want_value
        print(
            f"step {kind:<13} -> kind={r.observation.kind!r:<15} "
            f"reward={got!r:<6} type={type(got).__name__:<9} "
            f"{'ok' if ok else 'MISMATCH'}"
        )
        if not ok:
            failures.append(
                f"{kind}: got {got!r} ({type(got).__name__}), "
                f"want {want_value!r} ({want_type.__name__})"
            )

    s = env.state()
    print(f"state  -> episode_id={s.episode_id} step_count={s.step_count}")
    if s.episode_id != "rw":
        failures.append(f"state.episode_id: got {s.episode_id!r}, want 'rw'")
    if s.step_count != len(EXPECT):
        failures.append(f"state.step_count: got {s.step_count}, want {len(EXPECT)}")

if failures:
    print()
    for f in failures:
        print(f"FAIL {f}")
    sys.exit(1)

print("INTEROP REWARDS OK")
