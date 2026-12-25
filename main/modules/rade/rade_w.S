/* open705 - module RADE: the small model weights in the module image (Opus weight blobs, tools/rade/fargan_q8.py blob; main/rade/weights,
 * main/rade/PROVENANCE.md): the V2 frame-sync net (rade_c 9d7a950, BSD-2-Clause) and the pitch DNN of the LPCNet analysis (Opus 1.6.1,
 * BSD-3-Clause). 64-byte aligned (the records' data are 64-byte blocks: floats, NEON loads). */
    .section .rodata.rade_w, "a"
    .balign 64
    .global rade_w_sync
rade_w_sync:
    .incbin "../rade/weights/radesync.bin"
rade_w_sync_end:
    .balign 64
    .global rade_w_pitch
rade_w_pitch:
    .incbin "../rade/weights/pitchdnn.bin"
rade_w_pitch_end:
    .balign 4
    .global rade_w_sync_len, rade_w_pitch_len
rade_w_sync_len:  .word rade_w_sync_end - rade_w_sync
rade_w_pitch_len: .word rade_w_pitch_end - rade_w_pitch
