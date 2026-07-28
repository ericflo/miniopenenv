# Packaging, embedding, and the container

Four ways to consume this library and one way to ship it, all of them tested by
something that runs:

```sh
make install PREFIX=/usr/local   # and uninstall, both honouring DESTDIR
make check-embed                 # three third-party consumers, each really built and run
make docker                      # FROM scratch, then prove the container contract
```

`make check-embed` and `make docker` are **not** part of `make check`. One
writes files and shells out to `pkg-config`; the other needs a docker daemon and
a network to pull alpine with. `make check` stays hermetic and under two
seconds. Both skip loudly, with the reason printed, when a tool is missing —
never silently, and never as a pass.

Every number and every transcript below is real output from this machine
(Linux 7.1.4, gcc 16.1.1, docker 29.6.2, pkgconf 3.0.3). Where a thing could not
be measured here, it says so instead of guessing.

---

## 1. `make install`

```console
$ make install PREFIX=$TMP/opt
  $TMP/opt/lib/libopenenv.a
  $TMP/opt/include/openenv/embed.h
  $TMP/opt/include/openenv/openenv.h
  $TMP/opt/lib/pkgconfig/openenv.pc
  $TMP/opt/bin/openenv-counter
  $TMP/opt/bin/openenv-echo
  $TMP/opt/bin/openenv-rewards
  $TMP/opt/bin/openenv-agent
  $TMP/opt/bin/openenv-probe
install: openenv 0.1.0 -> $TMP/opt
```

Nine files. One archive, two headers, one `.pc`, five programs.

**The binaries are renamed, and that is not cosmetic.** `envs/echo.c` builds a
program called `echo`. Copying that to `/usr/local/bin/echo` is how you find out
which of `/usr/local/bin` and `/bin` comes first in your `PATH` — at two in the
morning, from a shell script that has stopped working. Everything installed is
`openenv-*`; the examples' leading `oe_` is dropped so the prefix is not spelled
twice; and the rename happens in the install recipe rather than in the build, so
the names inside the tree stay the names the documentation uses.

**Nothing from `tour/` is installed.** `tour/01_minimal.c` opens with a banner
saying it has no length caps, no timeouts and no depth limit and must not be
exposed. Putting it on `PATH` would be this repository contradicting its own
loudest warning. `tools/embed.sh` asserts the absence, and derives the list from
the directory rather than naming files, so a tour program added next year is
covered on the day it lands.

`make uninstall` removes exactly those nine paths and then `rmdir`s
`$(INCLUDEDIR)/openenv`, the one directory this project owns outright. It does
not remove `bin`, `lib` or `include`, because it did not create them:

```console
$ make uninstall PREFIX=$TMP/opt
uninstall: openenv removed from $TMP/opt
$ find $TMP/opt
.
./bin
./include
./lib
./lib/pkgconfig
```

Empty directories, no files. `tools/embed.sh` runs the same sequence against a
`DESTDIR` staging tree and fails if `find -type f` returns anything.

### `PREFIX` versus `DESTDIR`, which is the whole of correct staging

> **`PREFIX` is where the files will BE. `DESTDIR` is where they are being PUT.**

Every path the install recipe writes *to* is `$(DESTDIR)$(SOMEDIR)`. Every path
it writes *into a file* is `$(SOMEDIR)` alone. That single asymmetry is the
entire discipline, and `make install DESTDIR=/tmp/stage PREFIX=/usr/local`
produces (the file's forty-four-line comment header is elided here; the
substance is the eleven lines below it, unaltered):

```console
$ cat /tmp/stage/usr/local/lib/pkgconfig/openenv.pc
...
prefix=/usr/local
exec_prefix=${prefix}
libdir=${prefix}/lib
includedir=${prefix}/include

Name: openenv
Description: The OpenEnv protocol in C99 — two headers, one static library, no dependencies
URL: https://github.com/ericflo/miniopenenv
Version: 0.1.0
Cflags: -I${includedir}
Libs: -L${libdir} -lopenenv
```

`prefix=/usr/local`, not `/tmp/stage/usr/local` — because the tarball that
staging directory becomes will be unpacked at `/`, and a `.pc` that recorded the
staging path would send every consumer of the package to a directory that
existed on the build machine for four seconds. `tools/embed.sh` greps the
installed file for the `DESTDIR` it just used and fails if it finds it.

**`libdir=${prefix}/lib` is unexpanded on purpose.** It is what lets somebody
point pkg-config at a staging tree from outside, with no edit — which is also
what a cross-compile does with a sysroot:

```sh
PKG_CONFIG_PATH=<stage>/usr/local/lib/pkgconfig \
pkg-config --define-variable=prefix=<stage>/usr/local --cflags openenv
```

The Makefile rewrites `$(LIBDIR)` back into terms of `${prefix}` on its way into
the file, and only when it genuinely starts with the prefix — somebody who says
`LIBDIR=/usr/lib64 PREFIX=/usr` has stated a path outside the prefix and the
`patsubst` leaves it alone rather than mangling it.

### The version is in two places and cannot drift

`VERSION` in the Makefile fills in `openenv.pc`; `oe_version()` in
`src/proto/value.c` answers C callers. `tools/check.sh` rule 21 fails the build
when they disagree, because a library that reports one version to pkg-config and
another to its own callers is worse than a library with no version at all.

---

## 2. The four routes in

| Route | What you write | What you need |
|---|---|---|
| **pkg-config** | `cc $(pkg-config --cflags openenv) app.c $(pkg-config --libs openenv)` | `make install` |
| **plain paths** | `cc -I$PREFIX/include app.c $PREFIX/lib/libopenenv.a` | `make install`, no pkg-config |
| **vendoring** | `include third_party/miniopenenv/openenv.mk`, then `$(OPENENV_SRC)` and `$(OPENENV_CFLAGS)` | a submodule |
| **embedding** | `<openenv/embed.h>` and nothing else | either of the above |

`openenv.mk` is eight variables — four of them optional per-layer subsets — and
it defines no rule, no target and no flag, so there is nothing in it that can
fight your Makefile:

```make
include third_party/miniopenenv/openenv.mk

myapp: myapp.c $(OPENENV_SRC)
	$(CC) $(MY_FLAGS) $(OPENENV_CFLAGS) $^ -o $@ $(OPENENV_LIBS)
```

There is no `OPENENV_DIR` to set: `$(lastword $(MAKEFILE_LIST))` is the path
make used to reach the fragment, so the directory is derived from the `include`
line you already wrote and cannot disagree with it.

`OPENENV_CFLAGS` carries **two** include paths, and the second is our `src/`,
because our translation units include each other as `"wire/json.h"`. If your
tree also has a top-level `wire/` or `proto/`, ours shadows it *inside our
sources* — and only there, since we add nothing to your own compiles. The
pkg-config route has no such effect; it needs only `$(INCLUDEDIR)`. The choice
between the two routes is really that paragraph.

---

## 3. `make check-embed` — three consumers, three routes

The whole point of `tests/embed/` is that these are *built*, not asserted. The
transcript below is the actual output.

```console
$ make check-embed
embed.sh — three consumers, three routes

--- (a) pkg-config, from a DESTDIR staging tree ---
        <stage>/usr/local/lib/libopenenv.a
        <stage>/usr/local/include/openenv/embed.h
        <stage>/usr/local/include/openenv/openenv.h
        <stage>/usr/local/lib/pkgconfig/openenv.pc
        <stage>/usr/local/bin/openenv-counter
        <stage>/usr/local/bin/openenv-echo
        <stage>/usr/local/bin/openenv-rewards
        <stage>/usr/local/bin/openenv-agent
        <stage>/usr/local/bin/openenv-probe
      install: openenv 0.1.0 -> <stage>/usr/local
ok    install: archive, both headers, openenv.pc, renamed binaries
ok    tour/ is not installed (its banners say do not expose it)
ok    openenv.pc records PREFIX and not DESTDIR
      pkg-config --modversion openenv -> 0.1.0
      pkg-config --cflags     openenv -> -I<stage>/usr/local/include
      pkg-config --libs       openenv -> -L<stage>/usr/local/lib -lopenenv
      consumer[pkg-config]: openenv 0.1.0
        ok    GET /health
        ok    WS reset
        ok    WS step {"n":7}
        ok    oe_serve and oe_client_open link
      consumer[pkg-config]: OK
ok    a consumer builds and runs from pkg-config alone
ok    uninstall removes exactly what install wrote

--- (b) vendored sources, compiled with a hostile flag set ---
      their flags:  cc -std=gnu17 -O2 -Wall -Wextra -Werror -D_GNU_SOURCE -D_FORTIFY_SOURCE=2 -DNDEBUG -funsigned-char -fvisibility=hidden -fno-common
      our flags:    none. 33 of our .c files on that same line.
      consumer[vendored]: openenv 0.1.0
        ok    GET /health
        ok    WS reset
        ok    WS step {"n":7}
        ok    oe_serve and oe_client_open link
      consumer[vendored]: OK
ok    the sources compile AND RUN under a flag set that is not ours

--- (c) embed.h alone: the protocol with no socket in the binary ---
ok    the control: build/rel/libopenenv.a does reference socket()
ok    no socket, no poll, no signal, no clock in the finished program
      nm -u build/embed/pure — everything it needs:
        abort  calloc  fflush  fprintf  free  getenv  malloc  memcmp
        memcpy  memset  printf  puts  snprintf  strlen  strtod
      pure: no socket, no clock, no server — just frames
        ok    {"type":"reset","data":{}}
              -> {"type":"observation","data":{"observation":{"metadata":{},"ticks":0},"reward":null,"done":false}}
        ok    {"type":"step","data":{"n":7}}
              -> {"type":"observation","data":{"observation":{"metadata":{},"ticks":7},"reward":7,"done":true}}
        ok    {"type":"teleport"}
              -> {"type":"error","data":{"message":"Unknown message type: teleport","code":"UNKNOWN_TYPE"}}
      pure: OK
ok    and it speaks the protocol: reset, step, and an error frame

embed.sh: all cases passed
```

*(Absolute paths shortened to `<stage>`; nothing else is edited. The
`nm -u` list is one symbol per line in the real output.)*

Three things in there are worth reading twice.

**Case (b) is why our feature-test macros live in the `.c` files.** Every
`#ifndef _POSIX_C_SOURCE / #define _POSIX_C_SOURCE 200809L / #endif` in this
tree sits at the top of a source file, above its first `#include`, and never in
`CFLAGS` and never in a header. In `CFLAGS` it works right up until somebody
vendors you, at which point their flags apply instead and `<netdb.h>` quietly
stops declaring `getaddrinfo`. Case (b) compiles 33 of our source files with a
flag set that has nothing in common with ours — no `-std=c99`, `-D_GNU_SOURCE`,
`-funsigned-char`, `-DNDEBUG`, `-Werror` — and then **runs** the result and
diffs protocol bytes, because `-funsigned-char` changing a UTF-8 decision is a
behaviour bug and not a compile error.

The honest limitation is in
[`tests/embed/README.md`](../tests/embed/README.md): a consumer who pins
`_POSIX_C_SOURCE` to an *old* value on the command line breaks the vendored
build of `src/wire/net.c`, with real output pasted there, because an `#ifndef`
guard can raise nothing. Raise the value or take the pkg-config route.

**Case (c) is the strongest claim in this repository.** `pure.c` includes
`<openenv/embed.h>` and nothing else of ours, and it links the *whole*
`libopenenv.a` — the archive that contains the accept loop, the client and
`src/wire/net.c`. A static archive is a bag of translation units and the linker
takes only what is referenced, so the fifteen libc functions above are the
**entire operating-system dependency of the OpenEnv protocol**. Where each one
comes from, since the list is short enough to account for completely:

| Symbols | Where they come from |
|---|---|
| `printf` `puts` | `pure.c`'s own output. gcc rewrites `printf` of a literal into `puts` |
| `malloc` `free` `calloc` `getenv` `fprintf` `fflush` `abort` | `src/wire/arena.c`, the one translation unit allowed to own memory. `getenv` is the `OE_ARENA_DEBUG_MALLOC` switch; the last three are the message it prints before aborting on a pointer that outlived its reset |
| `strtod` `snprintf` | JSON numbers, in `json_parse.c` and `json_write.c` |
| `memcmp` `memcpy` `memset` `strlen` | the string primitives, shared with `pure.c` |

**The positive control matters as much as the assertion.** A negative result
about something that is not there proves nothing, so the test first asserts that
`nm` does find `socket` inside the archive. Without that line, an empty library
would pass.

---

## 4. The container

### The contract is two sentences

> **Listen on port 8000, bound `0.0.0.0`. Answer `GET /health`.**

That is the whole of what an OpenEnv runtime provider requires of an image: no
protocol version, no registration call, no sidecar, no environment variable that
must be set. Providers map the container side to 8000 and several refuse any
other value, and they never read `/health`'s body — a 200 is the answer. Our
server's defaults are exactly those two sentences, so `docker run` with no
arguments is a conforming server.

### `HEALTHCHECK` without curl

The reference image declares `HEALTHCHECK CMD curl -f localhost:8000/health`. An
image built `FROM scratch` has no curl to run and no shell to run it in. So the
server probes itself:

```dockerfile
HEALTHCHECK --interval=5s --timeout=3s --start-period=1s --retries=3 \
    CMD ["/openenv", "healthcheck"]
```

`openenv healthcheck` opens a connection to `127.0.0.1:8000`, sends
`GET /health`, and exits 0 only for a 200. It is a handful of lines in
`src/server/main.c` reusing the client's own connect path, and it is why this
image needs nothing in it but one file. The `CMD` is **exec form** — a JSON
array — because shell form would be run as `/bin/sh -c "..."` and there is no
`/bin/sh`.

### `make docker` — build, then prove it

```console
$ make docker
--- build ---
ok    built miniopenenv:counter

--- the container contract ---
      5dc58d9d610b -> 127.0.0.1:32769
ok    GET /health answers from outside — so it bound 0.0.0.0, not loopback
      HTTP/1.1 200 OK
      content-length: 20
      content-type: application/json
      connection: close

      {"status":"healthy"}
ok    HEALTHCHECK reports healthy — the binary probed itself, with no curl in the image
ok    docker stop returned in 1s (the grace period is 10)

--- size ---
  miniopenenv:counter                              198344 bytes
  ghcr.io/huggingface/openenv-base:latest       467705200 bytes

  ratio: 2358x

docker: the container contract holds
```

Four assertions, in the order a runtime provider discovers them:

1. **`GET /health` answers from outside.** This is also the `0.0.0.0` test: a
   server that bound the loopback would be unreachable through `-p`, because the
   published port arrives on the bridge interface and not on `lo`. The host
   probe is our own binary's `healthcheck` subcommand rather than curl, so the
   assertion does not depend on a tool another machine might not have; curl is
   used only to print the bytes, because a transcript is worth more than an exit
   code.
2. **The daemon's own `HEALTHCHECK` turns the container `healthy`.** That can
   only happen if `/openenv healthcheck` ran successfully *inside* an image with
   no shell, no curl and no libc on disk.
3. **`docker stop` returns in about a second.** The grace period is ten. A
   server that ignored `SIGTERM` would still pass a health check and would cost
   ten seconds on every deploy, restart and scale-down; `OE_SHUTDOWN_MS` is
   2000 and this is the single assertion that catches every way of breaking it.
4. **The size, measured.**

### The size, and what it is fair to compare

```
  miniopenenv:counter                              198344 bytes    (198 kB)
  ghcr.io/huggingface/openenv-base:latest       467705200 bytes    (468 MB)
```

Both numbers are `docker image inspect --format '{{.Size}}'` on `linux/amd64`,
on the same machine, on the same day: uncompressed on-disk size, measured the
same way. The ratio is **2358×**.

`docker history` says the image is one layer and that layer is the binary. The
`CREATED` and `COMMENT` columns are cut for width and the metadata rows below
`LABEL` are elided; nothing else is changed:

```console
$ docker history miniopenenv:counter
IMAGE          CREATED BY                                      SIZE
ca73ab97d739   ENTRYPOINT ["/openenv"]                         0B
<missing>      HEALTHCHECK {Test:[CMD /openenv healthcheck]…   0B
<missing>      STOPSIGNAL SIGTERM                              0B
<missing>      USER 65532:65532                                0B
<missing>      EXPOSE [8000/tcp]                               0B
<missing>      COPY /openenv /openenv # buildkit               194kB
<missing>      LABEL org.opencontainers.image.licenses=Apac…   0B
...
```

198,344 bytes is also, exactly, the size of the stripped static binary inside
it — the image has no second file to account for.

**What that ratio is not.** `openenv-base` is a *base* image: it carries CPython,
pip, and the dependency set every OpenEnv environment inherits, and an
environment built on it adds its own layers on top. Ours is a finished server
with one environment compiled in. So this compares a Python runtime with
batteries to a static C binary — which is a real and useful thing to know when
you are paying to pull it onto a hundred nodes, and is not a claim that anyone
did anything wrong. The comparable statement is the narrow one: **the smallest
image that can answer `GET /health` and run an episode is 194 kB, and 468 MB is
what you start from if the answer is written in Python.**

Both numbers were measured here. If `ghcr.io/huggingface/openenv-base` is not on
your machine, `tools/docker.sh` prints `not on this machine` and the words
`UNMEASURED HERE` rather than quoting this page's number back at you — a test
that needs a registry is a test that fails on an aeroplane.

### Why `FROM scratch` and not alpine

Alpine is a fine base and it is about 8 MB before you add anything. Every one of
those megabytes is a package a scanner will find CVEs in and an attacker who
reaches RCE will find tools in. A server that opens no file, spawns no process
and reads no configuration has no use for a filesystem — and this one does not:
that is what the `nm -u` list in case (c) above is evidence of. `USER
65532:65532` works with no `/etc/passwd`, which is fortunate, because there is
no `/etc` either.

If you want a shell in your image for debugging, change the last `FROM`. That is
a policy choice, not a protocol one.

### The build, end to end

```console
$ time docker build --no-cache -t miniopenenv:counter --build-arg OE_ENV=counter .
#6 [build 2/5] RUN apk add --no-cache build-base                        DONE 9.3s
#9 [build 5/5] RUN make check-portability && make LDFLAGS=-static ...   DONE 4.3s
#10 [stage-1 1/1] COPY --from=build /openenv /openenv                   DONE 0.0s

real    0m14.703s
```

(Three of eleven `#n` steps, the rest being sub-second loads and metadata.)
Fifteen seconds from nothing, and nine of them are `apk`. The builder stage
runs `make check-portability` first — every translation unit under exactly
`-std=c99 -pedantic-errors -Wall -Wextra` and no `-D` of ours — because an
artefact nobody will recompile is the right place to spend two seconds
confirming the C99 claim on a second libc:

```
check-portability: 73 sources, 35 headers, flags: -std=c99 -pedantic-errors -Wall -Wextra
```

`LDFLAGS=-static` is the *only* flag passed in. The Makefile defines no `-D` and
needs no configuration, so there is nothing else to say.

`OE_ENV` selects the environment: `make docker OE_ENV=echo` builds an image from
`envs/echo.c` instead. `counter` is the default because it is the literal port of
the Python environment the captured corpus was recorded against, so an image
built from it answers the reference's own conformance suite.

### `.dockerignore`, and one trap worth naming

`build/` is excluded and the reason is not size. `COPY` preserves modification
times, so a host build directory copied into the image would arrive with object
files *newer* than the sources beside them — and make would then skip the
compile and try to link x86-64 glibc objects with musl. The failure reads like a
toolchain bug and is a stale cache.

---

## 5. What is deliberately not here

- **No amalgamation, no `dist/`.** A checked-in second copy of the codebase
  that rots. `make install` and `openenv.mk` cover adoption.
- **No shared library.** `libopenenv.a` is 33 objects with no dependencies; a
  `.so` would buy a soname policy, a symbol-version script and an ABI promise,
  in exchange for saving a few hundred kilobytes on a machine that has one
  consumer. The symbol namespace is checked either way (`tools/check.sh` rule 8:
  `nm -g` on the archive must show only `oe_`-prefixed definitions), which is
  what makes it safe to link us next to a project that already has its own SHA-1
  or base64 — and `tests/embed/consumer.c` defines five such names on purpose.
- **No CMake, no autotools, no configure.** There is nothing to configure.
- **No `Requires:` and no `Libs.private:` in the `.pc`.** There is nothing to
  require: this library links against the C runtime and nothing else — not
  `-lm`, not `-lpthread`, not `-lssl`. A dependency list that is empty because
  the dependencies are genuinely absent is worth more than any feature this
  project could have added.
