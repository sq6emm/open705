# src/scope_fft22c.inc: NOT INCLUDED. The 22C fast window / FFT / power / bin steps (split-complex buffer, type-1 dual moves,
# block 2, PM bus), kept for reference: 24B (with them) showed all bins 0xFF on the radio (2026-12-10), the model never did.
# 24C / 24D and 23I / 23J run the 22A / 22B steps again (scope.inc). Tables they need: SC_BUFI / WR_BUFI / SC_SIN / WR_SIN and the
# absolute bit-reversal tables of src/gen_rx_tables.py 22C (also reverted).

# (22C) The window, FFT and power steps use hardware loops, DAG post-modify and parallel moves. The FFT buffer is split: real
# parts in SC_BUF / WR_BUF (block 1 / 3), imaginary parts in SC_BUFI / WR_BUFI (block 2), so each dual access (DM: real part,
# PM: imaginary part) reaches two different blocks [PGR 7-20]. The arithmetic of every value is the 22A code's, operation for
# operation (the frames are bit for bit the same; rxcheck scope / cosim scope, scopew).
# Registers: R0..R15 / F0..F15, I0 I1 I2 I3 I4 I5 I9 I10 I11, M0 M2 M3 M8 M9 M10 (M1 = 1 is read only).
sw_win:                         # up to 64 points, never across the ring's end: BUF[bitrev(k)] = RING[(RST + k) & MASK] x WIN[k]
    R2 = DM(SC_B)               # k
    R3 = DM(SC_NF)
    R12 = DM(SC_MASK)
    R4 = DM(SC_RST)
    R4 = R4 + R2
    R4 = R4 AND R12             # ring index r
    R5 = R3 - R4                # to the ring's end
    R6 = R3 - R2                # points left
    R5 = MIN(R5, R6)
    R6 = 64
    R5 = MIN(R5, R6)            # n (>= 1)
    R4 = R4 + R4
    R6 = DM(SC_PRING)
    R4 = R4 + R6
    I1 = R4                     # ring (re, im)
    R6 = DM(SC_PWIN)
    R6 = R6 + R2
    I5 = R6
    R6 = DM(SC_PBR)
    R6 = R6 + R2
    I2 = R6                     # address of the real part of BUF[bitrev(k)] (rx_tables.inc)
    R6 = DM(SC_PBI)
    R7 = DM(SC_PBUF)
    R6 = R6 - R7
    M0 = R6                     # imaginary part = real part's address + (BUFI - BUF)
    R2 = R2 + R5
    DM(SC_B) = R2
    LCNTR = R5, DO sww_e UNTIL LCE
    F4 = DM(I5, M1)             # w
    I4 = DM(I2, M1)
    F0 = DM(I1, M1)             # re
    F0 = F0 * F4, F1 = DM(I1, M1)
    F1 = F1 * F4, DM(I4, M0) = F0
sww_e: DM(I4, M1) = F1
    COMP(R2, R3)
    IF LT RTS
    DM(SC_B) = R13
    DM(SC_S) = R13
    R4 = 3
    DM(SC_ST) = R4
    RTS

sw_fft:                         # one slice of stage s: K = min(row, 128) butterflies (radix 2, decimation in time, in place;
    R10 = DM(SC_S)              # the data in bit-reversed order). Butterfly b of the stage, h = 2^s, ng = N / 2h groups:
    R14 = DM(SC_LOG)            #   h >= ng: rows = groups, b = g h + p (positions inner: data step D = 1, twiddle step T = ng)
    R14 = R14 - 1               #   h <  ng: rows = positions, b = p ng + g (groups inner: D = 2h, T = 0, one twiddle a row)
    R14 = R14 - R10             # e = LOG - 1 - s, ng = 2^e; a row has max(h, ng) >= 32 butterflies, K divides it
    R11 = 1
    R12 = LSHIFT R11 BY R14     # ng
    R11 = LSHIFT R11 BY R10     # h
    R2 = DM(SC_B)
    COMP(R10, R14)
    IF LT JUMP swf_b
    R15 = -R10
    R4 = LSHIFT R2 BY R15       # g = b >> s
    R5 = R11 - 1
    R5 = R2 AND R5              # p = b & (h - 1)
    R6 = 1                      # D
    R7 = R12                    # T = ng
    R8 = R11                    # row = h
    JUMP swf_c
swf_b:
    R15 = -R14
    R5 = LSHIFT R2 BY R15       # p = b >> e
    R4 = R12 - 1
    R4 = R2 AND R4              # g = b & (ng - 1)
    R6 = R11 + R11              # D = 2h
    R7 = 0                      # T
    R8 = R12                    # row = ng
swf_c:
    R9 = R10 + 1
    R4 = LSHIFT R4 BY R9        # 2h g
    R4 = R4 + R5                # i0 = 2h g + p
    R4 = R4 + R11               # j0 = i0 + h
    R5 = LSHIFT R5 BY R14       # k0 = p ng: W = cos(2 pi k / N) - j sin(2 pi k / N)
    R9 = 128
    R8 = MIN(R8, R9)            # K
    R2 = R2 + R8
    DM(SC_B) = R2
    R9 = 2
    R8 = R8 - R9                # the loop: butterflies 2 .. K - 1
    I0 = R8                     # (the butterflies use F0..F12, F14, F15)
    R9 = DM(SC_PBUF)
    R9 = R9 + R4
    I1 = R9                     # reads x[j], then x[i] (real parts, DM)
    I3 = R9                     # writes, two butterflies behind the reads
    R9 = DM(SC_PBI)
    R9 = R9 + R4
    I9 = R9                     # the same for the imaginary parts (PM)
    I11 = R9
    R9 = DM(SC_PCOS)
    R9 = R9 + R5
    I5 = R9
    R9 = DM(SC_PSIN)
    R9 = R9 + R5
    I10 = R9
    R9 = R11 + R6               # h + D: from x[i] to the next x[j]
    M2 = R9
    M9 = R9
    R9 = -R11                   # -h: from x[j] to its x[i]
    M3 = R9
    M10 = R9
    M0 = R7                     # twiddle step
    M8 = R7
    # x = x[j] (F4 re, F5 im), a = x[i] (F8, F9), W = c - j s (F0 c, F1 s): tr = c xr + s xi (F12), ti = c xi - s xr (F14);
    # x[j] = (ar - tr, ai - ti) (F2, F3), x[i] = (ar + tr, ai + ti) (F6, F7): the 22A order of operations. Products c xr F10,
    # c xi F11, s xi F12 (tr is dead then), s xr F15. R13 stays 0 (the program's zero register, reserved for C as well).
    F4 = DM(I1, M3), F5 = PM(I9, M10)
    F0 = DM(I5, M0), F1 = PM(I10, M8)
    F10 = F0 * F4
    F11 = F0 * F5
    F12 = F1 * F5
    F15 = F1 * F4, F8 = DM(I1, M2), F9 = PM(I9, M9)
    F12 = F10 + F12, F0 = DM(I5, M0), F1 = PM(I10, M8)
    F14 = F11 - F15, F4 = DM(I1, M3), F5 = PM(I9, M10)
    F10 = F0 * F4, F2 = F8 - F12            # butterfly 1's products, butterfly 0's results
    F11 = F0 * F5, F6 = F8 + F12
    F12 = F1 * F5, F3 = F9 - F14
    F15 = F1 * F4, F7 = F9 + F14, F8 = DM(I1, M2), F9 = PM(I9, M9)
    F12 = F10 + F12, F0 = DM(I5, M0), F1 = PM(I10, M8)
    F14 = F11 - F15, F4 = DM(I1, M3), F5 = PM(I9, M10)
    LCNTR = I0, DO swf_e UNTIL LCE          # butterfly n: products of n, results of n - 1, stores of n - 2
    F10 = F0 * F4, F2 = F8 - F12, DM(I3, M3) = F2, PM(I11, M10) = F3
    F11 = F0 * F5, F6 = F8 + F12, DM(I3, M2) = F6, PM(I11, M9) = F7
    F12 = F1 * F5, F3 = F9 - F14
    F15 = F1 * F4, F7 = F9 + F14, F8 = DM(I1, M2), F9 = PM(I9, M9)
    F12 = F10 + F12, F0 = DM(I5, M0), F1 = PM(I10, M8)
swf_e: F14 = F11 - F15, F4 = DM(I1, M3), F5 = PM(I9, M10)
    F2 = F8 - F12, DM(I3, M3) = F2, PM(I11, M10) = F3
    F6 = F8 + F12, DM(I3, M2) = F6, PM(I11, M9) = F7
    F3 = F9 - F14
    F7 = F9 + F14
    DM(I3, M3) = F2, PM(I11, M10) = F3
    DM(I3, M2) = F6, PM(I11, M9) = F7
    R2 = DM(SC_B)
    R3 = DM(SC_NF)
    R3 = LSHIFT R3 BY -1        # NF / 2 butterflies a stage
    COMP(R2, R3)
    IF LT RTS
    DM(SC_B) = R13
    R10 = DM(SC_S)
    R10 = R10 + 1
    DM(SC_S) = R10
    R3 = DM(SC_LOG)
    COMP(R10, R3)
    IF LT RTS
    R4 = 4
    DM(SC_ST) = R4
    RTS

sw_pow:                         # 64 bins: P = re^2 + im^2, POW = P (first frame / no averaging) or POW + (P - POW) / avg
    R2 = DM(SC_B)
    R4 = DM(SC_PBUF)
    R4 = R4 + R2
    I1 = R4
    R4 = DM(SC_PBI)
    R4 = R4 + R2
    I9 = R4
    R4 = DM(SC_PPOW)
    R4 = R4 + R2
    I2 = R4
    I4 = R4
    M8 = 1
    F10 = DM(SC_AINV)
    R5 = 64
    R2 = R2 + R5
    DM(SC_B) = R2
    R11 = DM(SC_FIRST)
    F2 = DM(I1, M1), F3 = PM(I9, M8)
    COMP(R11, R13)
    IF NE JUMP swp_f
    LCNTR = R5, DO swp_e UNTIL LCE
    F2 = F2 * F2, F1 = DM(I2, M1)
    F3 = F3 * F3
    F6 = F2 + F3, F2 = DM(I1, M1), F3 = PM(I9, M8)
    F6 = F6 - F1
    F6 = F6 * F10
    F6 = F6 + F1
swp_e: DM(I4, M1) = F6
    JUMP swp_d
swp_f:
    LCNTR = R5, DO swp_g UNTIL LCE
    F2 = F2 * F2
    F3 = F3 * F3
    F6 = F2 + F3, F2 = DM(I1, M1), F3 = PM(I9, M8)
swp_g: DM(I4, M1) = F6
swp_d:
    R2 = DM(SC_B)               # (F2 is R2)
    R3 = DM(SC_NF)
    COMP(R2, R3)
    IF LT RTS
    DM(SC_FIRST) = R13
    DM(SC_B) = R13
    R4 = 5
    DM(SC_ST) = R4
    RTS

sw_bin:                         # 16 output bins: max of their FFT bins, value = 6.0206 log2(P) + C2, clipped 0..255
    R2 = DM(SC_B)               # j
    R3 = 16
swb1:
    R4 = DM(SC_PGRP)
    R4 = R4 + R2
    I1 = R4
    R5 = DM(I1, M1)             # lo (FFT index; negative frequencies wrap: index & MASK)
    R6 = DM(I1, M1)             # hi
    F7 = 1.0e-30
    R12 = DM(SC_MASK)
    R14 = DM(SC_PPOW)
    R8 = R6 - R5                # (22C) lo >= 0: one run lo .. hi - 1
    R11 = 0
    COMP(R5, R13)
    IF GE JUMP swb2
    R8 = MIN(R6, R13)           # lo < 0: lo & MASK .. MASK, then 0 .. hi - 1
    R8 = R8 - R5
    R11 = MAX(R6, R13)
swb2:
    R5 = R5 AND R12
    R5 = R5 + R14
    I2 = R5
    F9 = DM(I2, M1)
    LCNTR = R8, DO swb4 UNTIL LCE
swb4: F7 = MAX(F7, F9), F9 = DM(I2, M1)
    COMP(R11, R13)
    IF EQ JUMP swb5
    I2 = R14
    F9 = DM(I2, M1)
    LCNTR = R11, DO swb6 UNTIL LCE
swb6: F7 = MAX(F7, F9), F9 = DM(I2, M1)
swb5:
    R8 = LOGB F7                # log2 P = e + log2(m), m in [1, 2)
    R9 = -R8
    F9 = SCALB F7 BY R9
    F10 = -0.34484843           # log2(m) ~ -0.34485 m^2 + 2.02467 m - 1.67488 (error < 0.005)
    F10 = F10 * F9
    F11 = 2.02466578
    F10 = F10 + F11
    F10 = F10 * F9
    F11 = -1.67487759
    F10 = F10 + F11
    F11 = FLOAT R8
    F10 = F10 + F11
    F11 = 6.0206
    F10 = F10 * F11
    F11 = DM(SC_C2)             # C2 = 6.0206 log2(1 / sum(w)^2) + 320 (src/gen_rx_tables.py SC_C2X1000 / WR_C2X1000)
    F10 = F10 + F11
    R11 = DM(SC_PEQ)            # (22) wide: + the span's DDC-droop correction (0.5 dB units)
    COMP(R11, R13)
    IF EQ JUMP swb3
    R11 = R11 + R2
    I2 = R11
    R11 = DM(0, I2)
    F11 = FLOAT R11
    F10 = F10 + F11
swb3:
    F11 = 0.0
    F10 = MAX(F10, F11)
    F11 = 255.0
    F10 = MIN(F10, F11)
    R10 = FIX F10
    R11 = SC_BINS
    R11 = R11 + R2
    I4 = R11
    DM(0, I4) = R10
    R2 = R2 + 1
    R3 = R3 - 1
    IF NE JUMP swb1
    DM(SC_B) = R2
    R3 = 240
    COMP(R2, R3)
    IF LT RTS
    R4 = 6
    DM(SC_ST) = R4
    RTS

