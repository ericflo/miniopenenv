# =============================================================================
# Dockerfile — the same container contract as the miniopenenv repository's own,
# but for a project that VENDORS the library instead of forking it.
#
# THE CONTRACT IS TWO SENTENCES.  Listen on port 8000, bound 0.0.0.0. Answer
# GET /health.  That is the whole of what an OpenEnv runtime provider asks of an
# image, and it is what this one delivers with one file in it.
#
# WHAT MAKES THIS DIFFERENT FROM THE REPO'S Dockerfile is the builder stage
# below: it does not `COPY . .` a checkout of miniopenenv. It fetches the library
# AT A PINNED COMMIT and compiles env.c against it. The pin is the argument
# MINIOPENENV_REF and it is a full commit SHA, so nothing about this image floats
# when the library's main branch moves — the tarball URL names one immutable
# tree. To move to a newer library, bump the SHA here (or a released tag) in one
# place, deliberately. This is the same vendoring openenv.mk performs for the
# local `make`; a submodule pins for the checkout, this SHA pins for the image.
#
# THE PORT IS STATED THREE TIMES — EXPOSE (via the ARG), HEALTHCHECK and CMD —
# because Docker does not expand a build argument inside an exec-form array and a
# FROM scratch image has no /bin/sh for shell form. The three literals are
# adjacent so a reader sees them at once, and the miniopenenv repo's check.sh
# fails the build if they ever disagree. See the library's own Dockerfile banner
# for the measured failure that rule exists to stop.
#
# THE HEALTHCHECK PROBES THE SERVER WITH ITSELF. An image built FROM scratch has
# no curl and no shell; `/openenv healthcheck` opens 127.0.0.1:8000, sends
# GET /health, and exits 0 only for a 200. env.c gets this for free from
# oe_main() — the environment author writes none of it.
#
# BUILD AND RUN IT:
#   docker build -t miniopenenv-starter .
#   docker run --rm -p 8000:8000 miniopenenv-starter
#   curl -s localhost:8000/health            # -> {"status":"healthy"}
# =============================================================================

# --- stage 1: build ----------------------------------------------------------
# Alpine because musl links a genuinely static binary that runs on an empty
# filesystem. build-base brings the C toolchain and make; busybox already has
# the wget ADD uses and the tar that unpacks the pinned tree.
FROM alpine:3.22@sha256:49340b346798875b5592e5d420241f2f9cfba5f47e62ebb1446a1b34734e898f AS build
RUN apk upgrade --no-cache

RUN apk add --no-cache build-base

WORKDIR /app

# Vendor miniopenenv at an immutable commit. The SHA is the pin: this URL names
# one tree forever, and the GitHub archive for a commit unpacks to
# miniopenenv-<sha>/, which the glob renames to the path the Makefile expects.
ARG MINIOPENENV_REF=0bcbd2c8a067a7917cb38d86508ad16935d50a2f
ADD https://github.com/ericflo/miniopenenv/archive/${MINIOPENENV_REF}.tar.gz \
    /tmp/miniopenenv.tar.gz
RUN mkdir -p third_party \
 && tar -xzf /tmp/miniopenenv.tar.gz -C third_party \
 && mv third_party/miniopenenv-* third_party/miniopenenv

# Only the project's own two files enter the image build. Everything else is the
# vendored library, fetched above and compiled by the same `make` a developer
# runs locally — here with LDFLAGS=-static so the result needs no libc on disk.
COPY env.c Makefile ./
RUN make LDFLAGS=-static \
 && cp starter /openenv \
 && strip /openenv

# --- stage 2: ship -----------------------------------------------------------
FROM scratch

ARG OE_PORT=8000

LABEL org.opencontainers.image.title="miniopenenv-starter"
LABEL org.opencontainers.image.description="An OpenEnv environment server in C99, built against a vendored miniopenenv"
LABEL org.opencontainers.image.licenses="Apache-2.0"

COPY --from=build /openenv /openenv

# The three port literals. EXPOSE takes the build argument; CMD and HEALTHCHECK
# cannot, so they are written out and kept in agreement by check.sh.
EXPOSE ${OE_PORT}

# A numeric UID needs no /etc/passwd, which is fortunate: there is no /etc here.
USER 65532:65532

# `docker stop` sends SIGTERM and waits ten seconds; oe_main() unwinds in under
# two. tools/docker.sh in the library asserts it.
STOPSIGNAL SIGTERM

HEALTHCHECK --interval=5s --timeout=3s --start-period=1s --retries=3 \
    CMD ["/openenv", "healthcheck", "--port", "8000"]

ENTRYPOINT ["/openenv"]

CMD ["--port", "8000"]
