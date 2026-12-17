/* recalc in C: words 11 / 20 / 21 / 22 changed -> DEMOD, ST1, ST2, COEFP. Same memory words in and
 * out as the assembly version `recalc_asm` of src/dsp_rx.asm (the reference; tools/ccheck.py compares
 * both bit for bit). Called from the 48 kHz interrupt through the glue (cc/README.md section 8). */
#include "addr.h"

void cc_recalc(void)
{
    int code, m, dem, kind, c, h, bfo, w, lo, hi, i, t, s1, s2;
    float f;

    code = (int)(((unsigned)MEM(CMDTAB + 0x22) >> 8) & 0xFF);   /* RX mode = byte 1 */
    m = 0;                                                       /* every code >= 19 is the USB set-up [I 126593] */
    if (code < 0x19)
        m = MEM(MODETAB + code);
    dem = m & 0xF;
    kind = (int)((unsigned)m >> 4);
    MEM(DEMOD) = dem;
    if (dem == 3)
        return;
    c = 1500;
    h = 1500;
    if (dem == 1) { c = 0; h = 4500; }
    if (dem == 2) { c = 0; h = 5000; }
    bfo = (int)((unsigned)MEM(CMDTAB + 0x11) << 19) >> 19;     /* 13 bit signed */
    if (dem == 0 && kind >= 2)
        c = bfo < 0 ? -bfo : bfo;
    w = MEM(LASTFIL);
    if (w == 0x20) {
        if (dem != 2) {
            w = MEM(CMDTAB + 0x20);
            if (dem == 0 && kind < 2)
                kind = (int)((unsigned)w >> 22) & 1;           /* SSB: bit 22 = mirrored pass band [I 128067, 1280bb] */
            hi = w & 0x1FF;
            hi = hi * 25;
            lo = ((int)((unsigned)w >> 9) & 0x1FF) * 25 - 8000;
            if (hi > 0 && hi > lo) {
                h = (int)((unsigned)(hi - lo) >> 1);
                if (dem == 0)
                    c = (hi + lo) >> 1;
            }
        }
    } else if (w == 0x21) {
        w = MEM(CMDTAB + 0x21);
        t = w & 0x3F;
        if (t != 0) {
            if (t > 10) {                                      /* ICOM's FM form [I 128559..128609]: three fixed filters */
                h = 7500;
                if (t <= 29)
                    h = 5000;
                if (t <= 23)
                    h = 3500;
            } else if (dem != 2) {
                if (dem == 0 && kind < 2)
                    kind = (int)((unsigned)w >> 9) & 1;        /* SSB: bit 9 = mirrored [I 1284ce] */
                c = 5 * ((int)((unsigned)w >> 11) & 0x1FFF);
                h = 25 * t;
            }
        }
    }
    if (dem != 0)                                /* (20) AM / FM: h x ~1.0703, their -3 dB cut-off stays at h */
        h = h + (h >> 4) + (h >> 7);
    t = 19 * h;                                  /* first class with 19 x -6 dB half width >= 19 h */
    i = 0;                                       /* (20) the same start as the assembly version: class 15 / 26 */
    if (t > MEM(CLS20 + 15)) {
        i = 15;
        if (t > MEM(CLS20 + 26))
            i = 26;
    }
    while (t > MEM(CLS20 + i)) {
        i = i + 1;
        if (i >= NCLS - 1)
            break;
    }
    MEM(COEFP) = BQC + 20 * i;
    if (dem == 2)                                /* (25S) FM / DV: the Bessel classes (gen_rx_tables.py BQF): 32 = FIL3, 34 = FIL2, above = FIL1 */
        MEM(COEFP) = i <= 32 ? BQF : i <= 34 ? BQF + 20 : BQF + 40;
    s1 = c;
    s2 = c;
    if (dem != 0) {
        s1 = 0;
        s2 = 0;
    } else if (kind == 1) {
        s1 = -c;
        s2 = -c;
    } else if (kind == 2) {
        s1 = c - bfo;
    } else if (kind == 3) {
        s1 = -c - bfo;
        s2 = -c;
    }
    f = (float)s1;
    f = f * 89478.4853f;                          /* 2^32 / 48000 */
    FIXR(f, t);
    MEM(ST1) = t;
    f = (float)s2;
    f = f * 89478.4853f;
    FIXR(f, t);
    MEM(ST2) = t;
}
