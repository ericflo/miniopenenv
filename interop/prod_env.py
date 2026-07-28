"""The counter environment registered in PRODUCTION mode — corpus port 8903.

WHAT THIS IS      The launcher `interop/recapture.py`'s docstring used to
                  confess it did not have. Production mode is not something
                  `create_app()` can produce: it is reached only by building a
                  bare `FastAPI()` and calling `HTTPEnvServer.register_routes`
                  with `ServerMode.PRODUCTION`, which registers everything
                  EXCEPT `/reset`, `/step` and `/state`.
WHAT THIS IS NOT  A different environment. It is `probe_env.CounterEnvironment`,
                  the same class the whole corpus is mostly about, wired to a
                  different route table. That is the point: the six 8903 cases
                  isolate the MODE, and would prove nothing about it if the
                  environment underneath had also changed.

Why the app is `FastAPI()` with no arguments: corpus case 47 records
`"info":{"title":"FastAPI","version":"0.1.0"}`, which is FastAPI's own default
and therefore evidence that the original capture passed no title. Reproducing
the capture means reproducing the omission.

  cd reference/OpenEnv && PYTHONPATH=src:../../interop \\
    .venv-oe/bin/python -m uvicorn prod_env:app --host 127.0.0.1 --port 8903
"""

from fastapi import FastAPI

from openenv.core.env_server.http_server import HTTPEnvServer
from openenv.core.env_server.types import ServerMode

from probe_env import CounterAction, CounterEnvironment, CounterObservation

app = FastAPI()
HTTPEnvServer(
    CounterEnvironment,
    CounterAction,
    CounterObservation,
    env_name="counter_env",
).register_routes(app, ServerMode.PRODUCTION)
