/* test program for the main-CPU harness (emu/rza1.py): RZ/A1H internal RAM */
ENTRY(_start)
MEMORY { RAM (rwx) : ORIGIN = 0x20000000, LENGTH = 0x100000 }
SECTIONS {
  .text : { KEEP(*(.start)) *(.text*) *(.rodata*) } > RAM
  .data : { *(.data*) } > RAM
  .bss  : { __bss = .; *(.bss*) *(COMMON) __ebss = .; } > RAM
  /DISCARD/ : { *(.ARM.*) *(.comment) }
}
