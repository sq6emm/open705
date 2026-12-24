# open705 - the build of the loadable modules (docs/MODULES.md). Included by main/firmware/Makefile (cwd main/firmware) with
# B = the build directory, CROSS = the toolchain prefix, after the flag sets (DIGIBASE, C2_FLAGS ...) it uses.
#   main/modules/MODULES          the module list (directory names; one per line)
#   main/modules/<m>/module.mk    MOD_<m>_SRCS (paths from main/firmware), MOD_<m>_CFLAGS, optional MOD_<m>_FILEFLAGS (may use $<)
# Per module: objects in $(B)/mod/<m>/, the ELF linked alone at 0 (mod.ld, -q, libgcc only, the module run-time modrt.c),
# $(B)/mod/<m>.MOD (tools/mkmod.py module: relocation table, "O705MODZ"). Then $(B)/mod_manifest.c (the hashes the resident image
# accepts) and $(B)/fw_full.bin = fw.bin + the module directory (the firmware-main payload; scripts/build_fw.sh packs it).
MODDIR   ?= ../modules
MOD_LIST := $(strip $(shell cat $(MODDIR)/MODULES))
# every module: no PIC, ABS32 words only (literal pools, not MOVW / MOVT), no unwind tables, no common symbols
MOD_COMMON := -mword-relocations -fno-common -fno-unwind-tables -fno-asynchronous-unwind-tables -fno-exceptions -I$(MODDIR)/include
MOD_LDARCH := -mcpu=cortex-a9 -marm -mfpu=neon-vfpv3 -mfloat-abi=softfp
$(foreach m,$(MOD_LIST),$(eval include $(MODDIR)/$(m)/module.mk))
mod_obj = $(B)/mod/$(1)/$(subst ../,,$(patsubst %.S,%.o,$(patsubst %.c,%.o,$(2))))
# (20261220) a module may bring its own run-time instead of modrt.c (MOD_<m>_RT: H264, whose C library has memcpy & co. already)
mod_rt = $(if $(MOD_$(1)_RT),$(MOD_$(1)_RT),$(MODDIR)/rt/modrt.c)
define MOD_OBJ_RULE
$(call mod_obj,$(1),$(2)): $(2) $(MODDIR)/include/o705mod.h $(wildcard $(dir $(2))*.h)
	@mkdir -p $$(dir $$@); echo CC $$<; $(CROSS)gcc $$(MOD_$(1)_CFLAGS) $$(MOD_$(1)_FILEFLAGS) $(MOD_COMMON) -c $$< -o $$@
endef
define MOD_RULES
MOD_$(1)_OBJS := $(foreach s,$(MOD_$(1)_SRCS) $(call mod_rt,$(1)),$(call mod_obj,$(1),$(s)))
$(foreach s,$(MOD_$(1)_SRCS) $(call mod_rt,$(1)),$(eval $(call MOD_OBJ_RULE,$(1),$(s))))
$(B)/mod/$(1)/mod.elf: $$(MOD_$(1)_OBJS) $(MODDIR)/mod.ld
	@echo LD $$@; $(CROSS)gcc $(MOD_LDARCH) -nostdlib -Wl,-q -Wl,--gc-sections -Wl,-T,$(MODDIR)/mod.ld -Wl,-Map,$(B)/mod/$(1)/mod.map -o $$@ \
	  -Wl,--start-group $$(MOD_$(1)_OBJS) -Wl,--end-group -lgcc
$(B)/mod/$(1).MOD: $(B)/mod/$(1)/mod.elf ../../tools/mkmod.py
	@python3 ../../tools/mkmod.py module $$< $$@
endef
$(foreach m,$(MOD_LIST),$(eval $(call MOD_RULES,$(m))))
MOD_FILES := $(foreach m,$(MOD_LIST),$(B)/mod/$(m).MOD)
# data packs (main/modules/DATA: NAME path-from-main/firmware): in the directory behind the modules, not in the manifest (no code)
MOD_DATA_N := $(shell awk 'NF == 2 && $$1 !~ /^\#/ { print $$1 }' $(MODDIR)/DATA)
define MOD_DATA_RULE
$(B)/mod/$(1).DAT: $(shell awk '$$1 == "$(1)" { print $$2 }' $(MODDIR)/DATA) ../../tools/mkmod.py
	@mkdir -p $$(dir $$@); python3 ../../tools/mkmod.py data $(1) $$< $$@
endef
$(foreach m,$(MOD_DATA_N),$(eval $(call MOD_DATA_RULE,$(m))))
MOD_DATA := $(foreach m,$(MOD_DATA_N),$(B)/mod/$(m).DAT)
$(B)/mod_manifest.c: $(MOD_FILES) ../../tools/mkmod.py
	@python3 ../../tools/mkmod.py manifest $@ $(MOD_FILES)
$(B)/mod_manifest.o: $(B)/mod_manifest.c api/mod.h
	@echo CC $<; $(CROSS)gcc $(CFLAGS) -c $< -o $@
$(B)/fw_full.bin: $(B)/fw.bin $(MOD_FILES) $(MOD_DATA) ../../tools/mkmod.py
	@python3 ../../tools/mkmod.py payload $(B)/fw.bin $@ $(MOD_FILES) $(MOD_DATA)
