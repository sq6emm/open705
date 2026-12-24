/* open705 product firmware - the RADE V2 receive speed test (docs/RADE.md): does the neural voice mode fit this CPU and its memory?
 *
 * A stored RADE signal (data pack RADESIG, 5 s, real, 8 kS/s) is decoded by the module RADE with the weights of the pack RADEW, both
 * unpacked into the decoder arena. No receiver input, no transmission. Three passes over the signal:
 *   A, B  as fast as the main loop gives time, the weight kernel without (A) and with (B) cache preloading: the microseconds of every
 *         stage over the signal's length = its CPU load (interrupts included); instructions and L1 data misses from the A9's PMU; a
 *         CRC-32 of the voice against RADE_CRC = the arithmetic is right on this chip
 *   C     in real time with the faster kernel, the voice to the speaker (rtcore/apath.h): gaps = the speaker ran dry (counted by the audio path): the main loop did not keep up
 * Softfp + NEON; main loop only. */
#include <stdint.h>
#include <string.h>
#include "rade.h"
#include "rade_mod.h"
#include "api.h"
#include "o705api.h"
#include "apath.h"
#include "mod.h"
#include "fdv.h"
int  log_printf(const char *fmt, ...);
int  snprintf_(char *b, int cap, const char *fmt, ...);
uint32_t crc32_upd(uint32_t crc, const void *p, uint32_t n);
int  tx_rx_busy(void);                                  /* rtcore/tx.c */
int  vplay_arena_busy(void);                            /* rtcore/vplay.c */
void dg_stop(void);
void dg_lf_stop(void);
void aprs_rx_stop(void);
extern uint8_t __dg_arena_start[], __dg_arena_end[];

#define RADE_CRC   0x21f4402fu                                 /* (set by emu/fw/test_fw_rade.py's reference run) */
#define SLICE_US   12000u                               /* stages of one main-loop pass (one stage may run over it) */
#define SIG_HZ     8000u

enum { S_IDLE, S_MOD, S_WEIGHTS, S_SIGNAL, S_MEM, S_OPEN, S_RUN, S_DONE, S_FAIL };
enum { T_DEMOD, T_DECODE, T_VOICE, T_N };
struct pass { uint32_t us[T_N], max[T_N], n[T_N], insn[T_N], miss[T_N], cyc[T_N], sig, crc, frames; };
static struct {
    uint8_t state, pass, best, vk, need_dec, muted, played;
    const struct rade_exports *E;
    uint8_t *w; int16_t *sig; void *st;
    uint32_t nsig, pos, t_ms, pct_seen, mem_mbs[2], under0, taken, gap_ms;
    struct mod_data d;
    struct pass p[3];
    int16_t pcm[RADE_VOICE_N]; int pcm_n, pcm_i;
    char why[48];
} R;
uint32_t rade_seq;
volatile uint8_t rade_in_poll;

/* ---- the A9's performance counters: 0 = instructions leaving the rename stage (0x68), 1 = L1 data refills (0x03); the cycle counter
 * runs since start.S (left alone) */
#define PMU_W(crm, op2, v) __asm__ volatile("mcr p15, 0, %0, c9, " #crm ", " #op2 :: "r"(v))
static uint32_t pmu_cyc(void) { uint32_t v; __asm__ volatile("mrc p15, 0, %0, c9, c13, 0" : "=r"(v)); return v; }
static uint32_t pmu_ev(uint32_t n) { uint32_t v; PMU_W(c12, 5, n); __asm__ volatile("isb\n mrc p15, 0, %0, c9, c13, 2" : "=r"(v)); return v; }
static void pmu_init(void)
{
    PMU_W(c12, 5, 0u); __asm__ volatile("isb"); PMU_W(c13, 1, 0x68u);
    PMU_W(c12, 5, 1u); __asm__ volatile("isb"); PMU_W(c13, 1, 0x03u);
    PMU_W(c12, 1, 3u); __asm__ volatile("isb");
}

static void release(void)
{
    if (R.muted) { apath_rx_mute(0); R.muted = 0; }
    if (R.E) { mod_put("RADE"); R.E = 0; }
}
static void end(int state, const char *why)
{
    release();
    R.state = (uint8_t)state; rade_seq++;
    snprintf_(R.why, sizeof R.why, "%s", why);
    log_printf("rade: speed test %s%s", state == S_DONE ? "done" : "ended: ", why);
}
int  rade_running(void) { return R.state != S_IDLE && R.state != S_DONE && R.state != S_FAIL; }
void rade_stop(const char *why) { if (rade_running()) end(S_FAIL, why); }
void rade_fault(void) { if (rade_running()) end(S_FAIL, "CPU fault (see the log)"); }

int rade_start(void)
{
    if (rade_running()) return 0;
    if (tx_rx_busy() || vplay_arena_busy()) return -1;
    dg_stop(); dg_lf_stop(); fdv_stop(); aprs_rx_stop();    /* (the arena's one user) */
    memset(&R, 0, sizeof R);
    R.state = S_MOD; R.t_ms = api_time_ms(); rade_seq++;
    log_printf("rade: speed test: loading");
    return 0;
}

static uint32_t load10(const struct pass *p, int t)      /* CPU load in 0.1 % */
{
    uint32_t sig_ms = p->sig / (SIG_HZ / 1000u);
    return sig_ms ? (p->us[t] + sig_ms / 2u) / sig_ms : 0u;
}
static uint32_t total10(const struct pass *p) { uint32_t s = 0; for (int t = 0; t < T_N; t++) s += load10(p, t); return s; }

static void stage(int t, int (*f)(void))
{
    struct pass *p = &R.p[R.pass];
    uint32_t i0 = pmu_ev(0), m0 = pmu_ev(1), c0 = pmu_cyc(), u0 = api_time_us(), us;
    (void)f();
    us = api_time_us() - u0;
    p->cyc[t] += (pmu_cyc() - c0) >> 6; p->miss[t] += pmu_ev(1) - m0; p->insn[t] += (pmu_ev(0) - i0) >> 6;
    p->us[t] += us; p->n[t]++; if (us > p->max[t]) p->max[t] = us;
}
static int ran;
static int f_demod(void) { ran = R.E->demod(R.st, R.sig + R.pos); return 0; }
static int f_decode(void) { R.E->decode(R.st); return 0; }
static int f_voice(void) { R.E->voice(R.st, R.vk, R.pcm); return 0; }

static int run_step(void)                                /* one stage; 1 = the signal is over */
{
    struct pass *p = &R.p[R.pass];
    if (R.vk < RADE_FRAMES) {
        stage(T_VOICE, f_voice);
        p->crc = crc32_upd(p->crc, R.pcm, sizeof R.pcm); p->frames++; R.vk++;
        if (R.pass == 2) { R.pcm_n = RADE_VOICE_N; R.pcm_i = 0; }
    } else if (R.need_dec) { stage(T_DECODE, f_decode); R.need_dec = 0; R.vk = 0; }
    else {
        uint32_t n = (uint32_t)R.E->nin(R.st);
        if (R.pos + n > R.nsig) return 1;
        stage(T_DEMOD, f_demod);
        R.pos += n; p->sig = R.pos;
        if (ran & 1) R.need_dec = 1;
    }
    return 0;
}

static int play(void)                                    /* the pending voice frame to the speaker; 0 = the queue is full: next pass */
{
    int k;
    if (!R.pcm_n) return 1;
    k = apath_rx_play(R.pcm + R.pcm_i, R.pcm_n - R.pcm_i, 16000);
    if (k > 0) {
        if (!R.taken) R.under0 = apath_rx_underruns();
        R.taken += (uint32_t)k; R.pcm_i += k;
    }
    if (R.pcm_i < R.pcm_n) return 0;
    R.pcm_n = 0;
    return 1;
}

static void pass_log(int i)
{
    static const char *const nm[T_N] = { "demodulator", "decoder", "voice" };
    const struct pass *p = &R.p[i];
    uint32_t t10 = total10(p);
    log_printf("rade: pass %c (%s): %u.%u %% of the CPU, %u frames, voice CRC %08x (%s)", 'A' + i, i == 2 ? "real time" : i ? "preload" : "no preload", t10 / 10u, t10 % 10u,
               p->frames, p->crc, p->crc == RADE_CRC ? "right" : "WRONG");
    for (int t = 0; t < T_N; t++)
        log_printf("rade:   %s %u.%u %%, %u calls, max %u us, cycles %u K, instructions %u K, L1 misses %u K", nm[t], load10(p, t) / 10u, load10(p, t) % 10u, p->n[t],
                   p->max[t], p->cyc[t] / 16u, p->insn[t] / 16u, p->miss[t] / 1024u);
}

static void poll(void)
{
    uint32_t t0 = api_time_us();
    uintptr_t a0 = ((uintptr_t)__dg_arena_start + 63u) & ~(uintptr_t)63u, a1 = (uintptr_t)__dg_arena_end;
    int st, rc;
    switch (R.state) {
    case S_MOD:
        R.E = mod_get("RADE", &st);
        if (!R.E) { if (st != MOD_PENDING) end(S_FAIL, mod_why("RADE")); else if (api_time_ms() - R.t_ms > 10000u) end(S_FAIL, "module load timeout"); return; }
        if (R.E->ver != RADE_EXPORTS_VER) { end(S_FAIL, "module version"); return; }
        R.w = (uint8_t *)a0; R.state = S_WEIGHTS;
        return;
    case S_WEIGHTS: case S_SIGNAL: {
        uint8_t *dst = R.state == S_WEIGHTS ? R.w : (uint8_t *)R.sig;
        rc = mod_data_step(R.state == S_WEIGHTS ? "RADEW" : "RADESIG", dst, (uint32_t)(a1 - (uintptr_t)dst), &R.d);
        if (rc < 0) { end(S_FAIL, "the stored data is damaged or missing"); return; }
        if (!(R.d.ci & 31u)) rade_seq++;
        if (rc) return;
        if (R.state == S_WEIGHTS) {
            if (R.d.done != R.E->weight_bytes) { end(S_FAIL, "wrong weights"); return; }
            R.sig = (int16_t *)(((uintptr_t)R.w + R.d.done + 63u) & ~(uintptr_t)63u); R.state = S_SIGNAL;
        } else {
            R.nsig = R.d.done / 2u;
            R.st = (void *)(((uintptr_t)R.sig + R.d.done + 63u) & ~(uintptr_t)63u);
            if ((uintptr_t)R.st + R.E->state_bytes > a1) { end(S_FAIL, "decoder memory too small"); return; }
            pmu_init(); R.state = S_MEM;
        }
        memset(&R.d, 0, sizeof R.d);
        return; }
    case S_MEM: {                                        /* one kind a pass */
        int k = R.mem_mbs[0] != 0; uint32_t us, n = 1024u * 1024u;
        R.E->memread(R.w, n, k); us = api_time_us() - t0;
        R.mem_mbs[k] = n / (us ? us : 1u);
        if (!R.mem_mbs[k]) R.mem_mbs[k] = 1u;
        if (k) { log_printf("rade: memory read %u MB/s, with preload %u MB/s", R.mem_mbs[0], R.mem_mbs[1]); R.state = S_OPEN; }
        return; }
    case S_OPEN:
        R.E->preload(R.pass == 2 ? R.best : R.pass);
        rc = R.E->open(R.st, R.w);
        if (rc) { end(S_FAIL, "the decoder refused its weights"); return; }
        R.pos = 0; R.vk = RADE_FRAMES; R.need_dec = 0; R.pcm_n = 0; R.state = S_RUN;
        if (R.pass == 2) { apath_rx_mute(1); R.muted = 1; }
        rade_seq++;
        return;
    case S_RUN:
        do {
            if (R.pass == 2 && !play()) return;
            if (run_step()) {
                pass_log(R.pass);
                if (R.pass == 1) R.best = total10(&R.p[1]) < total10(&R.p[0]);
                if (R.pass == 2) { R.played = 1; R.gap_ms = (apath_rx_underruns() - R.under0 + 15u) / 16u; log_printf("rade: played %u ms, gaps %u ms", R.taken / 16u, R.gap_ms); end(S_DONE, ""); return; }
                R.pass++; R.state = S_OPEN;
                return;
            }
        } while (api_time_us() - t0 < SLICE_US);
        if (R.pos / SIG_HZ != R.pct_seen) { R.pct_seen = R.pos / SIG_HZ; rade_seq++; }
        return;
    default: return;
    }
}
void rade_poll(void)
{
    if (!rade_running()) return;
    if (tx_rx_busy()) { rade_stop("stopped: transmitting"); return; }
    rade_in_poll = 1; poll(); rade_in_poll = 0;
}

void rade_text(int row, char *o, int cap)
{
    const struct pass *p = &R.p[R.best];
    uint32_t t = total10(p), cyc = 0, ins = 0;
    int have = R.pass == 2 || R.state == S_DONE;         /* both measuring passes are over */
    if (row == 0) {
        switch (R.state) {
        case S_IDLE: snprintf_(o, cap, "tap: start (about 20 s)"); return;
        case S_MOD: snprintf_(o, cap, "loading"); return;
        case S_WEIGHTS: case S_SIGNAL: snprintf_(o, cap, "loading %u %%", R.d.n ? R.d.ci * 100u / R.d.n : 0u); return;
        case S_DONE: snprintf_(o, cap, "done - tap: again"); return;
        case S_FAIL: snprintf_(o, cap, "%s", R.why); return;
        default: snprintf_(o, cap, "%s %u of 3: %u s", R.pass == 2 ? "playing" : "measuring", R.pass + 1u, R.pos / SIG_HZ); return;
        }
    }
    if (!have) { snprintf_(o, cap, "-"); return; }
    for (int i = 0; i < T_N; i++) { cyc += p->cyc[i]; ins += p->insn[i] >> 7; }
    if (row == 1) snprintf_(o, cap, "%u.%u %% (max %u ms)", t / 10u, t % 10u, (p->max[T_DECODE] + 999u) / 1000u);
    else if (row == 2) snprintf_(o, cap, "%u.%u + %u.%u + %u.%u %%", load10(p, 0) / 10u, load10(p, 0) % 10u, load10(p, 1) / 10u, load10(p, 1) % 10u, load10(p, 2) / 10u, load10(p, 2) % 10u);
    else if (row == 3) {
        uint32_t cpi = ins ? cyc / ins * 100u / 128u : 0u;   /* cycles per instruction x 100 */
        snprintf_(o, cap, "%u / %u MB/s, %u.%u%u c/i", R.mem_mbs[0], R.mem_mbs[1], cpi / 100u, cpi / 10u % 10u, cpi % 10u);
    } else if (R.played) snprintf_(o, cap, "%s, gaps %u ms", R.p[0].crc == RADE_CRC && R.p[1].crc == RADE_CRC && R.p[2].crc == RADE_CRC ? "right" : "WRONG", R.gap_ms);
    else snprintf_(o, cap, "%s", R.p[0].crc == RADE_CRC && R.p[1].crc == RADE_CRC ? "right" : "WRONG");
}

int rade_console(const char *a, char *o, int cap)
{
    char t[5][48];
    while (*a == ' ') a++;
    if (!strcmp(a, "start")) return snprintf_(o, cap, rade_start() ? "rade: refused" : "rade: started");
    if (!strcmp(a, "stop")) { rade_stop("stopped"); return snprintf_(o, cap, "rade: stopped"); }
    for (int i = 0; i < 5; i++) rade_text(i, t[i], sizeof t[i]);
    return snprintf_(o, cap, "rade: %s | load %s | parts (demodulator + decoder + voice) %s | memory %s | voice %s, played %u ms | crc %08x %08x %08x", t[0], t[1], t[2], t[3], t[4],
                     R.taken / 16u, R.p[0].crc, R.p[1].crc, R.p[2].crc);
}
