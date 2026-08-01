# =============================================================================
# Makefile — miniopenenv.
#
# WHAT THIS IS      The whole build. One file, no recursion into subdirectories,
#                   no autotools, no cmake, no configure, no generated makefiles.
# WHAT THIS IS NOT  A portability layer. There is exactly one #ifdef-bearing
#                   source file in this project (src/wire/net.c) and this
#                   Makefile is not allowed to become a second one: it defines
#                   NO -D flags. Feature-test macros live at the top of the .c
#                   files that need them, because a vendoring consumer compiles
#                   our sources with THEIR flags, not ours.
# REQUIRES          GNU make 3.81+ (what macOS ships as /usr/bin/make) and any
#                   C99 compiler. `make check-portability` is the target that
#                   keeps the C99 claim true.
#
# Knobs:  DEBUG=1  SAN=1  WERROR=1  NOSAN=1  CC=  PREFIX=  DESTDIR=
# Run `make help` for the target list.
# =============================================================================

CC      ?= cc
PREFIX  ?= /usr/local
DESTDIR ?=

# --- Warnings ----------------------------------------------------------------
# The first line is non-negotiable: it is the flag set the project promises to
# compile clean under. The second line is the rest of the discipline —
# -Wwrite-strings makes string literals const, -Wconversion catches the silent
# narrowing that turns an attacker's 64-bit length claim into a small size_t.
WARN = -std=c99 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wswitch-enum -Wvla
WARN += -Wstrict-prototypes -Wmissing-prototypes -Wold-style-definition \
        -Wwrite-strings -Wpointer-arith -Wcast-qual -Wformat=2 -Wundef

ifeq ($(WERROR),1)
WARN += -Werror
endif

# --- Build variants ----------------------------------------------------------
# Each variant gets its own object directory, so `make` and `make SAN=1` never
# hand each other an object built with different flags.
VARIANT  = rel
OPTFLAGS = -O2 -g
SANFLAGS =

ifeq ($(DEBUG),1)
VARIANT  = dbg
OPTFLAGS = -O0 -g3
endif

# float-cast-overflow IS NAMED, because it is in clang's `undefined` group and
# NOT in gcc's. C99 6.3.1.4 makes `(int64_t) d` undefined when d is out of
# range, and `{"action":{"amount":1e400}}` is one unauthenticated request that
# reaches such a cast — a real defect this project shipped, found by
# tests/fuzz/fuzz_http.c under clang and invisible to the same suite under gcc.
# Naming the check costs nothing and makes the two compilers check the same set.
ifeq ($(SAN),1)
VARIANT  = san
OPTFLAGS = -O1 -g3 -fno-omit-frame-pointer
SANFLAGS = -fsanitize=address,undefined,float-cast-overflow \
           -fno-sanitize-recover=all
endif

# --- Coverage: a FOURTH variant, with its own object tree -------------------
# This is the case item 11's flag stamp was built for. `--coverage` instruments
# every object it compiles; drop those into build/rel and the next plain `make`
# links the release binaries against gcov-poisoned objects and dies in
# `undefined reference to __gcov_init`. So coverage keys a variant of its OWN —
# build/cov — and the stamp guards the seam: the release tree stays release, the
# coverage tree stays coverage, and neither recompiles the other's objects under
# its own name. `make coverage` is the only thing that sets COVERAGE=1; it is
# never a default target and NEVER a gate, because coverage is a measurement and
# a measurement that can fail the build is a number people learn to route around.
#
# `-u __gcov_dump` ON THE LINK, AND IT IS LOAD-BEARING. The server tests fork a
# child, drive it over a socket, then kill it — and a killed child never writes
# its .gcda, so src/server/serve.c read 0% however hard the suite drove it. Under
# coverage the child now catches SIGTERM, leaves its loop and calls __gcov_dump()
# before _exit() (tests/cov.h). But a weak *undefined* reference does not pull
# that symbol out of libgcov.a — it stays NULL and the flush silently no-ops — so
# the link forces the archive member in. Off coverage the reference is NULL by
# design and the teardown is the SIGKILL it always was: no behavior change, and
# no -D of ours anywhere, exactly as the banner at the top of this file promises.
COVFLAGS   =
COVLDFLAGS =
ifeq ($(COVERAGE),1)
VARIANT    = cov
OPTFLAGS   = -O0 -g
COVFLAGS   = --coverage
COVLDFLAGS = --coverage -u __gcov_dump
endif

OBJDIR = build/$(VARIANT)

CPPFLAGS_ALL = -Iinclude -Isrc $(CPPFLAGS)
CFLAGS_ALL   = $(WARN) $(OPTFLAGS) $(SANFLAGS) $(COVFLAGS) $(CFLAGS)
LDFLAGS_ALL  = $(SANFLAGS) $(COVLDFLAGS) $(LDFLAGS)

# --- Sources -----------------------------------------------------------------
# The LAYERS are written out; the files inside a layer are discovered. The layer
# list is the architecture and it is stated here in dependency order:
#
#     wire  -> proto -> server
#                    -> client
#
# wire/ knows no application vocabulary; proto/ makes no syscall; server/ and
# client/ are the only layers that touch a socket. tools/check.sh enforces the
# first two; this variable order is the third statement of the same fact.
WIRE_SRC   = $(sort $(wildcard src/wire/*.c))
PROTO_SRC  = $(sort $(wildcard src/proto/*.c))
SERVER_SRC = $(sort $(wildcard src/server/*.c))
CLIENT_SRC = $(sort $(wildcard src/client/*.c))
LIB_SRC    = $(WIRE_SRC) $(PROTO_SRC) $(SERVER_SRC) $(CLIENT_SRC)
LIB_OBJ    = $(LIB_SRC:%.c=$(OBJDIR)/%.o)

# An archive with no members is not portable to create (Apple's ar refuses), so
# during early bring-up there simply is no archive and programs link the sources
# they need. This resolves itself the moment src/wire/ has content.
ifeq ($(strip $(LIB_OBJ)),)
LIB =
else
LIB = $(OBJDIR)/libopenenv.a
endif

ENV_SRC   = $(sort $(wildcard envs/*.c))
TOUR_SRC  = $(sort $(wildcard tour/*.c))
EX_SRC    = $(sort $(wildcard examples/*.c))
TEST_SRC  = $(sort $(wildcard tests/t_*.c))

# arcade/ IS THE OTHER SIDE OF THIS PROJECT'S OWN BOUNDARY, and the build says
# so by treating it like any stranger's code: environment servers and their
# network clients, written against the installed public header and nothing else. envs/ is
# corpus-coupled and may not change; the one oracle that names arcade/ skips
# when it is absent, so no corpus verdict or generated proof depends on it.
#
# It links -lm, which nothing else here does. arcade/cartpole.c integrates the
# Barto-Sutton-Anderson equations and calls sin and cos; that is one library
# flag on one link line, not a -D and not a portability layer.
ARCADE_SRC = $(sort $(wildcard arcade/*.c))

# The fuzz targets are NOT part of `all`, because they are built with a
# different sanitizer configuration and, when clang is present, with a different
# compiler entirely. `make fuzz` is their entry point. They are listed here so
# that check-portability and the formatter can see them.
FUZZ_SRC  = $(sort $(wildcard tests/fuzz/fuzz_*.c))
FUZZ_AUX  = tests/fuzz/standalone_main.c tests/fuzz/mkseeds.c
FUZZ_NAME = $(patsubst tests/fuzz/fuzz_%.c,%,$(FUZZ_SRC))
AUTO_SRC  = $(sort $(wildcard tests/autobahn/*.c))

# tests/embed/ is a THIRD-PARTY project that happens to live in our tree. It is
# never built by `all` and never linked against $(LIB) by a rule of ours —
# tools/embed.sh builds it three times, three different ways, and two of those
# ways must not know this Makefile exists. It is named here only so that
# check-portability and the formatter can see the files.
EMBED_SRC = $(sort $(wildcard tests/embed/*.c))

ENV_BIN    = $(patsubst envs/%.c,$(OBJDIR)/bin/%,$(ENV_SRC))
TOUR_BIN   = $(patsubst tour/%.c,$(OBJDIR)/bin/%,$(TOUR_SRC))
EX_BIN     = $(patsubst examples/%.c,$(OBJDIR)/bin/%,$(EX_SRC))
ARCADE_BIN = $(patsubst arcade/%.c,$(OBJDIR)/bin/%,$(ARCADE_SRC))
TEST_BIN   = $(patsubst tests/%.c,$(OBJDIR)/tests/%,$(TEST_SRC))

ALL_C     = $(LIB_SRC) $(ENV_SRC) $(TOUR_SRC) $(EX_SRC) $(ARCADE_SRC) \
            $(TEST_SRC) $(FUZZ_SRC) $(FUZZ_AUX) $(AUTO_SRC) $(EMBED_SRC)
ALL_H     = $(sort $(wildcard include/openenv/*.h) $(wildcard src/*/*.h) \
                   $(wildcard arcade/*.h) \
                   $(wildcard tests/*.h) $(wildcard tests/fuzz/*.h))

# --- Default target ----------------------------------------------------------
.PHONY: all
all: $(LIB) $(ENV_BIN) $(TOUR_BIN) $(EX_BIN) $(ARCADE_BIN) $(TEST_BIN)
	@echo "built: $(VARIANT)  lib=$(if $(LIB),$(LIB),<none yet>)  programs=$(words $(ENV_BIN) $(TOUR_BIN) $(EX_BIN) $(ARCADE_BIN) $(TEST_BIN))"

.PHONY: cli
cli: $(OBJDIR)/bin/openenv_cli
	@echo "cli: $(OBJDIR)/bin/openenv_cli"
	@echo "     $(OBJDIR)/bin/openenv_cli connect http://host:port"

# --- The flag stamp ----------------------------------------------------------
# THE BLIND SPOT: $(OBJDIR) keys on VARIANT alone (rel/dbg/san), so it partitions
# the three flag sets this Makefile itself chooses — and NOTHING ELSE. A build
# that varies the flags WITHOUT changing VARIANT — `make CFLAGS=--coverage`, the
# coverage build item 18 needs, is the case that bit us — drops incompatible
# objects into build/rel under the same names. The sources are unchanged, so the
# next plain `make` recompiles nothing and links the release binaries straight
# against gcov-instrumented objects, dying in a screenful of `undefined reference
# to __gcov_init` — out of a directory the VARIANT key swore was the release
# tree. VARIANT records which flags this Makefile picked; it cannot record the
# ones the caller added, and that gap is the whole defect.
#
# The stamp records what VARIANT cannot see. build/<variant>/.flags holds the
# exact CC + flag set the objects there were compiled with; every compile and
# link waits on `flagcheck` (an ORDER-ONLY prerequisite, so it runs once, before
# the first object, and stops the build before a single stale link happens), and
# it REFUSES in one sentence when the live flags do not match the stamp.
#
# REFUSE, not auto-clean, and the refusal is the safer of the two the plan
# offers. A silent `rm -rf` of the variant would throw away a coverage run's
# .gcda/.gcno — the very output the developer set those flags to collect — and,
# worse, two alternating flag sets (`make`, `make CFLAGS=...`, `make`, ...) would
# reclobber each other's entire object tree on every invocation, unasked and
# unseen. One `make clean` is cheap; leaving the decision with the caller is the
# same discipline the rest of this build keeps — make the boundary visible, then
# let the human cross it. No per-flag object directories: that is the scope creep
# the plan rejects by name.
FLAGSIG = CC=$(CC) :: CPPFLAGS=$(CPPFLAGS_ALL) :: CFLAGS=$(CFLAGS_ALL) :: LDFLAGS=$(LDFLAGS_ALL)

.PHONY: flagcheck
flagcheck:
	@mkdir -p $(OBJDIR)
	@stamp=$(OBJDIR)/.flags; sig='$(FLAGSIG)'; \
	 if [ -f "$$stamp" ] && [ "$$(cat "$$stamp")" != "$$sig" ]; then \
	    echo "build [$(VARIANT)]: $(OBJDIR) was compiled with a different flag set (e.g. a coverage build) — run 'make clean' before building with these flags."; \
	    exit 1; \
	 fi; \
	 printf '%s\n' "$$sig" > "$$stamp"

# --- Compile and link --------------------------------------------------------
$(OBJDIR)/%.o: %.c | flagcheck
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS_ALL) $(CFLAGS_ALL) -MMD -MP -c $< -o $@

$(OBJDIR)/libopenenv.a: $(LIB_OBJ)
	@mkdir -p $(@D)
	@rm -f $@
	$(AR) rcs $@ $(LIB_OBJ)

$(OBJDIR)/bin/%: envs/%.c $(LIB) | flagcheck
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS_ALL) $(CFLAGS_ALL) -MMD -MP $< $(LIB) -o $@ $(LDFLAGS_ALL)

$(OBJDIR)/bin/%: tour/%.c $(LIB) | flagcheck
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS_ALL) $(CFLAGS_ALL) -MMD -MP $< $(LIB) -o $@ $(LDFLAGS_ALL)

$(OBJDIR)/bin/%: examples/%.c $(LIB) | flagcheck
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS_ALL) $(CFLAGS_ALL) -MMD -MP $< $(LIB) -o $@ $(LDFLAGS_ALL)

# -lm goes LAST, after the objects that need it, because a static archive is
# searched once in command-line order and a math symbol referenced by a file to
# its right is a symbol the linker has already walked past.
$(OBJDIR)/bin/%: arcade/%.c $(LIB) | flagcheck
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS_ALL) $(CFLAGS_ALL) -MMD -MP $< $(LIB) -o $@ $(LDFLAGS_ALL) -lm

$(OBJDIR)/tests/%: tests/%.c $(LIB) | flagcheck
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS_ALL) $(CFLAGS_ALL) -MMD -MP $< $(LIB) -o $@ $(LDFLAGS_ALL)

# The programs are compiled and linked in one command, so their dependency files
# sit beside the BINARY and carry no .o suffix to strip. Including them matters
# more here than for the library: a test binary that did not notice a header
# change is a green suite reporting on code that is no longer there, and this
# project's whole claim is a byte diff.
-include $(LIB_OBJ:.o=.d)
-include $(ENV_BIN:=.d) $(TOUR_BIN:=.d) $(EX_BIN:=.d) $(ARCADE_BIN:=.d) \
         $(TEST_BIN:=.d)

# --- Tests -------------------------------------------------------------------
# `make test` is hermetic: no Python, no network for the protocol layer, and it
# runs the whole suite twice — once as built, once under ASan+UBSan with the
# arena switched to one real malloc per allocation, so a sanitizer sees genuine
# use-after-reset instead of a bump pointer moving backwards.
.PHONY: test test-run
test: test-run
ifneq ($(NOSAN),1)
ifneq ($(SAN),1)
	@echo "--- second pass: ASan + UBSan + OE_ARENA_DEBUG_MALLOC=1 ---"
	@$(MAKE) --no-print-directory SAN=1 test-run
endif
endif

# THE CHECK COUNT IS ADDED UP HERE AND COMPARED TO EVERY DOCUMENT THAT STATES
# IT, because a number in a document that its producer does not also assert is a
# number nobody re-checks. Four separate counts in this repository went stale
# exactly that way. The tests already print their own totals; this adds them and
# refuses when a document says something else.
#
# THE LIST IS A VARIABLE AND NOT A LITERAL, AND THAT IS THE REPAIR. This rule
# read README.md alone, so tests/README.md — the file whose entire subject is
# the test suite — sat at 10,884 against a run of 10,936 with every gate green.
# `tools/check.sh` rule 22e reads CHECKS_STATED_IN back out of this Makefile and
# fails if any OTHER document states the sum, so the two halves close the loop:
# nothing may quote this number anywhere the producer is not looking.
CHECKS_STATED_IN = README.md tests/README.md

# `tee` rather than a captured variable so a hanging test still shows where it
# hung; the exit status travels through a file because a POSIX pipeline reports
# the status of its LAST command and `pipefail` is not POSIX.
test-run: $(TEST_BIN)
	@if [ -z "$(strip $(TEST_BIN))" ]; then \
	    echo "test [$(VARIANT)]: no tests/t_*.c yet — nothing to run"; \
	else \
	    d=$$(mktemp -d "$${TMPDIR:-/tmp}/oetest.XXXXXX") || exit 1; \
	    fail=0; \
	    for t in $(TEST_BIN); do \
	        ( OE_ARENA_DEBUG_MALLOC=$(if $(filter san,$(VARIANT)),1,0) $$t; \
	          echo $$? >"$$d/rc" ) | tee -a "$$d/log"; \
	        [ "$$(cat $$d/rc)" = 0 ] || fail=1; \
	    done; \
	    ran=$$(sed -n 's/^ok  *[A-Za-z0-9_]*: \([0-9][0-9]*\) checks,.*/\1/p' "$$d/log" \
	           | awk '{ s += $$1 } END { print s + 0 }'); \
	    rm -rf "$$d"; \
	    [ $$fail -eq 0 ] || { echo "test [$(VARIANT)]: FAILED"; exit 1; }; \
	    for f in $(CHECKS_STATED_IN); do \
	        [ -f "$$f" ] || continue; \
	        said=$$(grep -oE '[0-9][0-9,]* checks, run twice' "$$f" \
	                | head -1 | sed 's/ checks.*//; s/,//g'); \
	        if [ -z "$$said" ]; then \
	            echo "test [$(VARIANT)]: $$f no longer says '<N> checks, run twice'," \
	                 "so this count is guarding nothing there. Restore the phrase" \
	                 "or take the file out of CHECKS_STATED_IN."; \
	            exit 1; \
	        fi; \
	        if [ "$$said" != "$$ran" ]; then \
	            echo "test [$(VARIANT)]: $$f says $$said checks; this run made $$ran"; \
	            exit 1; \
	        fi; \
	    done; \
	    echo "test [$(VARIANT)]: all $(words $(TEST_BIN)) binaries passed, $$ran checks"; \
	fi

# --- Checks ------------------------------------------------------------------
# `make check` is the gate: the mechanical rules first (they are fast and they
# fail loudly), then the tests.
.PHONY: check
check: all
	@CC="$(CC)" sh tools/check.sh
	@$(OBJDIR)/bin/openenv_cli --self-test
	@$(MAKE) --no-print-directory test

# This target is what makes "C99, no extensions, no flags of ours" true rather
# than aspirational: every translation unit is compiled with exactly the four
# flags below and nothing else. If a file needs _POSIX_C_SOURCE, it defines it
# itself, before its first #include, and this target proves it.
#
# -Itests is an include PATH and not a flag in the sense this target is about:
# tests/fuzz/fuzz_http.c includes tests/counter_env.h, which a quoted include
# finds from tests/ and not from tests/fuzz/. The promise being kept here is
# "-std=c99 -pedantic-errors, and NO -D of ours"; where the headers live is not
# part of it.
PORTFLAGS = -std=c99 -pedantic-errors -Wall -Wextra -Iinclude -Isrc -Itests

.PHONY: check-portability
check-portability:
	@echo "check-portability: $(words $(ALL_C)) sources, $(words $(ALL_H)) headers, flags: -std=c99 -pedantic-errors -Wall -Wextra"
	@fail=0; \
	for f in $(ALL_C); do \
	    $(CC) $(PORTFLAGS) -fsyntax-only $$f || fail=1; \
	done; \
	for h in $(ALL_H); do \
	    $(CC) $(PORTFLAGS) -fsyntax-only -x c $$h || fail=1; \
	done; \
	[ $$fail -eq 0 ] || { echo "check-portability: FAILED"; exit 1; }; \
	echo "check-portability: ok"

# --- Coverage ----------------------------------------------------------------
# `make coverage` builds the whole suite in the build/cov variant, runs every
# test once so the .gcda counters exist, and prints per-file LINE coverage for
# the library, ASCENDING — worst first, because the top of that list is the next
# test worth writing. It NEVER gates: a coverage number that can fail the build
# is a number contributors learn to route around, and this is a measurement, not
# a rule. (The rule that DOES read this data — every public function executes at
# least once — lives in tools/check.sh, reads what this target leaves in
# build/cov, and LOUD-SKIPs when gcov is absent.)
#
# Two invocations, because the recursive one is how COVERAGE=1 reaches the
# compile and link flags without the outer `make` having to know the variant.
# `-k` so one failing test still leaves usable data for the rest.
.PHONY: coverage coverage-run
coverage:
	@if ! command -v gcov >/dev/null 2>&1; then \
	    echo "coverage: gcov is not installed — skipping (this is a measurement, not a gate)"; \
	else \
	    $(MAKE) --no-print-directory COVERAGE=1 coverage-run; \
	fi

coverage-run: all
	@echo "--- running the suite under --coverage (build/cov) ---"
	@for t in $(TEST_BIN); do \
	    OE_ARENA_DEBUG_MALLOC=0 "$$t" >/dev/null 2>&1 || \
	        echo "  (note: $$t exited non-zero; its counters are still recorded)"; \
	done
	@echo
	@sh tools/coverage.sh report $(OBJDIR) || \
	    echo "coverage: no gcov data produced (is gcov present and the build instrumented?)"
	@echo
	@echo "coverage: measurement only; nothing here gates. The every-public-function"
	@echo "          rule reads this same data on the next 'make check'."

# --- The negative check ------------------------------------------------------
# `make check-negative` proves the gate has teeth: for each rule in check.sh it
# injects the one violation that rule guards, runs check.sh, and asserts the rule
# fails BY NAME — then reverts. A rule whose injection does NOT trip it is an
# ANCHOR-MISS, a loud failure of check-negative itself, because a rule that can
# only ever pass is the probe's silent-zero incident wearing a green light.
#
# MANUAL, never part of `make check`: it mutates the tree and runs the whole gate
# dozens of times (minutes), and one of its rows rebuilds the library. Same
# standing as `make mutate`. Pass a substring to run one row: `make check-negative
# NEG=banned`.
NEG ?=
.PHONY: check-negative
check-negative:
	@CC="$(CC)" sh tools/check-negative.sh $(NEG)

# --- Mutation testing --------------------------------------------------------
# `make mutate` is the systematic version of the ad-hoc mutation testing that
# already found two real blind spots here — the WebSocket reward encoder and the
# pyrepr escape branches, both run by zero tests while every gate stayed green.
# For one source file at a time it makes a single small edit — an operator
# swapped, a boundary moved by one, a boolean flipped, a statement deleted —
# rebuilds, and asks the suite whether any test noticed. A mutant nothing notices
# is a SURVIVOR: a line the tests do not actually pin, which is either a missing
# test or a mutation with no observable effect.
#
# THE GRADER IS THE SAN LEG, and that is not an implementation detail. Some edits
# are only observable as undefined behaviour — validate.c's integral_real writes
# its range test on the double side precisely because the out-of-range cast past
# it is UB — so a plain build runs the broken mutant straight through (it
# SURVIVES, a false all-clear) while ASan/UBSan aborts on it (it is KILLED). So
# mutate builds SAN=1 and runs each test binary under OE_ARENA_DEBUG_MALLOC=1,
# which is exactly the second leg of `make test`. tools/mutate.py says all of
# this, loudly, in its header and its output.
#
# MANUAL, never part of `make check`, same standing as check-negative: it
# rebuilds and reruns the suite once per mutant — minutes for a file, an hours
# sweep across the tree — and a hermetic gate every contributor runs cannot host
# that. The survivor ledger is a printed report COMPARED HERE, inside this
# target, against the accept-list (tools/mutate.accept) — an unexpected survivor
# or a stale accept fails the run — and it is deliberately NOT a rule in
# check.sh. Defaults to the two files above; MUT selects others (a path or a
# substring), MUTMAX caps the count for a quick smoke:
#   make mutate                        the two default files
#   make mutate MUT=src/proto/decode.c one file
#   make mutate MUT=ws MUTMAX=20        20 mutants of the file(s) matching "ws"
MUT ?=
MUTMAX ?=
.PHONY: mutate
mutate:
	@python3 tools/mutate.py $(if $(MUTMAX),--max $(MUTMAX),) $(MUT)

# --- The conformance ledger --------------------------------------------------
# t_replay writes build/conformance/expectations.json — one machine-readable
# verdict per exchange in the captured corpus — when OE_CONFORMANCE_LEDGER names
# the file. A second-language implementer (Go, Rust, anything) grades themselves
# against that file without reading a line of C; docs/CONFORMANCE.md is the
# four-sentence how. The variable GATES the write, so a plain `make test`
# produces no ledger; `make check` regenerates it and fails if its entry count
# ever drifts from the total the test asserts. build/ is gitignored: the artifact
# is derived here on demand, never committed. The rel binary is the producer.
.PHONY: conformance
conformance: build/rel/tests/t_replay
	@mkdir -p build/conformance
	@OE_CONFORMANCE_LEDGER=build/conformance/expectations.json build/rel/tests/t_replay \
	    > build/conformance/replay.log 2>&1 \
	    || { echo 'conformance: t_replay failed:'; cat build/conformance/replay.log; exit 1; }
	@sed -n 's/^  ledger:/conformance:/p' build/conformance/replay.log

# --- Interop -----------------------------------------------------------------
# The half of correctness `make test` cannot reach: a second implementation.
# Fifteen oracles in eight families, none of them ours — the reference project's
# own validator (1), the upstream Python client against four servers of ours
# (2a-2e) and learning to play a fifth (8), our client — library and the
# hand-written wire/-only tour — against
# the upstream Python server (3a-3d), the official Model Context Protocol SDK
# refusing both implementations the same way (4), a stdlib-only Python server
# that bounds how small a tool surface can be (5), a real trainer's tool-
# discovery predicate reading our schema (6), and a live clock measuring the
# connection lifetime the corpus forced Connection: close and never saw (7).
# Deliberately NOT part of `check`: it needs a reference tree and a virtualenv
# this project does not ship, and it skips cleanly without them.
.PHONY: interop
interop: all
	@BIN='$(abspath $(OBJDIR)/bin)' sh tools/interop.sh

# --- Interop, the heavier peers ----------------------------------------------
# Three checks that need more than the oracles' curl-and-venv. Each ships its own
# runner that supplies the dependency and SKIPS, loudly and green, when it is
# absent, so not one of them belongs in `make check`:
#   interop-docker  the launcher TRL and verifiers actually call —
#                   GenericEnvClient.from_docker_image(...) resolved, reset,
#                   stepped to done — through a real daemon (item 15). Builds the
#                   image if it is not already local.
#   drift           SAME/CHANGED for the seven reference files that bear the wire
#                   this project replicates, the corpus pin against upstream; it
#                   reads a git checkout and fetches, so it is a report and never
#                   a gate (item 14).
#   bench           reset/step throughput, and the RSS-stays-flat leak gate that
#                   is the only thing here that can fail — ours beside the
#                   reference server when the venv provides one (item 23).
.PHONY: interop-docker
interop-docker:
	@sh interop/docker_launch.sh

.PHONY: drift
drift:
	@python3 interop/drift.py

.PHONY: bench
bench: all
	@BIN='$(abspath $(OBJDIR)/bin/counter)' sh interop/bench.sh

# --- The demo ----------------------------------------------------------------
# The same two actions over both transports: HTTP says 2 and 2, the WebSocket
# says 2 and 4. It is the shortest complete explanation of what WS /ws is FOR,
# and README.md prints its transcript — so it is a target that ASSERTS its own
# punchline rather than a paragraph, and it fails if the claim ever stops being
# true. Not part of `check`: it binds a port and shells out to curl.
#
# BIN is relative here and absolute for interop, because this script never
# leaves the tree and its transcript is meant to be retyped: `build/rel/bin/...`
# is a command a reader can run, and an absolute path out of somebody else's
# home directory is not.
.PHONY: demo-stateless
demo-stateless: all
	@BIN='$(OBJDIR)/bin' sh tools/demo.sh

# --- The other demo, which is a test -----------------------------------------
# One recorded observation, read the two ways: from the top level of `data`,
# which is right, and from inside `observation`, which is what two shipped
# upstream clients do (envs/chess_env/client.py:73, envs/sumo_rl_env/client.py:107
# in the reference tree). The second one answers `false` about an episode that
# has ended — and it would answer `true` just as readily, because the key is not
# there and what comes back is the caller's own default.
#
# THE DEMO IS A TEST BINARY AND THAT IS THE POINT. A demonstration nobody
# asserts is a screenshot; this one runs the same walk `make check` runs, over
# every observation payload in the captured corpus, and fails if a single one of
# them ever carries a nested `reward` or `done`. It opens no port and needs no
# reference tree — the two cases behind it are pure functions over recorded
# bytes — so unlike demo-stateless it is already inside `make check`.
.PHONY: demo-two-readers
demo-two-readers: all
	@$(OBJDIR)/tests/t_client

# --- The arcade ---------------------------------------------------------------
# Twenty-two environment servers and three clients, all of them ordinary
# consumers of the public header. `make` already builds them; the targets here
# RUN them, which is the part that cannot be faked. The original recorded
# gallery remains fourteen servers; the math wing has its own short recording:
#
#   make arcade              build all twenty-five binaries and say where they are
#   make train-snake         start snake on its pinned port, train against it
#                            over a real WebSocket, print the curve, stop it
#   make task-dyna           start one synth-lab task server, point synthlab at
#                            it, print the demo and the sweep, stop it
#   make math-space          start one math server, point mathlab at it, verify
#                            correct/wrong/deterministic/frozen behavior, stop it
#   make record-math         run that check for all eight math servers
#   make record-arcade       do that for all fourteen, plus one hand-driven
#                            episode each (oe_probe, three steps), into
#                            arcade/recordings.txt
#   make arcade-up           start all fourteen and LEAVE them running, with a
#                            manifest naming where each one is
#   make arcade-down         stop exactly those, and nothing else
#
# THE PORTS ARE PINNED PER SERVER, one apart, because the recording runs all
# fourteen in sequence and a port left in TIME_WAIT by the previous one is the
# one failure that would look like a bug in the client. Override with PORT= for
# a single server when 88xx is taken on your machine.
#
# GAMES IS WRITTEN OUT AND NOT GLOBBED. arcade/*.c also contains the two
# clients, and `train train` is not a thing; the list is also the order the
# recording is written in, which is the order the site page prints. Wave 2's
# five are appended rather than interleaved, so the ports stay ascending and
# plates 1-5 keep their numbers — renumbering a plate is churn with no reader.
ARCADE_GAMES = bandit cartpole snake g2048 wordle \
               blackjack maze pong connect4 kuhn

# WAVE 3'S FOUR ARE A SECOND LIST, NOT FIVE MORE ENTRIES ON THE FIRST, because
# they are driven by a different client: `synthlab`, not `train` (CHARTER §3c —
# the seam is the algorithm family). They also take a decade of their own,
# 8821-8824, because 8811 is in the committed recording already: it serves
# interop/bandit_env.py in the ratio section, and one port number meaning two
# servers in one file is exactly the muddle pins exist to prevent.
ARCADE_TASKS = dyna inducto logic filtro

# The math wing is deliberately a third list. Its client does not train a
# policy and it does not share synthlab's grammars: it parses the prose each
# math server printed, recomputes the answer, then attacks the reward boundary.
ARCADE_MATH = measure algebra change space discrete chance evidence reason

ARCADE_PORT_bandit    = 8801
ARCADE_PORT_cartpole  = 8802
ARCADE_PORT_snake     = 8803
ARCADE_PORT_g2048     = 8804
ARCADE_PORT_wordle    = 8805
ARCADE_PORT_blackjack = 8806
ARCADE_PORT_maze      = 8807
ARCADE_PORT_pong      = 8808
ARCADE_PORT_connect4  = 8809
ARCADE_PORT_kuhn      = 8810
ARCADE_PORT_dyna      = 8821
ARCADE_PORT_inducto   = 8822
ARCADE_PORT_logic     = 8823
ARCADE_PORT_filtro    = 8824
ARCADE_PORT_measure   = 8831
ARCADE_PORT_algebra   = 8832
ARCADE_PORT_change    = 8833
ARCADE_PORT_space     = 8834
ARCADE_PORT_discrete  = 8835
ARCADE_PORT_chance    = 8836
ARCADE_PORT_evidence  = 8837
ARCADE_PORT_reason    = 8838

PORT ?=

# oe_probe IS A PREREQUISITE AND NOT A NICETY. Every plate on site/arcade.html
# pokes a freshly started server with it before any training happens, and the
# page's own three-command setup is `make arcade`, then a server, then a probe.
# A fresh clone that followed the page got "No such file or directory", because
# this target built the games and the trainer and left the one binary the page
# needs to somebody else's earlier full build. record-arcade already knew to
# ask for it.
.PHONY: arcade
arcade: $(ARCADE_BIN) $(OBJDIR)/bin/oe_probe
	@echo "arcade: $(words $(ARCADE_BIN)) binaries in $(OBJDIR)/bin — $(notdir $(ARCADE_BIN))"
	@echo "        plus oe_probe for byte-level inspection"
	@echo "        any running server works with: $(OBJDIR)/bin/openenv_cli connect URL"

# One target per game, and they are LISTED rather than pattern-matched into
# existence, so `make train-tetris` is an error a reader can act on rather than
# a rule that starts a server called tetris and waits for it forever. (The
# example used to be train-pong, which wave 2 made real — a joke that ages into
# a working target is a comment that has stopped being true.)
ARCADE_TRAIN = $(addprefix train-,$(ARCADE_GAMES))

.PHONY: $(ARCADE_TRAIN)
$(ARCADE_TRAIN): train-%: $(OBJDIR)/bin/% $(OBJDIR)/bin/train
	@BIN='$(OBJDIR)/bin' sh tools/arcade.sh play \
	    $* $(if $(PORT),$(PORT),$(ARCADE_PORT_$*)) $(TRAIN_ARGS)

# THE WING'S TARGETS ARE NOT CALLED train-, and the name is the honesty. Three
# of the four synthlab runs learn nothing at all — they parse the text, compute
# the answer and check it — so a target called `train-logic` would put a word in
# the run's mouth that its own header refuses (CHARTER §3c). `task-` says what
# happens: one task server, one client, one table.
ARCADE_TASK_RUN = $(addprefix task-,$(ARCADE_TASKS))

.PHONY: $(ARCADE_TASK_RUN)
$(ARCADE_TASK_RUN): task-%: $(OBJDIR)/bin/% $(OBJDIR)/bin/synthlab
	@BIN='$(OBJDIR)/bin' sh tools/arcade.sh play-task \
	    $* $(if $(PORT),$(PORT),$(ARCADE_PORT_$*)) $(TRAIN_ARGS)

# One target per math family. `mathlab` solves from input_text, then repeats the
# same seed, submits a correct-looking near miss, and steps past done; its flat
# exact table is a validation report, not a learning curve.
ARCADE_MATH_RUN = $(addprefix math-,$(ARCADE_MATH))
ARCADE_MATH_BIN = $(addprefix $(OBJDIR)/bin/,$(ARCADE_MATH)) \
                  $(OBJDIR)/bin/mathlab

.PHONY: math $(ARCADE_MATH_RUN)
math: $(ARCADE_MATH_BIN) $(OBJDIR)/bin/oe_probe
	@echo "math: 8 environment servers and mathlab in $(OBJDIR)/bin"
	@echo "      try: make math-measure"

$(ARCADE_MATH_RUN): math-%: $(OBJDIR)/bin/% $(OBJDIR)/bin/mathlab \
                              $(OBJDIR)/bin/oe_probe
	@BIN='$(OBJDIR)/bin' sh tools/math.sh play \
	    $* $(if $(PORT),$(PORT),$(ARCADE_PORT_$*)) $(MATH_ARGS)

.PHONY: record-math
record-math: $(ARCADE_MATH_BIN) $(OBJDIR)/bin/oe_probe
	@BIN='$(OBJDIR)/bin' NAMES='$(ARCADE_MATH)' \
	 PORTS='$(foreach m,$(ARCADE_MATH),$(ARCADE_PORT_$(m)))' \
	 sh tools/math.sh record arcade/math-recordings.txt

# THE RECORDING IS THE ONLY PLACE THE SITE'S NUMBERS COME FROM. It runs the real
# binaries — no fixtures, no hand-editing — and writes arcade/recordings.txt,
# which site/arcade.html quotes and `make site` refuses to publish a line
# outside of. Seeded, so a re-record reproduces the same games; the wall-clock
# figures are measured and therefore move, which is the honest half of the
# transaction. Budget (CHARTER §4, re-set for ten and unchanged by wave 3):
# under two minutes for the whole run, and no single server out-spending
# g2048's recorded twelve seconds. The wing's four cost under two seconds
# between them, which is why the line held without renegotiation.
.PHONY: record-arcade
record-arcade: $(ARCADE_BIN) $(OBJDIR)/bin/oe_probe
	@BIN='$(OBJDIR)/bin' GAMES='$(ARCADE_GAMES)' \
	 PORTS='$(foreach g,$(ARCADE_GAMES),$(ARCADE_PORT_$(g)))' \
	 TASKS='$(ARCADE_TASKS)' \
	 TASK_PORTS='$(foreach t,$(ARCADE_TASKS),$(ARCADE_PORT_$(t)))' \
	 sh tools/arcade.sh record arcade/recordings.txt

# --- The arcade, left running, for a training run -----------------------------
# EVERY OTHER ARCADE TARGET STARTS A SERVER AND STOPS IT AGAIN, because a target
# that returns to the prompt with processes still behind it is a target that has
# to be honest about them. These two are the exception, and the manifest is why:
# each of docs/TRAINING.md's three walkthroughs opens by hand-typing a table of
# servers and ports, and a table typed into a document is a table that goes stale
# in a document. `arcade-up` writes that table itself, from the pins below, as
# $(OBJDIR)/arcade.json — one object from a server's name to its base URL — and
# the shipped adapters read it. Everything else those adapters need is on the
# wire at GET /schema; the address of the wire is the one thing that is not.
#
# THE MANIFEST IS NOT A TRACKED FILE AND MUST NOT BECOME ONE. It names ports and
# a host, which are a machine's business, and it is produced in about a second by
# a target that also proves every one of them answered. It lives under build/,
# which is gitignored, so it adds no file to any count and `make clean` takes it.
#
# THE PINS ARE THE PINS. `up` reads the same ARCADE_PORT_* variables the
# recording, the plates and the train-<game> targets read, so the manifest cannot
# disagree with arcade/recordings.txt about where wordle is. Three overrides,
# each of them the way the rest of this file already works:
#
#   make arcade-up ARCADE_PORT_wordle=9005    one server somewhere else
#   make arcade-up HOST=0.0.0.0               bind wider than loopback
#   make arcade-up MANIFEST=/tmp/arcade.json  write the manifest elsewhere
#
# The manifest is written from whatever host and ports the run actually used, so
# an override needs no second edit — but MANIFEST= moves a path this Makefile
# cannot remember, so pass the same MANIFEST= to `arcade-down`.
#
# NOTHING DEPENDS ON THESE, and nothing may. `make check` is hermetic and binds
# no ports; these bind fourteen and leave them bound. They are run by a person
# who is about to train something.
.PHONY: arcade-up arcade-down
arcade-up: $(ARCADE_BIN) $(OBJDIR)/bin/oe_probe
	@BIN='$(OBJDIR)/bin' \
	 HOST='$(if $(HOST),$(HOST),127.0.0.1)' \
	 MANIFEST='$(if $(MANIFEST),$(MANIFEST),$(OBJDIR)/arcade.json)' \
	 NAMES='$(ARCADE_GAMES) $(ARCADE_TASKS)' \
	 PORTS='$(foreach g,$(ARCADE_GAMES) $(ARCADE_TASKS),$(ARCADE_PORT_$(g)))' \
	 sh tools/arcade.sh up

# NO PREREQUISITE, DELIBERATELY. `arcade-down` must work after `make clean` has
# removed the binaries out from under a running arcade — it reads a pidfile and
# signals numbers, and rebuilding fourteen servers in order to stop them would be
# the one way this target could fail when it is needed most.
arcade-down:
	@BIN='$(OBJDIR)/bin' \
	 MANIFEST='$(if $(MANIFEST),$(MANIFEST),$(OBJDIR)/arcade.json)' \
	 sh tools/arcade.sh down

# The math wing can stay up independently of the recorded arcade. Separate
# pidfiles make `math-down` incapable of stopping a game server and vice versa.
.PHONY: math-up math-down
math-up: $(ARCADE_MATH_BIN) $(OBJDIR)/bin/oe_probe
	@BIN='$(OBJDIR)/bin' \
	 HOST='$(if $(HOST),$(HOST),127.0.0.1)' \
	 PIDFILE='$(OBJDIR)/math.pids' \
	 MANIFEST='$(if $(MANIFEST),$(MANIFEST),$(OBJDIR)/math.json)' \
	 RUN_GROUP='math room' UP_TARGET='math-up' DOWN_TARGET='math-down' \
	 LOG_PREFIX='math' \
	 NAMES='$(ARCADE_MATH)' \
	 PORTS='$(foreach m,$(ARCADE_MATH),$(ARCADE_PORT_$(m)))' \
	 sh tools/arcade.sh up

math-down:
	@BIN='$(OBJDIR)/bin' \
	 PIDFILE='$(OBJDIR)/math.pids' \
	 MANIFEST='$(if $(MANIFEST),$(MANIFEST),$(OBJDIR)/math.json)' \
	 RUN_GROUP='math room' UP_TARGET='math-up' DOWN_TARGET='math-down' \
	 LOG_PREFIX='math' \
	 sh tools/arcade.sh down

# THE SHIPPED ADAPTERS, AGAINST THE ARCADE THAT IS ALREADY RUNNING. It binds no
# port of its own: `make arcade-up` did that, and this drives what it started.
# Not a dependency of `make test` or `make check`, which are hermetic and stay
# that way, and it skips in writing when the arcade is not built — arcade/ is
# outside the proof boundary and everything that touches it has to keep that
# promise.
.PHONY: adapters
adapters: $(ARCADE_BIN)
	@BIN='$(OBJDIR)/bin' \
	 MANIFEST='$(if $(MANIFEST),$(MANIFEST),$(OBJDIR)/arcade.json)' \
	 sh tools/adapters.sh

# --- The size ledger ---------------------------------------------------------
# "The protocol is N lines; the RFC plumbing beneath it is M; your environment
# is 35." That is a teaching fact, so it is a build target and not a sentence in
# a README that nobody re-measures.
.PHONY: lines
lines:
	@printf '%-28s %6s %7s\n' 'GROUP / DIRECTORY' 'CODE' 'TOTAL'
	@printf '%s\n' '-----------------------------------------------'
	@$(MAKE) --no-print-directory -s lines-row DIR=src/proto           LABEL='proto  (THE PROTOCOL)'
	@printf '%s\n' '-----------------------------------------------'
	@$(MAKE) --no-print-directory -s lines-row DIR=src/wire            LABEL='wire   (RFC plumbing)'
	@$(MAKE) --no-print-directory -s lines-row DIR=src/server          LABEL='server (I/O)'
	@$(MAKE) --no-print-directory -s lines-row DIR=src/client          LABEL='client (I/O)'
	@printf '%s\n' '-----------------------------------------------'
	@$(MAKE) --no-print-directory -s lines-row DIR=envs                LABEL='envs   (YOURS)'
	@$(MAKE) --no-print-directory -s lines-row DIR=tour                LABEL='tour'
	@$(MAKE) --no-print-directory -s lines-tour
	@$(MAKE) --no-print-directory -s lines-row DIR=examples            LABEL='examples'
	@$(MAKE) --no-print-directory -s lines-row DIR=tests               LABEL='tests'
	@$(MAKE) --no-print-directory -s lines-row DIR=include/openenv     LABEL='include (public API)'

# Helper for `lines`. Kept separate because a `wc -l` with no file arguments
# reads standard input and hangs, and empty directories are normal here.
# The split that carries the whole claim. tour/01_minimal.c is fenced into two
# programs — the protocol, and the socket plumbing uvicorn performs for the
# Python twin — and the number nobody can retrieve by looking at a file size is
# the first one. So it is a build target: the fences are grepped, the two halves
# are counted, and the README panel prints the fenced region rather than a
# paragraph asserting its size. Comment and blank lines are excluded from both
# sides, because a comparison of comment density is not the comparison being
# made.
#
# THE CLIENT'S HALF IS FENCED THE SAME WAY. tour/03_client.c is the OTHER chair
# — a client, wire/ only, driving the same episode — and it is fenced into a
# protocol region and a socket region exactly as 01_minimal is, so the claim
# that the CLIENT protocol is small (the twenty 8.B MUSTs) is a measurement and
# not a paragraph. Its protocol half is the headline; its socket half is larger
# than 01's, because a client INITIATES — it parses a URL, polls /health over
# HTTP and drives the handshake — where a server binds a port and answers.
#
# THE LAST STANZA IS THE LIBRARY STOP. tour/02_conformant.c is the same
# environment written with the library, and its whole-file count is printed
# beside the two hand-written halves because that contrast is the lesson of the
# file: it is smaller than 01's protocol region while serving fourteen more
# routes. It gets no fences, because it has no socket half to fence off — that
# is the number.
#
# THREE ROWS, NOT TWO, AND THE THIRD IS THE ARITHMETIC CLOSING. The fences cut
# the file into a protocol region and a socket region, and twelve `#include`
# lines plus one `#define` fall outside both — so `64 + 177` did not add up to
# the file's 254 and nothing said where the other thirteen went. The Python
# side's counted range includes its imports, so leaving ours uncounted made the
# headline comparison unlike-for-unlike; the residue row is how a reader sees
# that for themselves instead of being told the conclusion.
#
# THE PYTHON FIGURES ARE MEASURED WHEN THE REFERENCE TREE IS PRESENT AND MARKED
# WITH A `*` WHEN IT IS NOT, because this repository deliberately vendors no
# upstream code and a fresh clone has no reference/ directory. A starred number
# is RECORDED, not measured, and the recipe that produced it is:
#   git clone https://github.com/huggingface/OpenEnv && cd OpenEnv
#   git checkout 60ecc7b7d6ecf830448aa9fbf330e3c7cecbc542
#   sed -n '23,105p' tests/test_core/aca_integration_server.py | grep -cvE '^[[:space:]]*(#|$)'
# -> 78.  Or run `sh interop/setup.sh`, after which this target measures it.
# The socket count is 0 because uvicorn, not that file, owns the socket, and
# that stays a constant because there is nothing in the file to count.
.PHONY: lines-tour
lines-tour:
	@f=tour/01_minimal.c; \
	if [ ! -f $$f ]; then exit 0; fi; \
	a=`grep -n 'THE PROTOCOL BEGINS' $$f | head -1 | cut -d: -f1`; \
	b=`grep -n 'END OF THE PROTOCOL' $$f | head -1 | cut -d: -f1`; \
	n=`wc -l < $$f | tr -d ' '`; \
	if [ -z "$$a" ] || [ -z "$$b" ]; then \
	    printf '%-28s %6s\n' '  01_minimal (unfenced)' "$$n"; exit 0; \
	fi; \
	code() { sed -n "$$1,$$2 p" $$f \
	         | grep -vE '^[[:space:]]*(/\*|\*|//|$$)' | wc -l | tr -d ' '; }; \
	whole=`grep -vcE '^[[:space:]]*(/\*|\*|//|$$)' $$f`; \
	proto=`code $$a $$b`; sock=`code $$b $$n`; \
	printf '%-28s %6s\n' '  of which: THE PROTOCOL' "$$proto"; \
	printf '%-28s %6s\n' '  of which: the socket'   "$$sock"; \
	printf '%-28s %6s\n' '  of which: neither half' "`expr $$whole - $$proto - $$sock`"; \
	py=reference/OpenEnv/tests/test_core/aca_integration_server.py; \
	if [ -f $$py ]; then \
	    printf '%-28s %6s\n' '  the Python: PROTOCOL' \
	        "`sed -n '23,105p' $$py | grep -cvE '^[[:space:]]*(#|$$)'`"; \
	else \
	    printf '%-28s %6s\n' '  the Python: PROTOCOL' '78*'; \
	fi; \
	printf '%-28s %6s\n' '  the Python: the socket' '0*'
	@f=tour/03_client.c; \
	if [ ! -f $$f ]; then exit 0; fi; \
	a=`grep -n 'THE PROTOCOL BEGINS' $$f | head -1 | cut -d: -f1`; \
	b=`grep -n 'END OF THE PROTOCOL' $$f | head -1 | cut -d: -f1`; \
	n=`wc -l < $$f | tr -d ' '`; \
	if [ -z "$$a" ] || [ -z "$$b" ]; then \
	    printf '%-28s %6s\n' '  03_client (unfenced)' "$$n"; exit 0; \
	fi; \
	code() { sed -n "$$1,$$2 p" $$f \
	         | grep -vE '^[[:space:]]*(/\*|\*|//|$$)' | wc -l | tr -d ' '; }; \
	whole=`grep -vcE '^[[:space:]]*(/\*|\*|//|$$)' $$f`; \
	proto=`code $$a $$b`; sock=`code $$b $$n`; \
	printf '%-28s %6s\n' '  03_client: THE PROTOCOL' "$$proto"; \
	printf '%-28s %6s\n' '  03_client: the socket'   "$$sock"; \
	printf '%-28s %6s\n' '  03_client: neither half' "`expr $$whole - $$proto - $$sock`"
	@g=tour/02_conformant.c; \
	if [ ! -f $$g ]; then exit 0; fi; \
	printf '%-28s %6s\n' '  02_conformant: WHOLE FILE' \
	    "`grep -vcE '^[[:space:]]*(/\*|\*|//|$$)' $$g`"

# TWO COLUMNS, AND THE REASON IS THE WHOLE POINT OF THE TABLE.
#
# `lines-tour` above already excludes comment and blank lines from both sides
# of its comparison, and says why: "a comparison of comment density is not the
# comparison being made". This row used to do a raw `cat | wc -l`, so one table
# printed two different measurements and the flagship rows used the wrong one —
# which made the protocol layer look like it cost as much as RFC 6455, RFC 8259
# and HTTP/1.1 combined, while what was actually being counted was that its
# headers are 60-90% teaching comment. CODE is the comparison; TOTAL is the
# other honest number, and printing both is cheaper than choosing.
.PHONY: lines-row
lines-row:
	@files=`find $(DIR) -type f \( -name '*.c' -o -name '*.h' \) 2>/dev/null | sort`; \
	if [ -z "$$files" ]; then c=0; t=0; else \
	    c=`cat $$files | grep -vcE '^[[:space:]]*(/\*|\*|//|$$)'`; \
	    t=`cat $$files | wc -l | tr -d ' '`; \
	fi; \
	printf '%-28s %6s %7s\n' '$(LABEL)' "$$c" "$$t"

# --- Fuzzing -----------------------------------------------------------------
# Six targets, one entry point each, and an engine chosen by probe: clang's
# libFuzzer when it is installed and links, tests/fuzz/standalone_main.c when it
# is not. The MUTATION run is deliberately NOT part of `check` — a step whose
# duration is a parameter does not belong in the gate every contributor runs.
# But `make fuzz-run` with no SECONDS is a deterministic corpus replay under
# ASan + UBSan that takes a couple of seconds, and `tools/check.sh` runs exactly
# that on every `make check`: the property oracles and every committed seed.
#
#   make fuzz                 build the targets and derive the seed corpus
#   make fuzz-run             replay the corpus through all six
#   make fuzz-run SECONDS=60  ... and then mutate for a minute per target
SECONDS ?= 0

.PHONY: fuzz fuzz-run
fuzz:
	@CC="$(CC)" sh tools/fuzz.sh build

fuzz-run:
	@CC="$(CC)" sh tools/fuzz.sh run "$(SECONDS)"

# --- WebSocket conformance ---------------------------------------------------
# The Autobahn|Testsuite's fuzzingclient against tests/autobahn/echo.c, which is
# src/wire/ws.c and nothing else. Needs docker; skips loudly without it.
.PHONY: autobahn
autobahn: $(LIB)
	@CC="$(CC)" LIB="$(LIB)" sh tools/autobahn.sh

# --- Generated documentation -------------------------------------------------
# The installed header promises this ("`make docs` turns those tags into a
# three-column table, so the index of what is and is not protocol cannot drift
# from the code"), and a promise a build target does not keep is worse than no
# promise. Three documents, all derived, none hand-edited:
#
#   docs/BOUNDARY.md  every [WIRE]/[SDK]/[POLICY] tag with its symbol and site,
#                     then every SAFETY: line — the two boundaries, one index
#   docs/WARTS.md     every WART- marker with its four lines VERBATIM, and the
#                     CONF- citations as a table — twenty-five of them, covering
#                     the twenty-three numbered server requirements
#   docs/GAPS.md      every GAP- marker with its three lines verbatim. Separate
#                     from WARTS.md on purpose: a wart is a fact about the
#                     reference, a gap is a fact about the specification
#
# tools/check.sh runs the same script with --check, so a stale document or a
# malformed marker fails the build rather than waiting to be noticed.
.PHONY: docs
docs:
	@sh tools/gendocs.sh

# --- Install ------------------------------------------------------------------
# PREFIX is where the files will BE. DESTDIR is where they are being PUT. Every
# path below is $(DESTDIR)$(SOMEDIR) and every path that is WRITTEN INTO a file
# is $(SOMEDIR) alone — that one asymmetry is the whole of correct staging, and
# tools/embed.sh asserts it by grepping the staged .pc for DESTDIR.
#
# VERSION is here and in src/proto/value.c's oe_version(). tools/check.sh rule
# 21 fails the build when the two disagree, because a library that reports one
# version to pkg-config and another to its own callers is worse than a library
# with no version at all.
VERSION = 0.1.0

BINDIR       = $(PREFIX)/bin
LIBDIR       = $(PREFIX)/lib
INCLUDEDIR   = $(PREFIX)/include
PKGCONFIGDIR = $(LIBDIR)/pkgconfig

# THE .pc FILE GETS THE UNEXPANDED FORM, AND THAT IS NOT A DETAIL.
#
# A pkg-config file that says `libdir=/usr/local/lib` is a file nobody can
# relocate. One that says `libdir=${prefix}/lib` can be pointed anywhere from
# outside, with no edit:
#
#     pkg-config --define-variable=prefix=/tmp/stage/usr/local --cflags openenv
#
# which is exactly what tools/embed.sh does to compile against a staging tree,
# and exactly what a cross-compile does with a sysroot. So the two directories
# are rewritten back into terms of ${prefix} on their way into the file — but
# only when they actually START with it. Somebody who says LIBDIR=/usr/lib64
# with PREFIX=/usr has stated a path that is not under the prefix, and the
# patsubst leaves it alone rather than mangling it.
PC_LIBDIR     = $(patsubst $(PREFIX)%,$${prefix}%,$(LIBDIR))
PC_INCLUDEDIR = $(patsubst $(PREFIX)%,$${prefix}%,$(INCLUDEDIR))

PUBLIC_HDR = $(sort $(wildcard include/openenv/*.h))

# WHAT GOES INTO $(BINDIR), AND WHAT DOES NOT.
#
# The environments and the examples: they are programs, and a program that
# is only useful from a build directory is a program nobody runs twice.
#
# NOT tour/. `tour/01_minimal.c` opens with a banner saying it has no length
# caps, no timeouts and no depth limit and must not be exposed; putting it on
# $PATH under a name like `01_minimal` would be this repository contradicting
# its own loudest warning. The whole directory stays files you read and run from
# the tree, and tools/embed.sh derives the absence check from the directory so
# that a tour program added later is covered without an edit.
#
# NOT under its own name, either. `envs/echo.c` builds a program called `echo`,
# and `cp build/rel/bin/echo /usr/local/bin/echo` is how you discover which of
# /usr/local/bin and /bin comes first in your PATH — at two in the morning,
# from a shell script that has stopped working. Everything installed here is
# renamed `openenv-*`, the leading `oe_` of the examples is dropped so the
# prefix is not spelled twice, and the rename happens in the install recipe
# rather than in the build so that the names inside the tree stay the names the
# documentation uses.
INSTALL_BIN = $(ENV_BIN) $(EX_BIN)

# The small install for somebody who wants the client command and none of the
# example servers. This is deliberately separate from `install`: installing a
# generic client must not quietly put every repository environment on PATH.
.PHONY: install-cli uninstall-cli
install-cli: $(OBJDIR)/bin/openenv_cli
	@mkdir -p '$(DESTDIR)$(BINDIR)'
	@chmod 755 '$(DESTDIR)$(BINDIR)'
	@rm -f '$(DESTDIR)$(BINDIR)/openenv'
	@cp '$(OBJDIR)/bin/openenv_cli' '$(DESTDIR)$(BINDIR)/openenv'
	@chmod 755 '$(DESTDIR)$(BINDIR)/openenv'
	@echo "install-cli: $(DESTDIR)$(BINDIR)/openenv"

uninstall-cli:
	@rm -f '$(DESTDIR)$(BINDIR)/openenv'
	@echo "uninstall-cli: removed $(DESTDIR)$(BINDIR)/openenv"

# `install(1)` is not in POSIX and the BSD one has no -D, so this uses mkdir,
# cp and chmod — three utilities that are. `rm -f` before every cp because
# copying over a RUNNING executable is ETXTBSY, and re-installing over a live
# server is the ordinary case, not the exotic one.
.PHONY: install
install: all
	@mkdir -p '$(DESTDIR)$(LIBDIR)' '$(DESTDIR)$(INCLUDEDIR)/openenv' \
	          '$(DESTDIR)$(BINDIR)' '$(DESTDIR)$(PKGCONFIGDIR)'
	@# THE DIRECTORY MODES ARE EXPLICIT FOR THE SAME REASON THE FILE MODES ARE,
	@# and they were not. `mkdir -p` takes the caller's umask, so
	@# `(umask 000; make install)` produced a world-writable
	@# $(INCLUDEDIR)/openenv — any local user could replace openenv.h for every
	@# later compile — and a world-writable $(BINDIR). Measured, before this
	@# line: drwxrwxrwx on all four. `chmod` rather than `install -d` because
	@# install(1) is not in POSIX, which is the reason this whole target is
	@# mkdir/cp/chmod in the first place.
	@chmod 755 '$(DESTDIR)$(LIBDIR)' '$(DESTDIR)$(INCLUDEDIR)/openenv' \
	           '$(DESTDIR)$(BINDIR)' '$(DESTDIR)$(PKGCONFIGDIR)'
	@rm -f '$(DESTDIR)$(LIBDIR)/libopenenv.a'
	@cp $(LIB) '$(DESTDIR)$(LIBDIR)/libopenenv.a'
	@chmod 644 '$(DESTDIR)$(LIBDIR)/libopenenv.a'
	@echo "  $(DESTDIR)$(LIBDIR)/libopenenv.a"
	@for h in $(PUBLIC_HDR); do \
	    n=`basename $$h`; \
	    rm -f "$(DESTDIR)$(INCLUDEDIR)/openenv/$$n"; \
	    cp "$$h" "$(DESTDIR)$(INCLUDEDIR)/openenv/$$n" || exit 1; \
	    chmod 644 "$(DESTDIR)$(INCLUDEDIR)/openenv/$$n"; \
	    echo "  $(DESTDIR)$(INCLUDEDIR)/openenv/$$n"; \
	done
	@sed -e 's|@PREFIX@|$(PREFIX)|g' \
	     -e 's|@LIBDIR@|$(PC_LIBDIR)|g' \
	     -e 's|@INCLUDEDIR@|$(PC_INCLUDEDIR)|g' \
	     -e 's|@VERSION@|$(VERSION)|g' \
	     openenv.pc.in > '$(DESTDIR)$(PKGCONFIGDIR)/openenv.pc'
	@chmod 644 '$(DESTDIR)$(PKGCONFIGDIR)/openenv.pc'
	@echo "  $(DESTDIR)$(PKGCONFIGDIR)/openenv.pc"
	@for b in $(INSTALL_BIN); do \
	    base=`basename $$b`; \
	    if [ "$$base" = openenv_cli ]; then n=openenv; \
	    else n=openenv-`printf '%s' "$$base" | sed 's/^oe_//'`; fi; \
	    rm -f "$(DESTDIR)$(BINDIR)/$$n"; \
	    cp "$$b" "$(DESTDIR)$(BINDIR)/$$n" || exit 1; \
	    chmod 755 "$(DESTDIR)$(BINDIR)/$$n"; \
	    echo "  $(DESTDIR)$(BINDIR)/$$n"; \
	done
	@echo "install: openenv $(VERSION) -> $(DESTDIR)$(PREFIX)"

# The inverse, and it removes exactly what the recipe above wrote — no
# `rm -rf $(PREFIX)/include/openenv` that would take a stranger's files with it
# if the directory were ever shared, and no rmdir of $(BINDIR) or $(LIBDIR),
# which we did not create. The one directory this project owns outright is
# $(INCLUDEDIR)/openenv, so that one is rmdir'd — plain rmdir, which refuses a
# directory that still has something in it, and the `|| true` is there because
# that refusal is a correct outcome and not a failure.
.PHONY: uninstall
uninstall:
	@rm -f '$(DESTDIR)$(LIBDIR)/libopenenv.a' \
	       '$(DESTDIR)$(PKGCONFIGDIR)/openenv.pc'
	@for h in $(PUBLIC_HDR); do \
	    rm -f "$(DESTDIR)$(INCLUDEDIR)/openenv/`basename $$h`"; \
	done
	@rmdir '$(DESTDIR)$(INCLUDEDIR)/openenv' 2>/dev/null || true
	@for b in $(INSTALL_BIN); do \
	    base=`basename $$b`; \
	    if [ "$$base" = openenv_cli ]; then n=openenv; \
	    else n=openenv-`printf '%s' "$$base" | sed 's/^oe_//'`; fi; \
	    rm -f "$(DESTDIR)$(BINDIR)/$$n"; \
	done
	@echo "uninstall: openenv removed from $(DESTDIR)$(PREFIX)"

# --- Embedding ----------------------------------------------------------------
# The other half of `install`: proof that a stranger can consume this, three
# ways, each one actually compiled and actually run. See tests/embed/README.md.
#
#   (a) pkg-config, against a real `make install` into a temporary DESTDIR
#   (b) the sources vendored, compiled with a HOSTILE flag set that is not ours
#   (c) <openenv/embed.h> alone — the protocol with no socket in the binary,
#       and `nm -u` is what says so
#
# It is not part of `check` for the same reason `interop` is not: it installs
# things, it is measured in seconds rather than milliseconds, and it depends on
# pkg-config being present. It skips loudly, per case, when a tool is missing.
#
# THE VARIANT IS FORCED BACK TO THE DEFAULT, and that is worth a sentence.
# `make SAN=1 check-embed` would hand a stranger an archive whose every object
# needs -fsanitize=address on the link line — and a stranger's compile command
# does not have it, so the link fails with two hundred lines about
# __asan_report_load8 and nothing about packaging. Nobody ships a sanitized
# archive; the sanitizer's coverage of this code is `make SAN=1 test`. So this
# target builds the release variant whatever it was asked for.
.PHONY: check-embed
check-embed:
	@$(MAKE) --no-print-directory SAN= DEBUG= check-embed-run

.PHONY: check-embed-run
check-embed-run: all
	@CC="$(CC)" MAKE="$(MAKE)" LIB="$(LIB)" sh tools/embed.sh

# --- Container ----------------------------------------------------------------
# THE CONTAINER CONTRACT IS TWO SENTENCES: listen on 8000 bound 0.0.0.0, and
# answer GET /health. Everything else in the Dockerfile is a consequence.
#
# `make docker` builds it and then proves it: the image starts, the daemon's own
# HEALTHCHECK turns the container `healthy` (which can only happen if the
# binary's `healthcheck` subcommand ran INSIDE an image with no shell and no
# curl), a request from outside gets the right bytes back, and `docker stop`
# returns in under three seconds. Skips loudly with no docker.
#
#   make docker            build ghcr-style image from envs/counter.c
#   make docker OE_ENV=echo   ... from envs/echo.c instead
OE_ENV ?= counter

.PHONY: docker
docker:
	@OE_ENV="$(OE_ENV)" sh tools/docker.sh

# --- The site ----------------------------------------------------------------
# The public site: hand-written pages in site/, every docs/*.md and every
# sub-README rendered by tools/site.py, output to build/site/. Python 3
# standard library only — the generator for a project with no dependencies may
# not have one either — and no external request from the pages it emits: no
# CDN, no webfont, no analytics, no JavaScript. Every link is relative, so the
# output works opened from disk and served from /miniopenenv/ alike.
#
# `make site` is build then check, in that order and always both, because a
# generated site nobody link-checked is a set of 404s waiting for a stranger.
# site-check re-reads the OUTPUT, resolves every href on disk and every
# #fragment against the ids the target page really emitted, prints every dead
# one and then exits 1 — all of them, because a check that reports one broken
# link per run is a check somebody runs once. It also holds the two
# hand-written pages to the same bar the rest of the tree is held to: every
# line of every transcript on site/index.html must be a line of README.md,
# which `make check` in turn holds against `make lines` and the corpus, so a
# number cannot be invented for the web. Annotation lines (`~`, never a byte)
# are the exemption there. site/wire.html gets no exemption at all: every line
# it prints, annotation included, must be a line of site/wire.txt — one
# recorded oe_probe session, start to finish, unedited — so the wire page
# cannot put a word in the probe's mouth.
# tools/deploy-site.sh publishes build/site/ to gh-pages; it runs this target
# first and will not publish without it.
SITEDIR = build/site

.PHONY: site
site: site-build site-check

.PHONY: site-build
site-build:
	@python3 tools/site.py build --out $(SITEDIR)

.PHONY: site-check
site-check:
	@python3 tools/site.py check --out $(SITEDIR)

# --- Housekeeping ------------------------------------------------------------
.PHONY: clean
clean:
	rm -rf build

.PHONY: fmt
fmt:
	@if ! command -v clang-format >/dev/null 2>&1; then \
	    echo "fmt: clang-format is not installed — skipping"; \
	elif [ -z "$(strip $(ALL_C) $(ALL_H))" ]; then \
	    echo "fmt: nothing to format yet"; \
	else \
	    clang-format -i $(ALL_C) $(ALL_H); \
	    echo "fmt: formatted $(words $(ALL_C) $(ALL_H)) files"; \
	fi

.PHONY: help
help:
	@echo 'miniopenenv — targets that exist today:'
	@echo '  all                 libopenenv.a + envs + arcade + tour + examples + tests'
	@echo '  test                the suite, twice: as built, then ASan+UBSan'
	@echo '                      V=1 prints every case name, and the case names ARE'
	@echo '                      the wire spec, one sentence each'
	@echo '  check               tools/check.sh, then test'
	@echo '  check-portability   every TU under exactly -std=c99 -pedantic-errors -Wall -Wextra'
	@echo '  conformance         write build/conformance/expectations.json — one verdict'
	@echo '                      per corpus exchange, the sheet a Go/Rust port grades by'
	@echo '  interop             fifteen oracles against the real Python implementation,'
	@echo '                      both directions; skips cleanly with no reference tree'
	@echo '  interop-docker      from_docker_image — the launcher a trainer calls: reset,'
	@echo '                      step, done through a real daemon; skips with none'
	@echo '  drift               the seven reference wire files, corpus pin vs upstream:'
	@echo '                      SAME/CHANGED per path. A report, never a gate; needs a checkout'
	@echo '  bench               reset/step throughput and the RSS-flat leak gate; the'
	@echo '                      reference server beside ours when the venv is there'
	@echo '  demo-stateless      the same two steps over both transports: HTTP says'
	@echo '                      2 and 2, WS /ws says 2 and 4. Asserts its own point'
	@echo '  demo-two-readers    one recorded observation read the right way and the'
	@echo '                      plausible-but-wrong way, and the corpus census behind'
	@echo '                      it: zero nested reward/done. A test, so it asserts'
	@echo '  fuzz                build the six fuzz targets and derive the seed corpus'
	@echo '  fuzz-run            replay the corpus through all six under ASan+UBSan;'
	@echo '                      SECONDS=n then mutates for n seconds per target'
	@echo '  mutate              mutation testing: one edit per rebuild, graded on the'
	@echo '                      SAN leg; survivors are unpinned lines. Manual, minutes'
	@echo '                      per file. MUT=<path|substr> MUTMAX=<n>'
	@echo '  autobahn            the Autobahn|Testsuite, 517 RFC 6455 cases, via docker;'
	@echo '                      skips cleanly without it. See docs/FUZZING.md'
	@echo '  arcade              twenty-two environment servers and three clients'
	@echo '                      (built by `make` already; this target names them and'
	@echo '                      where they are)'
	@echo '  cli                 build the generic URL-driven OpenEnv CLI'
	@echo '  install-cli         install only that CLI as $(PREFIX)/bin/openenv'
	@echo '  train-<game>        start one game on its pinned port, train against it'
	@echo '                      over a real WebSocket, print the curve, stop it:'
	@echo '                      bandit cartpole snake g2048 wordle blackjack maze'
	@echo '                      pong connect4 kuhn. PORT= to move it'
	@echo '  task-<name>         start one synth-lab task server on its pinned port,'
	@echo '                      point synthlab at it, print the generation demo and'
	@echo '                      the sweep or curve, stop it: dyna inducto logic'
	@echo '                      filtro. PORT= to move it'
	@echo '  math / math-<name>  build the eight math environments, or start one and'
	@echo '                      have mathlab independently solve and attack it:'
	@echo '                      measure algebra change space discrete chance evidence'
	@echo '                      reason. PORT= to move it'
	@echo '  record-math         regenerate arcade/math-recordings.txt from all eight'
	@echo '  math-up / math-down leave the eight running with build/rel/math.json, or'
	@echo '                      stop exactly those math servers'
	@echo '  record-arcade       all fourteen, plus one hand-driven episode each, into'
	@echo '                      arcade/recordings.txt — the only source of the'
	@echo '                      numbers on the arcade page of the site'
	@echo '  arcade-up           all fourteen servers on their pinned ports, plus'
	@echo '                      build/rel/arcade.json — the manifest the shipped'
	@echo '                      training adapters read. HOST= MANIFEST= to move them'
	@echo '  arcade-down         stop what arcade-up started'
	@echo '  adapters            the shipped adapters against the running arcade, with no'
	@echo '                      GPU and no model. Skips in writing when the arcade is not'
	@echo '                      built'
	@echo '  lines               the size ledger: CODE and TOTAL, tour/ split at its fences'
	@echo "  docs                regenerate BOUNDARY.md, WARTS.md and GAPS.md from the tree"
	@echo '  install             lib, headers, openenv.pc and openenv-* binaries under'
	@echo '                      $$(DESTDIR)$$(PREFIX). uninstall removes exactly those'
	@echo '  check-embed         three third-party consumers, each really built and run:'
	@echo '                      pkg-config, vendored-with-hostile-flags, embed.h alone'
	@echo '  docker              multi-stage build to FROM scratch, then prove the'
	@echo '                      container contract: /health, HEALTHCHECK, docker stop'
	@echo '  fmt                 clang-format -i (no-op if clang-format is absent)'
	@echo '  clean               rm -rf build'
	@echo 'knobs: DEBUG=1 SAN=1 WERROR=1 NOSAN=1 CC= PREFIX= DESTDIR= OE_ENV= PORT='
