/* open705 product firmware - DATV receive: DVB-S (EN 300 421) from the wide IQ stream to transport-stream packets
 * (docs/BANDWIDTH.md section 7). GPL-3.
 *
 * `datv rx <symbols/s> [12|23|34|56|78|auto]` opens the wide IQ stream (rtcore/iqw.c) in the mode whose sample rate is at least
 * 1.25 x the symbol rate - mode 1 (96 kS/s) to 76.8 kS/s, mode 2 (192 kS/s, 16 bit) to 153.6 kS/s, mode 3 (384 kS/s, 8 bit) to
 * 307.2 kS/s - and feeds main/datv's receiver (dvbs_rx.c: matched filter, timing, carrier, Viterbi, deinterleaver, Reed-Solomon,
 * energy dispersal). The receiver is centred on the dial (+ the scope offset word 12), as the wide stream is.
 *
 * CPU: the receiver costs about 300..380 instructions per input sample (main/datv/dvbs.h), i.e. about 30..38 % of the CPU at
 * 125 kS/s and 59..75 % at 250 kS/s (192 MIPS assumed). datv_poll therefore works in slices of DATV_SLICE_MS and returns to the
 * main loop in between; a slice also keeps the DMA of the wide stream fed (iqw_read). When the receiver cannot keep up the wide
 * stream drops the oldest samples (counted there) and the receiver locks again.
 *
 * Level: the FPGA's gain (AB gg) is stepped by 6 dB to keep the mean |I| near a quarter of full scale (8 bit: 20 LSB).
 *
 * The transport stream is counted and hashed here (packets, uncorrectable, continuity per PID, FNV-1a over all packet bytes);
 * a sink (datv_sink) may take the packets - sending them on (UDP over the WLAN, a file) and video decoding are not in this file.
 * datv_feed_s8 / datv_feed_s16 feed the receiver from memory instead of the stream (tests; later a file). */
#include "rt.h"
#include "api.h"
#include "../../datv/dvbs.h"
#include "../../modules/dvbs/dvbs_mod.h"
#include "mod.h"

#define DATV_SLICE_MS   8u                          /* work per datv_poll */
#define DATV_FRAMES     128u                        /* 48 kHz frames per read: 1024 samples in mode 3 */
#define NPID            8

/* 20261220: the receiver itself is module DVBS (main/modules/dvbs; its state in the module's .bss): loaded at the first open / memory
 * start, put at the close. The load is waited for here (a ~30 KB module: tens of ms, the watchdog fed): a DATV start is an operator
 * action, its first pass may be long. */
static const struct dvbs_exports *X;
#define RXD (*X->state())
static struct {
    uint8_t on, src, mode, rate, gain, have_hash;   /* src: 0 the wide stream, 1 memory (datv_feed_*) */
    uint32_t symrate, fs, t_open, t_agc, t_first;
    uint32_t packets, bad, corrected, nulls, cc_err, hash, samples;
    uint32_t lvl_sum, lvl_n, lvl_last;
    struct { uint16_t pid; uint8_t cc, have; uint32_t n; } pid[NPID];
} D;
void (*datv_sink)(const uint8_t ts[188], int corrected);   /* optional consumer of the packets (0 = none) */

static void ts_cb(void *user, const uint8_t ts[DVBS_TS_LEN], int corrected)
{
    uint16_t pid = (uint16_t)((ts[1] & 0x1Fu) << 8 | ts[2]);
    (void)user;
    if (!D.have_hash) { D.hash = 2166136261u; D.have_hash = 1; D.t_first = ms_now(); }
    for (int i = 0; i < DVBS_TS_LEN; i++) D.hash = (D.hash ^ ts[i]) * 16777619u;
    D.packets++;
    if (corrected < 0) D.bad++; else D.corrected += (uint32_t)corrected;
    if (pid == 0x1FFFu) D.nulls++;
    else if (corrected >= 0) {
        int k, fr = -1;
        for (k = 0; k < NPID; k++) { if (D.pid[k].have && D.pid[k].pid == pid) break; if (!D.pid[k].have && fr < 0) fr = k; }
        if (k == NPID && fr >= 0) { k = fr; D.pid[k].have = 1; D.pid[k].pid = pid; D.pid[k].n = 0; D.pid[k].cc = (uint8_t)((ts[3] - 1u) & 15u); }
        if (k < NPID) {
            if ((ts[3] & 0x10u) && (ts[3] & 15u) != ((D.pid[k].cc + 1u) & 15u)) D.cc_err++;      /* payload present: the counter steps */
            if (ts[3] & 0x10u) D.pid[k].cc = ts[3] & 15u;
            D.pid[k].n++;
        }
    }
    if (datv_sink) datv_sink(ts, corrected);
}
static void idle(void) { wdt_feed(); }                /* dvbs_rx_init builds its filter tables: some 10 ms */
static int mod_up(void)                             /* 0 = module DVBS ready (X set), else O705_ESTATE (refused: `mod list`) */
{
    int st = 0; uint32_t t0 = ms_now();
    if (X) return 0;
    while (!(X = mod_get("DVBS", &st))) {
        if (st != MOD_PENDING || ms_now() - t0 > 3000u) { log_printf("datv: module DVBS not available: %s", mod_why("DVBS")); return O705_ESTATE; }
        mod_poll(); wdt_feed();
    }
    if (X->ver != DVBS_EXPORTS_VER) { mod_put("DVBS"); X = 0; log_printf("datv: module DVBS: wrong exports version"); return O705_ESTATE; }
    *X->idle = idle;
    return 0;
}
static void mod_down(void) { if (X) { mod_put("DVBS"); X = 0; } }
static int start_rx(uint32_t symrate, unsigned rate)
{
    int r;
    memset(&D, 0, sizeof D);
    if ((r = mod_up()) != 0) return r;
    D.symrate = symrate; D.rate = (uint8_t)rate;
    D.mode = symrate * 5u <= 96000u * 4u ? 1 : symrate * 5u <= 192000u * 4u ? 2 : 3;     /* fs >= 1.25 x the symbol rate */
    D.fs = 48000u << D.mode;
    if (symrate < 8000u || symrate * 5u > 384000u * 4u || rate > DVBS_RAUTO) { mod_down(); return O705_EINVAL; }
    if (X->rx_init(&RXD, D.fs, symrate, (dvbs_rate_t)rate, ts_cb, 0) != 0) { mod_down(); return O705_EINVAL; }
    return O705_OK;
}
int datv_open(uint32_t symrate, unsigned rate)
{
    int r;
    if (D.on) return O705_EBUSY;
    if ((r = start_rx(symrate, rate)) != O705_OK) return r;
    D.gain = D.mode == 3 ? 4 : 0;
    if ((r = iqw_open(D.mode, D.gain, 0)) != O705_OK) { mod_down(); return r; }
    D.on = 1; D.src = 0; D.t_open = D.t_agc = ms_now();
    log_printf("datv: DVB-S receive %u symbols/s on the wide IQ stream mode %u (%u kS/s)", symrate, D.mode, D.fs / 1000u);
    return O705_OK;
}
int datv_close(void)
{
    if (D.on && !D.src) iqw_close();
    D.on = 0; mod_down();
    return O705_OK;
}
/* memory source (tests): the receiver without the stream. A first call (re)starts it. */
int datv_feed_start(uint32_t fs_mode, uint32_t symrate, unsigned rate)
{
    int r;
    if (D.on && !D.src) return O705_EBUSY;
    if ((r = start_rx(symrate, rate)) != O705_OK) return r;
    if (fs_mode >= 1 && fs_mode <= 3) { D.mode = (uint8_t)fs_mode; D.fs = 48000u << fs_mode; if (X->rx_init(&RXD, D.fs, symrate, (dvbs_rate_t)rate, ts_cb, 0) != 0) { mod_down(); return O705_EINVAL; } }
    D.on = 1; D.src = 1; D.t_open = ms_now();
    return O705_OK;
}
unsigned datv_feed_s8(const int8_t *iq, unsigned npairs)   { if (!D.on || !D.src) return 0; X->rx_s8(&RXD, iq, npairs); D.samples += npairs; return D.packets; }
unsigned datv_feed_s16(const int16_t *iq, unsigned npairs) { if (!D.on || !D.src) return 0; X->rx_s16(&RXD, iq, npairs); D.samples += npairs; return D.packets; }

static void level(const uint32_t *w, unsigned nwords)       /* mean |I| of a chunk (every 8th sample) */
{
    if (D.mode == 3) { const int8_t *b = (const int8_t *)w; for (unsigned i = 0; i < nwords * 4u; i += 16) { int v = b[i]; D.lvl_sum += (uint32_t)(v < 0 ? -v : v); D.lvl_n++; } }
    else { const int16_t *b = (const int16_t *)w; for (unsigned i = 0; i < nwords * 2u; i += 16) { int v = b[i]; D.lvl_sum += (uint32_t)(v < 0 ? -v : v); D.lvl_n++; } }
}
static uint8_t datv_agc_off;                  /* `datv agc off`: the FPGA gain stays where it is */
static void agc(uint32_t now)
{
    uint32_t target = D.mode == 3 ? 20u : 5000u, m;
    if (now - D.t_agc < 200u || D.lvl_n < 256u) return;
    m = D.lvl_sum / D.lvl_n; D.lvl_last = m; D.lvl_sum = D.lvl_n = 0; D.t_agc = now;
    if (m * 5u < target * 2u && D.gain < 15u) { D.gain++; (void)iqw_gain(D.gain); }          /* below 0.4 x: + 6 dB */
    else if (m * 5u > target * 8u && D.gain > 0u) { D.gain--; (void)iqw_gain(D.gain); }      /* above 1.6 x: - 6 dB */
}
void datv_poll(void)
{
    static uint32_t buf[DATV_FRAMES * 4u];
    uint32_t t0, now;
    if (!D.on || D.src) return;
    if (!iqw_is_open()) { D.on = 0; mod_down(); log_printf("datv: the wide IQ stream closed: receive stopped"); return; }
    t0 = ms_now();
    do {
        unsigned n, wpf = D.mode == 1 ? 2u : 4u;
        if (!D.on || !X) break;                     /* (20261220: a stop in between - e.g. a console command run while this loop was paused, as
                                                     *  the emulator's calls do - has put the module: never call it through a cleared pointer) */
        n = iqw_read(buf, DATV_FRAMES);
        if (!n) break;
        if (D.mode == 3) X->rx_s8(&RXD, (const int8_t *)buf, n * 8u);
        else X->rx_s16(&RXD, (const int16_t *)buf, n * wpf);
        D.samples += D.mode == 3 ? n * 8u : n * wpf;
        level(buf, n * wpf);
        now = ms_now();
    } while (now - t0 < DATV_SLICE_MS);
    if (!datv_agc_off) agc(ms_now());
}

static int f10(float v) { return (int)(v * 10.0f + (v < 0 ? -0.5f : 0.5f)); }
/* 20261219 (api_datv_get, the DATV screen): the receiver's part of struct o705_datv */
void datv_status(struct o705_datv *d)
{
    dvbs_stats_t st;
    memset(&st, 0, sizeof st);
    if (X) X->rx_stats(&RXD, &st);
    d->rx_on = D.on; d->rate_cfg = D.rate; d->symrate = D.symrate;
    d->lock = D.on || D.packets ? (uint8_t)st.lock : 0u; d->rate = (uint8_t)(D.on || D.packets ? st.rate : D.rate);
    d->mer_db10 = (int16_t)(d->lock ? f10(st.mer_db) : -1);
    d->carrier_hz10 = (int16_t)(d->lock ? (int)(st.carrier_hz / 10.0f) : 0);
    d->ber_ppm = d->lock ? (uint32_t)(st.ber_in * 1000000.0f) : 0u;
    d->packets = D.packets; d->uncorrectable = D.bad; d->relocks = st.relocks;
}
static unsigned num(const char **a) { unsigned v = 0; while (**a == ' ') (*a)++; while (**a >= '0' && **a <= '9') v = v * 10u + (unsigned)(*(*a)++ - '0'); return v; }
int datv_console(const char *args, char *o, int cap)
{
    static const char *const rn[] = { "1/2", "2/3", "3/4", "5/6", "7/8", "auto" };
    int n = 0;
    while (*args == ' ') args++;
    if (!strncmp(args, "rx", 2)) {
        const char *a = args + 2; unsigned sr = num(&a), r = num(&a), rate; int st;
        rate = r == 12 ? DVBS_R12 : r == 23 ? DVBS_R23 : r == 34 ? DVBS_R34 : r == 56 ? DVBS_R56 : r == 78 ? DVBS_R78 : DVBS_RAUTO;
        st = datv_open(sr, rate);
        return snprintf_(o, cap, "datv: rx %u symbols/s rate %s: %s", sr, rn[rate], st == O705_OK ? "OK" : st == O705_EINVAL ? "refused: 8000..307200 symbols/s" :
                         st == O705_EBUSY ? "refused: running already" : "refused: the wide IQ stream did not open (`iqw stat`)");
    }
    if (!strcmp(args, "stop")) { datv_close(); return snprintf_(o, cap, "datv: stopped"); }
    if (!strncmp(args, "video", 5)) return vplay_console(args + 5, o, cap);       /* 20261219: the picture player (rtcore/vplay.c) */
    if (!strcmp(args, "agc off") || !strcmp(args, "agc on")) { datv_agc_off = args[5] == 'f'; return snprintf_(o, cap, "datv: AGC %s (FPGA gain %u)", datv_agc_off ? "off" : "on", D.gain); }
    /* memory source (tests; later a file): `datv mem <mode 1..3> <symbols/s> <rate>` starts it, `datv feed <hex address> <pairs>`
     * gives the receiver that many I, Q pairs (int8 in mode 3, else int16) from RAM - at most 4096 a call (a main loop step) */
    if (!strncmp(args, "mem", 3)) {
        const char *a = args + 3; unsigned md = num(&a), sr = num(&a), r = num(&a); int st;
        st = datv_feed_start(md, sr, r == 12 ? DVBS_R12 : r == 23 ? DVBS_R23 : r == 34 ? DVBS_R34 : r == 56 ? DVBS_R56 : r == 78 ? DVBS_R78 : DVBS_RAUTO);
        return snprintf_(o, cap, "datv: memory source mode %u, %u symbols/s: %s", md, sr, st == O705_OK ? "OK" : "refused");
    }
    if (!strncmp(args, "feed", 4)) {
        const char *a = args + 4; uint32_t ad = 0; unsigned np;
        while (*a == ' ') a++;
        for (;; a++) { unsigned c = (unsigned char)*a, d = c >= '0' && c <= '9' ? c - '0' : (c | 32u) >= 'a' && (c | 32u) <= 'f' ? (c | 32u) - 'a' + 10u : 16u; if (d > 15u) break; ad = ad << 4 | d; }
        np = num(&a); if (np > 4096u) np = 4096u;
        if (!D.on || !D.src || ad < 0x20000000u || ad >= 0x20A00000u) return snprintf_(o, cap, "datv: feed: refused (no memory source, or the address is not RAM)");
        if (D.mode == 3) (void)datv_feed_s8((const int8_t *)ad, np); else (void)datv_feed_s16((const int16_t *)ad, np);
        return snprintf_(o, cap, "datv: feed: %u pairs, packets %u", np, D.packets);
    }
    if (*args && strcmp(args, "stat")) return snprintf_(o, cap, "datv: usage: datv [stat] | rx <symbols/s> [12|23|34|56|78] | stop | mem <mode> <symbols/s> [rate] | feed <hex address> <pairs> | video [on|off|stat]");
    {
        dvbs_stats_t st; int mer, cf, ppm, ber;
        memset(&st, 0, sizeof st);
        if (X) X->rx_stats(&RXD, &st);
        mer = f10(st.mer_db); cf = (int)st.carrier_hz; ppm = f10(st.timing_ppm); ber = (int)(st.ber_in * 1000000.0f);
        n += snprintf_(o + n, cap - n, "datv: %s, %u symbols/s at %u kS/s (%s), code rate %s%s\n", !D.on ? "off" : D.src ? "ON (memory source)" : "ON (wide IQ stream)",
                       D.symrate, D.fs / 1000u, D.mode == 3 ? "8 bit" : "16 bit", rn[D.on || D.packets ? st.rate : D.rate], D.rate == DVBS_RAUTO ? " (searched)" : "");
        n += snprintf_(o + n, cap - n, "datv: lock %s%s%s%s, MER %s%d.%d dB, input BER %d ppm, carrier %d Hz, clock %s%d.%d ppm, relocks %u, FPGA gain %u (mean |I| %u)\n",
                       st.lock & DVBS_LOCK_TIMING ? "T" : "-", st.lock & DVBS_LOCK_CARRIER ? "C" : "-", st.lock & DVBS_LOCK_SYNC ? "S" : "-", st.lock & DVBS_LOCK_TS ? "P" : "-",
                       mer < 0 ? "-" : "", (mer < 0 ? -mer : mer) / 10, (mer < 0 ? -mer : mer) % 10, ber, cf, ppm < 0 ? "-" : "", (ppm < 0 ? -ppm : ppm) / 10, (ppm < 0 ? -ppm : ppm) % 10,
                       st.relocks, D.gain, D.lvl_last);
        n += snprintf_(o + n, cap - n, "datv: packets %u, uncorrectable %u, corrected bytes %u, null %u, continuity errors %u, hash %08x, samples %u", D.packets, D.bad, D.corrected,
                       D.nulls, D.cc_err, D.hash, D.samples);
        for (int k = 0; k < NPID; k++) if (D.pid[k].have) n += snprintf_(o + n, cap - n, "%sPID %u: %u", k ? ", " : "\ndatv: ", D.pid[k].pid, D.pid[k].n);
    }
    return n;
}
