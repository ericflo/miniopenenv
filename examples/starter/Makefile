# Makefile — build env.c against a vendored miniopenenv. The five lines below
# the banner are the whole of it: point at the submodule, include the openenv.mk
# it ships, choose YOUR flags, and compile env.c together with the library's
# sources. openenv.mk defines no rule and no flag of its own — it states where
# the sources are ($(OPENENV_SRC)) and the two include paths they need
# ($(OPENENV_CFLAGS)), and stops. See README.md for the two-command setup.

MINIOPENENV ?= third_party/miniopenenv
include $(MINIOPENENV)/openenv.mk

CFLAGS ?= -std=c99 -O2 -Wall -Wextra

starter: env.c $(OPENENV_SRC)
	$(CC) $(CFLAGS) $(OPENENV_CFLAGS) $(LDFLAGS) $^ -o $@ $(OPENENV_LIBS)

.PHONY: clean
clean:
	rm -f starter
