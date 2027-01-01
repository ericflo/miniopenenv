# =============================================================================
# Dockerfile — the container contract, in two stages and one binary.
#
# THE CONTRACT IS TWO SENTENCES.
#
#     Listen on port 8000, bound 0.0.0.0.
#     Answer GET /health.
#
# That is what every OpenEnv runtime provider requires of an image and it is the
# whole of it: no protocol version, no registration call, no sidecar, no agent,
# no environment variable that must be set. Providers map the container side to
# 8000 and several refuse any other value, and they never read /health's body —
# a 200 is the answer. See PROTOCOL.md section 9.1 and docs/PACKAGING.md.
#
# Everything else in this file is a consequence of those two sentences plus one
# decision: the final image is FROM scratch, so the only file in it is the
# server. That decision is what makes the HEALTHCHECK below unusual, and the
# reason is worth the paragraph:
#
#   THE REFERENCE IMAGE DECLARES `HEALTHCHECK CMD curl -f localhost:8000/health`.
#   An image built FROM scratch has no curl to run and no shell to run it in.
#   So the server probes ITSELF — `openenv healthcheck` opens a connection to
#   127.0.0.1:8000, sends GET /health, and exits 0 only for a 200. It is forty
#   lines in src/server/main.c, it reuses the client's own connect path, and it
#   is the reason this image needs nothing in it but one file.
#
#   The CMD is EXEC form (a JSON array). Shell form would be run as
#   `/bin/sh -c "..."`, and there is no /bin/sh.
#
# THE PORT IS A BUILD CONSTANT, AND `docker run img --port N` BREAKS THE PROBE.
#   Docker does not expand build arguments inside an exec-form array, and shell
#   form needs the /bin/sh a scratch image does not have — so the number in
#   HEALTHCHECK cannot be derived from anything. It is therefore written out
#   three times below, in EXPOSE, CMD and HEALTHCHECK, adjacent so a reader sees
#   all three at once, and `tools/check.sh` fails if the three ever disagree.
#
#   MEASURED, so that nobody has to find this the hard way: with the port left
#   to the flag, `docker run -d -p 127.0.0.1:19400:9000 img --port 9000` answers
#   `{"status":"healthy"}` from outside within two seconds and the daemon still
#   goes `starting -> unhealthy` at t=15 s and stays there, logging
#   `exit=1 out=healthcheck: OE_EIO (status 0)` on every probe, because the
#   probe dialled 8000. A perfectly working server reported dead is worse than
#   one that does not start: Compose's `depends_on: service_healthy`, Swarm,
#   Nomad and ECS all gate on it, so the container is never routed to or is
#   restart-looped.
#
#   TO SERVE A DIFFERENT PORT, rebuild: `--build-arg OE_PORT=9000` changes
#   EXPOSE, and you must change the two literals in CMD and HEALTHCHECK to
#   match — check.sh will tell you if you change one and not the others. To
#   override at run time instead, replace the probe too:
#   `docker run --health-cmd '/openenv healthcheck --port 9000' img --port 9000`.
#
# WHY NOT alpine FOR THE FINAL STAGE. Alpine is a fine base and it is about 8 MB
# before you add anything. Every one of those megabytes is a package a scanner
# will find CVEs in and an attacker who reaches RCE will find tools in. A server
# that spawns no process and opens no file it was told about has little use for
# a filesystem, and this one has almost none. What `nm -u` on the shipped binary
# actually reports — tools/embed.sh case (c) prints the list — is:
#
#   no exec and no fopen, at all;
#   ONE getenv, `OE_ARENA_DEBUG_MALLOC` in src/wire/arena.c, which only makes
#     the arena's budget STRICTER and relaxes no cap (wire/limits.h opens with
#     "a limit you can raise from outside is a limit an attacker can raise from
#     outside", and this one cannot be raised from outside);
#   TWO open() calls, both on fixed paths under /dev: `/dev/null` for the
#     descriptor reserve (src/wire/net.c) and `/dev/urandom` for the client's
#     masking keys.
#
# Those two files exist in a scratch image only because the container runtime
# bind-mounts /dev — which is also the precondition for the reserve: without it,
# the server logs `no descriptor reserve` at startup and falls back to the
# accept back-off. If you want a shell in your image for debugging, change the
# last FROM — that is a policy choice, not a protocol one.
#
# BUILD AND PROVE IT:  make docker      (tools/docker.sh builds, then checks
#                                        /health, the daemon's own HEALTHCHECK,
#                                        and that `docker stop` returns fast)
# BUILD BY HAND:       docker build -t openenv-counter --build-arg OE_ENV=counter .
# =============================================================================

# --- stage 1: build ----------------------------------------------------------
# Alpine because it is musl, and musl links a genuinely static binary that runs
# on an empty filesystem. A glibc -static build works too, and then warns that
# getaddrinfo needs the shared libraries of the glibc version it was built
# against — which is exactly the file that is not going to be there.
FROM alpine:3.22@sha256:49340b346798875b5592e5d420241f2f9cfba5f47e62ebb1446a1b34734e898f AS build
RUN apk upgrade --no-cache

RUN apk add --no-cache build-base

WORKDIR /src
COPY . .

# Which environment becomes the image. envs/counter.c is the default because it
# is the literal port of the Python environment the captured corpus was
# recorded against, so an image built from it answers the reference's own
# conformance suite.
ARG OE_ENV=counter

# One binary, not `all`: an image build has no use for the test suite. LDFLAGS
# is the ONLY flag passed in — the Makefile defines no -D and needs no
# configuration, so there is nothing else to say here.
#
# `make check-portability` first, because a build that is about to produce an
# artefact nobody will recompile is the right place to spend two seconds
# confirming the C99 claim on a second libc.
RUN make check-portability \
 && make LDFLAGS=-static "build/rel/bin/${OE_ENV}" \
 && cp "build/rel/bin/${OE_ENV}" /openenv \
 && strip /openenv

# --- stage 2: ship -----------------------------------------------------------
FROM scratch

ARG OE_ENV=counter
ARG OE_PORT=8000

LABEL org.opencontainers.image.title="miniopenenv/${OE_ENV}"
LABEL org.opencontainers.image.description="An OpenEnv environment server in C99"
LABEL org.opencontainers.image.source="https://github.com/ericflo/miniopenenv"
LABEL org.opencontainers.image.licenses="Apache-2.0"

COPY --from=build /openenv /openenv

# 8000 is the contract. The next three directives are the only places this image
# says a port number, they are together so that all three are read at once, and
# check.sh fails if they ever disagree. EXPOSE takes the build argument; CMD and
# HEALTHCHECK cannot, because Docker does not expand one inside an exec-form
# array — see THE PORT IS A BUILD CONSTANT at the top of this file.
EXPOSE ${OE_PORT}

# A numeric UID works with no /etc/passwd, which is fortunate, because there is
# no /etc either. 65532 is the conventional "nonroot" id; the port is above
# 1024, so nothing here needs privilege.
USER 65532:65532

# The default already, stated because the shutdown path is a protocol-adjacent
# promise: `docker stop` sends SIGTERM and waits ten seconds, and this server
# unwinds inside two (OE_SHUTDOWN_MS). tools/docker.sh asserts it.
STOPSIGNAL SIGTERM

HEALTHCHECK --interval=5s --timeout=3s --start-period=1s --retries=3 \
    CMD ["/openenv", "healthcheck", "--port", "8000"]

ENTRYPOINT ["/openenv"]

# The default arguments, and they exist to make the port VISIBLE rather than
# implied: `docker run img` is `/openenv --port 8000`, which is the same number
# the HEALTHCHECK dials. `docker run img --port 9000` REPLACES this line and not
# the one above it, which is the failure the banner measures.
CMD ["--port", "8000"]
