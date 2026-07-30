"""Train arcade/bandit.c with the REAL upstream Python client.

Every other script in this directory asks the reference client whether our
server ANSWERS. This one asks whether our server can be LEARNED FROM: the
judge is not a byte comparison, it is whether epsilon-greedy running inside
`openenv.core.env_client.EnvClient` — upstream's client, its WebSocket library,
its pydantic models — comes out of a few thousand pulls holding a better arm
than it started with.

The algorithm is the smallest one there is and it is written out in full below,
because the point of this file is that NOTHING about it is ours: a table of ten
running means, a coin flip against epsilon, and the argmax. The environment is
`arcade/bandit.c`, which knows nothing about Python, and the only thing the two
share is JSON on a socket.

The ladder is 0.05, 0.15 ... 0.95 shuffled by the reset seed — that is the
env's own published description, not a secret this file was let in on — so a
learner that ends up pulling an arm worth 0.85 or 0.95 has found the top of it.

Usage: train_bandit.py [base_url] [visits]
Exit status 0 and a final `INTEROP TRAIN OK` when the run learned; 1 otherwise.
"""
import sys
import time
from typing import Any, Dict

from openenv.core.client_types import StepResult
from openenv.core.env_client import EnvClient
from openenv.core.env_server.types import Action, Observation, State

PULLS = 100  # the env ends an episode here
ARMS = 10
EPS = 0.10
BUCKETS = 10


class BanditAction(Action):
    arm: int = 0


class BanditObservation(Observation):
    pulls: int = 0
    last_arm: int = -1
    last_payout: float = 0.0


class BanditState(State):
    winnings: int = 0


class BanditEnv(EnvClient[BanditAction, BanditObservation, BanditState]):
    def _step_payload(self, action: BanditAction) -> Dict[str, Any]:
        return {"arm": action.arm}

    def _parse_result(self, payload: Dict[str, Any]) -> StepResult[BanditObservation]:
        obs = payload.get("observation", {})
        return StepResult(
            observation=BanditObservation(
                pulls=obs.get("pulls", 0),
                last_arm=obs.get("last_arm", -1),
                last_payout=obs.get("last_payout", 0.0),
                done=payload.get("done", False),
                reward=payload.get("reward"),
                metadata=obs.get("metadata", {}),
            ),
            reward=payload.get("reward"),
            done=payload.get("done", False),
            metadata=payload.get("metadata"),
        )

    def _parse_state(self, payload: Dict[str, Any]) -> BanditState:
        return BanditState(**payload)


class Rng:
    """splitmix64, the arcade's generator, so this run is reproducible too.

    `random` is banned repository-wide and a trainer whose exploration comes
    out of the system clock cannot be re-run by whoever reads the transcript.
    """

    def __init__(self, seed: int) -> None:
        self.s = seed & 0xFFFFFFFFFFFFFFFF

    def next(self) -> int:
        self.s = (self.s + 0x9E3779B97F4A7C15) & 0xFFFFFFFFFFFFFFFF
        z = self.s
        z = ((z ^ (z >> 30)) * 0xBF58476D1CE4E5B9) & 0xFFFFFFFFFFFFFFFF
        z = ((z ^ (z >> 27)) * 0x94D049BB133111EB) & 0xFFFFFFFFFFFFFFFF
        return z ^ (z >> 31)

    def unit(self) -> float:
        return (self.next() >> 11) / 9007199254740992.0

    def below(self, n: int) -> int:
        return self.next() % n


def eps_greedy(q, eps: float, rng: Rng) -> int:
    if rng.unit() < eps:
        return rng.below(ARMS)
    best = max(q)
    ties = [i for i, v in enumerate(q) if v == best]
    return ties[rng.below(len(ties))]


def main() -> int:
    url = sys.argv[1] if len(sys.argv) > 1 else "http://127.0.0.1:8801"
    visits = int(sys.argv[2]) if len(sys.argv) > 2 else 40
    seed = 7

    rng = Rng(seed)
    bucket_sum = [0.0] * BUCKETS
    bucket_n = [0] * BUCKETS
    favourite_rate = 0.0
    steps = 0

    started = time.monotonic()
    with BanditEnv(base_url=url).sync() as env:
        for visit in range(visits):
            # A fresh player on a fresh machine, exactly as arcade/train.c
            # runs it: the learning to look for is inside one hundred pulls.
            env.reset(seed=seed + visit)
            q = [0.0] * ARMS
            pulls = [0] * ARMS
            for pull in range(PULLS):
                arm = eps_greedy(q, EPS, rng)
                r = env.step(BanditAction(arm=arm))
                paid = float(r.reward or 0.0)
                pulls[arm] += 1
                q[arm] += (paid - q[arm]) / pulls[arm]
                b = pull * BUCKETS // PULLS
                bucket_sum[b] += paid
                bucket_n[b] += 1
                steps += 1
                if r.done:
                    break
            fond = max(range(ARMS), key=lambda i: pulls[i])
            favourite_rate += (q[fond] - favourite_rate) / (visit + 1)
    secs = time.monotonic() - started

    avg = [bucket_sum[b] / bucket_n[b] if bucket_n[b] else 0.0 for b in range(BUCKETS)]
    print(f"upstream EnvClient -> {url}")
    print(f"{visits} visits of {PULLS} pulls, epsilon-greedy eps {EPS:.2f}, seed {seed}")
    for b in range(BUCKETS):
        lo = b * PULLS // BUCKETS + 1
        hi = (b + 1) * PULLS // BUCKETS
        bar = "#" * int(round(40 * avg[b]))
        print(f"pulls {lo:4d}-{hi:4d}  {avg[b]:5.2f}  {bar}")
    print(
        f"{steps} steps in {secs:.1f} s "
        f"({steps / secs:.0f} steps/s through the Python client)"
    )
    print(f"first ten pulls {avg[0]:.2f}, last ten {avg[-1]:.2f}, "
          f"favourite arm paid {favourite_rate:.2f}")

    # THE ASSERTIONS, AND WHY THESE THREE. A learner that never learned sits at
    # the ladder's mean of 0.50 forever, so the first is that the end of a visit
    # pays better than its start; the second is that it is not a wobble; and the
    # third is that the arm it kept coming back to is one of the ladder's top
    # rungs (0.85 and 0.95) rather than a middling one it never questioned.
    problems = []
    if avg[-1] <= avg[0]:
        problems.append(f"last ten pulls {avg[-1]:.2f} did not beat the first {avg[0]:.2f}")
    if avg[-1] - avg[0] < 0.10:
        problems.append(f"the rise {avg[-1] - avg[0]:.2f} is under 0.10")
    if favourite_rate < 0.75:
        problems.append(f"favourite arm paid {favourite_rate:.2f}, under 0.75")
    if problems:
        for p in problems:
            print(f"INTEROP TRAIN FAILED: {p}")
        return 1
    print("INTEROP TRAIN OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
