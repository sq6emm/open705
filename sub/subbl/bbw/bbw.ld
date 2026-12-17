/* open705 boot-region writer: an application image 0x08002000..0x0800FFFF (same layout rules as subfw/app.ld).
 * 0x0800C000..0x0800E1FF: job descriptor + new boot region, filled in by tools/mkbbw.py (zero in the build). */
ENTRY(bbw_entry)
MEMORY {
  APP (rx)  : ORIGIN = 0x08002000, LENGTH = 0xA000
  RAM (rwx) : ORIGIN = 0x20000000, LENGTH = 0x1C00
}
SECTIONS {
  .stubs 0x08002000 : { KEEP(*(.stubs)) } > APP
  .text : { KEEP(*(.fwver)) *(.text*) *(.rodata*) . = ALIGN(4); } > APP
  .data : { *(.data*) } > RAM
  .bss (NOLOAD) : { *(.bss*) *(COMMON) } > RAM
  ASSERT(SIZEOF(.data) == 0, "no initialised RAM data")
  .job 0x0800C000 (NOLOAD) : { . = . + 0x2200; }
  .trailer 0x0800FFF0 : {
    LONG(0)                 /* CRC-32 of 0x08002000..0x0800FFEF, tools/mkbbw.py */
    LONG(bbw_version_zero)
    LONG(bbw_version_text)
    LONG(0x08000F4C)        /* "Icom Inc" in the boot region = application valid */
  }
  /DISCARD/ : { *(.ARM.*) *(.comment) }
}
