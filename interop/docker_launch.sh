#!/bin/sh
# =============================================================================
# interop/docker_launch.sh — the runner for the docker-launcher oracle.
#
# WHAT THIS IS      The three things interop/docker_launch.py needs, supplied and
#                   then cleaned up: a Docker daemon, the image, and the
#                   reference venv. It builds the image if it is not already
#                   local (a prebuilt one is reused as-is), runs the episode
#                   through the reference launcher, asserts it reached done, and
#                   removes any container the run may have left behind.
#
# WHAT THIS IS NOT  Part of `make check`. It needs a daemon, a venv and — on a
#                   first run, to build the image — a network to pull the Alpine
#                   builder. It SKIPS, loudly and exit 0, when the daemon or the
#                   venv is absent, exactly as tools/interop.sh skips without a
#                   venv. A missing dependency is not evidence of anything.
#
# WHY A RUNNER AT ALL, when the .py is one call. from_docker_image RUNS an image;
# it does not BUILD one. So the image has to exist before the peer is invoked,
# and building it, deciding whether it already exists, launching the venv Python
# with the right PYTHONPATH, and sweeping up a stray container on a crash are all
# shell concerns that would clutter the oracle. The oracle asks one question; this
# arranges for it to be askable.
#
# POSIX sh only, same as tools/interop.sh and tools/docker.sh.
#
# Knobs:  OE_ENV=counter  IMAGE=miniopenenv  DOCKER_LAUNCH_REBUILD=1
#         REF=<OpenEnv checkout>  PY=<venv python>
#
# Exit status: 0 if the episode reached done or the run skipped cleanly; 1 if the
# peer was present and the episode did not reach done.
# =============================================================================

set -u

cd "$(dirname "$0")/.." || exit 1
ROOT=$(pwd)

OE_ENV=${OE_ENV:-counter}
IMAGE=${IMAGE:-miniopenenv}
TAG=$IMAGE:$OE_ENV
REF=${REF:-$ROOT/reference/OpenEnv}
PY=${PY:-$REF/.venv-oe/bin/python}

ok()   { printf 'ok    %s\n' "$1"; }
skip() { printf 'skip  %s  (%s)\n' "$1" "$2"; }
fail() {
    printf 'FAIL  %s\n      why: %s\n' "$1" "$2"
    [ -n "${3:-}" ] && printf '%s\n' "$3" | sed 's/^/      /'
}

# Sweep any container the reference provider named `miniopenenv-<timestamp>`
# (LocalDockerProvider derives the name from the image, dropping the tag). The
# oracle's close() already removes its own; this catches one orphaned by a crash
# and never touches the image or anything not named ours.
sweep() {
    ids=$(docker ps -aq --filter "name=${IMAGE}-" 2>/dev/null)
    [ -n "$ids" ] && docker rm -f $ids >/dev/null 2>&1
    return 0
}
trap 'sweep' EXIT HUP INT TERM

# --- the three preconditions, each a clean skip --------------------------------
if ! command -v docker >/dev/null 2>&1; then
    skip 'docker-launcher oracle' 'docker is not installed'
    exit 0
fi
if ! docker info >/dev/null 2>&1; then
    skip 'docker-launcher oracle' 'the docker daemon is not reachable'
    exit 0
fi
if [ ! -x "$PY" ]; then
    skip 'docker-launcher oracle' "no reference venv at $PY — run sh interop/setup.sh"
    exit 0
fi

# --- the image: reuse if local, build if not -----------------------------------
# A prebuilt image is the common case (tools/docker.sh or an earlier run left
# one). Building is the same command `make docker` runs, minus its assertions,
# and needs a network for the Alpine base the first time only.
if [ "${DOCKER_LAUNCH_REBUILD:-0}" != 1 ] \
   && docker image inspect "$TAG" >/dev/null 2>&1; then
    SIZE=$(docker image inspect "$TAG" --format '{{.Size}}' 2>/dev/null)
    ok "using prebuilt $TAG (${SIZE:-?} bytes)"
else
    printf -- '--- building %s ---\n' "$TAG"
    mkdir -p build || exit 1
    if ! docker build -t "$TAG" --build-arg OE_ENV="$OE_ENV" . \
            > build/docker-launch.log 2>&1; then
        fail 'build the launch image' 'docker build failed (a first build needs a network for the Alpine base)'
        tail -20 build/docker-launch.log | sed 's/^/      /'
        exit 1
    fi
    SIZE=$(docker image inspect "$TAG" --format '{{.Size}}' 2>/dev/null)
    ok "built $TAG (${SIZE:-?} bytes)"
fi

# --- the episode, through the launcher the ecosystem uses ----------------------
printf -- '--- launching through GenericEnvClient.from_docker_image ---\n'
out=$(cd "$REF" && PYTHONPATH=src "$PY" "$ROOT/interop/docker_launch.py" "$TAG" 2>&1)
rc=$?
printf '%s\n' "$out" | sed 's/^/      /'

if [ $rc -eq 0 ] && printf '%s\n' "$out" | grep -q '^DOCKER LAUNCH OK'; then
    ok "docker-launcher oracle: $TAG reset and stepped to done through the reference launcher"
    exit 0
fi
fail 'docker-launcher oracle' 'the launched container did not reach done' ''
exit 1
