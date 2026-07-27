# =============================================================================
# tests/embed/Makefile — the vendoring consumer's OWN build. Case (b).
#
# WHAT THIS IS      What somebody's Makefile looks like after they add this
#                   repository as a git submodule: one `include`, one rule, and
#                   their own flags on the compile line.
# WHAT THIS IS NOT  Part of this project's build. The root Makefile never
#                   recurses into here; tools/embed.sh invokes it, and only
#                   after `make install` has proved the other route.
#
# THE HOSTILE FLAG SET, AND WHY IT IS THE POINT OF THIS FILE.
#
# CFLAGS below is not our flag set. It is not even a friendly flag set. Every
# entry is there because it could plausibly break somebody who put their
# feature-test macros in the wrong place:
#
#   -std=gnu17           a different language dialect from the -std=c99 we
#                        promise. If any of our sources depended on C99-only
#                        semantics that gnu17 changed, this is where it shows.
#   -D_GNU_SOURCE        the macro half the world defines globally. Our .c files
#                        guard theirs with #ifndef, so both can be true at once.
#   -D_FORTIFY_SOURCE=2  re-declares memcpy/snprintf with size checks. It needs
#                        an optimiser, hence -O2, and it turns a class of latent
#                        overflow into an abort at run time — which matters
#                        because tools/embed.sh RUNS this binary.
#   -DNDEBUG             deletes every assert() in our sources. tools/check.sh
#                        rule 13 already forbids a struct whose layout depends
#                        on NDEBUG; this is the same rule from outside.
#   -funsigned-char      plain `char` becomes unsigned. Every byte in this
#                        library came off a socket and is classified by hand
#                        (there is no <ctype.h> here), so a single place that
#                        assumed a signed char would decode UTF-8 wrong — and
#                        the byte assertions in consumer.c would catch it.
#   -fvisibility=hidden  nothing here is a shared object, but a consumer whose
#                        project is will have this on globally, and a static
#                        archive built under it must still link.
#   -Werror              so that a warning from OUR sources under THEIR flags is
#                        this test failing, not scrollback.
#
# What is deliberately NOT here: -std=c99, -Wconversion, -Wshadow, and every
# other flag from the root Makefile. Those are our discipline. The claim under
# test is that a stranger does not have to adopt it.
#
# THE ONE LINE THAT MATTERS is the `include` below. There is no OPENENV_DIR to
# set, no configure step, and no copy of our source list here that could go
# stale — openenv.mk derives its own location and wildcards the four layers.
# =============================================================================

include ../../openenv.mk

CC     ?= cc
OUT    ?= consumer
CFLAGS  = -std=gnu17 -O2 -Wall -Wextra -Werror \
          -D_GNU_SOURCE -D_FORTIFY_SOURCE=2 -DNDEBUG \
          -funsigned-char -fvisibility=hidden -fno-common

.PHONY: all clean
all: $(OUT)

# $(OPENENV_SRC) is compiled here, in this recipe, with $(CFLAGS) above and no
# flag of ours anywhere on the line. That is the whole experiment.
$(OUT): consumer.c $(OPENENV_SRC)
	$(CC) $(CFLAGS) $(OPENENV_CFLAGS) $^ -o $@ $(OPENENV_LIBS)

clean:
	rm -f $(OUT)
