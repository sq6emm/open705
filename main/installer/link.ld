/* open705 release installer (main/installer/): firmware-main loaded by the open bootloader to 0x20100000 and entered there.
 * The bootloader contract (docs/BOOTLOADER.md): 0x20000000-0x20004FFF is never written (service block, confirm()),
 * the payload lies inside 0x20100000-0x209FFFFF.
 *  0x20100000-0x206FFFFF  IMAGE: code, data, then the bundle (.bundle, main/installer/bundle.S) - payload limit 6 MiB here (5 MiB until
 *                         20261225), then the decompressed sub-CPU part (main.c FREE_END); firmware-main is streamed, never in RAM
 *  0x20700000-0x207FFFFF  bootloader region image (main.c BLIMG)
 *  0x20800000-0x208FFFFF  decompressed bootloader body / copy buffer (BLBODY); from step 5 the bootloader region as it was before
 *                         step 5 (main.c BLOLD = BLBODY: put back on POWER 3 s; 0x20600000 until 20261225)
 *  0x20900000-0x2093FFFF  LCD frame buffer (main/probes/common/lcd.h LCD_FB_ADDR)
 *  0x20940000-0x209EFFFF  BSS
 *  0x209F0000-0x209FFFFF  stacks */
MEMORY
{
  IMG (rwx) : ORIGIN = 0x20100000, LENGTH = 0x600000
  BSS (rw)  : ORIGIN = 0x20940000, LENGTH = 0xB0000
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
  .data : { *(.data*) . = ALIGN(16); } > IMG
  .bundle : { __bundle_start = .; KEEP(*(.bundle)) . = ALIGN(16); __image_end = .; } > IMG
  .bss (NOLOAD) : { __bss_start = .; *(.bss*) *(COMMON) . = ALIGN(4); __bss_end = .; } > BSS
  __arena_bss_start = __bss_end;    /* main/firmware/start.S (M3) clears the digi arena's .bss: none in the installer (empty range) */
  __arena_bss_end = __bss_end;
  __fastbss_start = __bss_end;      /* start.S (fw 20261219v14 / 20261220v17) also clears .fastbss / .fastfb: none here (empty ranges) */
  __fastbss_end = __bss_end;
  __fastfb_start = __bss_end;
  __fastfb_end = __bss_end;
  __stack_svc = 0x209FB000;
  __stack_sys = 0x209FC000;
  __stack_abt = 0x209FD000;
  __stack_und = 0x209FE000;
  __stack_irq = 0x209FF000;
  __stack_fiq = 0x20A00000;
  /DISCARD/ : { *(.comment) *(.note*) *(.ARM.attributes) }
}
