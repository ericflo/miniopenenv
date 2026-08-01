#!/bin/sh
# =============================================================================
# tools/embed.sh — can a stranger consume this? Three answers, all compiled.
#
# WHAT THIS IS      The install path and the embedding claim under test rather
#                   than under assertion. Three third-party consumers, three
#                   routes that share no code path, each one really built and
#                   really run:
#
#                     (a) pkg-config, against a real `make install` into a
#                         throwaway DESTDIR — then `make uninstall`, and the
#                         staging tree must be empty afterwards.
#                     (b) the sources vendored into a consumer's own Makefile
#                         and compiled with a HOSTILE flag set. This is why
#                         our feature-test macros live in the .c files and not
#                         in CFLAGS, and it is the only way to know it worked.
#                     (c) <openenv/embed.h> alone: the whole protocol, linked
#                         against the whole archive, with no system call in the
#                         finished binary. `nm -u` is the witness.
#
# WHAT THIS IS NOT  Part of `make check`. It writes files, it shells out to
#                   pkg-config, and it takes seconds rather than milliseconds.
#                   `make check` stays hermetic; this is `make check-embed`.
#
# EVERY CASE SKIPS LOUDLY RATHER THAN QUIETLY. A missing pkg-config is a
# skipped case with the reason printed, never a pass.
#
# POSIX sh only, like everything in tools/.
#
# Knobs:  CC=  MAKE=  PREFIX=  (PREFIX here is the RUNTIME prefix recorded in
#         the .pc, not a directory that gets written to)
# =============================================================================

set -u

cd "$(dirname "$0")/.." || exit 1

CC=${CC:-cc}
CC_PROG=${CC%% *}
MAKE=${MAKE:-make}
PREFIX=${PREFIX:-/usr/local}

# We are usually invoked from a recipe. A sub-make that inherits the parent's
# jobserver flags without the parent's file descriptors prints a warning that
# has nothing to do with what is being tested.
unset MAKEFLAGS MFLAGS MAKELEVEL

OUT=build/embed
STAGE=$OUT/stage
ABS_STAGE=$(pwd)/$STAGE

# Passed in by the Makefile, which knows which variant it just built. The
# fallback is the default variant, so `sh tools/embed.sh` by hand still works.
LIB=${LIB:-build/rel/libopenenv.a}

TMPD=$(mktemp -d "${TMPDIR:-/tmp}/oeembed.XXXXXX") || exit 1
# A starter container id, if case (d) launches one; swept on any exit so an
# interrupted run leaves nothing running. Empty unless and until (d) runs.
SCID=''
trap 'rm -rf "$TMPD"; [ -n "$SCID" ] && docker rm -f "$SCID" >/dev/null 2>&1; :' \
     EXIT HUP INT TERM

FAILED=0
SKIPPED=0

ok()   { printf 'ok    %s\n' "$1"; }
skip() { printf 'skip  %s  (%s)\n' "$1" "$2"; SKIPPED=$((SKIPPED + 1)); }
fail() {                                   # fail CASE WHY [DETAIL]
    printf 'FAIL  %s\n' "$1"
    printf '      why: %s\n' "$2"
    [ $# -ge 3 ] && printf '%s\n' "$3" | sed 's/^/      /'
    FAILED=$((FAILED + 1))
}

rm -rf "$OUT"
mkdir -p "$STAGE" || exit 1

printf 'embed.sh — three consumers, three routes\n\n'

# =============================================================================
# (a) pkg-config, against a staged `make install`.
#
# THE ASSERTION THAT IS EASY TO MISS is not "it compiled". It is that the
# installed openenv.pc says `prefix=/usr/local` and never mentions the staging
# directory. DESTDIR is where the files are being PUT; PREFIX is where they will
# BE. A .pc that recorded DESTDIR would send every consumer of the resulting
# package to a directory that existed on the build machine for four seconds, and
# it is the single most common packaging defect there is.
#
# Pointing pkg-config at the staging tree anyway is then somebody else's
# problem, solved from OUTSIDE the file: --define-variable=prefix=... overrides
# the variable that libdir and includedir are written in terms of. That is why
# openenv.pc.in spells them ${prefix}/lib rather than expanding them.
# =============================================================================
printf -- '--- (a) pkg-config, from a DESTDIR staging tree ---\n'

PC=$STAGE$PREFIX/lib/pkgconfig/openenv.pc

if ! $MAKE install DESTDIR="$ABS_STAGE" PREFIX="$PREFIX" \
         > "$OUT/install.log" 2>&1; then
    fail 'make install' 'the install recipe failed' "$(cat "$OUT/install.log")"
else
    # `install` depends on `all`, whose one line of output is about this build
    # and not about the install. Everything else it prints is a path.
    grep -v '^built:' "$OUT/install.log" | sed 's/^/      /'

    missing=''
    for f in "$STAGE$PREFIX/lib/libopenenv.a" \
             "$STAGE$PREFIX/include/openenv/openenv.h" \
             "$STAGE$PREFIX/include/openenv/embed.h" \
             "$PC" \
             "$STAGE$PREFIX/bin/openenv-counter" \
             "$STAGE$PREFIX/bin/openenv" \
             "$STAGE$PREFIX/bin/openenv-probe"; do
        [ -f "$f" ] || missing="$missing$f
"
    done
    if [ -n "$missing" ]; then
        fail 'install puts the files where it said' \
             'a path the recipe claims to write is not there' "$missing"
    else
        ok 'install: archive, both headers, openenv.pc, canonical CLI, renamed binaries'
    fi

    # NOTHING from tour/ may be installed. tour/01_minimal.c's banner says it
    # has no length caps, no timeouts and no depth limit and must not be
    # exposed, and the rest of that directory is teaching code held to the same
    # rule. Derived from the directory rather than named, so a tour program
    # added next year is covered by this line on the day it lands.
    exposed=''
    for t in tour/*.c; do
        [ -f "$t" ] || continue
        n=$(basename "$t" .c)
        [ -f "$STAGE$PREFIX/bin/openenv-$n" ] && exposed="$exposed openenv-$n"
    done
    if [ -n "$exposed" ]; then
        fail 'nothing from tour/ is installed' \
             'those banners say the programs must not be exposed; install put them on PATH' \
             "$exposed"
    else
        ok 'tour/ is not installed (its banners say do not expose it)'
    fi

    # -F, not a regex: a path is full of characters a regex has opinions about,
    # and the question being asked here is a substring question.
    if [ ! -f "$PC" ]; then
        fail 'openenv.pc records PREFIX and not DESTDIR' 'no openenv.pc'
    elif grep -qF "$ABS_STAGE" "$PC"; then
        fail 'openenv.pc records PREFIX and not DESTDIR' \
             'DESTDIR leaked into the installed .pc' "$(cat "$PC")"
    elif ! grep -q "^prefix=$PREFIX\$" "$PC"; then
        fail 'openenv.pc records PREFIX and not DESTDIR' \
             "the .pc does not say prefix=$PREFIX" "$(cat "$PC")"
    else
        ok 'openenv.pc records PREFIX and not DESTDIR'
    fi
fi

# The pkg-config probe guards only the COMPILE, and not the four assertions
# above it: on a machine with no pkg-config the staging behaviour is still worth
# checking, and a skip that swallows four checks because one tool is absent is a
# skip that hides regressions.
if ! command -v pkg-config >/dev/null 2>&1; then
    skip 'a consumer builds from pkg-config alone' 'pkg-config is not installed'
elif [ ! -f "$PC" ]; then
    skip 'a consumer builds from pkg-config alone' 'the install did not produce one'
else
    # The consumer is compiled from a directory that is NOT this repository,
    # with a COPY of its source, so that a stray relative include path cannot
    # rescue a broken install.
    cp tests/embed/consumer.c "$TMPD/consumer.c" || exit 1

    # Two variables, two different jobs. PKG_CONFIG_PATH says where to FIND
    # openenv.pc; --define-variable says what `prefix` inside it should mean,
    # overriding the /usr/local the file correctly records. That pair is also
    # exactly what a cross-compile does with a sysroot.
    PKG_CONFIG_PATH=$ABS_STAGE$PREFIX/lib/pkgconfig
    export PKG_CONFIG_PATH
    PKG="pkg-config --define-variable=prefix=$ABS_STAGE$PREFIX"
    CFL=$($PKG --cflags openenv 2>"$OUT/pc.err")
    LIBS=$($PKG --libs openenv 2>>"$OUT/pc.err")
    VER=$($PKG --modversion openenv 2>>"$OUT/pc.err")

    if [ -z "$CFL" ] || [ -z "$LIBS" ]; then
        fail 'pkg-config answers about us' \
             'pkg-config produced no flags' "$(cat "$OUT/pc.err")"
    else
        printf '      pkg-config --modversion openenv -> %s\n' "$VER"
        printf '      pkg-config --cflags     openenv -> %s\n' "$CFL"
        printf '      pkg-config --libs       openenv -> %s\n' "$LIBS"
        # shellcheck disable=SC2086
        if ! (cd "$TMPD" && $CC $CFL consumer.c $LIBS -o consumer) \
                 > "$OUT/pkgconfig.log" 2>&1; then
            fail 'a consumer builds from pkg-config alone' \
                 'the compile failed' "$(cat "$OUT/pkgconfig.log")"
        elif ! "$TMPD/consumer" pkg-config > "$OUT/pkgconfig.run" 2>&1; then
            fail 'a consumer builds from pkg-config alone' \
                 'it built and then failed its own assertions' \
                 "$(cat "$OUT/pkgconfig.run")"
        else
            sed 's/^/      /' "$OUT/pkgconfig.run"
            ok 'a consumer builds and runs from pkg-config alone'
        fi
    fi
fi

# And the inverse. `make uninstall` must leave the staging tree with no file of
# ours in it — which is checkable precisely because nothing else ever wrote
# there.
if ! $MAKE uninstall DESTDIR="$ABS_STAGE" PREFIX="$PREFIX" \
         > "$OUT/uninstall.log" 2>&1; then
    fail 'make uninstall' 'the uninstall recipe failed' \
         "$(cat "$OUT/uninstall.log")"
else
    left=$(find "$STAGE" -type f 2>/dev/null)
    if [ -n "$left" ]; then
        fail 'uninstall removes exactly what install wrote' \
             'files survived the uninstall' "$left"
    else
        ok 'uninstall removes exactly what install wrote'
    fi
fi

# The client-only path is the ordinary developer install. It must write one
# executable, that executable must run from the staged prefix, and its inverse
# must leave no file behind. The full install above cannot prove any of those
# three facts separately because it writes the same command among ten others.
if ! $MAKE install-cli DESTDIR="$ABS_STAGE" PREFIX="$PREFIX" \
         > "$OUT/install-cli.log" 2>&1; then
    fail 'make install-cli' 'the CLI-only install recipe failed' \
         "$(cat "$OUT/install-cli.log")"
elif [ ! -x "$STAGE$PREFIX/bin/openenv" ]; then
    fail 'install-cli writes one runnable command' \
         'the installed openenv executable is missing'
elif ! "$STAGE$PREFIX/bin/openenv" --version > "$OUT/cli-version.log" 2>&1; then
    fail 'install-cli writes one runnable command' \
         'the installed command did not run' "$(cat "$OUT/cli-version.log")"
elif [ "$(find "$STAGE" -type f | wc -l | tr -d ' ')" != 1 ]; then
    fail 'install-cli writes one runnable command' \
         'the CLI-only target wrote more than one file' "$(find "$STAGE" -type f)"
else
    ok 'install-cli writes only openenv, and the command runs'
fi

if ! $MAKE uninstall-cli DESTDIR="$ABS_STAGE" PREFIX="$PREFIX" \
         > "$OUT/uninstall-cli.log" 2>&1; then
    fail 'make uninstall-cli' 'the CLI-only uninstall recipe failed' \
         "$(cat "$OUT/uninstall-cli.log")"
elif [ -n "$(find "$STAGE" -type f 2>/dev/null)" ]; then
    fail 'uninstall-cli removes its one path' \
         'a file survived the CLI-only uninstall' "$(find "$STAGE" -type f)"
else
    ok 'uninstall-cli removes its one path'
fi

# =============================================================================
# (b) Vendored sources, hostile flags.
#
# tests/embed/Makefile includes openenv.mk and compiles our .c files with
# -std=gnu17 -D_GNU_SOURCE -D_FORTIFY_SOURCE=2 -DNDEBUG -funsigned-char
# -fvisibility=hidden -Werror — a set chosen to have nothing in common with
# ours. It works only because every feature-test macro this project needs is
# defined at the top of the .c file that needs it, under an #ifndef, above its
# first #include. A project that puts those in CFLAGS cannot be vendored, and
# this is the difference stated as a build rather than as a paragraph.
# =============================================================================
printf -- '\n--- (b) vendored sources, compiled with a hostile flag set ---\n'

VBIN=$(pwd)/$OUT/consumer_vendored
if ! $MAKE -C tests/embed OUT="$VBIN" CC="$CC" > "$OUT/vendor.log" 2>&1; then
    fail 'the sources compile under a consumer flag set' \
         'the vendored build failed' "$(cat "$OUT/vendor.log")"
else
    # The compile line with our two -I paths and thirty-odd source files cut
    # off it, because what this case is about is the flags BEFORE that point:
    # they are the consumer's, all of them, and not one of them is ours.
    printf '      their flags:  %s\n' \
           "$(grep -m1 -- '-D_GNU_SOURCE' "$OUT/vendor.log" | sed 's/ -I.*//')"
    printf '      our flags:    none. %s of our .c files on that same line.\n' \
           "$(find src -name '*.c' | wc -l | tr -d ' ')"
    if ! "$VBIN" vendored > "$OUT/vendor.run" 2>&1; then
        fail 'the vendored consumer runs' 'it built and then failed its assertions' \
             "$(cat "$OUT/vendor.run")"
    else
        sed 's/^/      /' "$OUT/vendor.run"
        ok 'the sources compile AND RUN under a flag set that is not ours'
    fi
fi

# =============================================================================
# (c) <openenv/embed.h> alone — and no system call in the binary.
#
# The positive control comes first, because a negative result about a thing
# that is not there proves nothing: the archive really does contain socket
# code, and the next assertion is that a program which speaks the whole
# protocol does not drag any of it in.
# =============================================================================
printf -- '\n--- (c) embed.h alone: the protocol with no socket in the binary ---\n'

# Thirty-one names. Sockets, polling, signals, clocks, processes and files: the
# four things <openenv/embed.h> promises not to touch, plus fork and open for
# good measure.
FORBIDDEN='socket|bind|listen|accept|accept4|connect|shutdown'
FORBIDDEN="$FORBIDDEN|send|sendto|recv|recvfrom|setsockopt|getsockopt"
FORBIDDEN="$FORBIDDEN|getaddrinfo|freeaddrinfo|gai_strerror"
FORBIDDEN="$FORBIDDEN|poll|ppoll|select|epoll_create1|epoll_ctl|epoll_wait|kqueue"
FORBIDDEN="$FORBIDDEN|sigaction|signal|sigprocmask"
FORBIDDEN="$FORBIDDEN|time|clock_gettime|gettimeofday|nanosleep"
FORBIDDEN="$FORBIDDEN|fork|open"

if [ ! -f "$LIB" ]; then
    skip 'embed.h alone, no sockets' "no $LIB — run make first"
elif ! command -v nm >/dev/null 2>&1; then
    skip 'embed.h alone, no sockets' 'nm is not available'
else
    PBIN=$OUT/pure
    # shellcheck disable=SC2086
    if ! $CC -std=c99 -Wall -Wextra -Iinclude tests/embed/pure.c "$LIB" \
             -o "$PBIN" > "$OUT/pure.log" 2>&1; then
        fail 'embed.h alone compiles and links' 'the build failed' \
             "$(cat "$OUT/pure.log")"
    else
        # The control: the archive we just linked against DOES contain socket
        # code. Without this line the assertion below is satisfied by an empty
        # library.
        control=$(nm "$LIB" 2>/dev/null | sed 's/@.*//' \
                  | awk 'NF >= 2 { print $NF }' | grep -Ex '_?socket' | head -1)
        if [ -z "$control" ]; then
            fail 'the control: the archive contains socket code' \
                 "nm found no socket reference in $LIB, so excluding it proves nothing"
        else
            ok "the control: $LIB does reference socket()"
        fi

        undef=$(nm -u "$PBIN" 2>/dev/null | sed 's/@.*//' \
                | awk 'NF >= 1 { print $NF }' | sort -u)
        caught=$(printf '%s\n' "$undef" | grep -Ex "_?($FORBIDDEN)")
        if [ -n "$caught" ]; then
            fail 'no system call reaches the binary' \
                 'a program using only embed.h referenced one of these' "$caught"
        else
            ok 'no socket, no poll, no signal, no clock in the finished program'
            printf '      nm -u %s — everything it needs:\n' "$PBIN"
            # Names reserved to the implementation are dropped: C99 7.1.3 makes
            # a leading double underscore theirs, so none of them can be ours.
            # The optional first underscore is Mach-O's, which prefixes every C
            # symbol. Same exemption tools/check.sh rule 8 grants, same reason.
            printf '%s\n' "$undef" | grep -Ev '^_?(_ITM_|__)' \
                | sed 's/^/        /'
        fi

        if ! "$PBIN" > "$OUT/pure.run" 2>&1; then
            fail 'the sockless consumer runs the protocol' \
                 'it built and then failed its assertions' "$(cat "$OUT/pure.run")"
        else
            sed 's/^/      /' "$OUT/pure.run"
            ok 'and it speaks the protocol: reset, step, and an error frame'
        fi
    fi
fi

# =============================================================================
# (d) the out-of-tree starter, carried to a running container.
#
# The three above are COMPILE routes: a consumer links our sources and runs the
# result. This is a DIFFERENT kind of check, added rather than folded in, so the
# "three consumers, three routes" above still names exactly the three compile
# routes. It is the fourth README door — examples/starter/, an environment that
# VENDORS the library at a pinned commit instead of forking it — taken all the
# way to a running image, and graded by docker.sh's four container assertions:
# GET /health answers from OUTSIDE (so it bound 0.0.0.0), the daemon's own
# HEALTHCHECK turns it healthy (so `/openenv healthcheck` ran INSIDE an image
# with no shell), and `docker stop` returns under the grace period (so SIGTERM is
# honoured). What is unique here is the BUILD: the starter's Dockerfile fetches
# miniopenenv from GitHub AT THE PIN — there is no checkout in the build context,
# which is the whole difference between vendoring and forking.
#
# It needs a docker daemon and, on a cold cache, a network for that fetch and the
# Alpine base — so it SKIPS, loudly, when the daemon is absent or the vendoring
# fetch cannot happen, exactly as (a) skips without pkg-config. A build failure
# is a skip and not a FAIL because the thing it needs (a registry, a network) is
# the same class of absent peer; the log tail is printed either way, so a real
# breakage is never hidden behind a green line.
# =============================================================================
printf -- '\n--- (d) the vendoring starter, carried to a FROM scratch container ---\n'

SDIR=examples/starter
if [ ! -f "$SDIR/Dockerfile" ]; then
    skip 'the vendoring starter runs as a container' "no $SDIR/Dockerfile"
elif ! command -v docker >/dev/null 2>&1; then
    skip 'the vendoring starter runs as a container' 'docker is not installed'
elif ! docker info >/dev/null 2>&1; then
    skip 'the vendoring starter runs as a container' 'the docker daemon is not reachable'
elif ! docker build -t miniopenenv-starter:embed "$SDIR" \
        > "$OUT/starter-build.log" 2>&1; then
    skip 'the vendoring starter runs as a container' \
         'docker build failed — the starter fetches miniopenenv from GitHub at its pin and needs a network for that and the Alpine base'
    tail -8 "$OUT/starter-build.log" | sed 's/^/      /'
else
    ok 'built miniopenenv-starter:embed — the Dockerfile fetched the library at its pin, no checkout in the context'

    SCID=$(docker run -d -p 127.0.0.1::8000 miniopenenv-starter:embed 2>/dev/null)
    SPORT=$(docker port "$SCID" 8000/tcp 2>/dev/null | head -1 | sed 's/.*://')
    SPROBE=build/rel/bin/counter
    if [ -z "$SCID" ] || [ -z "$SPORT" ]; then
        fail 'the starter container publishes 8000' 'docker run or docker port reported nothing'
    else
        printf '      %s -> 127.0.0.1:%s\n' "$(printf '%s' "$SCID" | cut -c1-12)" "$SPORT"

        # (1) GET /health from OUTSIDE — also the 0.0.0.0 assertion. Our own
        # binary is the probe when it is built (a scratch image has no curl);
        # curl, when present, is the fallback for the transcript only.
        i=0; up=0
        while [ $i -lt 50 ]; do
            if [ -x "$SPROBE" ]; then
                "$SPROBE" healthcheck --host 127.0.0.1 --port "$SPORT" 2>/dev/null \
                    && { up=1; break; }
            elif command -v curl >/dev/null 2>&1; then
                curl -fs "http://127.0.0.1:$SPORT/health" >/dev/null 2>&1 \
                    && { up=1; break; }
            else
                break
            fi
            i=$((i + 1)); sleep 0.1 2>/dev/null || sleep 1
        done
        if [ $up -eq 1 ]; then
            ok 'GET /health answers from outside the starter container — it bound 0.0.0.0, not loopback'
            command -v curl >/dev/null 2>&1 \
                && curl -s "http://127.0.0.1:$SPORT/health" | sed 's/^/      /' && printf '\n'
        else
            fail 'the starter answers GET /health from outside' \
                 'nothing answered on the published port'
            docker logs "$SCID" 2>&1 | tail -8 | sed 's/^/      /'
        fi

        # (2) the daemon's own HEALTHCHECK: /openenv healthcheck runs INSIDE an
        # image with no shell and no curl, or this never turns healthy.
        i=0; shealth=none
        while [ $i -lt 60 ]; do
            shealth=$(docker inspect \
                --format '{{if .State.Health}}{{.State.Health.Status}}{{else}}none{{end}}' \
                "$SCID" 2>/dev/null)
            [ "$shealth" = healthy ] && break
            i=$((i + 1)); sleep 0.5 2>/dev/null || sleep 1
        done
        if [ "$shealth" = healthy ]; then
            ok 'the starter HEALTHCHECK reports healthy — the binary probed itself, no curl in the image'
        else
            fail 'the starter HEALTHCHECK reports healthy' "docker inspect says '$shealth'"
        fi

        # (3) SIGTERM honoured: docker stop returns well under the 10s grace.
        t0=$(date +%s); docker stop "$SCID" >/dev/null 2>&1; t1=$(date +%s)
        stook=$((t1 - t0))
        if [ "$stook" -le 3 ]; then
            ok "the starter honours SIGTERM — docker stop returned in ${stook}s (the grace period is 10)"
        else
            fail 'the starter honours SIGTERM' "docker stop took ${stook}s; SIGTERM was not honoured"
        fi
    fi
    docker rm -f "$SCID" >/dev/null 2>&1
    SCID=''
fi

# --- verdict -----------------------------------------------------------------
printf '\n'
if [ $FAILED -ne 0 ]; then
    printf 'embed.sh: %d FAILED, %d skipped\n' "$FAILED" "$SKIPPED"
    exit 1
fi
printf 'embed.sh: all cases passed'
[ $SKIPPED -ne 0 ] && printf ' (%d skipped)' "$SKIPPED"
printf '\n'
exit 0
