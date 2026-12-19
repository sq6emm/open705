/* open705 product firmware (firmware-main, main/firmware/): loaded by the open bootloader to 0x20100000 and entered there.
 * Memory map: docs/PRODUCT_FW_PLAN.md 1.5 (M0 numbers; the bootloader contract of docs/BOOTLOADER.md holds:
 * 0x20000000-0x20004FFF is never touched by this image, the payload stays inside 0x20100000-0x209FFFFF).
 *
 *  0x20000000-0x20004FFF  bootloader's reserved area (service block at 0x20004000, confirm() at 0x20004100): never written
 *  0x20005000-0x200FFFFF  unused in M0
 *  0x20100000-0x202FFFFF  IMAGE (code, rodata, data; later the embedded FPGA / IF-DSP images, fonts)
 *  0x20300000-0x204FFFFF  BSS
 *  0x20500000-0x206FFFFF  API rings (section .rings, M1) + stream rings, audio DMA (uncached once the MMU is on)
 *  0x20700000-0x208FFFFF  digi arena (from M3)
 *  0x20900000-0x209DFFFF  LCD front buffer (main/probes/common/lcd.h LCD_FB_ADDR) + app back buffer
 *  0x209E0000-0x209EFFFF  no-init crumbs (fault record of the last start)
 *  0x209F0000-0x209FFFFF  stacks: SVC 44 KiB, SYS/ABT/UND/IRQ/FIQ 4 KiB each
 */
MEMORY
{
  IMG  (rwx) : ORIGIN = 0x20100000, LENGTH = 0x200000
  BSS  (rw)  : ORIGIN = 0x20300000, LENGTH = 0x200000
  RING (rw)  : ORIGIN = 0x20500000, LENGTH = 0x200000
  ARENA (rw) : ORIGIN = 0x20700000, LENGTH = 0x200000      /* M3: digi arena (cached once the MMU is on, rtcore/mmu.c) */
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
  /* 20261219v14: the UI's hot pixel buffers (the gfx canvas, the scope / 3D tables) in IMG, which is CACHED (write-back) once the MMU
   * is on (rtcore/mmu.c) - in .bss (strongly ordered) every pixel store waited for the bus: the 3D surface took 59 ms on the radio.
   * Not in the payload (NOLOAD, after __image_end), zeroed by start.S; nothing DMAs to or from it. */
  .fastbss (NOLOAD) : { . = ALIGN(32); __fastbss_start = .; *(.fastbss*) . = ALIGN(4); __fastbss_end = .; } > IMG
  ASSERT(__fastbss_end <= 0x20300000, "IMG full: code + data + .fastbss (the UI buffers) run above 0x20300000")
  .bss (NOLOAD) : { __bss_start = .; *(EXCLUDE_FILE(*libdigi.a:*) .bss*) *(COMMON) . = ALIGN(4); __bss_end = .; } > BSS
  /* M3: the digi library's .bss (zeroed by start.S) and then the decoder arena (main/firmware/dg: __dg_arena_start .. __dg_arena_end), cached */
  .arena (NOLOAD) : { __arena_bss_start = .; *libdigi.a:*(.bss*) . = ALIGN(8); __arena_bss_end = .; . = ALIGN(4096); __dg_arena_start = .; } > ARENA
  __dg_arena_end = 0x20900000;
  .rings (NOLOAD) : { __rings_start = .; *(.rings*) . = ALIGN(32); __rings_end = .; } > RING      /* main/firmware/api/api.c: set up by api_rings_init() */
  ASSERT(__rings_end <= 0x20580000, "the rings run into the transmit sample stream (O705_TXA_AREA)")
  __noinit = 0x209E0000;
  __stack_svc = 0x209FB000;
  __stack_sys = 0x209FC000;
  __stack_abt = 0x209FD000;
  __stack_und = 0x209FE000;
  __stack_irq = 0x209FF000;
  __stack_fiq = 0x20A00000;
  /DISCARD/ : { *(.comment) *(.note*) *(.ARM.attributes) }
}
