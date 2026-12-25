/* open705 - the mini-FARGAN's int8 weights (an Opus weight blob, tools/rade/fargan_q8.py convert; main/rade/mini/fargan_mini.h).
 * 64-byte aligned: the records' data are then 64-byte aligned too (floats, NEON loads). GPL-3.0-or-later (the weights: ezDV PR #62). */
    .section .rodata.fargan_mini_blob, "a"
    .balign 64
    .global fargan_mini_blob
    .type fargan_mini_blob, %object
fargan_mini_blob:
    .incbin "../rade/mini/fargan_mini.bin"
fargan_mini_blob_end:
    .size fargan_mini_blob, fargan_mini_blob_end - fargan_mini_blob
    .balign 4
    .global fargan_mini_blob_len
    .type fargan_mini_blob_len, %object
fargan_mini_blob_len:
    .word fargan_mini_blob_end - fargan_mini_blob
    .size fargan_mini_blob_len, 4
