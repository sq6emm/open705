/* open705 diagnostic firmware (firmware-main): loaded by the open bootloader (or the service
 * monitor) to 0x20100000 and entered there.
 *
 *  0x20000000-0x20004FFF  bootloader's reserved area: never touched
 *  0x20005000-0x200FFFFF  free (RAM test region 0; when started with `go` this is the service image,
 *                         which is never returned to)
 *  0x20100000-0x202FFFFF  IMAGE (<= 2 MiB)       0x20300000-0x204FFFFF  BSS
 *  0x20500000-0x208FFFFF  free (RAM test region 1; capture buffers of the audio test)
 *  0x20900000-0x2093FFFF  LCD frame buffer (main/probes/common/lcd.h)
 *  0x20940000-0x209DFFFF  free (RAM test region 2)
 *  0x209E0000-0x209EFFFF  no-init area (breadcrumb of the running test at its end)
 *  0x209F0000-0x209FFFFF  stacks: SVC 44 KiB, SYS/ABT/UND/IRQ/FIQ 4 KiB each
 */
MEMORY
{
  IMG  (rwx) : ORIGIN = 0x20100000, LENGTH = 0x200000
  BSS  (rw)  : ORIGIN = 0x20300000, LENGTH = 0x200000
}
ENTRY(_start)
SECTIONS
{
  .text : {
    KEEP(*(.head))
    *(.text*) *(.rodata*) *(.glue_7*) *(.vfp11_veneer) *(.v4_bx)
    . = ALIGN(4);
  } > IMG
  .ARM.exidx : { *(.ARM.exidx*) *(.ARM.extab*) } > IMG
  .data : { *(.data*) . = ALIGN(4); __image_end = .; } > IMG
  .bss (NOLOAD) : { __bss_start = .; *(.bss*) *(COMMON) . = ALIGN(4); __bss_end = .; } > BSS
  __stack_svc = 0x209FB000;
  __stack_sys = 0x209FC000;
  __stack_abt = 0x209FD000;
  __stack_und = 0x209FE000;
  __stack_irq = 0x209FF000;
  __stack_fiq = 0x20A00000;
  /DISCARD/ : { *(.comment) *(.note*) *(.ARM.attributes) }
}
