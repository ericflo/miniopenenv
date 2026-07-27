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

ifeq ($(SAN),1)
VARIANT  = san
OPTFLAGS = -O1 -g3 -fno-omit-frame-pointer
SANFLAGS = -fsanitize=address,undefined -fno-sanitize-recover=all
endif

OBJDIR = build/$(VARIANT)

CPPFLAGS_ALL = -Iinclude -Isrc $(CPPFLAGS)
CFLAGS_ALL   = $(WARN) $(OPTFLAGS) $(SANFLAGS) $(CFLAGS)
LDFLAGS_ALL  = $(SANFLAGS) $(LDFLAGS)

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

ENV_BIN   = $(patsubst envs/%.c,$(OBJDIR)/bin/%,$(ENV_SRC))
TOUR_BIN  = $(patsubst tour/%.c,$(OBJDIR)/bin/%,$(TOUR_SRC))
EX_BIN    = $(patsubst examples/%.c,$(OBJDIR)/bin/%,$(EX_SRC))
TEST_BIN  = $(patsubst tests/%.c,$(OBJDIR)/tests/%,$(TEST_SRC))

ALL_C     = $(LIB_SRC) $(ENV_SRC) $(TOUR_SRC) $(EX_SRC) $(TEST_SRC)
ALL_H     = $(sort $(wildcard include/openenv/*.h) $(wildcard src/*/*.h) \
                   $(wildcard tests/*.h))

# --- Default target ----------------------------------------------------------
.PHONY: all
all: $(LIB) $(ENV_BIN) $(TOUR_BIN) $(EX_BIN) $(TEST_BIN)
	@echo "built: $(VARIANT)  lib=$(if $(LIB),$(LIB),<none yet>)  programs=$(words $(ENV_BIN) $(TOUR_BIN) $(EX_BIN) $(TEST_BIN))"

# --- Compile and link --------------------------------------------------------
$(OBJDIR)/%.o: %.c
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS_ALL) $(CFLAGS_ALL) -MMD -MP -c $< -o $@

$(OBJDIR)/libopenenv.a: $(LIB_OBJ)
	@mkdir -p $(@D)
	@rm -f $@
	$(AR) rcs $@ $(LIB_OBJ)

$(OBJDIR)/bin/%: envs/%.c $(LIB)
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS_ALL) $(CFLAGS_ALL) -MMD -MP $< $(LIB) -o $@ $(LDFLAGS_ALL)

$(OBJDIR)/bin/%: tour/%.c $(LIB)
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS_ALL) $(CFLAGS_ALL) -MMD -MP $< $(LIB) -o $@ $(LDFLAGS_ALL)

$(OBJDIR)/bin/%: examples/%.c $(LIB)
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS_ALL) $(CFLAGS_ALL) -MMD -MP $< $(LIB) -o $@ $(LDFLAGS_ALL)

$(OBJDIR)/tests/%: tests/%.c $(LIB)
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS_ALL) $(CFLAGS_ALL) -MMD -MP $< $(LIB) -o $@ $(LDFLAGS_ALL)

# The programs are compiled and linked in one command, so their dependency files
# sit beside the BINARY and carry no .o suffix to strip. Including them matters
# more here than for the library: a test binary that did not notice a header
# change is a green suite reporting on code that is no longer there, and this
# project's whole claim is a byte diff.
-include $(LIB_OBJ:.o=.d)
-include $(ENV_BIN:=.d) $(TOUR_BIN:=.d) $(EX_BIN:=.d) $(TEST_BIN:=.d)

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

test-run: $(TEST_BIN)
	@if [ -z "$(strip $(TEST_BIN))" ]; then \
	    echo "test [$(VARIANT)]: no tests/t_*.c yet — nothing to run"; \
	else \
	    fail=0; \
	    for t in $(TEST_BIN); do \
	        OE_ARENA_DEBUG_MALLOC=$(if $(filter san,$(VARIANT)),1,0) $$t || fail=1; \
	    done; \
	    [ $$fail -eq 0 ] || { echo "test [$(VARIANT)]: FAILED"; exit 1; }; \
	    echo "test [$(VARIANT)]: all $(words $(TEST_BIN)) binaries passed"; \
	fi

# --- Checks ------------------------------------------------------------------
# `make check` is the gate: the mechanical rules first (they are fast and they
# fail loudly), then the tests.
.PHONY: check
check: all
	@CC="$(CC)" sh tools/check.sh
	@$(MAKE) --no-print-directory test

# This target is what makes "C99, no extensions, no flags of ours" true rather
# than aspirational: every translation unit is compiled with exactly the four
# flags below and nothing else. If a file needs _POSIX_C_SOURCE, it defines it
# itself, before its first #include, and this target proves it.
.PHONY: check-portability
check-portability:
	@echo "check-portability: $(words $(ALL_C)) sources, $(words $(ALL_H)) headers, flags: -std=c99 -pedantic-errors -Wall -Wextra"
	@fail=0; \
	for f in $(ALL_C); do \
	    $(CC) -std=c99 -pedantic-errors -Wall -Wextra -Iinclude -Isrc \
	          -fsyntax-only $$f || fail=1; \
	done; \
	for h in $(ALL_H); do \
	    $(CC) -std=c99 -pedantic-errors -Wall -Wextra -Iinclude -Isrc \
	          -fsyntax-only -x c $$h || fail=1; \
	done; \
	[ $$fail -eq 0 ] || { echo "check-portability: FAILED"; exit 1; }; \
	echo "check-portability: ok"

# --- Interop -----------------------------------------------------------------
# The half of correctness `make test` cannot reach: a second implementation.
# Three oracles, none of them ours — the reference project's own validator, the
# upstream Python client against our server, and our client against the upstream
# Python server. Deliberately NOT part of `check`: it needs a reference tree and
# a virtualenv this project does not ship, and it skips cleanly without them.
.PHONY: interop
interop: all
	@BIN='$(abspath $(OBJDIR)/bin)' sh tools/interop.sh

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
# The Python figures are constants, not measurements, because this repository
# deliberately vendors no upstream code. Reproduce them with:
#   git clone https://github.com/huggingface/OpenEnv && cd OpenEnv
#   git checkout 60ecc7b7d6ecf830448aa9fbf330e3c7cecbc542
#   sed -n '23,105p' tests/test_core/aca_integration_server.py | grep -cvE '^[[:space:]]*(#|$)'
# -> 78.  Its socket count is 0 because uvicorn, not that file, owns the socket.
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
	printf '%-28s %6s\n' '  of which: THE PROTOCOL' "`code $$a $$b`"; \
	printf '%-28s %6s\n' '  of which: the socket'   "`code $$b $$n`"; \
	printf '%-28s %6s\n' '  the Python: PROTOCOL'   '78'; \
	printf '%-28s %6s\n' '  the Python: the socket' '0'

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

# --- Generated documentation -------------------------------------------------
# The installed header promises this ("`make docs` turns those tags into a
# three-column table, so the index of what is and is not protocol cannot drift
# from the code"), and a promise a build target does not keep is worse than no
# promise. Two documents, both derived, neither hand-edited:
#
#   docs/BOUNDARY.md  every [WIRE]/[SDK]/[POLICY] tag, with its symbol and site
#   docs/WARTS.md     every WART-/GAP-/CONF- marker, with its four lines verbatim
#
# tools/check.sh runs the same script with --check, so a stale document or a
# malformed marker fails the build rather than waiting to be noticed.
.PHONY: docs
docs:
	@sh tools/gendocs.sh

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
	@echo '  all                 libopenenv.a + envs + tour + examples + tests'
	@echo '  test                the suite, twice: as built, then ASan+UBSan'
	@echo '                      V=1 prints every case name — the wire spec, ~150 lines'
	@echo '  check               tools/check.sh, then test'
	@echo '  check-portability   every TU under exactly -std=c99 -pedantic-errors -Wall -Wextra'
	@echo '  interop             three oracles against the real Python implementation,'
	@echo '                      both directions; skips cleanly with no reference tree'
	@echo '  lines               the size ledger: CODE and TOTAL, tour/ split at its fences'
	@echo '  docs                regenerate docs/BOUNDARY.md and docs/WARTS.md from the tree'
	@echo '  fmt                 clang-format -i (no-op if clang-format is absent)'
	@echo '  clean               rm -rf build'
	@echo 'knobs: DEBUG=1 SAN=1 WERROR=1 NOSAN=1 CC= PREFIX= DESTDIR='
	@echo 'later phases add: demo-stateless autobahn fuzz install docker'
