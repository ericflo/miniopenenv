# =============================================================================
# openenv.mk — the vendoring fragment. Eight variables; include it and build.
#                Four of the eight are the per-layer subsets described under
#                SUBSETS below, and a consumer who does not want them uses
#                three: OPENENV_SRC, OPENENV_CFLAGS, OPENENV_LIBS.
#
# WHAT THIS IS      What you include when you have this repository as a git
#                   submodule and you want its sources compiled by YOUR build
#                   with YOUR flags. It states where the sources are and what
#                   include path they need, and stops.
# WHAT THIS IS NOT  A build. It defines no rule, no target, no recipe and no
#                   flag. Nothing here can fight your Makefile, because there is
#                   nothing here to fight with.
#
# USE IT LIKE THIS.
#
#     include third_party/miniopenenv/openenv.mk
#
#     myapp: myapp.c $(OPENENV_SRC)
#             $(CC) $(MY_FLAGS) $(OPENENV_CFLAGS) $^ -o $@ $(OPENENV_LIBS)
#
# There is no OPENENV_DIR to set. `$(lastword $(MAKEFILE_LIST))` is the path
# make used to reach THIS file, so the directory is derived from the include
# line you already wrote and cannot disagree with it.
#
# WHY THERE ARE NO -D FLAGS HERE, WHICH IS THE ENTIRE POINT OF THIS FILE.
#   The line above compiles our sources with $(MY_FLAGS) — yours — and they
#   still work, because every feature-test macro this project needs
#   (_POSIX_C_SOURCE, _DARWIN_C_SOURCE) is defined at the top of the .c file
#   that needs it, above its first #include, with an #ifndef guard. A project
#   that puts those in CFLAGS is a project you cannot vendor: the moment your
#   flags replace its flags, <netdb.h> stops declaring getaddrinfo and the
#   failure reads like our bug.
#
#   tests/embed/ case (b) is that claim under test rather than under assertion.
#   It compiles this variable list with a flag set chosen to be hostile —
#   -std=gnu17 -D_GNU_SOURCE -D_FORTIFY_SOURCE=2 -funsigned-char -Werror and
#   more — and then RUNS the result and diffs the protocol bytes.
#
# THE ONE THING TO KNOW ABOUT OPENENV_CFLAGS.
#   It carries TWO include paths, and the second one is the src/ directory,
#   because our own translation units include each other as "wire/json.h" and
#   "proto/encode.h". If your tree also has a top-level `wire/` or `proto/`,
#   ours will shadow it inside our sources — and only inside them, since we add
#   nothing to your own compiles. Linking the installed static library instead
#   (`make install`, then pkg-config) has no such effect; that route needs only
#   $(INCLUDEDIR), and the choice between the two routes is really this
#   paragraph.
#
# SUBSETS. The four layers are separate variables because a consumer who wants
# the protocol without the sockets can say so. In practice they should not
# bother: link the static archive and the linker does the selection for them,
# which is what tests/embed/ case (c) demonstrates — a program that speaks the
# whole protocol, linked against the archive that contains the entire server,
# whose undefined-symbol list contains no system call at all.
# =============================================================================

OPENENV_DIR := $(dir $(lastword $(MAKEFILE_LIST)))

OPENENV_WIRE_SRC   := $(sort $(wildcard $(OPENENV_DIR)src/wire/*.c))
OPENENV_PROTO_SRC  := $(sort $(wildcard $(OPENENV_DIR)src/proto/*.c))
OPENENV_SERVER_SRC := $(sort $(wildcard $(OPENENV_DIR)src/server/*.c))
OPENENV_CLIENT_SRC := $(sort $(wildcard $(OPENENV_DIR)src/client/*.c))

OPENENV_SRC    := $(OPENENV_WIRE_SRC) $(OPENENV_PROTO_SRC) \
                  $(OPENENV_SERVER_SRC) $(OPENENV_CLIENT_SRC)
OPENENV_CFLAGS := -I$(OPENENV_DIR)include -I$(OPENENV_DIR)src
OPENENV_LIBS   :=
