/* open705 sub updater RAM stub: loaded by ICOM's boot block to 0x20000008, word 0 = entry.
 * The boot block copies its own flash routines to 0x20000608 and keeps the cipher state at
 * 0x20000808..0x2000080A, so the stub must end below 0x20000608. */
MEMORY { RAM (rwx) : ORIGIN = 0x20000008, LENGTH = 0x600 }
SECTIONS {
  .text : { KEEP(*(.entry)) *(.text*) *(.rodata*) *(.data*) } > RAM
  /DISCARD/ : { *(.bss*) *(COMMON) *(.ARM.*) *(.comment) }
}
