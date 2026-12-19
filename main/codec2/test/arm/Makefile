# open705 - the FreeDV target harness image (arm_main.c): the codec2 port + the engine with the firmware's flags (codec2.mk).
#   make -C main/codec2/test/arm B=<build dir>         (svc705-tools:1; main/codec2/tools/ref.sh runs it)
CROSS ?= arm-none-eabi-
B     ?= ../../../../build/c2ref/arm
C2DIR := ../..
include ../../codec2.mk
ENG   := ../../../firmware/fdv/fdv_eng.c
OBJS  := $(patsubst %.c,$(B)/%.o,$(notdir $(C2_SRCS) $(ENG) arm_main.c))
VPATH := $(sort $(dir $(C2_SRCS) $(ENG))) .
all: $(B)/fdv_arm.bin
$(B)/%.o: %.c
	@mkdir -p $(B)
	@$(CROSS)gcc $(C2_FLAGS) $(C2_FILEFLAGS) -I../../../firmware/fdv -MMD -MP -c $< -o $@
$(B)/fdv_arm.elf: $(OBJS) link.ld
	$(CROSS)gcc $(C2_FLAGS) -nostdlib -Wl,--gc-sections -Wl,-T,link.ld -Wl,-Map,$(B)/fdv_arm.map -o $@ $(OBJS) -lgcc
	@if $(CROSS)nm -u $@ | grep -q .; then echo "UNDEFINED:"; $(CROSS)nm -u $@; exit 1; fi
$(B)/fdv_arm.bin: $(B)/fdv_arm.elf
	$(CROSS)objcopy -O binary $< $@
	$(CROSS)nm -n $< > $(B)/fdv_arm.sym
	$(CROSS)size $<
clean:
	rm -rf $(B)
-include $(OBJS:.o=.d)
