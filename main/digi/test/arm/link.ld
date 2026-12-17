/* link check / instruction-count image: same regions as main/diag/link.ld (image at 0x20100000, BSS at 0x20300000),
 * arenas in the free RAM at 0x20500000 */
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
