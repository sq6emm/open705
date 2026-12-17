/* Memory words shared with the assembly kernel (src/dsp_rx.asm, src/board.inc, generated tables).
 * These are the .equ values of the assembly sources. They are NOT generated: tools/ccheck.py --addr
 * assembles the variant and compares every #define below with the assembler's symbol of the same
 * name (build.sh runs it, a mismatch stops the build). When an .equ moves, change it here too. */
#ifndef CC_ADDR_H
#define CC_ADDR_H
#define CMDTAB   0xB2000        /* board.inc: last command word per opcode */
#define ST1      0xB2304        /* dsp_rx.asm: NCO 1 step */
#define ST2      0xB2306        /* NCO 2 step */
#define DEMOD    0xB2307        /* 0 SSB / CW, 1 AM, 2 FM, 3 muted */
#define COEFP    0xB2317        /* address of the selected low-pass class */
#define LASTFIL  0xB231D        /* opcode of the last pass band word: 0x20 / 0x21 / 0 */
#define MODETAB  0xB2C00        /* mode code -> demodulator | kind << 4 (17 words) */
#define BQC      0xB2D00        /* rx_tables.inc: low-pass coefficients, 20 words per class */
#define CLS20    0xB2600        /* 19 x -6 dB half width per class (20) */
#define BQF      0xB76B0        /* (25S) rx_tables.inc: FM Bessel low-pass classes, 3 x 20 words */
#define NCLS     38

#define MEM(a)   (*(volatile int *)(a))
/* FIX Fn: float -> int, round to nearest (MODE1.TRUNC = 0) and saturate: what the assembly version
 * uses. g21k's own (int) cast truncates (it masks the fraction bits first), which would differ. */
#define FIXR(f, r) asm("%0 = fix %1;" : "=d"(r) : "d"(f))
#endif
