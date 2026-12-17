/* open705 probe blob: loaded by the SVC monitor (`wb` / svc705.py put) to the start of user RAM
 * and entered there (`go 0x20100000 a0 a1 a2 a3`) in SYS mode, sp = top of RAM, lr = monitor return.
 *   0x20100000-0x207FFFFF  probe image + bss
 *   0x20800000-0x209EFFFF  scratch for probes (LCD frame buffer at 0x20900000, see lcd.h)
 *   0x209F0000-0x209FFFFF  stack (set by the monitor) */
MEMORY { USER (rwx) : ORIGIN = 0x20100000, LENGTH = 0x700000 }
ENTRY(_start)
SECTIONS
{
  .text : { KEEP(*(.probe_head)) *(.text*) *(.rodata*) *(.glue_7*) *(.vfp11_veneer) *(.v4_bx) . = ALIGN(4); } > USER
  .ARM.exidx : { *(.ARM.exidx*) *(.ARM.extab*) } > USER
  .data : { *(.data*) . = ALIGN(4); __probe_image_end = .; } > USER
  .bss (NOLOAD) : { __probe_bss_start = .; *(.bss*) *(COMMON) . = ALIGN(4); __probe_bss_end = .; } > USER
  ASSERT(__probe_bss_end <= 0x20800000, "probe too large")
  /DISCARD/ : { *(.comment) *(.note*) *(.ARM.attributes) }
}
