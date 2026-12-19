# datv - host build of the DVB-S modem and its tests (run inside gcc:13 via tools/host.sh).  O = output directory.
O      ?= /o/host
CC     ?= gcc
OPT    ?= -O2
CFLAGS := $(OPT) -g -std=gnu11 -fno-math-errno -ffp-contract=off -Wall -Wextra -Wshadow -Wno-unused-function -Wno-unused-parameter -I. $(EXTRA)
SRC    := dvbs_fec.c dvbs_rx.c dvbs_tx.c ts.c
OBJ    := $(patsubst %.c,$(O)/obj/%.o,$(SRC))
TESTS  := $(patsubst test/%.c,$(O)/%,$(wildcard test/*.c))

all: $(TESTS)
$(O)/obj/%.o: %.c dvbs.h ts.h
	@mkdir -p $(dir $@); $(CC) $(CFLAGS) -c $< -o $@
$(O)/%: test/%.c test/thd.h dvbs.h ts.h $(OBJ)
	@mkdir -p $(dir $@); $(CC) $(CFLAGS) $< $(OBJ) -lm -o $@
.PHONY: all
