/* vdm.ld - the DATV video module (vdm.h) at its fixed place at the end of the decoder arena (main/firmware/link.ld ARENA,
 * 0x20700000..0x208FFFFF). The firmware unpacks the image (head, text, rodata, data) to VDM_BASE and zeroes the bss. */
MEMORY { VDM (rwx) : ORIGIN = 0x20860000, LENGTH = 0xA0000 }
ENTRY(vdm_api)
SECTIONS
{
  .head : { KEEP(*(.vdm_head)) } > VDM
  .text : { *(.text*) *(.rodata*) *(.glue_7*) *(.vfp11_veneer) *(.v4_bx) . = ALIGN(4); } > VDM
  .ARM.exidx : { *(.ARM.exidx*) *(.ARM.extab*) } > VDM
  .data : { *(.data*) . = ALIGN(8); __vdm_image_end = .; } > VDM
  .bss (NOLOAD) : { __vdm_bss_start = .; *(.bss*) *(COMMON) . = ALIGN(8); __vdm_bss_end = .; } > VDM
  /DISCARD/ : { *(.comment) *(.note*) *(.ARM.attributes) *(.init_array*) *(.fini_array*) }
}
