/* test_dvbs.c - unit and end-to-end tests of the DVB-S modem (host).  GPL-3.0-or-later.
 *   test_dvbs            everything
 *   test_dvbs unit       the FEC blocks only (fast) */
#include "thd.h"

/* independent GF(256) arithmetic for the RS check (field polynomial x^8 + x^4 + x^3 + x^2 + 1) */
static uint8_t gmul(uint8_t a, uint8_t b) { uint8_t p = 0; while (b) { if (b & 1) p ^= a; a = (uint8_t)((a << 1) ^ ((a & 0x80) ? 0x1D : 0)); b >>= 1; } return p; }

static void t_rs(void)
{
    rng_t r = { 12345, 0, 0 };
    uint8_t msg[188], cw[204], x[204];
    for (int t = 0; t < 50; t++) {
        for (int i = 0; i < 188; i++) msg[i] = (uint8_t)rng_u64(&r);
        dvbs_rs_encode(msg, cw);
        CHECK(!memcmp(cw, msg, 188), "RS is systematic");
        /* the code word (first byte = highest power) has the roots alpha^0 .. alpha^15, alpha = 2 */
        uint8_t a = 1; int roots = 0;
        for (int j = 0; j < 16; j++) {
            uint8_t s = 0;
            for (int i = 0; i < 204; i++) s = gmul(s, a) ^ cw[i];
            roots += s == 0; a = gmul(a, 2);
        }
        CHECK(roots == 16, "RS code word has %d of 16 roots", roots);
        memcpy(x, cw, 204);
        CHECK(dvbs_rs_decode(x) == 0, "clean word decodes with 0 corrections");
        for (int ne = 1; ne <= 8; ne++) {
            memcpy(x, cw, 204);
            int pos[8], k = 0;
            while (k < ne) { int p = (int)(rng_u64(&r) % 204), dup = 0; for (int q = 0; q < k; q++) dup |= pos[q] == p; if (!dup) pos[k++] = p; }
            for (int q = 0; q < ne; q++) x[pos[q]] ^= (uint8_t)(1 + rng_u64(&r) % 255);
            int rc = dvbs_rs_decode(x);
            CHECK(rc == ne && !memcmp(x, cw, 204), "RS corrects %d errors (rc %d)", ne, rc);
        }
        memcpy(x, cw, 204);
        for (int q = 0; q < 9; q++) x[q * 20 + 3] ^= (uint8_t)(1 + rng_u64(&r) % 255);
        int rc = dvbs_rs_decode(x);
        CHECK(rc == -1 || memcmp(x, cw, 204), "9 errors are not silently 'corrected' to the sent word");
        if (t < 10) CHECK(rc == -1, "9 errors reported uncorrectable (rc %d)", rc);
    }
    memset(msg, 0, 188); dvbs_rs_encode(msg, cw);
    int z = 1; for (int i = 0; i < 204; i++) z &= cw[i] == 0;
    CHECK(z, "all-zero message gives the all-zero word");
}

static void t_ilv(void)
{
    static dvbs_ilv_t a, b;
    dvbs_ilv_init(&a, 0); dvbs_ilv_init(&b, 1);
    int ok = 1, sync0 = 1;
    for (int i = 0; i < 204 * 40; i++) {
        uint8_t in = (uint8_t)(i * 7 + (i >> 8)), m = dvbs_ilv_byte(&a, in);
        if (i % 12 == 0) sync0 &= m == in;                       /* branch 0 of the interleaver has no delay */
        uint8_t out = dvbs_ilv_byte(&b, m);
        if (i >= 2244) { int j = i - 2244; ok &= out == (uint8_t)(j * 7 + (j >> 8)); }
    }
    CHECK(sync0, "interleaver branch 0 passes straight through");
    CHECK(ok, "interleaver + deinterleaver = a delay of 2244 bytes");
}

static void t_prbs(void)
{
    const uint8_t *p = dvbs_prbs();
    CHECK(p[0] == 0x03, "PRBS starts 0000 0011 (EN 300 421 4.4.1), got %02x", p[0]);
    /* 1 + x^14 + x^15 from the state 100101010000000, bit by bit */
    unsigned reg[16] = { 0, 1, 0, 0, 1, 0, 1, 0, 1, 0, 0, 0, 0, 0, 0, 0 }; int ok = 1;
    for (int i = 0; i < DVBS_PRBS_LEN; i++) {
        unsigned v = 0;
        for (int b = 0; b < 8; b++) { unsigned o = reg[14] ^ reg[15]; for (int k = 15; k > 1; k--) reg[k] = reg[k - 1]; reg[1] = o; v = v << 1 | o; }
        ok &= v == p[i];
    }
    CHECK(ok, "PRBS table equals the shift register of the standard");
    /* the coder: sync bytes B8 47 x 7, the rest scrambled, repeating every 8 packets */
    static dvbs_tx_t tx; static dvbs_ilv_t de; uint8_t ts[188], sym[DVBS_TX_MAXSYM];
    dvbs_tx_init(&tx, DVBS_R12); dvbs_ilv_init(&de, 1);
    unsigned st = 0, cst = 0, acc = 0; int nb = 0, nbyte = 0, okc = 1, oksync = 1, okpay = 1;
    static uint8_t bytes[204 * 30];
    for (int k = 0; k < 30; k++) {
        ts_packet((uint32_t)k, ts);
        int ns = dvbs_tx_symbols(&tx, ts, sym);
        CHECK(ns == 1632, "rate 1/2: 1632 symbols per packet (%d)", ns);
        for (int s = 0; s < ns; s++) {                           /* rate 1/2: I = X, Q = Y; invert the code by its first polynomial */
            unsigned bit = 2;
            for (unsigned b = 0; b < 2; b++) { unsigned t = st; if (dvbs_conv_step(&t, b) == sym[s]) { bit = b; cst = t; } }
            if (bit > 1) { okc = 0; bit = 0; cst = st; }
            st = cst; acc = acc << 1 | bit;
            if (++nb == 8) { bytes[nbyte++] = dvbs_ilv_byte(&de, (uint8_t)acc); nb = 0; acc = 0; }
        }
    }
    CHECK(okc, "every symbol is a valid branch of the (171,133) code");
    for (int k = 11; k < 30; k++) {                              /* deinterleaver delay = 11 packets */
        uint8_t *q = bytes + 204 * k, e[204]; int src = k - 11;
        oksync &= q[0] == (src % 8 == 0 ? 0xB8 : 0x47);
        ts_packet((uint32_t)src, ts);
        for (int i = 1; i < 188; i++) ts[i] ^= p[(src % 8) * 188 + i - 1];
        ts[0] = q[0];
        dvbs_rs_encode(ts, e);
        okpay &= !memcmp(e, q, 204);
    }
    CHECK(oksync, "sync bytes: B8 once per 8 packets, 47 otherwise");
    CHECK(okpay, "packets = RS(scrambled TS) after the deinterleaver");
}

static void t_viterbi(void)
{
    static dvbs_vit_t v; rng_t r = { 777, 0, 0 };
    for (int rate = DVBS_R12; rate <= DVBS_R78; rate++) {
        const dvbs_punct_t *pp = dvbs_punct((dvbs_rate_t)rate);
        enum { N = 20000 };
        static uint8_t in[N], out[N + 512];
        /* hard decisions with flipped channel bits: random at 1 % / 0.4 % for the strong codes, one per 500 / 1000 / 2000 for the weak ones */
        static const unsigned FL[5] = { 100, 40, 500, 1000, 2000 };
#define FLIP() (rate <= DVBS_R23 ? rng_u64(&r) % 10000 < FL[rate] : (unsigned)sent % FL[rate] == FL[rate] / 2)
        unsigned st = 0; int no = 0, flips = 0, sent = 0;
        dvbs_vit_init(&v);
        for (int i = 0; i < N; i++) {
            in[i] = (uint8_t)(rng_u64(&r) & 1);
            unsigned xy = dvbs_conv_step(&st, in[i]), s = (unsigned)(i % pp->n);
            unsigned ux = 0, uy = 0, ex = 0, ey = 0;
            if (pp->px[s]) { unsigned b = xy >> 1; if (FLIP()) { b ^= 1; flips++; } ux = b ? 13 : 2; ex = 15; sent++; }
            if (pp->py[s]) { unsigned b = xy & 1;  if (FLIP()) { b ^= 1; flips++; } uy = b ? 13 : 2; ey = 15; sent++; }
            no += dvbs_vit_step(&v, ux, ex, uy, ey, out + no);
        }
        int err = 0; for (int i = 16; i < no; i++) err += out[i] != in[i];      /* (the first bits: the decoder does not know the start state) */
        CHECK(no >= N - DVBS_VIT_N && err == 0, "Viterbi rate %d: %d bits out, %d errors, %d channel flips", rate, no, err, flips);
        double ber = v.ber_bits ? (double)v.ber_errs / v.ber_bits : -1;
        CHECK(fabs(ber - (double)flips / sent) < 0.004, "Viterbi rate %d: channel BER estimate %.4f, true %.4f", rate, ber, (double)flips / sent);
        int per = 0, ncoded = 0; for (int s = 0; s < pp->n; s++) { per++; ncoded += pp->px[s] + pp->py[s]; }
        static const int want[5][2] = { { 1, 2 }, { 2, 3 }, { 3, 4 }, { 5, 6 }, { 7, 8 } };
        CHECK(per == want[rate][0] && ncoded == want[rate][1], "puncture pattern %d/%d", per, ncoded);
    }
}

static void e2e(const char *name, double fs, double rs, dvbs_rate_t rate, dvbs_rate_t rxrate, int bits, double esn0, double foff, double ppm, int conj, uint32_t npk, uint64_t seed)
{
    chan_t c = { fs, rs, rate, npk, esn0, foff, ppm, bits, bits == 8 ? 25 : 2500, conj, seed };
    run_t o = chan_run(&c, rxrate, 4800);
    double acq = o.c.sym_at_first / rs;
    uint32_t lost_tail = npk - (o.c.started ? o.c.next : 0);
    printf("  %-34s Es/N0 %4.1f dB: %u packets, %u good, %u bad, %u uncorrectable, first = #%u after %.3f s (%u symbols), tail %u; MER %.1f dB, BER_in %.2e, RS bytes %u, carrier %+.0f Hz, timing %+.1f ppm, rate %d, relocks %u\n",
           name, esn0, o.c.got, o.c.good, o.c.bad, o.c.uncorr, o.c.first, acq, o.c.sym_at_first, lost_tail, o.st.mer_db, o.st.ber_in, o.st.corrected_bytes,
           o.st.carrier_hz, o.st.timing_ppm, (int)o.st.rate, o.st.relocks);
    CHECK(o.c.started && o.c.bad == 0 && o.c.uncorr == 0, "%s: bit-exact TS after lock (good %u bad %u uncorrectable %u)", name, o.c.good, o.c.bad, o.c.uncorr);
    CHECK(o.c.good >= npk - 400 && lost_tail <= 14, "%s: at least %u of %u packets delivered (%u), tail %u", name, npk - 400, npk, o.c.good, lost_tail);
    CHECK((o.st.lock & 15u) == 15u, "%s: all lock flags (%x)", name, o.st.lock);
    CHECK(o.st.rate == rate, "%s: code rate reported %d", name, (int)o.st.rate);
    CHECK(fabs(o.st.carrier_hz - (conj ? -1 : 1) * foff * rs) < 0.002 * rs, "%s: carrier offset %.0f Hz, sent %.0f", name, o.st.carrier_hz, foff * rs);
    CHECK(fabs(o.st.timing_ppm - ppm) < 15, "%s: timing %.1f ppm, sent %.1f", name, o.st.timing_ppm, ppm);
    CHECK(fabs(o.st.mer_db - esn0) < 2.0 || (esn0 > 15 && o.st.mer_db > 14), "%s: MER %.1f dB at Es/N0 %.1f", name, o.st.mer_db, esn0);
}

int main(int argc, char **argv)
{
    t_rs(); t_ilv(); t_prbs(); t_viterbi();
    if (argc > 1 && !strcmp(argv[1], "unit")) goto end;
    /* required cases: threshold of EN 300 421 (Es/N0 4.1 dB at 1/2, 8.5 dB at 7/8) + 2 dB */
    e2e("125k @192k s16 r1/2", 192000, 125000, DVBS_R12, DVBS_R12, 16, 6.2, 0.07, 20, 0, 2400, 1);
    e2e("125k @192k s16 r7/8", 192000, 125000, DVBS_R78, DVBS_R78, 16, 10.5, -0.07, -20, 0, 2400, 2);
    e2e("250k @384k s8 r1/2", 384000, 250000, DVBS_R12, DVBS_R12, 8, 6.2, 0.07, 20, 0, 2400, 3);
    e2e("250k @384k s8 r7/8", 384000, 250000, DVBS_R78, DVBS_R78, 8, 10.5, -0.10, 20, 0, 2400, 4);
    /* the other code rates, the automatic search, an inverted spectrum, the low symbol rates */
    e2e("250k @384k s8 r2/3", 384000, 250000, DVBS_R23, DVBS_R23, 8, 7.9, 0.03, 5, 0, 1500, 5);
    e2e("250k @384k s8 r3/4", 384000, 250000, DVBS_R34, DVBS_R34, 8, 8.9, -0.05, -5, 0, 1500, 6);
    e2e("250k @384k s8 r5/6", 384000, 250000, DVBS_R56, DVBS_R56, 8, 9.9, 0.09, 30, 0, 1500, 7);
    e2e("250k @384k s8 auto (3/4)", 384000, 250000, DVBS_R34, DVBS_RAUTO, 8, 8.9, 0.02, 0, 0, 2400, 8);
    e2e("125k @192k s16 auto (1/2) inv", 192000, 125000, DVBS_R12, DVBS_RAUTO, 16, 6.2, 0.05, 10, 1, 2400, 9);
    e2e("66k @192k s16 r1/2", 192000, 66000, DVBS_R12, DVBS_R12, 16, 6.2, 0.06, 10, 0, 1200, 10);
    e2e("33k @192k s16 r7/8", 192000, 33000, DVBS_R78, DVBS_R78, 16, 10.5, -0.06, -10, 0, 1200, 11);
    e2e("250k @384k s8 r1/2 clean", 384000, 250000, DVBS_R12, DVBS_R12, 8, 30, 0.0, 0, 0, 600, 12);
    {
        static dvbs_rx_t rx;
        CHECK(dvbs_rx_init(&rx, 192000, 250000, DVBS_R12, chk_cb, 0) == -1, "sps < 1.25 refused");
        CHECK(dvbs_rx_init(&rx, 384000, 33000, DVBS_R12, chk_cb, 0) == -1, "sps > 8 refused");
    }
end:
    printf("%s test_dvbs: %d checks passed, %d failed\n", th_fail ? "FAIL" : "PASS", th_pass, th_fail);
    return th_fail != 0;
}
