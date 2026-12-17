/* open705 bootloader - start code. One ELF, two parts:
 *   .xip    runs in place at 0x18000000 (flash offset 0), must end before the header at 0x400
 *   .stage  stored at flash 0x800, copied by .xip to RAM 0x20004000 and run there (the code that
 *           switches the SPI flash controller cannot run from that flash) */
MEMORY
{
  XIP   (rx)  : ORIGIN = 0x18000000, LENGTH = 0x400
  STAGE (rwx) : ORIGIN = 0x20004000, LENGTH = 0xF00
}
ENTRY(_start)
SECTIONS
{
  .xip : { KEEP(*(.vectors)) *(.xip*) . = ALIGN(4); } > XIP
  .stage : AT(0x18000800) {
    __stage_start = .;
    KEEP(*(.stage.entry)) *(.text*) *(.rodata*) *(.glue_7*) *(.v4_bx)
    . = ALIGN(4);
    __stage_end = .;
  } > STAGE
  __stage_load = LOADADDR(.stage);
  .bad : { *(.data*) *(.bss*) *(COMMON) } > STAGE
  ASSERT(SIZEOF(.bad) == 0, "the start code must not have .data/.bss (nothing initialises them)")
  ASSERT(__stage_end <= 0x20004F00, "RAM part exceeds 0x20004F00 (IOKEEP flag at 0x20004F20)")
  /DISCARD/ : { *(.comment) *(.note*) *(.ARM.attributes) *(.ARM.exidx*) *(.ARM.extab*) }
}
