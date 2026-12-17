/* open705 sub diagnostic firmware: application region of the IC-705 sub CPU (STM32L051R8).
 * 0x08000000..0x08001FFF is ICOM's boot block and is not part of this image.
 * Fixed by the boot block: exception stubs at 0x08002000 + 10 * (n - 2), entry at 0x0800220C,
 * word at 0x0800FFFC -> "Icom Inc", word at 0x0800FFF4 -> version text for the downgrade check. */
ENTRY(app_entry)
MEMORY {
  APP (rx)  : ORIGIN = 0x08002000, LENGTH = 0xE000
  RAM (rwx) : ORIGIN = 0x20000000, LENGTH = 0x1C00     /* stack above, up to 0x20002000 */
}
SECTIONS {
  .stubs 0x08002000 : { KEEP(*(.stubs)) } > APP
  .text : {
    . = ALIGN(256);
    __vectors = .;
    KEEP(*(.vectors))
    KEEP(*(.fwver))
    *(.text*) *(.rodata*)
    . = ALIGN(4);
  } > APP
  __data_load = LOADADDR(.data);
  .data : { __data = .; *(.data*) . = ALIGN(4); __edata = .; } > RAM AT > APP
  .bss (NOLOAD) : { __bss = .; *(.bss*) *(COMMON) . = ALIGN(4); __ebss = .; } > RAM
  .trailer 0x0800FFF0 : {
    LONG(0)                 /* CRC-32 of 0x08002000..0x0800FFEF, filled in by tools/mkimage.py */
    LONG(fw_version_zero)   /* 0xFFF4: parses to 0, so the stock main firmware may always replace us */
    LONG(fw_version_text)   /* 0xFFF8 */
    LONG(0x08000F4C)        /* 0xFFFC: "Icom Inc" inside the boot block = "application valid" */
  } > APP
  __image_end = __data_load + SIZEOF(.data);
  ASSERT(__ebss <= 0x20001C00 - 0x400, "less than 1 KiB left for the stack below the keep words (0x20001C00)")
  ASSERT(__image_end <= 0x0800FFF0, "image too large")
  /DISCARD/ : { *(.ARM.*) *(.comment) }
}
