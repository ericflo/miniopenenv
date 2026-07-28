"""BRANCH 3: an environment with `mcp_server` and no `mcp_client` — port 8906.

WHAT THIS IS      The only server in this repository whose `POST /mcp` bytes
                  are OpenEnv's own decisions and nothing else. It exists so the
                  corpus can pin the shape `MCP-STORY.md §2.5` says this project
                  emits on the agent door, captured from the reference's own
                  dispatcher rather than asserted from its source.
WHAT THIS IS NOT  A FastMCP server. There is no `import fastmcp` in this file
                  and no FastMCP object in the process. That is the load-bearing
                  property: it proves the three-key camelCase shape at
                  `http_server.py:945-958` is reachable with no third-party
                  model anywhere in the answer.

HOW THE DISPATCHER GETS HERE (`http_server.py`, in source order):

  :897  `mcp_client is None and mcp_server is None` -> the step-door fallback,
        or `-32603 "Environment does not support MCP"`.   NOT US: we set one.
  :925  `if mcp_client:` -> `mcp.types.Tool.model_dump()`, nine keys, camelCase,
        FastMCP artefacts and all.                        NOT US: we set none.
  :945  `if mcp_server:` -> a hand-built dict, exactly three keys:
            {"name": tool.name,
             "description": tool.description or "",
             "inputSchema": tool.parameters or {}}        <- THIS ONE.

`MCPEnvironment.__init__` (`mcp_environment.py:189-190`) sets BOTH attributes,
and `if mcp_client:` is tested first, so no SHIPPED environment can reach :945.
Setting only `mcp_server` is the whole trick, and it is legal: the dispatcher
reads the attribute, never the type.

DUCK TYPING, AND EXACTLY HOW MUCH OF IT IS NEEDED. `get_server_tools`
(`mcp_environment.py:87-103`) asks for `get_tools()` and takes the dict it
returns; `:1013-1017` reads `.fn` off the value and calls it with `**arguments`;
`:948-953` reads `.name`, `.description`, `.parameters`. Five attributes and one
method — that is the entire contract FastMCP satisfies here, and `_Tool` below
satisfies the same one in nine lines.

THE ONE-HOUR TRAP, RECORDED SO NOBODY PAYS IT TWICE. `get_tools()` MUST be a
coroutine. `mcp_environment.py:96` calls `run_async_safely(mcp_server.get_tools())`,
and a synchronous method makes EVERY `/mcp` method answer
`-32603 "a coroutine was expected"` — which is indistinguishable from branch 3
being unreachable.

WHAT THE TWO TOOLS ARE FOR. `bump` carries a schema with a `title` key and a
`default`, so the capture shows `inputSchema` is `tool.parameters` VERBATIM —
whatever `src/proto/schema.c` emits is a legal value there. `cat` carries
neither a description nor a schema, so the capture shows the `or ""` and the
`or {}` at `:951-952`: a missing description publishes an empty string and a
missing schema publishes an empty object, rather than either key being omitted.
That is `WART-28`, measured rather than reasoned.

  cd reference/OpenEnv && PYTHONPATH=src:../../interop \\
    .venv-oe/bin/python -m uvicorn mcp_srvonly_env:app --host 127.0.0.1 --port 8906
"""

from typing import Any, Dict, Optional

from openenv.core.env_server.http_server import create_app
from openenv.core.env_server.interfaces import Environment
from openenv.core.env_server.types import Action, Observation, State


class _Tool:
    """The five attributes `http_server.py` reads off a tool. Nothing else."""

    def __init__(self, name: str, description: Optional[str],
                 parameters: Optional[Dict[str, Any]], fn: Any):
        self.name = name
        self.description = description   # None -> "" on the wire  (:951)
        self.parameters = parameters     # None -> {} on the wire  (:952)
        self.fn = fn                     # called as fn(**arguments) (:1013)


def _bump(amount: int = 1) -> int:
    """Deliberately unvalidated: `{"amount": "seven"}` returns "sevenseven".

    Python's `*` does that, and nothing between the socket and here checks the
    published `"type": "integer"` — which is `GAP-21`, and which is why this
    function multiplies rather than adds.
    """
    return amount * 2


def _cat() -> str:
    return "meow"


class _BareServer:
    """A stand-in for FastMCP that imports nothing and inherits from nothing."""

    async def get_tools(self) -> Dict[str, _Tool]:
        return {
            "bump": _Tool(
                "bump",
                "Double the amount.",
                # Key order preserved on the wire exactly as written here — it
                # is NOT the ASCII order a pydantic model would produce, and
                # that difference is the evidence that this value is copied
                # rather than regenerated.
                {"additionalProperties": False,
                 "properties": {"amount": {"type": "integer",
                                           "description": "How much",
                                           "default": 1,
                                           "title": "Amount"}},
                 "type": "object"},
                _bump,
            ),
            "cat": _Tool("cat", None, None, _cat),
        }


class SrvOnlyAction(Action):
    amount: int = 1


class SrvOnlyObservation(Observation):
    total: int = 0


class SrvOnlyEnvironment(Environment):
    """An ordinary environment that happens to declare `mcp_server`.

    Note what is ABSENT and must stay absent: `self.mcp_client`. The dispatcher
    reads it with `getattr(env, "mcp_client", None)`, so adding it — even as
    `None` — is harmless, but assigning any truthy value moves every answer
    below to branch 2 and the capture stops being about OpenEnv.
    """

    SUPPORTS_CONCURRENT_SESSIONS = True

    def __init__(self) -> None:
        super().__init__()
        self.mcp_server = _BareServer()
        self._n = 0

    def reset(self, seed=None, episode_id=None, **kwargs) -> Observation:
        self._n = 0
        return SrvOnlyObservation(total=0, reward=None, done=False)

    def step(self, action) -> Observation:
        self._n += 1
        return SrvOnlyObservation(total=self._n, reward=None, done=False)

    @property
    def state(self) -> State:
        # Fixed episode id, like probe_env.py: a UUID here would make the
        # corpus differ from itself on every re-capture.
        return State(episode_id="srvonly", step_count=self._n)


app = create_app(SrvOnlyEnvironment, SrvOnlyAction, SrvOnlyObservation,
                 env_name="srvonly_env")
