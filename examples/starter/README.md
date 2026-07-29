# examples/starter — the smallest OpenEnv server, without forking anything

This is the fourth door of the top-level README (*"you want the smallest possible
OpenEnv server"*) as a directory you **copy out and keep**, not a repository you
fork. Three files — `env.c`, `Makefile`, `Dockerfile` — plus miniopenenv vendored
as a dependency. Your environment is the ten lines of `env.c`; everything else is
the library, and it stays the library.

Copy this directory somewhere of your own and run two commands:

```console
$ git submodule add https://github.com/ericflo/miniopenenv third_party/miniopenenv
$ make
cc -std=c99 -O2 -Wall -Wextra -Ithird_party/miniopenenv/include \
   -Ithird_party/miniopenenv/src env.c third_party/miniopenenv/src/wire/*.c \
   third_party/miniopenenv/src/proto/*.c third_party/miniopenenv/src/server/*.c \
   third_party/miniopenenv/src/client/client.c -o starter
```

That is the whole build: `Makefile` includes the `openenv.mk` the library ships,
which states where the sources are and the two include paths they need — no
configure step, no copy of the source list to go stale, no flag of the library's
on your compile line. You compiled its sources with **your** flags and they
worked, which is the property `openenv.mk` exists to guarantee.

```console
$ ./starter --port 8000 &
openenv info   listening on: 0.0.0.0:8000  max_sessions=8 max_connections=64

$ curl -s localhost:8000/health
{"status":"healthy"}

$ curl -s -X POST localhost:8000/step -H 'content-type: application/json' \
      -d '{"action":{"amount":5}}'
{"observation":{"metadata":{},"total":5},"reward":null,"done":false,"metadata":null}
```

A complete, conforming OpenEnv server: every route, `GET /schema`, `GET /metadata`,
`GET /openapi.json`, eight concurrent WebSocket sessions, RFC 6455 — all of it, from
`env.c` and a linked library. Point the library's own schema-only agent at it and
watch it drive an episode having never heard the word `amount`:

```console
$ third_party/miniopenenv/build/rel/bin/oe_agent http://127.0.0.1:8000 --max-steps 3
  --- what GET /schema says an action is ---
    title: StarterAction
    amount         integer    default 1
  --- episode 1 ---
    reset  -> done=false
    step 1   {"amount":5}    -> reward null   done=false
    every action it sent was composed from GET /schema alone.
```

## The three files

| File | What it is |
|---|---|
| `env.c` | the environment: two field tables, one state struct, two callbacks, one `main`. `oe_main()` gives it the `--port`/`--host` flags and the `healthcheck` subcommand the container below needs. |
| `Makefile` | five lines. `include third_party/miniopenenv/openenv.mk`, then compile `env.c` with `$(OPENENV_SRC)` and `$(OPENENV_CFLAGS)`. This is the **vendoring** route — the library compiled from source, by your build, with your flags. |
| `Dockerfile` | a two-stage `FROM scratch` image that vendors miniopenenv **at a pinned commit** and needs no local checkout — the pin lives in the `MINIOPENENV_REF` build argument. |

To change the environment, edit `env.c`. The fully-commented version of this exact
shape, with every line explained, is `envs/echo.c` in the vendored library; the
next two examples up from it, `envs/counter.c` (adds `reward` and `done`) and
`envs/rewards.c`, are one directory over.

## The container is `FROM scratch` and vendors at a pin

The `Dockerfile` does not copy a checkout of the library in. It fetches it at an
immutable commit SHA and compiles `env.c` against it, so the image does not float
when the library's main branch moves:

```console
$ docker build -t miniopenenv-starter .
 => [build 4/7] ADD https://github.com/ericflo/miniopenenv/archive/0bcbd2c...tar.gz
 => [build 7/7] RUN make LDFLAGS=-static && cp starter /openenv && strip /openenv
 => naming to docker.io/library/miniopenenv-starter

$ docker run --rm -p 8000:8000 miniopenenv-starter &
$ curl -si localhost:8000/health | head -1
HTTP/1.1 200 OK
```

Measured on this build: a **222,920-byte** image — one file, the server, with no
shell, no curl and no libc on disk. The container contract it implements is two
sentences: *listen on port 8000 bound `0.0.0.0`, answer `GET /health`*. The daemon's
own `HEALTHCHECK` works without a shell because the server probes itself —
`/openenv healthcheck` re-executes the one binary in the image — and the port is
stated three times (`EXPOSE`, `HEALTHCHECK`, `CMD`) because Docker cannot expand a
build argument inside an exec-form array and a scratch image has no `/bin/sh`.

**To move the pin**, bump `MINIOPENENV_REF` in the `Dockerfile` (a commit SHA or a
released tag), and update the submodule for the local build. Both are deliberate,
one-line changes; nothing here tracks a moving branch.

## Why this is not "fork the repo"

Forking couples your environment to the library's whole tree, its tests, its docs
and its history, and every upstream change becomes a merge. Vendoring couples you to
one commit of a header and a `.mk` file. Your repository is `env.c` and three
support files; the library is a dependency you bump when you choose to. The full
packaging story — `pkg-config` against `make install`, the hostile-flag vendoring
test, and the reverse-proxy answer for TLS — is
<https://github.com/ericflo/miniopenenv/blob/main/docs/PACKAGING.md>.
