# open705 sub-CPU firmware (subcpu/ of the open705 tree). Run inside the tools container:  ./dk.sh sub-build make all
CC      = arm-none-eabi-gcc
OBJCOPY = arm-none-eabi-objcopy
OBJDUMP = arm-none-eabi-objdump
M0FLAGS = -mcpu=cortex-m0plus -mthumb -Os -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns \
          -ffunction-sections -fdata-sections -Wall -Wextra -Werror -std=c11 -g0 \
          -ffile-prefix-map=$(CURDIR)=. -fno-ident
A9FLAGS = -mcpu=cortex-a9 -marm -O2 -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns \
          -Wall -Wextra -Werror -std=c11 -g0 -ffile-prefix-map=$(CURDIR)=. -fno-ident -mgeneral-regs-only
B = build

all: out/open705_substub.bin out/open705_sub_diag.bin $(B)/mainprog.bin subbl md5

# ---- own sub-CPU bootloader (boot region 0x08000000..0x08001FFF, reset core in slot A or B) and the
#      boot-region writer application (docs/SUB_BOOTLOADER.md). Built and emulated only; nothing installs them.
SUBBL_SRC = subbl/start.S subbl/core.c subbl/upd.c subbl/ram.c
subbl: out/open705_subbl_A.bin out/open705_subbl_B.bin out/open705_subbbw.bin

out/open705_subbl_%.bin: $(SUBBL_SRC) subbl/bl.ld subbl/bl_%.ld subfw/hw.h tools/mkbl.py | $(B) out
	$(CC) $(M0FLAGS) -DCORE_SLOT_CHAR=$(if $(filter A,$*),0x41,0x42) -nostdlib -Wl,-T,subbl/bl_$*.ld -Lsubbl \
	  -Wl,--gc-sections -Wl,--build-id=none -Wl,-Map,$(B)/subbl_$*.map -o $(B)/subbl_$*.elf $(SUBBL_SRC) -lgcc
	$(OBJCOPY) -O binary --gap-fill 0x00 --pad-to 0x08002000 $(B)/subbl_$*.elf $(B)/subbl_$*_raw.bin
	$(OBJDUMP) -d $(B)/subbl_$*.elf > $(B)/subbl_$*.lst
	python3 tools/mkbl.py $(B)/subbl_$*_raw.bin $* $@

out/open705_subbbw.bin: subbl/bbw/start.S subbl/bbw/bbw.c subbl/bbw/bbw.ld subfw/hw.h | $(B) out
	$(CC) $(M0FLAGS) -nostdlib -Wl,-T,subbl/bbw/bbw.ld -Wl,--gc-sections -Wl,--build-id=none \
	  -o $(B)/subbbw.elf subbl/bbw/start.S subbl/bbw/bbw.c -lgcc
	$(OBJCOPY) -O binary --gap-fill 0x00 --pad-to 0x08010000 $(B)/subbbw.elf $@
	$(OBJDUMP) -d $(B)/subbbw.elf > $(B)/subbbw.lst

$(B) out:
	mkdir -p $@

# ---- RAM stub (uploaded through ICOM's boot block)
out/open705_substub.bin: subprog/stub/stub.c subprog/stub/stub.ld | $(B) out
	$(CC) $(M0FLAGS) -nostdlib -Wl,-T,subprog/stub/stub.ld -Wl,--gc-sections -Wl,--build-id=none \
	  -o $(B)/stub.elf subprog/stub/stub.c -lgcc
	$(OBJCOPY) -O binary $(B)/stub.elf $@
	$(OBJDUMP) -d $(B)/stub.elf > $(B)/stub.lst
	python3 tools/bin2c.py $@ subprog_stub_blob > subprog/subprog_stub_blob.h

# ---- sub diagnostic firmware (application region 0x08002000..0x0800FFFF)
SUBFW_SRC = $(wildcard subfw/*.c)
out/open705_sub_diag.bin: $(SUBFW_SRC) subfw/startup.S subfw/app.ld $(wildcard subfw/*.h) | $(B) out
	$(CC) $(M0FLAGS) -nostdlib -Wl,-T,subfw/app.ld -Wl,--gc-sections -Wl,--build-id=none \
	  -Wl,-Map,$(B)/subfw.map -o $(B)/subfw.elf subfw/startup.S $(sort $(SUBFW_SRC)) -lgcc
	$(OBJCOPY) -O binary --gap-fill 0x00 --pad-to 0x08010000 $(B)/subfw.elf $(B)/subfw_raw.bin
	$(OBJDUMP) -d $(B)/subfw.elf > $(B)/subfw.lst
	python3 tools/mkimage.py $(B)/subfw_raw.bin $@

# ---- main-CPU test program: subprog + the RZ/A1H HAL, run by emu/rza1.py
MAIN_SRC = subprog/subprog.c subprog/subprog_dat.c subprog/subprog_hal_rza1.c subprog/md5.c subprog/subbl_job.c \
           emu/mainprog/test_main.c
$(B)/mainprog.bin: $(MAIN_SRC) $(wildcard subprog/*.h) emu/mainprog/main.ld out/open705_substub.bin | $(B) out
	$(CC) $(A9FLAGS) -nostdlib -Isubprog -Wl,-T,emu/mainprog/main.ld -Wl,--build-id=none \
	  -o $(B)/mainprog.elf $(MAIN_SRC) -lgcc
	$(OBJCOPY) -O binary $(B)/mainprog.elf $@
	arm-none-eabi-nm $(B)/mainprog.elf > $(B)/mainprog.sym

md5: out/open705_substub.bin out/open705_sub_diag.bin subbl
	cd out && md5sum open705_sub_diag.bin open705_substub.bin open705_subbl_A.bin open705_subbl_B.bin \
	  open705_subbbw.bin > MD5SUMS && cat MD5SUMS

test: all
	cd emu && python3 -m unittest discover -p 'test_*.py' -v

clean:
	rm -rf $(B) out/*.bin out/MD5SUMS

.PHONY: all md5 test clean subbl
