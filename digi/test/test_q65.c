/* test_q65.c - Q65 decoder: unit tests of the building blocks of q65dec.c (FFT, CRC-12, QRA encoder, belief
 * propagation, unpacking), the batch decoder, and end-to-end tests encoder -> AWGN -> front end -> period engine
 * (digi_q65.c) for every supported period / sub-mode.  Usage: test_q65 [name ...]   (default: all).
 * Moderate SNR; sweep_q65 measures the limits.  Off-air check: the owner's anchor recording, mounted read-only at
 * /q65data (EXTRA_MOUNTS="-v <local Q65 sample data>:/q65data:ro"), skipped when absent.  Host only. */
#include "th.h"
#include "q65dec.h"
#include "q65enc.h"
#include "q65msg.h"
#include "ft8/message.h"

static uint8_t *arena;
static th_results_t res;
static digi_pdec_t dec;
static void *get_arena(uint32_t bytes) { free(arena); arena = aligned_alloc(64, (bytes + 63u) & ~63u); return arena; }
static digi_pcfg_t cfg(float lo, float hi, int period, int sub)
{
    digi_pcfg_t c;
    memset(&c, 0, sizeof c);
    c.f_lo = lo; c.f_hi = hi; c.submode = sub; c.on_result = th_collect; c.user = &res; c.period_s = period;
    return c;
}
static const char *mname(int period, int sub) { static char b[16]; snprintf(b, sizeof b, "Q65-%d%c", period, 'A' + sub); return b; }
static const int PER[3] = { 15, 30, 60 };
static int nsub(int period) { return period == 15 ? 3 : period == 30 ? 4 : 5; }
static double nominal(int period) { return period == 60 ? 1.0 : 0.5; }
/* comfortable SNR for the functional tests: about 7 dB above the nominal threshold of the period */
static double easy_snr(int period) { return period == 60 ? -19.0 : period == 30 ? -16.0 : -13.0; }

static void show(const char *tag)
{
    for (int i = 0; i < res.n; i++)
        printf("  %-10s '%s' snr %+.1f f %.2f dt %+.3f q %d\n", tag, res.r[i].text, res.r[i].snr_db, res.r[i].freq_hz, res.r[i].dt_s, res.r[i].quality);
}

/* one period of noise (sigma 2000) with an optional transmission */
static void make_scene(th_scene_t *s, int period, int sub, const char *msg, double f0, double dt, double snr, double fs, uint64_t seed)
{
    th_rng_t r;
    th_seed(&r, seed);
    th_scene_init(s, fs, period, 0, 2000.0);
    if (msg) {
        digi_txmsg_t m;
        int rc = digi_tx_q65(&m, msg, period, sub);
        CHECK(rc == 0, "encode '%s' rc %d", msg, rc);
        th_scene_add(s, &m, f0, nominal(period) + dt, snr);
    }
    th_scene_noise(s, &r);
}

static int run_engine(const th_scene_t *s, digi_in_t in, digi_pcfg_t c, uint32_t budget, int steps)
{
    uint32_t bytes = DIGI_Q65_ARENA_REC_P(c.period_s ? c.period_s : 60);
    res.n = 0;
    int rc = digi_q65_init(&dec, &c, get_arena(bytes), bytes);
    CHECK(rc == 0, "q65 init rc %d", rc);
    if (rc) return rc;
    th_run(s, in, 0, &dec, budget, steps);
    return 0;
}

/* ---------------------------------------------------------------------------------------------------- units */
static void t_fft(void)
{
    static const uint32_t N[] = { 1200, 2400, 4800, 16, 60, 250, 1920 };
    th_rng_t r; th_seed(&r, 5);
    for (unsigned q = 0; q < sizeof N / sizeof N[0]; q++) {
        uint32_t n = N[q], need = q65_rfft_floats(n);
        CHECK(need > 0, "fft %u supported", n);
        float *mem = malloc(sizeof(float) * need), *pw = malloc(sizeof(float) * (n / 2));
        int16_t *x = malloc(sizeof(int16_t) * n);
        q65_rfft_t f;
        CHECK(q65_rfft_init(&f, n, mem) == 0, "fft %u init", n);
        for (uint32_t i = 0; i < n; i++) x[i] = (int16_t)(6000.0 * th_gauss(&r) + 9000.0 * sin(2.0 * M_PI * 37.3 * i / n));
        q65_rfft(&f, x);
        q65_rfft_powers(&f, 0, pw, n / 2);
        double worst = 0, tot = 0;
        for (uint32_t k = 0; k < n / 2; k += (n > 600 ? 7 : 1)) {
            double re = 0, im = 0;
            for (uint32_t i = 0; i < n; i++) { double a = 2.0 * M_PI * (double)k * i / n; re += x[i] / 32768.0 * cos(a); im -= x[i] / 32768.0 * sin(a); }
            double p = re * re + im * im, e = fabs(p - pw[k]);
            tot += p;
            if (e / (p + 1e-3) > worst) worst = e / (p + 1e-3);
        }
        CHECK(worst < 2e-3, "fft %u: worst relative error of |X|^2 %.2e", n, worst);
        CHECK(tot > 0, "fft %u: energy", n);
        /* a window of the bins equals the same bins of the full spectrum */
        float part[4];                                   /* n = 16: bins 4 .. 7, the last ones */
        q65_rfft_powers(&f, n / 4, part, 4);
        CHECK(!memcmp(part, pw + n / 4, sizeof part), "fft %u: partial read", n);
        free(mem); free(pw); free(x);
    }
    CHECK(q65_rfft_floats(4802) == 0 && q65_rfft_floats(4801) == 0 && q65_rfft_floats(14) == 0 && q65_rfft_floats(0) == 0, "unsupported sizes refused");
    CHECK(q65_nsps(15) == 1200 && q65_nsps(30) == 2400 && q65_nsps(60) == 4800 && q65_nsps(120) == 0 && q65_nsps(300) == 0 && q65_nsps(45) == 0, "nsps");
}

static void t_modes(void)
{
    int n = 0;
    for (int p = 0; p < 3; p++)
        for (int s = 0; s < 5; s++) {
            int ok = q65_supported(PER[p], s);
            CHECK(ok == (s < nsub(PER[p])), "%s supported = %d", mname(PER[p], s), ok);
            n += ok;
            if (ok) {
                float lo = q65_f_min(PER[p], s), hi = q65_f_max(PER[p], s);
                double baud = 8000.0 / q65_nsps(PER[p]), top = hi + 65.0 * baud * (1 << s) + 64.0 * baud;
                CHECK(lo > 0 && hi > lo && top <= 4000.0 + 1e-3, "%s range %.1f .. %.1f Hz, top bin at %.1f", mname(PER[p], s), lo, hi, top);
                CHECK(lo <= 1000.0 && hi >= 1100.0, "%s: default range 900..1100 usable (%.1f .. %.1f)", mname(PER[p], s), lo, hi);
            }
        }
    CHECK(n == 12, "%d supported modes", n);
    CHECK(!q65_supported(120, 0) && !q65_supported(300, 0) && !q65_supported(60, 5) && !q65_supported(60, -1) && !q65_supported(0, 0), "others refused");
}

/* tones of the library's (independent) encoder -> user symbols, CRC, check symbols */
static void t_code(void)
{
    static const char *M[] = { "VK7MO K6QPV DM12", "CQ SP6ABC JO81", "SP6ABC SR6LEG -15", "DE SR6LEG JO81", "K1ABC W9XYZ RR73" };
    for (unsigned q = 0; q < sizeof M / sizeof M[0]; q++) {
        uint8_t tones[Q65_NSYM], cw[63], x[15], y[65], crc[2];
        int z = 0, k = 0;
        CHECK(q65_encode(M[q], tones) == 0, "encode '%s'", M[q]);
        for (int i = 0; i < Q65_NSYM; i++) { if (tones[i] == 0) z++; else if (k < 63) cw[k++] = (uint8_t)(tones[i] - 1); }
        CHECK(z == 22 && k == 63, "'%s': %d sync %d data symbols", M[q], z, k);
        memcpy(x, cw, 13);
        q65_crc12(x, crc);
        x[13] = crc[0]; x[14] = crc[1];
        CHECK(crc[0] < 64 && crc[1] < 64, "crc symbols in range");
        q65_qra_encode(x, y);
        int bad = 0;
        for (int i = 0; i < 63; i++) bad += y[q65_intr_row(i)] != cw[i];
        CHECK(bad == 0 && y[13] == crc[0] && y[14] == crc[1], "'%s': QRA encoder + CRC-12 agree with q65enc.c (%d symbols differ)", M[q], bad);
        char text[40];
        CHECK(q65_unpack(x, text, sizeof text) == 0 && !strcmp(text, M[q]), "'%s' unpacks as '%s'", M[q], text);
        /* a changed user symbol changes the CRC */
        uint8_t c2[2];
        x[3] ^= 1; q65_crc12(x, c2);
        CHECK(c2[0] != crc[0] || c2[1] != crc[1], "crc sensitive to one bit");
    }
    /* CRC-12 of the all-zero message is zero; known value for 1,0,0,... (polynomial 0xF01 reflected, as WSJT-X) */
    uint8_t x0[13] = { 0 }, c[2];
    q65_crc12(x0, c);
    CHECK(c[0] == 0 && c[1] == 0, "crc of zeros");
    {   /* bit-serial reference */
        th_rng_t r; th_seed(&r, 9); int bad = 0;
        for (int t = 0; t < 200; t++) {
            uint8_t x[13]; uint32_t sr = 0;
            for (int i = 0; i < 13; i++) x[i] = (uint8_t)(th_uniform(&r) * 64);
            for (int i = 0; i < 13; i++) { uint32_t v = x[i]; for (int b = 0; b < 6; b++) { sr = ((v ^ sr) & 1u) ? (sr >> 1) ^ 0xF01u : sr >> 1; v >>= 1; } }
            q65_crc12(x, c);
            bad += c[0] != (sr & 63u) || c[1] != (sr >> 6);
        }
        CHECK(bad == 0, "crc-12 against the bit-serial reference (%d differ)", bad);
    }
    char text[40];
    uint8_t ones[13]; memset(ones, 63, sizeof ones);
    int rc = q65_unpack(ones, text, sizeof text);
    CHECK(rc == 0 || rc == -1, "unpack of all-ones terminates (rc %d)", rc);
    CHECK(q65_unpack(ones, text, 0) == -1, "unpack with no room");
}

/* payload (77 bits, ftx_message_t layout) -> the 13 user symbols */
static void user_of_payload(const uint8_t *pay, uint8_t x[13])
{
    memset(x, 0, 13);
    for (int i = 0; i < 77; i++) if ((pay[i >> 3] >> (7 - (i & 7))) & 1u) x[i / 6] |= (uint8_t)(1u << (5 - i % 6));
}
/* the 13 user symbols of a text (ft8_lib's packer, which knows every 77-bit type), 0 if it cannot be packed */
static int user_of(const char *msg, uint8_t x[13])
{
    ftx_message_t fm;
    memset(&fm, 0, sizeof fm);
    if (ftx_message_encode(&fm, 0, msg) != FTX_MESSAGE_RC_OK) return 0;
    user_of_payload(fm.payload, x);
    return 1;
}
/* a standard message (i3 = 1) from raw fields: lets a test build calls that the packer refuses */
static void put_bits(uint8_t *p, int pos, int n, uint32_t v) { for (int i = 0; i < n; i++) if ((v >> (n - 1 - i)) & 1u) p[(pos + i) >> 3] |= (uint8_t)(0x80u >> ((pos + i) & 7)); }
static uint32_t n28_std(const char *c6)                  /* 6 characters, standard layout (digit in column 3) */
{
    static const char *A1 = " 0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ", *A2 = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ", *A4 = " ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    uint32_t n = (uint32_t)(strchr(A1, c6[0]) - A1);
    n = n * 36u + (uint32_t)(strchr(A2, c6[1]) - A2);
    n = n * 10u + (uint32_t)(c6[2] - '0');
    for (int i = 3; i < 6; i++) n = n * 27u + (uint32_t)(strchr(A4, c6[i]) - A4);
    return 2063592u + 4194304u + n;
}

/* Every 77-bit message type.  Payloads and texts from WSJT-X itself: lib/77bit/packjt77.f90 pack77 / unpack77, built
 * offline in gcc:13 (gfortran) as out/digi/q65ref/ref77 (ref77.f90, msgs.txt).  hex = the 77 bits left-aligned in 20
 * hex digits; full = unpack77 with the hash table filled by packing the message; fresh = unpack77 with empty tables. */
typedef struct { const char *type, *hex, *full, *fresh; } vec77_t;
static const vec77_t V77[] = {
    { "1",   "0000002675F629114448", "CQ SP6ABC JO81", "CQ SP6ABC JO81" },
    { "1",   "09BDE3506149DC1FAA08", "K1ABC W9XYZ -11", "K1ABC W9XYZ -11" },
    { "1",   "0C293B804DEF1ABFAB08", "W9XYZ K1ABC R-07", "W9XYZ K1ABC R-07" },
    { "1",   "09BDE3506149DC1F9D48", "K1ABC W9XYZ RR73", "K1ABC W9XYZ RR73" },
    { "1",   "09BDE3506149DC3FAE08", "K1ABC W9XYZ R+05", "K1ABC W9XYZ R+05" },
    { "1",   "E7086DCCAE3290EA1988", "WA9XYZ/R KA1ABC/R R FN42", "WA9XYZ/R KA1ABC/R R FN42" },
    { "1",   "000046F675F629114448", "CQ DX SP6ABC JO81", "CQ DX SP6ABC JO81" },
    { "1",   "00615F904DEF1A8A1988", "CQ TEST K1ABC FN42", "CQ TEST K1ABC FN42" },
    { "1",   "000009404DEF1A8A1988", "CQ 145 K1ABC FN42", "CQ 145 K1ABC FN42" },
    { "1",   "000000104DEF1A8A1988", "QRZ K1ABC FN42", "QRZ K1ABC FN42" },
    { "1",   "0000000675F629114448", "DE SP6ABC JO81", "DE SP6ABC JO81" },
    { "1",   "02B42AC06149DC1FAA08", "<YW18FIFA> W9XYZ -11", "<...> W9XYZ -11" },
    { "1",   "0C293B8015A1561FA488", "W9XYZ <YW18FIFA> RRR", "W9XYZ <...> RRR" },
    { "1",   "0352B0A06149DC1FA448", "<PJ4/K1ABC> W9XYZ", "<...> W9XYZ" },
    { "2",   "B79DF02BE86CA9713590", "PA3XYZ/P GM4ABC/P R JO22", "PA3XYZ/P GM4ABC/P R JO22" },
    { "4",   "56B001A3A311CAA00460", "CQ PJ4/K1ABC", "CQ PJ4/K1ABC" },
    { "4",   "978045B4CFD7E5735860", "CQ SP6ABC/QRP", "CQ SP6ABC/QRP" },
    { "4",   "F31001A3A311CAA00520", "<W9XYZ> PJ4/K1ABC RR73", "<...> PJ4/K1ABC RR73" },
    { "4",   "F31001A3A311CAA007A0", "PJ4/K1ABC <W9XYZ> 73", "PJ4/K1ABC <...> 73" },
    { "0.1", "09BDE350C293B8325240", "K1ABC RR73; W9XYZ <KH1/KH7Z> -12", "K1ABC RR73; W9XYZ <...> -12" },
    { "0.3", "E7086DC95C6521F816C0", "WA9XYZ KA1ABC R 16A EMA", "WA9XYZ KA1ABC R 16A EMA" },
    { "0.4", "E7086DC95C6521781700", "WA9XYZ KA1ABC 32A EMA", "WA9XYZ KA1ABC 32A EMA" },
    { "0.3", "0C293B809BDE353198C0", "W9XYZ K1ABC 7B WI", "W9XYZ K1ABC 7B WI" },
    { "3",   "86149DC04DEF1AEFD558", "TU; W9XYZ K1ABC R 579 MA", "TU; W9XYZ K1ABC R 579 MA" },
    { "3",   "06149DC04DEF1A980358", "W9XYZ K1ABC 559 0013", "W9XYZ K1ABC 559 0013" },
    { "5",   "C8B87B17F403A6B87268", "<G4ABC/P> <PA9XYZ> R 570007 JO22DB", "<...> <...> R 570007 JO22DB" },
    { "0.5", "2468ACF13579BDE02540", "123456789ABCDEF012", "123456789ABCDEF012" },
    { "0.0", "63EDCEE2A4AE07F50000", "TNX BOB 73 GL", "TNX BOB 73 GL" },
    { "0.0", "02139A4F9AD402F38E00", "PSE QSY 1296", "PSE QSY 1296" },
    { "0.6", "09BDE3550CCB00000180", "K1ABC FN42 37", "K1ABC FN42 37" },
    { "0.6", "09BDE3581405C0000180", "PJ4/K1ABC 37", "PJ4/K1ABC 37" },
    { "0.6", "09BDE35B6475C0000180", "K1ABC/7 37", "K1ABC/7 37" },
};
#define NV77 ((int)(sizeof V77 / sizeof V77[0]))
/* the calls whose hashes the vectors use (what the receiver has heard before) */
static const char *V77_CALLS[] = { "YW18FIFA", "PJ4/K1ABC", "W9XYZ", "KH1/KH7Z", "G4ABC/P", "PA9XYZ" };

static void user_of_hex(const char *hex, uint8_t x[13])
{
    uint8_t pay[10] = { 0 };
    for (int i = 0; i < 20; i++) {
        int v = hex[i] <= '9' ? hex[i] - '0' : hex[i] - 'A' + 10;
        if (i / 2 < 10) pay[i / 2] |= (uint8_t)(i & 1 ? v : v << 4);
    }
    pay[9] &= 0xF8u;                                     /* 77 bits */
    user_of_payload(pay, x);
}

/* unpacking of every type against WSJT-X; failures where unpack77 fails; the 31RCN word of the sweep */
static void t_types(void)
{
    static q65_calls_t tab;
    uint8_t x[13]; char text[48];
    q65_calls_init(&tab);
    for (unsigned i = 0; i < sizeof V77_CALLS / sizeof *V77_CALLS; i++) q65_calls_add(&tab, V77_CALLS[i]);
    for (int i = 0; i < NV77; i++) {
        user_of_hex(V77[i].hex, x);
        int rc = q65_unpack77(x, 0, text, sizeof text);
        CHECK(rc == 0 && !strcmp(text, V77[i].fresh), "type %s, no table: '%s' (rc %d), WSJT-X '%s'", V77[i].type, text, rc, V77[i].fresh);
        rc = q65_unpack77(x, &tab, text, sizeof text);
        CHECK(rc == 0 && !strcmp(text, V77[i].full), "type %s, calls known: '%s' (rc %d), WSJT-X '%s'", V77[i].type, text, rc, V77[i].full);
        rc = q65_unpack(x, text, sizeof text);
        CHECK(rc == 0 && !strcmp(text, V77[i].fresh), "q65_unpack: '%s'", text);
    }
    /* what unpack77 refuses */
    struct { const char *what; int pos[4], n[4]; uint32_t v[4]; } B[] = {
        { "0.2 (undefined)",  { 71, 0, 0, 0 }, { 6, 0, 0, 0 }, { 2u << 3, 0, 0, 0 } },
        { "0.7 (undefined)",  { 71, 0, 0, 0 }, { 6, 0, 0, 0 }, { 7u << 3, 0, 0, 0 } },
        { "i3 6",             { 0, 74, 0, 0 }, { 28, 3, 0, 0 }, { 5000000u, 6u, 0, 0 } },
        { "i3 7",             { 0, 74, 0, 0 }, { 28, 3, 0, 0 }, { 5000000u, 7u, 0, 0 } },
        { "0.0 blank",        { 0, 0, 0, 0 }, { 1, 0, 0, 0 }, { 0, 0, 0, 0 } },
        { "0.3 section 0",    { 0, 28, 71, 0 }, { 28, 28, 6, 0 }, { n28_std(" K1ABC"), n28_std(" W9XYZ"), 3u << 3, 0 } },
        { "1 'CQ ... R grid'",{ 0, 29, 58, 59 }, { 28, 28, 1, 18 }, { 2u, n28_std(" K1ABC"), 1u, (1000u << 3) | 1u } },
        { "1 'CQ ... RR73'",  { 0, 29, 59, 74 }, { 28, 28, 15, 3 }, { 2u, n28_std(" K1ABC"), 32403u, 1u } },
        { "1 grid 32400",     { 0, 29, 59, 74 }, { 28, 28, 15, 3 }, { n28_std(" K1ABC"), n28_std(" W9XYZ"), 32400u, 1u } },
        { "5 grid6 out of range", { 38, 74, 0, 0 }, { 36, 3, 0, 0 }, { 0xFFFFFFFFu, 5u, 0, 0 } },
    };
    for (unsigned b = 0; b < sizeof B / sizeof *B; b++) {
        uint8_t pay[10] = { 0 };
        for (int k = 0; k < 4; k++) if (B[b].n[k]) {
            if (B[b].n[k] > 32) { put_bits(pay, B[b].pos[k], B[b].n[k] - 32, 0xFu); put_bits(pay, B[b].pos[k] + B[b].n[k] - 32, 32, B[b].v[k]); }
            else put_bits(pay, B[b].pos[k], B[b].n[k], B[b].v[k]);
        }
        user_of_payload(pay, x);
        int rc = q65_unpack77(x, 0, text, sizeof text);
        CHECK(rc == -1, "%s refused (rc %d '%s')", B[b].what, rc, rc ? "" : text);
    }
    {   /* the wrong text of the sweep (Q65-60E, -27 dB): calls " 31RCN" and "9R7AZD" - WSJT-X's callok refuses a prefix
         * without a letter, so unpack77 fails on it ("31RCN 9R7AZD JO81" is never printed by WSJT-X either) */
        uint8_t pay[10] = { 0 };
        put_bits(pay, 0, 28, n28_std(" 31RCN")); put_bits(pay, 29, 28, n28_std("9R7AZD"));
        put_bits(pay, 59, 15, (uint32_t)((('J' - 'A') * 18 + ('O' - 'A')) * 100 + 81)); put_bits(pay, 74, 3, 1u);
        user_of_payload(pay, x);
        CHECK(q65_unpack77(x, 0, text, sizeof text) == -1, "the sweep's wrong word '31RCN 9R7AZD JO81' is not a valid message");
    }
    CHECK(q65_unpack77(0, 0, text, sizeof text) == -1 && q65_unpack77(x, 0, 0, 40) == -1, "null arguments");
    user_of_hex(V77[19].hex, x);
    CHECK(q65_unpack77(x, &tab, text, 8) == 0 && strlen(text) == 7, "short buffer: truncated '%s'", text);
    {   /* random payloads: share that unpack77 accepts (information) */
        th_rng_t r; th_seed(&r, 77);
        uint32_t n = 200000, unp = 0;
        for (uint32_t t = 0; t < n; t++) {
            for (int i = 0; i < 13; i++) x[i] = (uint8_t)(th_uniform(&r) * 64.0);
            x[12] &= 0x3Eu;
            unp += q65_unpack77(x, &tab, text, sizeof text) == 0;
        }
        printf("  random payloads: %u of %u (%.1f %%) are valid messages\n", unp, n, 100.0 * unp / n);
        CHECK(unp > 0 && unp < n, "random payloads: %u valid", unp);
    }
}

/* the hash table: ihashcall values, replacement, capacity, learning from decoded messages */
static void t_calls(void)
{
    static q65_calls_t t;
    uint8_t x[13]; char text[48];
    /* hashes of the WSJT-X vectors: "<YW18FIFA> W9XYZ -11" carries n22 in its first call field, type 4 n12 */
    user_of_hex(V77[11].hex, x);
    {
        uint32_t n28 = 0;
        for (int i = 0; i < 28; i++) n28 = (n28 << 1) | ((x[i / 6] >> (5 - i % 6)) & 1u);
        CHECK(q65_hash_call("YW18FIFA", 22) == (int32_t)(n28 - 2063592u), "hash22 of YW18FIFA %d, payload %u", q65_hash_call("YW18FIFA", 22), n28 - 2063592u);
    }
    CHECK(q65_hash_call("W9XYZ", 12) == q65_hash_call("W9XYZ", 22) >> 10 && q65_hash_call("W9XYZ", 10) == q65_hash_call("W9XYZ", 22) >> 12, "10 / 12-bit hashes are the top bits");
    CHECK(q65_hash_call("w9xyz", 22) == -1 && q65_hash_call("ABCDEFGHIJKL", 22) == -1 && q65_hash_call(0, 22) == -1, "unhashable calls");
    q65_calls_init(&t);
    q65_calls_add(&t, "AB"); q65_calls_add(&t, "<...>"); q65_calls_add(&t, 0); q65_calls_add(0, "K1ABC");
    CHECK(t.n == 0, "short / placeholder calls not saved (%u)", t.n);
    q65_calls_add(&t, "<YW18FIFA>");
    CHECK(t.n == 1 && !strcmp(t.call[0], "YW18FIFA"), "brackets stripped: '%s'", t.call[0]);
    q65_calls_add(&t, "YW18FIFA");
    CHECK(t.n == 1, "same call once (%u)", t.n);
    for (int i = 0; i < Q65_CALLS_N + 5; i++) { char c[12]; snprintf(c, sizeof c, "K%dX%c%c", i % 10, 'A' + i / 26 % 26, 'A' + i % 26); q65_calls_add(&t, c); }
    CHECK(t.n == Q65_CALLS_N, "capacity %u", t.n);
    user_of_hex(V77[11].hex, x);
    CHECK(q65_unpack77(x, &t, text, sizeof text) == 0 && !strcmp(text, "<...> W9XYZ -11"), "the oldest call dropped out: '%s'", text);
    /* learning: "CQ PJ4/K1ABC" (type 4) teaches PJ4/K1ABC, "K1ABC W9XYZ -11" teaches W9XYZ */
    q65_calls_init(&t);
    user_of_hex(V77[15].hex, x); q65_calls_learn(&t, x);
    user_of_hex(V77[1].hex, x); q65_calls_learn(&t, x);
    user_of_hex(V77[13].hex, x);
    CHECK(q65_unpack77(x, &t, text, sizeof text) == 0 && !strcmp(text, "<PJ4/K1ABC> W9XYZ"), "learnt from 'CQ PJ4/K1ABC': '%s'", text);
    user_of_hex(V77[17].hex, x);
    CHECK(q65_unpack77(x, &t, text, sizeof text) == 0 && !strcmp(text, "<W9XYZ> PJ4/K1ABC RR73"), "learnt from 'K1ABC W9XYZ -11': '%s'", text);
    user_of_hex(V77[11].hex, x); q65_calls_learn(&t, x);           /* a hashed call teaches nothing */
    user_of_hex(V77[0].hex, x); q65_calls_learn(&t, x);            /* CQ token: only SP6ABC */
    CHECK(t.n == 4, "learnt K1ABC W9XYZ PJ4/K1ABC SP6ABC: %u entries", t.n);
    q65_calls_learn(&t, 0); q65_calls_learn(0, x);
    /* a repeat moves to the front; a blank inside is refused; a type 4 field that is no call is not learnt */
    q65_calls_add(&t, "W9XYZ");
    CHECK(!strcmp(t.call[0], "W9XYZ") && t.n == 4, "repeat moved to the front ('%s', %u)", t.call[0], t.n);
    q65_calls_add(&t, "ABC DEF");
    CHECK(t.n == 4, "call with a blank inside refused (%u)", t.n);
    {
        uint8_t pay[10] = { 0 };
        put_bits(pay, 12, 26, 0x1234567u); put_bits(pay, 38, 32, 0x89ABCDEFu); put_bits(pay, 73, 1, 1u); put_bits(pay, 74, 3, 4u);
        user_of_payload(pay, x);
        int rc = q65_unpack77(x, &t, text, sizeof text);
        q65_calls_learn(&t, x);
        printf("  type 4 from arbitrary bits: '%s' (rc %d), table %u\n", text, rc, t.n);
        int callish = 0, l = 0, d = 0, b = 0;
        for (const char *p = text + 3; *p; p++) { l += *p >= 'A' && *p <= 'Z'; d += *p >= '0' && *p <= '9'; b += *p == ' '; }
        callish = l && d && !b;
        CHECK(t.n == (uint32_t)(4 + callish), "learnt only if call-like (%u)", t.n);
    }
}

/* work budget (q65_params_t.max_polls) and the engine's deadline for 60 s periods */
static q65_params_t prm(int period, int sub);
static int npolls;
static int count_poll(void) { npolls++; return 0; }
static void t_budget(void)
{
    th_scene_t s; th_rng_t r; digi_txmsg_t m;
    /* direct: an empty 60D period with a small budget stops early and returns 0, not an abort */
    th_seed(&r, 950);
    th_scene_init(&s, 8000.0, 55.2, 0, 2000.0);
    th_scene_noise(&s, &r);
    int16_t *x = th_scene_s16(&s, 0);
    q65_params_t p = prm(60, 3);
    void *w = aligned_alloc(8, Q65_WORK_BYTES);
    q65_result_t out[Q65_MAXOUT];
    npolls = 0;
    int rc = q65_decode(x, s.n, &p, out, Q65_MAXOUT, w, Q65_WORK_BYTES, count_poll);
    int full = npolls;
    p.max_polls = 600; npolls = 0;
    int rc2 = q65_decode(x, s.n, &p, out, Q65_MAXOUT, w, Q65_WORK_BYTES, count_poll);
    printf("  empty Q65-60D: %d polls without a budget, %d with max_polls 600\n", full, npolls);
    CHECK(rc == 0 && rc2 == 0, "empty period: rc %d / %d with the budget", rc, rc2);
    CHECK(npolls <= 600 && full > 2400, "budget respected: %d polls (unlimited %d)", npolls, full);
    free(x); th_scene_free(&s);
    /* a decode found just before the budget runs out is kept (its SNR pass is free) */
    make_scene(&s, 60, 3, "CQ SP6ABC JO81", 1003.0, 0.2, -19.0, 8000.0, 951);
    x = th_scene_s16(&s, 0);
    p.max_polls = 0; npolls = 0;
    rc = q65_decode(x, s.n, &p, out, Q65_MAXOUT, w, Q65_WORK_BYTES, count_poll);
    int need = npolls;
    CHECK(rc == 1 && !strcmp(out[0].msg, "CQ SP6ABC JO81"), "reference decode (%d)", rc);
    int kept = 1;
    for (int b = need - 120; b <= need + 5; b += 5) {
        p.max_polls = (uint32_t)(b > 0 ? b : 1);
        rc = q65_decode(x, s.n, &p, out, Q65_MAXOUT, w, Q65_WORK_BYTES, 0);
        if (rc < 0 || (rc == 1 && strcmp(out[0].msg, "CQ SP6ABC JO81"))) kept = 0;
    }
    CHECK(kept, "budgets near the decode point give the decode or nothing, never an error or another text");
    free(x); th_scene_free(&s); free(w);
    /* engine, 60 s, one slot, a slow main loop (8 polls x 2 steps per 50 ms = 320 polls/s, about half the CPU):
     * an empty period, then one with a signal.  Before the budget and the deadline the second period was skipped. */
    th_seed(&r, 952);
    th_scene_init(&s, 12000.0, 121.0, 0, 2000.0);
    CHECK(digi_tx_q65(&m, "CQ SP6ABC JO81", 60, 3) == 0, "encode");
    th_scene_add(&s, &m, 1003.0, 60.0 + 1.0 + 0.2, -19.0);
    th_scene_noise(&s, &r);
    if (run_engine(&s, DIGI_IN_REAL_12K, cfg(0, 0, 60, 3), 8, 2) == 0) {
        show("deadline");
        CHECK(dec.nslots == 1, "one slot (%d)", dec.nslots);
        CHECK(dec.stats.periods == 2 && dec.stats.skipped == 0, "both periods captured: periods %u skipped %u aborted %u", dec.stats.periods, dec.stats.skipped, dec.stats.aborted);
        CHECK(res.n == 1 && !strcmp(res.r[0].text, "CQ SP6ABC JO81") && res.r[0].t_ms == 60000u, "the second period decoded (%d)", res.n);
    }
    th_scene_free(&s);
}

/* The source's deterministic test vectors (bp.rs: test_vector): a random valid frame through a noisy 64-FSK channel
 * model -> 63 rows of intrinsics; level scales the noise (about 1.0 = near the threshold). */
static void bp_vector(uint32_t seed, float level, float *intr65, uint8_t x[15])
{
    uint32_t s = seed * 2654435761u + 12345u;
#define RND() (s ^= s << 13, s ^= s >> 17, s ^= s << 5, s)
    uint8_t y[65], crc[2];
    for (int i = 0; i < 13; i++) x[i] = (uint8_t)(RND() % 64u);
    q65_crc12(x, crc); x[13] = crc[0]; x[14] = crc[1];
    q65_qra_encode(x, y);
    for (int k = 0; k < 63; k++) {
        int sym = y[q65_intr_row(k)];
        float *r = intr65 + 64 * q65_intr_row(k), sum = 0;
        for (int j = 0; j < 64; j++) {
            float u = (float)(RND() >> 8) / 16777216.0f, ll = 6.0f * u * u;
            if (j == sym) ll += 3.2f / level;
            r[j] = expf(ll); sum += r[j];
        }
        for (int j = 0; j < 64; j++) r[j] /= sum;
    }
#undef RND
}

static int polls_left, polls_seen;
static int abort_after(void) { polls_seen++; return --polls_left < 0; }
static int count_polls(void) { polls_seen++; return 0; }

static void t_bp(void)
{
    float *intr = malloc(sizeof(float) * Q65_INTR_FLOATS), *mem = malloc(sizeof(float) * Q65_BP_FLOATS);
    uint8_t x[15], msg[13], cw[63], y[65];
    /* clean round trip: certain symbols */
    th_rng_t r; th_seed(&r, 77);
    for (int t = 0; t < 20; t++) {
        uint8_t crc[2];
        for (int i = 0; i < 13; i++) x[i] = (uint8_t)(th_uniform(&r) * 64);
        q65_crc12(x, crc); x[13] = crc[0]; x[14] = crc[1];
        q65_qra_encode(x, y);
        for (int k = 0; k < 63; k++) { float *row = intr + 64 * q65_intr_row(k); for (int j = 0; j < 64; j++) row[j] = j == y[q65_intr_row(k)] ? 0.9f : 0.1f / 63.0f; }
        int it = q65_bp_decode(intr, mem, Q65_BP_ITERS, msg, cw, 0);
        int bad = 0;
        for (int k = 0; k < 63; k++) bad += cw[k] != y[q65_intr_row(k)];
        CHECK(it >= 0 && it < 5 && !memcmp(msg, x, 13) && bad == 0, "clean round trip %d: rc %d, %d channel symbols differ", t, it, bad);
    }
    /* erasures: 20 of the 63 channel symbols carry no information */
    for (int t = 0; t < 10; t++) {
        uint8_t crc[2];
        for (int i = 0; i < 13; i++) x[i] = (uint8_t)(th_uniform(&r) * 64);
        q65_crc12(x, crc); x[13] = crc[0]; x[14] = crc[1];
        q65_qra_encode(x, y);
        for (int k = 0; k < 63; k++) {
            float *row = intr + 64 * q65_intr_row(k);
            int erased = ((k * 7 + t) % 63) < 20;
            for (int j = 0; j < 64; j++) row[j] = erased ? 1.0f / 64.0f : j == y[q65_intr_row(k)] ? 0.9f : 0.1f / 63.0f;
        }
        int it = q65_bp_decode(intr, mem, Q65_BP_ITERS, msg, cw, 0);
        CHECK(it >= 0 && !memcmp(msg, x, 13), "20 erasures, trial %d: rc %d", t, it);
    }
    /* the source's vector set: both outcomes occur, a decode is never a wrong message */
    int nok = 0, nfail = 0, nwrong = 0, ncrc = 0;
    for (uint32_t i = 0; i < 600; i++) {
        float level = 0.7f + 0.05f * (float)(i % 14u);
        bp_vector(i, level, intr, x);
        int it = q65_bp_decode(intr, mem, Q65_BP_ITERS, msg, cw, 0);
        if (it >= 0) { nok++; nwrong += memcmp(msg, x, 13) != 0; }
        else { nfail++; ncrc += it == Q65_ERR_CRC; CHECK(it == Q65_ERR_NOCONV || it == Q65_ERR_CRC, "vector %u rc %d", i, it); }
    }
    printf("  bp vectors: %d decoded, %d failed (%d by CRC), %d wrong\n", nok, nfail, ncrc, nwrong);
    CHECK(nok > 100 && nfail > 100, "vector set exercises both outcomes (ok %d, fail %d)", nok, nfail);
    CHECK(nwrong == 0, "%d decodes with a wrong message", nwrong);
    /* uniform input (no information) does not decode */
    for (uint32_t i = 0; i < Q65_INTR_FLOATS; i++) intr[i] = 1.0f / 64.0f;
    CHECK(q65_bp_decode(intr, mem, Q65_BP_ITERS, msg, cw, 0) < 0, "uniform intrinsics do not decode");
    /* zeros / garbage rows terminate */
    memset(intr, 0, sizeof(float) * Q65_INTR_FLOATS);
    CHECK(q65_bp_decode(intr, mem, Q65_BP_ITERS, msg, cw, 0) < 0, "all-zero intrinsics do not decode");
    /* poll: once per iteration at least; abort stops */
    bp_vector(3, 3.0f, intr, x);
    polls_seen = 0;
    int it = q65_bp_decode(intr, mem, Q65_BP_ITERS, msg, cw, count_polls);
    CHECK(it < 0 && polls_seen >= Q65_BP_ITERS, "undecodable vector: rc %d, %d polls", it, polls_seen);
    bp_vector(3, 3.0f, intr, x);
    polls_left = 3; polls_seen = 0;
    CHECK(q65_bp_decode(intr, mem, Q65_BP_ITERS, msg, cw, abort_after) == Q65_ERR_ABORT && polls_seen == 4, "abort in the 4th poll (%d polls)", polls_seen);
    free(intr); free(mem);
}

/* ------------------------------------------------------------------------------------------------ direct API */
static q65_params_t prm(int period, int sub)
{
    q65_params_t p = { period, sub, 900.0f, 1100.0f, (float)nominal(period), (float)nominal(period), period == 15 ? 1.7f : 3.0f, 0u, 0 };
    return p;
}

static int direct(int period, int sub, const char *msg, double f0, double dt, double snr, uint64_t seed, int (*ab)(void), q65_result_t *out, int maxout)
{
    th_scene_t s;
    make_scene(&s, period, sub, msg, f0, dt, snr, 8000.0, seed);
    int16_t *x = th_scene_s16(&s, 0);
    q65_params_t p = prm(period, sub);
    uint32_t need = q65_work_need(&p, s.n);
    void *w = aligned_alloc(8, (need + 7u) & ~7u);
    int rc = q65_decode(x, s.n, &p, out, maxout, w, need, ab);
    free(w); free(x); th_scene_free(&s);
    return rc;
}

static void t_api(void)
{
    static q65_result_t out[Q65_MAXOUT];
    static uint8_t small[1024] __attribute__((aligned(8)));
    static int16_t z[480000];
    q65_params_t p = prm(60, 3);
    uint32_t need = q65_work_need(&p, 480000);
    CHECK(need > 0 && need <= Q65_WORK_BYTES, "work need %u (Q65_WORK_BYTES %u)", need, Q65_WORK_BYTES);
    for (int i = 0; i < 3; i++)
        for (int s = 0; s < nsub(PER[i]); s++) {
            q65_params_t q = prm(PER[i], s);
            q.f_lo = 600; q.f_hi = 1600;                                   /* +-500 Hz */
            if (q.f_hi > q65_f_max(PER[i], s)) q.f_hi = q65_f_max(PER[i], s);
            uint32_t nd = q65_work_need(&q, (uint32_t)PER[i] * 8000u);
            CHECK(nd > 0 && nd <= Q65_WORK_BYTES, "%s: work need %u for a 1 kHz search", mname(PER[i], s), nd);
        }
    void *w = aligned_alloc(8, Q65_WORK_BYTES);
    CHECK(q65_decode(0, 480000, &p, out, Q65_MAXOUT, w, Q65_WORK_BYTES, 0) == Q65_ERR_ARGS, "null pcm");
    CHECK(q65_decode(z, 480000, 0, out, Q65_MAXOUT, w, Q65_WORK_BYTES, 0) == Q65_ERR_ARGS, "null params");
    CHECK(q65_decode(z, 480000, &p, 0, Q65_MAXOUT, w, Q65_WORK_BYTES, 0) == Q65_ERR_ARGS, "null out");
    CHECK(q65_decode(z, 480000, &p, out, 0, w, Q65_WORK_BYTES, 0) == Q65_ERR_ARGS, "maxout 0");
    CHECK(q65_decode(z, 480000, &p, out, Q65_MAXOUT, small, sizeof small, 0) == Q65_ERR_ARGS, "work too small");
    CHECK(q65_decode(z, 480000, &p, out, Q65_MAXOUT, (uint8_t *)w + 4, Q65_WORK_BYTES - 8, 0) == Q65_ERR_ARGS, "misaligned work");
    q65_params_t q = p; q.period_s = 120;
    CHECK(q65_decode(z, 480000, &q, out, Q65_MAXOUT, w, Q65_WORK_BYTES, 0) == Q65_ERR_ARGS && q65_work_need(&q, 480000) == 0, "period 120 refused");
    q = p; q.submode = 5;
    CHECK(q65_decode(z, 480000, &q, out, Q65_MAXOUT, w, Q65_WORK_BYTES, 0) == Q65_ERR_ARGS, "submode 5 refused");
    q = p; q.f_lo = 1100; q.f_hi = 900;
    CHECK(q65_decode(z, 480000, &q, out, Q65_MAXOUT, w, Q65_WORK_BYTES, 0) == Q65_ERR_ARGS, "empty frequency range refused");
    q = p; q.f_lo = 200; q.f_hi = 3900;
    CHECK(q65_work_need(&q, 480000) == 0 || q65_work_need(&q, 480000) > Q65_WORK_BYTES, "a search area beyond the work area is reported (%u)", q65_work_need(&q, 480000));
    CHECK(q65_decode(z, 480000, &p, out, Q65_MAXOUT, w, Q65_WORK_BYTES, 0) == 0, "silence -> 0 results");
    CHECK(q65_decode(z, 0, &p, out, Q65_MAXOUT, w, Q65_WORK_BYTES, 0) == 0, "empty input -> 0");
    CHECK(q65_decode(z, 4000, &p, out, Q65_MAXOUT, w, Q65_WORK_BYTES, 0) == 0, "input shorter than a symbol -> 0");
    CHECK(q65_decode(z, 300000, &p, out, Q65_MAXOUT, w, Q65_WORK_BYTES, 0) == 0, "input shorter than a frame -> 0");
    free(w);
}

static void t_direct(void)
{
    static q65_result_t out[Q65_MAXOUT];
    int rc = direct(60, 3, "VK7MO K6QPV DM12", 1000.0, 0.3, -15.0, 21, 0, out, Q65_MAXOUT);
    CHECK(rc == 1, "direct: %d results", rc);
    if (rc >= 1) {
        printf("  direct '%s' f %.2f dt %+.3f snr %+.1f iters %d ibw %d sync %.3f\n", out[0].msg, out[0].freq_hz, out[0].dt_s, out[0].snr_db, out[0].iters, out[0].ibw, out[0].sync);
        CHECK(!strcmp(out[0].msg, "VK7MO K6QPV DM12"), "direct text '%s'", out[0].msg);
        CHECK(fabs(out[0].freq_hz - 1000.0) < 1.0, "direct freq %.3f", out[0].freq_hz);
        CHECK(fabs(out[0].dt_s - 0.3) < 0.05, "direct dt %.4f", out[0].dt_s);
        CHECK(fabs(out[0].snr_db - -15.0) < 2.0, "direct snr %.1f", out[0].snr_db);
        CHECK(out[0].plog > Q65_MIN_PLOG && out[0].plog <= 0.0f && out[0].nhard <= 63, "plog %.1f nhard %d", out[0].plog, out[0].nhard);
        CHECK(out[0].ibw >= 8 && out[0].ibw <= 14 && out[0].iters >= 0 && out[0].sync > 0 && out[0].sync <= 1, "ibw %d iters %d sync %g", out[0].ibw, out[0].iters, out[0].sync);
    }
    /* SNR estimate over a range (Q65-60A, strong to weak) */
    for (int k = 0; k < 4; k++) {
        double snr = -22.0 + 6.0 * k;
        rc = direct(60, 0, "CQ SP6ABC JO81", 1001.0, 0.0, snr, 30 + (uint64_t)k, 0, out, Q65_MAXOUT);
        CHECK(rc == 1 && !strcmp(out[0].msg, "CQ SP6ABC JO81"), "60A at %+.0f dB: rc %d", snr, rc);
        CHECK(rc < 1 || out[0].plog > Q65_MIN_PLOG, "60A at %+.0f dB: plog %.1f above the acceptance limit", snr, out[0].plog);
        if (rc == 1) { printf("  60A snr %+.0f -> %+.1f\n", snr, out[0].snr_db); CHECK(fabs(out[0].snr_db - snr) < 2.5, "60A snr %.1f want %.1f", out[0].snr_db, snr); }
    }
    /* near the threshold: whatever is delivered passed the acceptance test and is the sent text */
    int got = 0;
    for (int k = 0; k < 6; k++) {
        rc = direct(30, 0, "K1ABC W9XYZ RR73", 1000.0 + 0.4 * k, 0.1, -24.0, 60 + (uint64_t)k, 0, out, Q65_MAXOUT);
        for (int i = 0; i < rc; i++) {
            CHECK(out[i].plog > Q65_MIN_PLOG, "30A -24 dB seed %d: plog %.1f", k, out[i].plog);
            CHECK(!strcmp(out[i].msg, "K1ABC W9XYZ RR73"), "30A -24 dB seed %d: '%s'", k, out[i].msg);
            got++;
        }
    }
    printf("  30A at -24 dB: %d of 6 decoded\n", got);
}

static void t_abort(void)
{
    static q65_result_t out[Q65_MAXOUT];
    polls_left = 0; polls_seen = 0;
    int rc = direct(30, 1, "CQ SP6ABC JO81", 1000.0, 0.0, -10.0, 40, abort_after, out, Q65_MAXOUT);
    CHECK(rc == Q65_ERR_ABORT && polls_seen == 1, "abort at the first poll (rc %d, %d polls)", rc, polls_seen);
    polls_seen = 0;
    rc = direct(30, 1, "CQ SP6ABC JO81", 1000.0, 0.0, -10.0, 40, count_polls, out, Q65_MAXOUT);
    int total = polls_seen;
    CHECK(rc == 1 && total > 100, "full decode: rc %d, %d polls", rc, total);
    int last = -9;
    for (int k = 1; k <= 4; k++) {
        polls_left = total * k / 5; polls_seen = 0;
        rc = direct(30, 1, "CQ SP6ABC JO81", 1000.0, 0.0, -10.0, 40, abort_after, out, Q65_MAXOUT);
        CHECK(rc == Q65_ERR_ABORT || rc == 0 || rc == 1, "abort after %d polls: rc %d", total * k / 5, rc);
        CHECK(polls_seen <= total * k / 5 + 1, "stops at the poll that says so (%d polls, limit %d)", polls_seen, total * k / 5);
        CHECK(rc >= last || rc == Q65_ERR_ABORT, "monotonic");
        if (rc >= 0) last = rc;
    }
    /* through the engine */
    th_scene_t s;
    make_scene(&s, 15, 0, "CQ SP6ABC JO81", 1000.0, 0.0, -8.0, 12000.0, 41);
    digi_pcfg_t c = cfg(0, 0, 15, 0);
    res.n = 0;
    CHECK(digi_q65_init(&dec, &c, get_arena(DIGI_Q65_ARENA_REC_P(15)), DIGI_Q65_ARENA_REC_P(15)) == 0, "init");
    {
        digi_fe_t fe; uint32_t blk = 600;
        int16_t *x = th_scene_s16(&s, 0), o[1024];
        digi_fe_init(&fe, DIGI_IN_REAL_12K, 0, 0.0f);
        for (uint32_t i = 0; i < s.n; i += blk) {
            uint32_t k = s.n - i < blk ? s.n - i : blk;
            digi_pdec_feed(&dec, o, digi_fe_run(&fe, x + i, k, o));
        }
        int n = 0, guard = 0;
        while (digi_pdec_step(&dec, 1) == DIGI_BUSY && guard++ < 1000000) if (++n == 3) digi_pdec_abort(&dec);
        CHECK(guard < 1000000, "engine: aborted decode terminates");
        CHECK(dec.stats.aborted == 1 && res.n == 0, "engine: aborted count %u, %d results", dec.stats.aborted, res.n);
        free(x);
    }
    th_scene_free(&s);
}

/* --------------------------------------------------------------------------------------------- end to end */
static void check_one(const char *tag, const char *msg, double f0, double dt, double snr, double baud, double snrtol)
{
    int i = th_find(&res, msg);
    CHECK(i >= 0, "%s: '%s' not decoded (%d results, rc %d)", tag, msg, res.n, dec.stats.last_rc);
    CHECK(res.n == 1, "%s: %d results", tag, res.n);
    if (i < 0) return;
    CHECK(res.r[i].mode == DIGI_Q65, "%s: mode %d", tag, res.r[i].mode);
    CHECK(fabs(res.r[i].freq_hz - f0) <= 0.75 * baud + 0.01, "%s: freq %.2f want %.2f", tag, res.r[i].freq_hz, f0);
    CHECK(fabs(res.r[i].dt_s - dt) < 0.125 / baud + 0.02, "%s: dt %.3f want %.3f", tag, res.r[i].dt_s, dt);
    if (snrtol > 0) CHECK(fabs(res.r[i].snr_db - snr) < snrtol, "%s: snr %.1f want %.1f", tag, res.r[i].snr_db, snr);
}

/* every supported period / sub-mode: real 12 kS/s -> front end -> engine */
static void t_modes_e2e(void)
{
    static const char *M[] = { "CQ SP6ABC JO81", "SP6ABC SR6LEG -15", "VK7MO K6QPV DM12", "SR6LEG SP6ABC RR73", "K1ABC W9XYZ RR73" };
    int q = 0;
    for (int p = 0; p < 3; p++)
        for (int sub = 0; sub < nsub(PER[p]); sub++, q++) {
            th_scene_t s;
            const char *msg = M[q % 5];
            double f0 = 1000.0 + 7.3 * (q % 5) - 12.0, dt = 0.1 * (q % 4), snr = easy_snr(PER[p]), baud = 8000.0 / q65_nsps(PER[p]);
            make_scene(&s, PER[p], sub, msg, f0, dt, snr, 12000.0, 100 + (uint64_t)q);
            if (run_engine(&s, DIGI_IN_REAL_12K, cfg(0, 0, PER[p], sub), 8, 2) == 0) {
                show(mname(PER[p], sub));
                check_one(mname(PER[p], sub), msg, f0, dt, snr, baud, 3.0);
                CHECK(res.n < 1 || res.r[0].t_ms == 0, "period time %u", res.n ? res.r[0].t_ms : 0);
            }
            th_scene_free(&s);
        }
}

/* the other inputs of the front end (one mode each) */
static void t_inputs(void)
{
    th_scene_t s; th_rng_t r;
    make_scene(&s, 15, 1, "CQ SP6ABC JO81", 1010.0, 0.2, -10.0, 8000.0, 200);
    if (run_engine(&s, DIGI_IN_REAL_8K, cfg(0, 0, 15, 1), 8, 2) == 0) check_one("real8k", "CQ SP6ABC JO81", 1010.0, 0.2, -10.0, 8000.0 / 1200, 3.0);
    th_scene_free(&s);
    /* IQ 12 kS/s: audio = IQ offset + 1500 Hz */
    digi_txmsg_t m;
    th_seed(&r, 201);
    th_scene_init(&s, 12000.0, 15, 1, 2000.0);
    CHECK(digi_tx_q65(&m, "CQ SP6ABC JO81", 15, 1) == 0, "encode");
    th_scene_add(&s, &m, 1010.0 - 1500.0, 0.5 + 0.2, -10.0);
    th_scene_noise(&s, &r);
    if (run_engine(&s, DIGI_IN_IQ_12K, cfg(0, 0, 15, 1), 8, 2) == 0) check_one("iq12k", "CQ SP6ABC JO81", 1010.0, 0.2, -10.0, 8000.0 / 1200, 3.0);
    th_scene_free(&s);
}

/* frequency: the edges of the default range, off the bin grid, a configured range elsewhere, outside the range */
static void t_freq(void)
{
    static const struct { int period, sub; double f0; float lo, hi; int want; } T[] = {
        { 60, 0, 900.4, 0, 0, 1 }, { 60, 0, 1099.6, 0, 0, 1 }, { 60, 0, 1000.83, 0, 0, 1 }, { 60, 3, 955.0, 0, 0, 1 },
        { 30, 1, 1098.4, 0, 0, 1 }, { 15, 2, 903.3, 0, 0, 1 }, { 15, 0, 1996.7, 1500, 2500, 1 }, { 60, 4, 1800.0, 1700, 2100, 1 },
        { 30, 0, 601.0, 500, 1500, 1 }, { 30, 0, 1300.0, 0, 0, 0 }, { 15, 0, 700.0, 0, 0, 0 },
    };
    for (unsigned i = 0; i < sizeof T / sizeof T[0]; i++) {
        th_scene_t s; char tag[48];
        double snr = easy_snr(T[i].period) + 2.0, baud = 8000.0 / q65_nsps(T[i].period);
        snprintf(tag, sizeof tag, "%s f %.1f", mname(T[i].period, T[i].sub), T[i].f0);
        make_scene(&s, T[i].period, T[i].sub, "SP6ABC SR6LEG -15", T[i].f0, 0.0, snr, 12000.0, 300 + i);
        if (run_engine(&s, DIGI_IN_REAL_12K, cfg(T[i].lo, T[i].hi, T[i].period, T[i].sub), 8, 2) == 0) {
            if (T[i].want) check_one(tag, "SP6ABC SR6LEG -15", T[i].f0, 0.0, snr, baud, 3.5);
            else CHECK(res.n == 0, "%s: outside the search range, %d results", tag, res.n);
        }
        th_scene_free(&s);
    }
}

/* time: early / late starts (60 s: -1.0 .. +3.0 s, the EME delay is up to 2.6 s) */
static void t_dt(void)
{
    static const struct { int period, sub; double dt; int want; } T[] = {
        { 60, 0, -0.95, 1 }, { 60, 0, 2.6, 1 }, { 60, 3, 2.95, 1 }, { 60, 1, -0.5, 1 }, { 60, 0, 1.33, 1 },
        { 30, 0, -0.45, 1 }, { 30, 2, 2.6, 1 }, { 30, 3, 2.95, 1 },
        { 15, 0, -0.45, 1 }, { 15, 1, 1.0, 1 }, { 15, 2, 1.5, 1 },
    };
    for (unsigned i = 0; i < sizeof T / sizeof T[0]; i++) {
        th_scene_t s; char tag[48];
        double snr = easy_snr(T[i].period) + 2.0, baud = 8000.0 / q65_nsps(T[i].period);
        snprintf(tag, sizeof tag, "%s dt %+.2f", mname(T[i].period, T[i].sub), T[i].dt);
        make_scene(&s, T[i].period, T[i].sub, "CQ SP6ABC JO81", 1003.0, T[i].dt, snr, 12000.0, 400 + i);
        if (run_engine(&s, DIGI_IN_REAL_12K, cfg(0, 0, T[i].period, T[i].sub), 8, 2) == 0) {
            if (T[i].want) check_one(tag, "CQ SP6ABC JO81", 1003.0, T[i].dt, snr, baud, 3.5);
        }
        th_scene_free(&s);
    }
}

static void t_noise(void)
{
    int tot = 0, periods = 0;
    for (int p = 0; p < 3; p++)
        for (int sub = 0; sub < nsub(PER[p]); sub += (PER[p] == 60 ? 3 : 2)) {
            for (int k = 0; k < (PER[p] == 60 ? 1 : 2); k++) {
                th_scene_t s;
                make_scene(&s, PER[p], sub, 0, 0, 0, 0, 12000.0, 500 + (uint64_t)(p * 20 + sub * 4 + k));
                if (run_engine(&s, DIGI_IN_REAL_12K, cfg(0, 0, PER[p], sub), 8, 2) == 0) {
                    tot += res.n; periods++;
                    /* 60 s: at this stepping (about half the CPU) the engine's deadline stops the search 0.3 s
                     * before the next period would start: rc = abort, counted in stats.aborted */
                    int rc_ok = dec.stats.last_rc == 0 || (PER[p] == 60 && dec.stats.last_rc == Q65_ERR_ABORT && dec.stats.aborted == 1);
                    CHECK(dec.stats.periods == 1 && rc_ok, "%s noise: periods %u rc %d aborted %u", mname(PER[p], sub), dec.stats.periods, dec.stats.last_rc, dec.stats.aborted);
                    CHECK(dec.stats.last_polls > 500, "%s noise: full search ran (%u polls)", mname(PER[p], sub), dec.stats.last_polls);
                }
                th_scene_free(&s);
            }
        }
    CHECK(tot == 0, "noise only: %d decodes in %d periods", tot, periods);
    /* strong carriers and silence */
    th_scene_t s;
    th_scene_init(&s, 12000.0, 30, 0, 2000.0);
    th_scene_add_tone(&s, 1000.0, 20000.0, 0, 30); th_scene_add_tone(&s, 1100.0, 5000.0, 3.0, 20);
    if (run_engine(&s, DIGI_IN_REAL_12K, cfg(0, 0, 30, 0), 8, 2) == 0) CHECK(res.n == 0, "carriers: %d decodes", res.n);
    th_scene_free(&s);
    /* two carriers one tone spacing apart look like the sync tone + the all-zero codeword (CRC valid): no decode */
    th_scene_init(&s, 12000.0, 30, 0, 2000.0);
    th_scene_add_tone(&s, 1000.0, 3000.0, 0, 30); th_scene_add_tone(&s, 1000.0 + 8000.0 / 2400.0, 3000.0, 0, 30);
    if (run_engine(&s, DIGI_IN_REAL_12K, cfg(0, 0, 30, 0), 8, 2) == 0) CHECK(res.n == 0, "two carriers one tone apart: %d decodes", res.n);
    th_scene_free(&s);
    th_scene_init(&s, 12000.0, 15, 0, 0.0);
    if (run_engine(&s, DIGI_IN_REAL_12K, cfg(0, 0, 15, 2), 8, 2) == 0) CHECK(res.n == 0 && dec.stats.periods == 1, "silence: %d decodes", res.n);
    th_scene_free(&s);
}

static void t_arena(void)
{
    digi_pcfg_t c = cfg(0, 0, 15, 0);
    for (int p = 0; p < 3; p++) {
        uint32_t mn = DIGI_Q65_ARENA_MIN_P(PER[p]), rec = DIGI_Q65_ARENA_REC_P(PER[p]);
        c.period_s = PER[p];
        CHECK(digi_q65_init(&dec, &c, get_arena(mn), mn - 1024u) == DIGI_ERR_ARENA, "%d s: arena min - 1 KB refused", PER[p]);
        CHECK(digi_q65_init(&dec, &c, get_arena(mn), mn) == 0 && dec.nslots == 1, "%d s: arena min accepted, one slot (%d)", PER[p], dec.nslots);
        CHECK(digi_q65_init(&dec, &c, get_arena(rec), rec) == 0 && dec.nslots >= 1, "%d s: recommended arena accepted", PER[p]);
        printf("  %d s: arena min %u, rec %u bytes (%d slot%s), capture %u samples\n", PER[p], mn, rec, dec.nslots, dec.nslots > 1 ? "s" : "", dec.capture_n);
        CHECK(rec >= mn && mn < 1200u * 1024u, "%d s: sizes", PER[p]);
    }
    CHECK(digi_q65_init(&dec, &c, get_arena(4096), 4096) == DIGI_ERR_ARENA, "tiny arena refused");
    CHECK(digi_q65_init(&dec, &c, 0, DIGI_Q65_ARENA_MIN_P(60)) == DIGI_ERR_ARG, "null arena");
    CHECK(digi_q65_init(&dec, &c, (uint8_t *)get_arena(DIGI_Q65_ARENA_MIN_P(60) + 64) + 4, DIGI_Q65_ARENA_MIN_P(60)) == DIGI_ERR_ARENA, "misaligned arena");
    uint32_t big = DIGI_Q65_ARENA_REC_P(60);
    get_arena(big);
    c = cfg(0, 0, 120, 0); CHECK(digi_q65_init(&dec, &c, arena, big) == DIGI_ERR_ARG, "period 120 refused");
    c = cfg(0, 0, 300, 0); CHECK(digi_q65_init(&dec, &c, arena, big) == DIGI_ERR_ARG, "period 300 refused");
    c = cfg(0, 0, 15, 3); CHECK(digi_q65_init(&dec, &c, arena, big) == DIGI_ERR_ARG, "Q65-15D refused");
    c = cfg(0, 0, 30, 4); CHECK(digi_q65_init(&dec, &c, arena, big) == DIGI_ERR_ARG, "Q65-30E refused");
    c = cfg(0, 0, 60, 7); CHECK(digi_q65_init(&dec, &c, arena, big) == DIGI_ERR_ARG, "submode 7 refused");
    c = cfg(0, 0, 60, -1); CHECK(digi_q65_init(&dec, &c, arena, big) == DIGI_ERR_ARG, "submode -1 refused");
    c = cfg(100, 3900, 60, 0); CHECK(digi_q65_init(&dec, &c, arena, big) == DIGI_ERR_ARG, "search range wider than the work area refused");
    c = cfg(3000, 3200, 60, 4); CHECK(digi_q65_init(&dec, &c, arena, big) == DIGI_ERR_ARG, "range above the usable band of 60E refused");
    c = cfg(0, 0, 0, 3); CHECK(digi_q65_init(&dec, &c, arena, big) == 0 && dec.period_n == 480000u, "period 0 = 60 s");
    /* decode with the minimum arena */
    th_scene_t s;
    make_scene(&s, 30, 1, "CQ SP6ABC JO81", 1000.0, 0.1, -12.0, 12000.0, 600);
    c = cfg(0, 0, 30, 1);
    res.n = 0;
    CHECK(digi_q65_init(&dec, &c, get_arena(DIGI_Q65_ARENA_MIN_P(30)), DIGI_Q65_ARENA_MIN_P(30)) == 0, "init min");
    th_run(&s, DIGI_IN_REAL_12K, 0, &dec, 8, 2);
    CHECK(res.n == 1, "decode with the minimum arena: %d", res.n);
    CHECK(dec.stats.stack_peak > 0 && dec.stats.stack_peak < DIGI_STACK_BYTES / 2, "stack peak %u", dec.stats.stack_peak);
    printf("  stack peak %u bytes\n", dec.stats.stack_peak);
    th_scene_free(&s);
}

/* time-sliced stepping with small budgets gives the same results as one big step */
static void t_slices(void)
{
    static const struct { int period, sub; int sig; } T[] = { { 15, 0, 1 }, { 30, 3, 1 }, { 60, 3, 1 }, { 15, 2, 0 } };
    for (unsigned i = 0; i < sizeof T / sizeof T[0]; i++) {
        th_scene_t s; th_results_t ref;
        make_scene(&s, T[i].period, T[i].sub, T[i].sig ? "VK7MO K6QPV DM12" : 0, 997.0, 0.4, easy_snr(T[i].period), 12000.0, 700 + i);
        if (run_engine(&s, DIGI_IN_REAL_12K, cfg(0, 0, T[i].period, T[i].sub), 1000000000u, 1) != 0) { th_scene_free(&s); continue; }
        ref = res;
        uint32_t polls = dec.stats.last_polls;
        CHECK(ref.n == T[i].sig, "%s: one big step: %d results", mname(T[i].period, T[i].sub), ref.n);
        static const uint32_t B[] = { 1, 3, 17 };
        for (int b = 0; b < 3; b++) {
            uint32_t worked;
            digi_pcfg_t c = cfg(0, 0, T[i].period, T[i].sub);
            res.n = 0;
            CHECK(digi_q65_init(&dec, &c, get_arena(DIGI_Q65_ARENA_REC_P(T[i].period)), DIGI_Q65_ARENA_REC_P(T[i].period)) == 0, "init");
            /* enough steps per 50 ms block (>= 18 polls) that a 60 s decode ends before the engine's deadline */
            int steps = T[i].period == 60 ? (int)(18u / B[b]) + 1 : 1;
            worked = th_run(&s, DIGI_IN_REAL_12K, 0, &dec, B[b], steps);
            int same = res.n == ref.n;
            for (int k = 0; same && k < res.n; k++)
                same = !strcmp(res.r[k].text, ref.r[k].text) && res.r[k].freq_hz == ref.r[k].freq_hz && res.r[k].dt_s == ref.r[k].dt_s &&
                       res.r[k].snr_db == ref.r[k].snr_db && res.r[k].quality == ref.r[k].quality;
            CHECK(same, "%s: budget %u gives the same results (%d vs %d)", mname(T[i].period, T[i].sub), B[b], res.n, ref.n);
            CHECK(dec.stats.last_polls == polls, "%s: budget %u: %u polls (one step: %u)", mname(T[i].period, T[i].sub), B[b], dec.stats.last_polls, polls);
            CHECK(worked + 2 >= polls / B[b], "%s: budget %u: %u steps for %u polls", mname(T[i].period, T[i].sub), B[b], worked, polls);
        }
        th_scene_free(&s);
    }
}

/* consecutive periods, UTC alignment, two signals in one period */
static void t_periods(void)
{
    th_scene_t s; th_rng_t r; digi_txmsg_t m;
    static const char *M[3] = { "CQ SP6ABC JO81", "SP6ABC SR6LEG -15", "SR6LEG SP6ABC RR73" };
    th_seed(&r, 800);
    th_scene_init(&s, 12000.0, 45.0 + 7.0 + 1.0, 0, 2000.0);
    /* the stream starts 7 s before a period boundary (UTC 00:01:08) */
    for (int k = 0; k < 3; k++) {
        CHECK(digi_tx_q65(&m, M[k], 15, 1) == 0, "encode");
        th_scene_add(&s, &m, 990.0 + 10.0 * k, 7.0 + 15.0 * k + 0.5 + 0.1 * k, -10.0);
    }
    th_scene_noise(&s, &r);
    digi_pcfg_t c = cfg(0, 0, 15, 1);
    res.n = 0;
    CHECK(digi_q65_init(&dec, &c, get_arena(DIGI_Q65_ARENA_REC_P(15)), DIGI_Q65_ARENA_REC_P(15)) == 0, "init");
    digi_q65_set_time(&dec, 68000u);
    th_run(&s, DIGI_IN_REAL_12K, 0, &dec, 8, 2);
    show("periods");
    CHECK(res.n == 3, "three periods: %d decodes", res.n);
    for (int k = 0; k < 3 && k < res.n; k++) {
        CHECK(!strcmp(res.r[k].text, M[k]), "period %d text '%s'", k, res.r[k].text);
        CHECK(res.r[k].t_ms == 75000u + 15000u * (uint32_t)k, "period %d time %u", k, res.r[k].t_ms);
        CHECK(fabs(res.r[k].dt_s - 0.1 * k) < 0.04, "period %d dt %.3f", k, res.r[k].dt_s);
    }
    CHECK(dec.stats.skipped == 0, "skipped %u", dec.stats.skipped);
    th_scene_free(&s);
    /* two stations in one period, 400 Hz apart (Q65-30A occupies 217 Hz) */
    th_seed(&r, 801);
    th_scene_init(&s, 12000.0, 30.0, 0, 2000.0);
    CHECK(digi_tx_q65(&m, M[0], 30, 0) == 0, "encode"); th_scene_add(&s, &m, 800.0, 0.5, -12.0);
    CHECK(digi_tx_q65(&m, M[1], 30, 0) == 0, "encode"); th_scene_add(&s, &m, 1200.0, 0.8, -14.0);
    th_scene_noise(&s, &r);
    if (run_engine(&s, DIGI_IN_REAL_12K, cfg(700, 1300, 30, 0), 8, 2) == 0) {
        show("two");
        CHECK(res.n == 2 && th_find(&res, M[0]) >= 0 && th_find(&res, M[1]) >= 0, "two signals in one period: %d decodes", res.n);
    }
    th_scene_free(&s);
}

/* a transmission of an arbitrary 77-bit payload: the library's encoder gives the timing, the tones come from the
 * decoder's own CRC-12 + QRA encoder (t_code checks that the two encoders agree) */
static void tx_payload(digi_txmsg_t *m, const char *hex, int period, int sub)
{
    uint8_t x[15], y[65], crc[2];
    CHECK(digi_tx_q65(m, "CQ SP6ABC JO81", period, sub) == 0, "encode");
    user_of_hex(hex, x);
    q65_crc12(x, crc); x[13] = crc[0]; x[14] = crc[1];
    q65_qra_encode(x, y);
    for (int i = 0, k = 0; i < Q65_NSYM; i++) if (m->tones[i]) { m->tones[i] = (uint8_t)(y[q65_intr_row(k)] + 1u); k++; }
}

/* every message type through the whole chain (12 kS/s -> front end -> engine) at a moderate SNR, a fresh decoder
 * each: hashed calls print "<...>" */
static void t_types_e2e(void)
{
    static const int MODES[][2] = { { 15, 0 }, { 15, 2 }, { 30, 0 }, { 30, 3 }, { 15, 1 }, { 60, 0 }, { 30, 1 }, { 15, 0 } };
    for (int i = 0; i < NV77; i++) {
        int period = MODES[i % 8][0], sub = MODES[i % 8][1];
        th_scene_t s; th_rng_t r; digi_txmsg_t m; char tag[64];
        double f0 = 985.0 + 3.7 * (i % 9), dt = 0.05 * (i % 5), snr = easy_snr(period) - 1.0, baud = 8000.0 / q65_nsps(period);
        snprintf(tag, sizeof tag, "type %s %s", V77[i].type, mname(period, sub));
        th_seed(&r, 1000 + (uint64_t)i);
        th_scene_init(&s, 12000.0, period, 0, 2000.0);
        tx_payload(&m, V77[i].hex, period, sub);
        th_scene_add(&s, &m, f0, nominal(period) + dt, snr);
        th_scene_noise(&s, &r);
        if (run_engine(&s, DIGI_IN_REAL_12K, cfg(0, 0, period, sub), 8, 2) == 0) check_one(tag, V77[i].fresh, f0, dt, snr, baud, 3.0);
        th_scene_free(&s);
    }
}

/* hashed calls resolved from earlier periods of the same decoder: "CQ PJ4/K1ABC" (type 4) then "<PJ4/K1ABC> W9XYZ"
 * (type 1 with a 22-bit hash), "K1ABC W9XYZ -11" then "<W9XYZ> PJ4/K1ABC RR73" (type 4, 12-bit hash), "K1ABC RR73;
 * W9XYZ <...> -12" stays unresolved (KH1/KH7Z never heard) */
static void t_hash_e2e(void)
{
    static const int SEQ[] = { 15, 13, 1, 17, 19 };
    static const char *WANT[] = { "CQ PJ4/K1ABC", "<PJ4/K1ABC> W9XYZ", "K1ABC W9XYZ -11", "<W9XYZ> PJ4/K1ABC RR73", "K1ABC RR73; W9XYZ <...> -12" };
    const int n = (int)(sizeof SEQ / sizeof *SEQ);
    th_scene_t s; th_rng_t r; digi_txmsg_t m;
    th_seed(&r, 1100);
    th_scene_init(&s, 12000.0, 15.0 * n, 0, 2000.0);
    for (int k = 0; k < n; k++) {
        tx_payload(&m, V77[SEQ[k]].hex, 15, 0);
        th_scene_add(&s, &m, 1000.0 + 5.0 * k, 15.0 * k + 0.5 + 0.1, -11.0);
    }
    th_scene_noise(&s, &r);
    if (run_engine(&s, DIGI_IN_REAL_12K, cfg(0, 0, 15, 0), 8, 2) == 0) {
        show("hash");
        CHECK(res.n == n, "%d periods: %d decodes", n, res.n);
        for (int k = 0; k < n && k < res.n; k++) CHECK(!strcmp(res.r[k].text, WANT[k]), "period %d: '%s', want '%s'", k, res.r[k].text, WANT[k]);
    }
    th_scene_free(&s);
}

/* Doppler spread: the sync tone and every data tone smeared (sum of many paths with random frequency offsets) */
static void t_spread(void)
{
    th_scene_t s; th_rng_t r; digi_txmsg_t m;
    th_seed(&r, 900);
    th_scene_init(&s, 12000.0, 60.0, 0, 2000.0);
    CHECK(digi_tx_q65(&m, "VK7MO K6QPV DM12", 60, 3) == 0, "encode");
    /* 24 paths, Gaussian frequency offsets with sigma 4 Hz (about 13 Hz between the 5 % and 95 % points), equal
     * power, total -12 dB */
    for (int k = 0; k < 24; k++) th_scene_add(&s, &m, 1000.0 + 4.0 * th_gauss(&r), 1.0 + 0.3, -12.0 - 10.0 * log10(24.0));
    th_scene_noise(&s, &r);
    if (run_engine(&s, DIGI_IN_REAL_12K, cfg(0, 0, 60, 3), 8, 2) == 0) {
        show("spread");
        CHECK(th_find(&res, "VK7MO K6QPV DM12") >= 0, "Q65-60D with 13 Hz Doppler spread at -12 dB: %d results", res.n);
    }
    th_scene_free(&s);
}

/* the owner's off-air anchor: WSJT-X shows "-15  2.6  997 :  VK7MO K6QPV DM12" (p6_apps/q65/BUILD.md) */
static void t_real_known(void)
{
    static const char *F[] = { "/q65data/anchor8k.wav", "/q65data/anchor/anchor8k.wav" };
    uint32_t rate = 0, n = 0; int16_t *x = 0; const char *file = 0;
    for (int i = 0; i < 2 && !x; i++) { x = th_wav_read(F[i], &rate, &n); file = F[i]; }
    if (!x) { printf("  /q65data/anchor8k.wav: not available, skipped\n"); return; }
    CHECK(rate == 8000 && n >= 440000u, "%s: rate %u, %u samples", file, rate, n);
    if (rate == 8000) {
        digi_pcfg_t c = cfg(0, 0, 60, 3);
        res.n = 0;
        CHECK(digi_q65_init(&dec, &c, get_arena(DIGI_Q65_ARENA_REC_P(60)), DIGI_Q65_ARENA_REC_P(60)) == 0, "init");
        /* 16 polls per 50 ms of input = about half the CPU.  With 4 (12 %, the earlier value) the decode is not done when
         * the recording reaches 0.3 s before the next period, and the engine's deadline stops it (next capture kept) */
        for (uint32_t i = 0; i < n; i += 400) { digi_q65_feed(&dec, x + i, n - i < 400 ? n - i : 400); digi_q65_step(&dec, 16); }
        digi_pdec_flush(&dec);
        for (int g = 0; g < 10000000 && digi_q65_step(&dec, 100) == DIGI_BUSY; g++) { }
        show("anchor");
        int i = th_find(&res, "VK7MO K6QPV DM12");
        CHECK(i >= 0, "%s: 'VK7MO K6QPV DM12' not decoded (%d results)", file, res.n);
        if (i >= 0) {
            CHECK(fabs(res.r[i].snr_db - -15.0) < 1.0, "anchor snr %.1f (WSJT-X: -15)", res.r[i].snr_db);
            CHECK(fabs(res.r[i].dt_s - 2.6) < 0.1, "anchor dt %.2f (WSJT-X: 2.6)", res.r[i].dt_s);
            CHECK(fabs(res.r[i].freq_hz - 997.0) < 16.0, "anchor freq %.1f (WSJT-X: 997; the source reads 982..997 depending on alignment)", res.r[i].freq_hz);
        }
        /* the companion files of the owner's performance set: noise only, and a simulated -28 dB signal (below threshold) */
        uint32_t r2, n2; int16_t *y = th_wav_read("/q65data/n000.wav", &r2, &n2);
        if (y && r2 == 8000) {
            res.n = 0;
            CHECK(digi_q65_init(&dec, &c, arena, DIGI_Q65_ARENA_REC_P(60)) == 0, "init");
            for (uint32_t k = 0; k < n2; k += 400) { digi_q65_feed(&dec, y + k, n2 - k < 400 ? n2 - k : 400); digi_q65_step(&dec, 4); }
            digi_pdec_flush(&dec);
            for (int g = 0; g < 10000000 && digi_q65_step(&dec, 100) == DIGI_BUSY; g++) { }
            CHECK(res.n == 0, "n000.wav (noise): %d decodes", res.n);
        }
        free(y);
    }
    free(x);
}

int main(int argc, char **argv)
{
    int all = argc < 2;
#define WANT(name) (all || ({ int w_ = 0; for (int i_ = 1; i_ < argc; i_++) if (!strcmp(argv[i_], name)) w_ = 1; w_; }))
    if (WANT("fft")) t_fft();
    if (WANT("modes")) t_modes();
    if (WANT("code")) t_code();
    if (WANT("types")) t_types();
    if (WANT("calls")) t_calls();
    if (WANT("budget")) t_budget();
    if (WANT("bp")) t_bp();
    if (WANT("api")) t_api();
    if (WANT("direct")) t_direct();
    if (WANT("abort")) t_abort();
    if (WANT("e2e")) t_modes_e2e();
    if (WANT("inputs")) t_inputs();
    if (WANT("freq")) t_freq();
    if (WANT("dt")) t_dt();
    if (WANT("noise")) t_noise();
    if (WANT("arena")) t_arena();
    if (WANT("slices")) t_slices();
    if (WANT("periods")) t_periods();
    if (WANT("types_e2e")) t_types_e2e();
    if (WANT("hash_e2e")) t_hash_e2e();
    if (WANT("spread")) t_spread();
    if (WANT("realknown")) t_real_known();
    free(arena);
    return th_summary("test_q65");
}
