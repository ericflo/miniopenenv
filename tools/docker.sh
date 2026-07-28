#!/bin/sh
# =============================================================================
# tools/docker.sh — build the image, then prove the container contract.
#
# WHAT THIS IS      Four assertions about a running container, in the order a
#                   runtime provider would discover them:
#
#                     1. GET /health answers 200 from OUTSIDE the container.
#                        That is also the 0.0.0.0 test: a server that bound the
#                        loopback would be unreachable through -p, because the
#                        published port arrives on the bridge interface and not
#                        on lo.
#                     2. The daemon's own HEALTHCHECK turns the container
#                        `healthy`. That can only happen if `/openenv
#                        healthcheck` ran successfully INSIDE an image with no
#                        shell, no curl and no libc on disk.
#                     3. `docker stop` returns in under three seconds. The
#                        grace period is ten; a server that ignored SIGTERM
#                        would still "pass" a health check and would cost ten
#                        seconds on every deploy, restart and scale-down.
#                     4. The image size, measured rather than claimed — and
#                        next to the reference base image's, but only when that
#                        image is actually on this machine.
#
# WHAT THIS IS NOT  Part of `make check`. It needs a docker daemon and a
#                   network to pull alpine with. It SKIPS, loudly, without one.
#
# THE HOST PROBE IS OUR OWN BINARY AND NOT curl, on purpose: the assertion that
# the container is up should not depend on a tool the container does not have
# and another machine might not either. curl is used, when present, only to print
# the bytes — because a transcript that shows `{"status":"healthy"}` is worth
# more to a reader than an exit code.
#
# POSIX sh only, like everything in tools/.
#
# Knobs:  OE_ENV=counter  IMAGE=miniopenenv  BASE_IMAGE=ghcr.io/...
# =============================================================================

set -u

cd "$(dirname "$0")/.." || exit 1

OE_ENV=${OE_ENV:-counter}
IMAGE=${IMAGE:-miniopenenv}
TAG=$IMAGE:$OE_ENV
BASE_IMAGE=${BASE_IMAGE:-ghcr.io/huggingface/openenv-base:latest}
PROBE=build/rel/bin/$OE_ENV

CID=''
cleanup() { [ -n "$CID" ] && docker rm -f "$CID" >/dev/null 2>&1; return 0; }
trap 'cleanup' EXIT HUP INT TERM

if ! command -v docker >/dev/null 2>&1; then
    printf 'docker: SKIP — docker is not installed.\n'
    printf 'docker: the Dockerfile is still readable, and the container\n'
    printf 'docker: contract it implements is two sentences: listen on 8000\n'
    printf 'docker: bound 0.0.0.0, answer GET /health.\n'
    exit 0
fi
if ! docker info >/dev/null 2>&1; then
    printf 'docker: SKIP — docker is installed but the daemon is not reachable.\n'
    exit 0
fi

FAILED=0
ok()   { printf 'ok    %s\n' "$1"; }
fail() { printf 'FAIL  %s\n      why: %s\n' "$1" "$2"; FAILED=$((FAILED + 1)); }

# --- 1. build ----------------------------------------------------------------
# `make docker` does not depend on `all`: the image compiles its own sources
# inside the builder stage, and requiring a host build first would make the one
# target that needs no toolchain need a toolchain. So the log directory is
# created here rather than assumed.
mkdir -p build || exit 1

printf -- '--- build ---\n'
if ! docker build -t "$TAG" --build-arg OE_ENV="$OE_ENV" . \
        > build/docker.log 2>&1; then
    printf 'docker: the build failed\n'
    tail -30 build/docker.log
    exit 1
fi
tail -3 build/docker.log
ok "built $TAG"

SIZE=$(docker image inspect "$TAG" --format '{{.Size}}' 2>/dev/null)
[ -n "$SIZE" ] || SIZE=0

# --- 2. run ------------------------------------------------------------------
# The host port is chosen by the daemon and read back, rather than picked here:
# a hard-coded port is a test that fails on a machine that happens to be using
# it, which is a false negative about somebody else's software.
printf -- '\n--- the container contract ---\n'
CID=$(docker run -d -p 127.0.0.1::8000 "$TAG") || exit 1
PORT=$(docker port "$CID" 8000/tcp | head -1 | sed 's/.*://')
if [ -z "$PORT" ]; then
    fail 'the container publishes 8000' 'docker port reported nothing'
    exit 1
fi
printf '      %s -> 127.0.0.1:%s\n' "$(echo "$CID" | cut -c1-12)" "$PORT"

# (1) GET /health from outside, which is also the 0.0.0.0 assertion.
i=0
up=0
while [ $i -lt 50 ]; do
    if [ -x "$PROBE" ]; then
        "$PROBE" healthcheck --host 127.0.0.1 --port "$PORT" 2>/dev/null \
            && { up=1; break; }
    elif command -v curl >/dev/null 2>&1; then
        curl -fs "http://127.0.0.1:$PORT/health" >/dev/null 2>&1 \
            && { up=1; break; }
    else
        printf 'docker: no probe available (build %s first, or install curl)\n' \
               "$PROBE"
        exit 1
    fi
    i=$((i + 1))
    sleep 0.1 2>/dev/null || sleep 1
done
if [ $up -ne 1 ]; then
    fail 'GET /health answers from outside the container' \
         'nothing answered on the published port'
    docker logs "$CID" 2>&1 | tail -10 | sed 's/^/      /'
else
    ok 'GET /health answers from outside — so it bound 0.0.0.0, not loopback'
    if command -v curl >/dev/null 2>&1; then
        curl -si "http://127.0.0.1:$PORT/health" | sed 's/\r$//' | sed 's/^/      /'
        printf '\n'
    fi
fi

# (2) The daemon's own HEALTHCHECK, which runs INSIDE an image with no shell.
i=0
health=none
while [ $i -lt 60 ]; do
    health=$(docker inspect --format '{{if .State.Health}}{{.State.Health.Status}}{{else}}none{{end}}' \
             "$CID" 2>/dev/null)
    [ "$health" = healthy ] && break
    i=$((i + 1))
    sleep 0.5 2>/dev/null || sleep 1
done
if [ "$health" = healthy ]; then
    ok 'HEALTHCHECK reports healthy — the binary probed itself, with no curl in the image'
else
    fail 'HEALTHCHECK reports healthy' "docker inspect says '$health'"
    docker inspect --format '{{json .State.Health}}' "$CID" 2>/dev/null \
        | cut -c1-400 | sed 's/^/      /'
fi

# (3) SIGTERM. `docker stop` waits ten seconds before SIGKILL, so a server that
# ignored it would still stop — ten seconds later, on every single deploy.
# Whole-second resolution is enough to tell 0 from 10 and is the only kind
# `date` is portable about.
t0=$(date +%s)
docker stop "$CID" >/dev/null 2>&1
t1=$(date +%s)
took=$((t1 - t0))
if [ $took -le 3 ]; then
    ok "docker stop returned in ${took}s (the grace period is 10)"
else
    fail 'docker stop returns promptly' "it took ${took}s; SIGTERM was not honoured"
fi
docker rm -f "$CID" >/dev/null 2>&1
CID=''

# --- 3. size -----------------------------------------------------------------
# Both numbers or neither. If the reference base image is not on this machine
# this prints that it is unmeasured — it does NOT pull (a test that needs a
# registry is a test that fails on an aeroplane) and it does not quote a number
# from somebody's blog post.
printf -- '\n--- size ---\n'
printf '  %-42s %12s bytes\n' "$TAG" "$SIZE"

BASE_SIZE=$(docker image inspect "$BASE_IMAGE" --format '{{.Size}}' 2>/dev/null)
if [ -z "$BASE_SIZE" ]; then
    printf '  %-42s %12s\n' "$BASE_IMAGE" 'not on this machine'
    printf '\n  UNMEASURED HERE. To compare:  docker pull %s\n' "$BASE_IMAGE"
else
    printf '  %-42s %12s bytes\n' "$BASE_IMAGE" "$BASE_SIZE"
    if [ "$SIZE" -gt 0 ]; then
        printf '\n  ratio: %sx\n' "$((BASE_SIZE / SIZE))"
    fi
fi

printf '\n'
if [ $FAILED -ne 0 ]; then
    printf 'docker: %d FAILED\n' "$FAILED"
    exit 1
fi
printf 'docker: the container contract holds\n'
exit 0
