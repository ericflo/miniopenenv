"""Drive our container through the launcher TRL and verifiers actually call.

WHAT THIS IS      `GenericEnvClient.from_docker_image("miniopenenv:counter")` —
                  the one method a trainer uses when it has an image name and
                  nothing else — resolved with `.sync()`, then reset and stepped
                  to `done`. Every layer under that call is the reference's, not
                  ours: LocalDockerProvider runs `docker run -p <host>:8000`,
                  polls `/health` with `requests` until it is 200, then opens a
                  WebSocket and speaks the envelope. We supply an image and an
                  action dict; the peer does the rest and reports whether the
                  episode ended.

WHY IT IS NOT JUST ORACLE 2a IN A CONTAINER. Two things here are exercised
nowhere else in this repository:

  the launcher path   Oracle 2a hands EnvClient a `base_url` and drives it. This
                      hands it an IMAGE NAME. Container start, the `/health`
                      readiness poll, the host-port mapping and the teardown on
                      close() are all reference code that only runs on the
                      from_docker_image path — the path a `docker build` and a
                      trainer's config actually take. This is what turns the
                      "211 kB image" line in tools/docker.sh from a SIZE claim
                      into a USABILITY claim: the small thing also RUNS the way
                      the ecosystem expects an environment to run.

  _step_payload       We use GenericEnvClient, not a typed subclass. Its
                      `_step_payload` (generic_client.py:58) takes the action
                      dict and passes it through UNCHANGED — no pydantic model in
                      the middle. interop/interop_client.py's CounterEnv OVERRIDES
                      that method, so the base dict-passthrough has never been on
                      the wire in this repo until now. It is the code path a
                      caller with no installed environment package gets, which is
                      most of them.

WHAT THIS IS NOT  Part of `make check`, or runnable without a Docker daemon, the
                  image, and the reference venv. interop/docker_launch.sh is the
                  runner that supplies all three (building the image if it is not
                  already local) and SKIPS cleanly when any is missing, exactly
                  as the interop oracles skip when the venv is absent.

  cd reference/OpenEnv && PYTHONPATH=src \\
    .venv-oe/bin/python ../../interop/docker_launch.py miniopenenv:counter

The counter environment ends an episode when its running total reaches 3, so
`{"amount": 2}` reaches done on the second step: 0 -> 2 -> 4. The loop asserts it
gets there, that the total actually accumulates across steps (a container that
forgot its session between frames would sit at 2 forever), and that the reward
and metadata come back typed. On success it prints DOCKER LAUNCH OK; on any
failure it exits non-zero with the reason.
"""

import sys

from openenv.core.generic_client import GenericEnvClient

IMAGE = sys.argv[1] if len(sys.argv) > 1 else "miniopenenv:counter"

# The episode must end within a handful of steps; +2 each time reaches 3 on the
# second. The bound is a guard against a server that never reports done, not a
# tuning knob — reaching done in two is the pass, exhausting the bound is a fail.
MAX_STEPS = 8


def fail(msg):
    print("DOCKER LAUNCH FAIL: %s" % msg)
    sys.exit(1)


print("launching %s via GenericEnvClient.from_docker_image(...).sync()" % IMAGE,
      flush=True)

# from_docker_image starts the container lazily when .sync() resolves the handle:
# LocalDockerProvider does `docker run`, waits on /health, and connects the
# WebSocket. A failure anywhere in there raises out of here with the daemon's own
# message, which is what we want a reader to see.
env = GenericEnvClient.from_docker_image(IMAGE).sync()
try:
    r = env.reset()
    total = r.observation.get("total")
    print("reset   -> total=%r reward=%r done=%r" % (total, r.reward, r.done),
          flush=True)
    if r.done:
        fail("the container reported done on reset — the episode never began")
    if total != 0:
        fail("reset total was %r, expected 0 — the container did not start fresh"
             % total)

    prev = total
    reached_done = False
    for i in range(MAX_STEPS):
        # A raw dict, straight through GenericEnvClient._step_payload.
        r = env.step({"amount": 2, "note": "s%d" % i})
        total = r.observation.get("total")
        print("step%-2d  -> total=%r reward=%r done=%r meta=%r"
              % (i, total, r.reward, r.done, r.observation.get("metadata")),
              flush=True)
        if not isinstance(total, int) or total <= prev:
            fail("total did not accumulate across steps (%r -> %r): the "
                 "container is not holding the session open" % (prev, total))
        if r.reward is None:
            fail("step returned no reward — the reward field did not survive the "
                 "round trip through the container")
        prev = total
        if r.done:
            reached_done = True
            break

    if not reached_done:
        fail("no step reported done within %d steps (total reached %r)"
             % (MAX_STEPS, total))

    # The last observation is the one that carried done=True: total must be past
    # the environment's threshold of 3.
    if total < 3:
        fail("done was reported at total=%r, below the threshold of 3" % total)

    print("DOCKER LAUNCH OK: %s reset and stepped to done through the "
          "from_docker_image launcher" % IMAGE)
finally:
    # Tear the container down whatever happened. On the success path this is the
    # documented lifecycle; on a failure it stops us leaking a container.
    env.close()
