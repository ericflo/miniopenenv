"""arcade/bandit.c, ported line for line onto the REFERENCE server stack.

WHY THIS FILE EXISTS. `arcade/train.c` prints a steps/s figure, and a figure
with nothing beside it is a number, not a measurement. The comparison the
arcade page wants is the same game, over the same protocol, driven by the same
client, served by two implementations — so this is that same game on upstream's
own machinery: their `create_app`, their FastAPI routing, their pydantic
validation, their WebSocket session handling, under uvicorn.

WHY NOT THE REFERENCE'S OWN snake_env, WHICH WOULD BE THE OBVIOUS CHOICE. It
imports `marlenv`, which pulls in `gym` and `numpy`, and the interop virtualenv
is pinned byte for byte against the corpus in tests/fixtures — tools/interop.sh
FAILS rather than skips when a pinned version moves, because a byte diff graded
against different libraries reports upstream's change as our regression. Adding
a physics stack to that venv to obtain one throughput number is a bad trade.
This is the same trade made the other way: an environment small enough to be
obviously identical to ours, on machinery that is entirely theirs.

THE PORT IS EXACT AND HAS TO BE. splitmix64 with 64-bit wrap, the ladder
0.05 + 0.10*i, Fisher-Yates walking down from the top, and the payout drawn as
`unit() < p[arm]` — every one of those is IEEE-754 double arithmetic on both
sides, so the same seed deals the same machine and pays the same coins in the
same order. A deterministic trainer therefore takes the same actions against
both servers and prints the same curve; if it ever does not, this port has
drifted and the comparison is void. tools/interop.sh checks exactly that.

Run it the way the recording does:
    PYTHONPATH=src:$ROOT/interop .venv-oe/bin/python -m uvicorn bandit_env:app \
        --host 127.0.0.1 --port 8811 --log-level warning
"""
from typing import Optional

from openenv.core.env_server.interfaces import Environment
from openenv.core.env_server.types import Action, Observation, State

ARMS = 10
PULLS = 100
MASK = 0xFFFFFFFFFFFFFFFF


class BanditAction(Action):
    arm: int


class BanditObservation(Observation):
    pulls: int = 0
    last_arm: int = -1
    last_payout: float = 0.0


class BanditState(State):
    winnings: int = 0


def _splitmix64(s: int) -> tuple:
    """Returns (new_state, output). The six lines every arcade file carries."""
    s = (s + 0x9E3779B97F4A7C15) & MASK
    z = s
    z = ((z ^ (z >> 30)) * 0xBF58476D1CE4E5B9) & MASK
    z = ((z ^ (z >> 27)) * 0x94D049BB133111EB) & MASK
    return s, z ^ (z >> 31)


class BanditEnvironment(Environment):
    """Ten arms, a shuffled ladder, a hundred pulls. The C file's twin.

    The class name is load-bearing: the reference derives GET /metadata's
    `name` from it, and `train bandit` refuses a server whose name is not
    `BanditEnvironment` before it opens a socket.
    """

    SUPPORTS_CONCURRENT_SESSIONS = True

    def __init__(self) -> None:
        super().__init__()
        self._deal(0)

    def _random(self) -> int:
        self._rng, out = _splitmix64(self._rng)
        return out

    def _unit(self) -> float:
        return (self._random() >> 11) / 9007199254740992.0

    def _deal(self, seed: int) -> None:
        self._rng = seed & MASK
        self._payout = [0.05 + 0.10 * i for i in range(ARMS)]
        for i in range(ARMS - 1, 0, -1):
            j = self._random() % (i + 1)
            self._payout[i], self._payout[j] = self._payout[j], self._payout[i]
        self._pulls = 0
        self._last_arm = -1
        self._last_payout = 0.0
        self._winnings = 0
        self._over = False
        self._steps = 0

    def _observe(self, reward, done: bool) -> BanditObservation:
        return BanditObservation(
            pulls=self._pulls,
            last_arm=self._last_arm,
            last_payout=self._last_payout,
            reward=reward,
            done=done,
        )

    def reset(self, seed: Optional[int] = None, **kwargs) -> BanditObservation:
        self._deal(0 if seed is None else int(seed))
        return self._observe(None, False)

    def step(self, action: BanditAction) -> BanditObservation:
        arm = int(action.arm)
        if arm < 0 or arm >= ARMS:
            raise ValueError(f"arm {arm} is outside 0..{ARMS - 1}")
        self._steps += 1
        if self._over:
            # The terminal observation, unchanged, with a null reward — the C
            # file's GAP-02 behaviour, so a trainer that forgot to reset draws
            # a flat line here too.
            return self._observe(None, True)
        paid = 1 if self._unit() < self._payout[arm] else 0
        self._last_arm = arm
        self._last_payout = float(paid)
        self._pulls += 1
        self._winnings += paid
        self._over = self._pulls >= PULLS
        return self._observe(paid, self._over)

    @property
    def state(self) -> BanditState:
        return BanditState(
            episode_id=None, step_count=self._steps, winnings=self._winnings
        )


from openenv.core.env_server.http_server import create_app  # noqa: E402

app = create_app(
    BanditEnvironment, BanditAction, BanditObservation, env_name="bandit_env"
)
