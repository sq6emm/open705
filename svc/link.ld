/* open705 bootloader - on-chip RAM only (IC-705 has no SDRAM). Loaded by the start code in flash block 0 (LZSS)
 * to 0x20005000 and entered there in ARM state, MMU + caches off.
 *
 *  0x20000000-0x20003FFF  stale L1 page table of the start code (unused, untouched)
 *  0x20004000-0x20004FFF  RAM part of the start code + IOKEEP flag; at the hand-over to firmware-main
 *                         replaced by the service block + confirm routine (fwm.c, blsvc.c)
 *  0x20005000-0x2002CFFF  IMAGE: vectors, Icom ID header, text, rodata, data  (<= 160 KiB, asserted)
 *  0x2002D000-0x200DFFFF  BSS (zeroed by start.S): 255 KiB LCD frame buffer (disp.c),
 *                         3 x 64 KiB block buffers, log ring, FatFs, ...
 *  0x200E0000-0x200FFFFF  stacks: SVC(main) 64 KiB, ABT/UND/IRQ/FIQ 4 KiB each (top-down)
 *  0x20100000-0x209EFFFF  USER area: uploaded code, gdb-loaded programs; firmware-main is loaded here;
 *                         blupdate stages its image at 0x20200000-0x203FFFFF
 *  0x209F0000-0x209FFFFF  debuggee stack (64 KiB, top of on-chip RAM)
 */
MEMORY
{
  IMG  (rwx) : ORIGIN = 0x20005000, LENGTH = 0x28000
  BSS  (rw)  : ORIGIN = 0x2002D000, LENGTH = 0xB3000
}
ENTRY(_start)
SECTIONS
{
  .text : {
    KEEP(*(.vectors))
    *(.text*) *(.rodata*) *(.glue_7*) *(.vfp11_veneer) *(.v4_bx)
    . = ALIGN(4); __blsvc_start = .; KEEP(*(.blsvc)) . = ALIGN(4); __blsvc_end = .;
    . = ALIGN(4);
  } > IMG
  .ARM.exidx : { *(.ARM.exidx*) *(.ARM.extab*) } > IMG
  .data : { *(.data*) . = ALIGN(4); __image_end = .; } > IMG
  .bss (NOLOAD) : { __bss_start = .; *(.bss*) *(COMMON) . = ALIGN(4); __bss_end = .; } > BSS
  __stack_svc = 0x200FC000;      /* 0x200EC000..0x200FC000 */
  __stack_abt = 0x200FD000;
  __stack_und = 0x200FE000;
  __stack_irq = 0x200FF000;
  __stack_fiq = 0x20100000;
  __stack_svc_limit = 0x200E0000;
  ASSERT(__image_end <= 0x2002D000, "image exceeds 160 KiB budget")
  ASSERT(__blsvc_end - __blsvc_start <= 0xE00, "confirm routine does not fit the service page")
  ASSERT(__bss_end <= 0x200E0000, "bss runs into the stacks")
  /DISCARD/ : { *(.comment) *(.note*) *(.ARM.attributes) }
}
