# open705 probes - RAM blobs for the SVC monitor (`go 0x20100000 ...`). Built in Docker on the
# build host: scripts/build.sh (or scripts/dk.sh probes make -C main/probes). Needs build/svc.sym + build/svc.bin
# (the probes bind to the SVC image they were built with and refuse to run on any other build).
#
# A probe = a directory main/probes/<name>/ with a file `probe.mk` (may be empty; it can add to
# EXTRA_CFLAGS - all probe.mk files are included here, so the additions are global) and C sources; it is linked with everything in main/probes/common/ (unused parts are
# garbage-collected) to $(B)/<name>.bin, load + entry address 0x20100000. Directories without
# probe.mk are ignored by this Makefile (other build conventions are welcome there).
CROSS ?= arm-none-eabi-
B     ?= ../../build/probes
SVCB  ?= ../../build
NAMES := $(if $(ONLY),$(ONLY),$(patsubst %/probe.mk,%,$(wildcard */probe.mk)))   # make ONLY="a b" builds a subset
EXTRA_CFLAGS :=
include $(wildcard */probe.mk)
COMMON_C := $(wildcard common/*.c)
COMMON_S := $(wildcard common/*.S)
COMMON_O := $(patsubst %.c,$(B)/%.o,$(COMMON_C)) $(patsubst %.S,$(B)/%.o,$(COMMON_S))
# build id of the probes = hash of all probe sources (printed in every probe's start line)
PROBE_ID := $(shell cat $(sort $(wildcard Makefile */*.c */*.h */*.S */*.ld */*.py */*.mk)) | sha256sum | cut -c1-12)
CFLAGS := -mcpu=cortex-a9 -marm -mfloat-abi=soft -mno-unaligned-access -Os -g -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns \
          -ffunction-sections -fdata-sections -Wall -Wextra -Wshadow -Werror=implicit-function-declaration \
          -Icommon -I$(B)

all: $(patsubst %,$(B)/%.bin,$(NAMES))
	@for n in $(NAMES); do printf "probe %-16s %6s bytes\n" $$n `wc -c < $(B)/$$n.bin`; done

$(B)/svcapi.h: $(SVCB)/svc.sym $(SVCB)/svc.bin common/gen_svcapi.py
	@mkdir -p $(B)
	python3 common/gen_svcapi.py $(SVCB)/svc.sym $(SVCB)/svc.bin > $@

# rewritten only when the id changes, so that an incremental make rebuilds exactly when a source changed
$(B)/probe_id.h: FORCE
	@mkdir -p $(B); echo '#define PROBE_BUILD_ID "$(PROBE_ID)"' > $@.tmp; cmp -s $@.tmp $@ || cp $@.tmp $@; rm -f $@.tmp
FORCE:

$(B)/%.o: %.c $(B)/svcapi.h $(B)/probe_id.h $(wildcard common/*.h) $(wildcard */*.h)
	@mkdir -p $(dir $@)
	@echo CC $<; $(CROSS)gcc $(CFLAGS) $(EXTRA_CFLAGS) -I$(dir $<) -c $< -o $@
$(B)/%.o: %.S
	@mkdir -p $(dir $@)
	@echo AS $<; $(CROSS)gcc $(CFLAGS) -c $< -o $@

.SECONDEXPANSION:
$(B)/%.elf: $$(addprefix $(B)/,$$(addsuffix .o,$$(basename $$(wildcard $$*/*.c)))) $(COMMON_O) common/probe.ld
	@echo LD $@; $(CROSS)gcc $(CFLAGS) -nostdlib -Wl,--gc-sections -Wl,-T,common/probe.ld -Wl,-Map,$(B)/$*.map \
	    -o $@ $(patsubst %.c,$(B)/%.o,$(wildcard $*/*.c)) $(COMMON_O) -lgcc
$(B)/%.bin: $(B)/%.elf
	@$(CROSS)objcopy -O binary $< $@
	@$(CROSS)nm -n $< > $(B)/$*.sym
.PRECIOUS: $(B)/%.elf $(B)/%.o
clean:
	rm -rf $(B)
