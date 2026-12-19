/* open705 - the FreeDV target harness image (main/codec2/test/arm/arm_main.c): image at 0x20100000 and BSS at 0x20300000 as the
 * firmware; heap 0x20400000, input 0x20600000, output 0x20780000, frame records 0x20900000 (arm_main.c), stack below 0x209FB000 */
MEMORY
{
  IMG  (rwx) : ORIGIN = 0x20100000, LENGTH = 0x200000
  BSS  (rw)  : ORIGIN = 0x20300000, LENGTH = 0x200000
  FREE (rw)  : ORIGIN = 0x20500000, LENGTH = 0x200000
}
ENTRY(_start)
SECTIONS
{
  .text : { KEEP(*(.head)) *(.text*) *(.rodata*) *(.glue_7*) *(.vfp11_veneer) *(.v4_bx) . = ALIGN(4); } > IMG
  .ARM.exidx : { *(.ARM.exidx*) *(.ARM.extab*) } > IMG
  .data : { *(.data*) . = ALIGN(4); __image_end = .; } > IMG
  .bss (NOLOAD) : { __bss_start = .; *(.bss*) *(COMMON) . = ALIGN(4); __bss_end = .; } > BSS
  .arena (NOLOAD) : { *(.arena*) } > FREE
  __stack_top = 0x209FB000;
  /DISCARD/ : { *(.comment) *(.note*) *(.ARM.attributes) }
}
