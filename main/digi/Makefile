# digi - host build (run inside gcc:13 via tools/host.sh).  O = output directory.
O      ?= /o/host
CC     ?= gcc
OPT    ?= -O2
CFLAGS := $(OPT) -g -std=gnu11 -fno-math-errno -ffp-contract=off -Wall -Wextra -Wshadow -Wno-unused-function -Wno-unused-parameter \
          -Iinclude -Isrc/core -Isrc/owner -Isrc/owner/ft8 -Isrc/modes $(EXTRA)
OWNFLAGS := -Wno-sign-compare -Wno-shadow -Wno-missing-field-initializers -Wno-unused-variable -Wno-unused-but-set-variable -Wno-type-limits -Wno-extra -Wno-misleading-indentation -Wno-parentheses

CORE   := $(wildcard src/core/*.c)
# AGENT_PAT='*cw*' builds only the base modes plus the files matching the pattern (parallel work on new modes)
ifdef AGENT_PAT
MODES  := $(wildcard src/modes/digi_ft8.c src/modes/digi_jt4.c src/modes/digi_pi4.c src/modes/digi_wspr.c $(foreach p,$(AGENT_PAT),src/modes/$(p).c))
else
MODES  := $(wildcard src/modes/*.c)
endif
OWNER  := $(wildcard src/owner/*.c)
VEND   := $(wildcard src/owner/ft8/ft8/*.c) src/owner/ft8/ft8_port.c
ifdef AGENT_PAT
TESTS  := $(wildcard $(foreach p,$(AGENT_PAT),test/$(p).c))
else
TESTS  := $(wildcard test/*.c)
endif

LIBOBJ := $(patsubst src/%.c,$(O)/obj/%.o,$(CORE) $(MODES) $(OWNER) $(VEND))
TESTBIN := $(patsubst test/%.c,$(O)/%,$(filter-out test/th.c,$(TESTS)))

all: $(O)/libdigi.a $(TESTBIN)

$(O)/obj/core/%.o: src/core/%.c $(wildcard include/*.h src/core/*.h)
	@mkdir -p $(dir $@); $(CC) $(CFLAGS) -c $< -o $@
$(O)/obj/modes/%.o: src/modes/%.c $(wildcard include/*.h src/core/*.h src/modes/*.h src/owner/*.h)
	@mkdir -p $(dir $@); $(CC) $(CFLAGS) -c $< -o $@
$(O)/obj/owner/ft8/%.o: src/owner/ft8/%.c
	@mkdir -p $(dir $@); $(CC) $(CFLAGS) $(OWNFLAGS) -include src/owner/ft8/ft8_port.h -c $< -o $@
$(O)/obj/owner/%.o: src/owner/%.c $(wildcard src/owner/*.h)
	@mkdir -p $(dir $@); $(CC) $(CFLAGS) $(OWNFLAGS) -c $< -o $@
$(O)/libdigi.a: $(LIBOBJ)
	@ar rcs $@.tmp $^ && mv -f $@.tmp $@
$(O)/obj/th.o: test/th.c test/th.h $(wildcard include/*.h)
	@mkdir -p $(dir $@); $(CC) $(CFLAGS) -c $< -o $@
$(O)/%: test/%.c $(O)/obj/th.o $(O)/libdigi.a test/th.h
	@$(CC) $(CFLAGS) $< $(O)/obj/th.o $(O)/libdigi.a -lm -o $@
.PHONY: all
