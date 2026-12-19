/* open705 - the link of one loadable module (docs/MODULES.md): at address 0, header first, then code / read-only data / data;
 * .bss after it (allocated and zeroed by the loader). Linked with -q (--emit-relocs): tools/mkmod.py keeps the R_ARM_ABS32
 * words as the module's relocation table, every other relocation must be PC-relative inside the module (anything else: the
 * build stops). No constructors, no unwind tables. */
ENTRY(o705_mod_hdr)
SECTIONS
{
  . = 0;
  .text : {
    KEEP(*(.mod_hdr))
    *(.text*) *(.rodata*) *(.glue_7*) *(.vfp11_veneer) *(.v4_bx)
    . = ALIGN(8);
  }
  .data : { *(.data*) . = ALIGN(8); _mod_image_end = .; }
  .bss (NOLOAD) : { _mod_bss_start = .; *(.bss*) *(COMMON) . = ALIGN(8); _mod_bss_end = .; }
  /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment) *(.note*) *(.ARM.attributes) *(.init_array*) *(.fini_array*) *(.ctors*) *(.dtors*) }
}
