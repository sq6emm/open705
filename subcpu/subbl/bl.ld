/* open705 sub-CPU bootloader: the boot region 0x08000000..0x08001FFF. Included by bl_A.ld / bl_B.ld, which set
 * CORE_ADDR (reset core slot: A = 0x08000A80, pages 21..25; B = 0x08000180, pages 3..7). Fixed addresses: start.S.
 * Pages ICOM's boot block needs on its way to the application (2, 16, 17, 26..30) hold only veneers and the
 * compatibility texts, so that a replacement in either direction can keep one boot path intact (docs/SUB_BOOTLOADER.md). */
ENTRY(core_reset)
SECTIONS {
  .vectors  0x08000000 : { KEEP(*(.vectors)) }
  .abi_cmp  0x08000100 : { KEEP(*(.abi_cmp)) }
  .updent   0x080007BC : { KEEP(*(.updent)) }
  .abi_spi  0x080008D4 : { KEEP(*(.abi_spi)) }
  .abi_gpio 0x080008F0 : { KEEP(*(.abi_gpio)) }
  .abi_tim2 0x08000A58 : { KEEP(*(.abi_tim2)) }
  .core CORE_ADDR      : { __core_start = .; KEEP(*(.core)) KEEP(*(.core.ro)) . = ALIGN(4); __core_end = .; }
  .xjump    0x08000E70 : { KEEP(*(.xjump)) }
  .cver     0x08000EF8 : { KEEP(*(.cver)) }
  .ckey     0x08000F04 : { KEEP(*(.ckey)) }
  .cmark    0x08000F4C : { KEEP(*(.cmark)) }
  .text     0x08000F80 : { *(.text*) *(.rodata*) . = ALIGN(4); __text_end = .; }
  .uvec     0x08001E00 : { __uvec = .; KEEP(*(.uvec)) }
  .desc     0x08001FC0 : { KEEP(*(.desc)) }
  .keyptr   0x08001FFC : { KEEP(*(.keyptr)) }
  .ramcode  0x20000608 : AT(__text_end) { __ram_vma = .; KEEP(*(.ramtab)) KEEP(*(.ramfunc)) . = ALIGN(4); __ram_end = .; }
  __ram_lma = LOADADDR(.ramcode);
  .bss      0x20000810 (NOLOAD) : { *(.bss*) *(COMMON) . = ALIGN(4); __bss_end = .; }
  .data     : { *(.data*) }
  ASSERT(SIZEOF(.data) == 0, "no initialised RAM data in the bootloader")
  ASSERT(__core_end - __core_start <= 0x280, "reset core larger than its 5-page slot")
  ASSERT(__ram_lma + (__ram_end - __ram_vma) <= 0x08001E00, "text + RAM routines reach the updater vector table")
  ASSERT(__ram_end <= 0x20000808, "RAM routines reach the cipher state at 0x20000808")
  ASSERT(__bss_end <= 0x20001000, "bss too large")
  /DISCARD/ : { *(.ARM.*) *(.comment) }
}
