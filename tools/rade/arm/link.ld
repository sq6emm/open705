/* open705 - the RADE harness image (tools/rade/arm): harness only, NOT the radio's memory map. Unicorn maps 64 MiB at 0x20000000
 * (the image with every weight table of a version is ~10-14 MiB); the figures that matter (RAM a port needs) are in the runner's output. */
MEMORY { IMG (rwx) : ORIGIN = 0x20100000, LENGTH = 0x01800000
         BSS (rw)  : ORIGIN = 0x21900000, LENGTH = 0x00300000 }
ENTRY(_start)
SECTIONS
{
  .text : { KEEP(*(.head)) *(.text*) *(.rodata*) *(.glue_7*) *(.vfp11_veneer) *(.v4_bx) . = ALIGN(4); } > IMG
  .ARM.exidx : { *(.ARM.exidx*) *(.ARM.extab*) } > IMG
  .data : { *(.data*) . = ALIGN(4); __image_end = .; } > IMG
  .bss (NOLOAD) : { __bss_start = .; *(.bss*) *(COMMON) . = ALIGN(4); __bss_end = .; } > BSS
  __stack_top = 0x21FF0000;
  /DISCARD/ : { *(.comment) *(.note*) *(.ARM.attributes) }
}
