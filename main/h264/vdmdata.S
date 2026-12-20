/* vdmdata.S - the compressed DATV video module (vdm.z, made by tools/zpack.py from vdm.bin) in the firmware image. open705, GPL-3.0-or-later. */
    .section .rodata.vdm_z, "a"
    .balign 4
    .global vdm_z
vdm_z:
    .incbin "vdm.z"
    .global vdm_z_end
vdm_z_end:
    .section .note.GNU-stack,"",%progbits
