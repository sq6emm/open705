/*
 * Standalone runner for the SHARC core (qemu-machine/src/sharc_core.c + sharc_iop.c).
 *
 *   sharc_run [-n insns] [-t ntrace] [-T from_insn] [-q] (--image dsp.image.bin | --prog test.bin)
 *
 * --image: IC-705 dsp.image.bin; region 1 at 0x40000 (8-byte tag, then bit-reversed u32 stream)
 *          is loaded HLE through sharc_boot_blocks() and started at the RSTI vector.
 * --prog:  test program from tools/sharc/sasm.py (header "SHT1", then load records), started at
 *          its entry; at the end the registers are printed for the test scripts.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#define _GNU_SOURCE
#include "sharc_core.h"
#include "sharc_iop.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>
#include <signal.h>
#include <sys/time.h>
#include <ucontext.h>

/* --sprof FILE: SIGPROF sampler (every 50 us of CPU time) writing the interrupted RIPs, for
 * tools/sharc/sprof.py (no perf on the build host) */
static uint64_t *sprof_buf;
static size_t sprof_n, sprof_cap;
static void sprof_handler(int sig, siginfo_t *si, void *uc_)
{
    (void)sig; (void)si;
#if defined(__x86_64__)
    ucontext_t *uc = uc_;
    if (sprof_n < sprof_cap) sprof_buf[sprof_n++] = (uint64_t)uc->uc_mcontext.gregs[REG_RIP];
#else
    (void)uc_;
#endif
}
static void sprof_start(void)
{
    sprof_cap = 1 << 22;
    sprof_buf = malloc(sprof_cap * 8);
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = sprof_handler;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigaction(SIGPROF, &sa, NULL);
    struct itimerval it = { { 0, 50 }, { 0, 50 } };
    setitimer(ITIMER_PROF, &it, NULL);
}
static void sprof_stop(const char *fn)
{
    struct itimerval it = { { 0, 0 }, { 0, 0 } };
    setitimer(ITIMER_PROF, &it, NULL);
    FILE *f = fopen(fn, "w");
    extern char __executable_start;
    fprintf(f, "base %llx\n", (unsigned long long)(uintptr_t)&__executable_start);
    for (size_t k = 0; k < sprof_n; k++) fprintf(f, "%llx\n", (unsigned long long)sprof_buf[k]);
    fclose(f);
}

int sharc_core_aot_gen(SharcCore *c, const uint32_t *prof, double cover, int maxlen, FILE *f);
void sharc_core_tail_mix(SharcCore *c, const uint32_t *prof, FILE *f);
#pragma weak sharc_core_tail_mix
#pragma weak sharc_core_aot_gen          /* absent in older cores (ref_check.sh builds one) */
void sharc_core_aot_blkstat(FILE *f);
#pragma weak sharc_core_aot_blkstat      /* only in -DSHARC_AOT_BLKSTAT builds */

static int cmp_desc_u32(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? 1 : x > y ? -1 : 0;
}
#include "sharc_scif.h"
#ifdef SHARC_HWC
#include "hwc.h"
#endif

static uint32_t rev32(uint32_t x)
{
    x = ((x >> 1) & 0x55555555u) | ((x & 0x55555555u) << 1);
    x = ((x >> 2) & 0x33333333u) | ((x & 0x33333333u) << 2);
    x = ((x >> 4) & 0x0F0F0F0Fu) | ((x & 0x0F0F0F0Fu) << 4);
    x = ((x >> 8) & 0x00FF00FFu) | ((x & 0x00FF00FFu) << 8);
    return (x >> 16) | (x << 16);
}

static uint8_t *slurp(const char *fn, size_t *len)
{
    FILE *f = fopen(fn, "rb");
    if (!f) { perror(fn); exit(1); }
    fseek(f, 0, SEEK_END);
    *len = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc(*len);
    if (fread(b, 1, *len, f) != *len) { perror("read"); exit(1); }
    fclose(f);
    return b;
}

/* --tone HZ:DBFS : complex tone on DFR_RXIF (SPORT4 A, I/Q in L/R); TX streams are measured */
static double tone_hz, tone_amp;
static bool tone_all;
static int tone_sp = -1;
static int tone_lr = -1;     /* --tone-lr 0/1: only the L / R slot of --tone-on */     /* --tone-on N: sport*2+ch instead of SPORT4 A */
static uint64_t tone_n;
static double tx_sum2[16], tx_last[16], tx_sum2_lr[16][2];
static uint64_t tx_cnt[16];
static uint32_t tx_snap[16][64];

/* --scope OFF_HZ:DBFS:SPAN_KHZ[:swap] : a tone on the scope IF (sharc_scif.h), the CPU's scope
 * commands appended, the DSP's DCX_FMT R packets decoded like the CPU (FUN_201204d8) */
static bool scope_on, scope_swap;
static uint32_t extra_cmds[32];
static int n_extra;
static double scope_off, scope_amp;
static unsigned scope_span = 50;
static SharcScif scif;
static uint32_t scif_w[3];
static int scif_lr[2];
static uint64_t scif_tn;
static unsigned sw_pts[476], sw_n, sw_count, sw_seq;
static int sw_pos = -1;
static uint64_t sw_hdr_words, sw_data_words;

static void scope_render(void *opaque, double t0, double fs, int n, double *xy)
{
    for (int k = 0; k < n; k++) {
        double ph = 2 * M_PI * scope_off * (t0 + k / fs);
        double re = scope_amp * cos(ph), im = scope_amp * sin(ph);
        /* a little noise so the floor is visible */
        re += 1e-5 * ((rand() / (double)RAND_MAX) - 0.5);
        im += 1e-5 * ((rand() / (double)RAND_MAX) - 0.5);
        xy[2 * k] = scope_swap ? im : re;          /* I, Q (sharc_scif.h packs x = Q, y = I) */
        xy[2 * k + 1] = scope_swap ? re : im;
    }
}

static void scope_fmt_word(uint32_t w)
{
    if ((w >> 30) == 1) {
        sw_hdr_words++;
        sw_seq = (w >> 16) & 0xf;
        if (((w >> 8) & 0xff) == 1) { sw_pos = 0; }
        return;
    }
    if ((w >> 30) == 2 && sw_pos >= 0) {
        sw_data_words++;
        sw_pts[2 * sw_pos] = (w >> 8) & 0x1ff;
        sw_pts[2 * sw_pos + 1] = (w >> 17) & 0x1ff;
        if (++sw_pos == 238) {
            sw_count++;
            sw_pos = -1;
            if (sw_count % 10 == 1) {
                unsigned best = 0, bi = 0;
                for (int i = 0; i < 475; i++) if (sw_pts[i] > best) { best = sw_pts[i]; bi = i; }
                printf("SWEEP %u seq %u: peak %u at point %u; pts[0,100,237,300,474] %u %u %u %u %u\n", sw_count, sw_seq, best, bi,
                       sw_pts[0], sw_pts[100], sw_pts[237], sw_pts[300], sw_pts[474]);
            }
        }
    }
}

/* --ak: the board's AK4951 codecs IC251 / IC301 (qemu-machine/src/ak4951.c) on DAX_DET1/2,
 * DAR_MIC1/2, both TWI buses and the PDN lines FLAG11/12, as in QEMU (sharc.c). Optional: the
 * build scripts that do not link ak4951.c get none (weak symbols).
 *   --ain CODEC:PIN:HZ:VPEAK   a tone on an analog pin (CODEC 251 / 301, PIN LIN1..RIN3; HZ 0 =
 *                              DC), VPEAK volts at the pin; several add up
 *   --akwin NAME:CODEC:REG=VAL:FROM:TO   output statistics of that codec (volts at HPL, HPR, pin
 *                              19 SPN/ROUT, pin 20 SPP/LOUT) over the frames FROM .. TO-1 after the
 *                              first write of VAL to register REG (hex); REG=VAL "*" = from frame 0
 * At the end: "AKWIN NAME PIN n N rms R mean M min A max B" and "AKREG IC251 00..4f: ..". */
#include "ak4951.h"
#pragma weak akb_init
#pragma weak akb_sport_tx
#pragma weak akb_sport_rx
#pragma weak akb_twi_byte
#pragma weak akb_flags
#pragma weak ak4951_read
static bool ak_on;
static int straps = 3;                      /* (open705 26A) the board straps FLAG11 / FLAG12: 3 = both AK4951 (the service manual) */
static AkBoard akb;
static struct { int codec, pin; double hz, amp; } ak_tone[8];
static int ak_ntone;
static uint64_t ak_frm[2];
static struct {
    char name[32];
    int codec, reg, val;
    int64_t from, to, anchor;
    double n, sum[AK_NAOUT], sum2[AK_NAOUT], mn[AK_NAOUT], mx[AK_NAOUT];
} akw[16];
static int nakw;

static void ak_ain(void *o, int k, double ain[AK_NAIN])
{
    uint64_t f = ak_frm[k]++;
    for (int t = 0; t < ak_ntone; t++) {
        if (ak_tone[t].codec == k) {
            ain[ak_tone[t].pin] += ak_tone[t].amp *
                                   (ak_tone[t].hz ? sin(2 * M_PI * ak_tone[t].hz * f / 48000.0) : 1.0);
        }
    }
}

static void ak_aout(void *o, int k, const double v[AK_NAOUT])
{
    for (int w = 0; w < nakw; w++) {
        int64_t rel = akb.c[k].now - akw[w].anchor;
        if (akw[w].codec != k || akw[w].anchor < 0 || rel < akw[w].from || rel >= akw[w].to) continue;
        for (int p = 0; p < AK_NAOUT; p++) {
            if (akw[w].n == 0 || v[p] < akw[w].mn[p]) akw[w].mn[p] = v[p];
            if (akw[w].n == 0 || v[p] > akw[w].mx[p]) akw[w].mx[p] = v[p];
            akw[w].sum[p] += v[p];
            akw[w].sum2[p] += v[p] * v[p];
        }
        akw[w].n++;
    }
}

static void ak_onwrite(void *o, AK4951 *a, int reg, uint8_t val)
{
    int k = a == &akb.c[1];
    for (int w = 0; w < nakw; w++) {
        if (akw[w].codec == k && akw[w].anchor < 0 && akw[w].reg == reg && akw[w].val == val) {
            akw[w].anchor = a->now;
        }
    }
}

static void ak_logmsg(void *o, const char *m)
{
    printf("AKLOG %s\n", m);
}

static bool run_twi_byte(void *o, int bus, int addr, int phase, bool rd, uint8_t *val)
{
    return akb_twi_byte(&akb, bus, addr, phase, rd, val);
}

static void run_flags_changed(void *o, uint32_t flags)
{
    akb_flags(&akb, flags);
}

static bool run_sport_rx(void *opaque, int sp, int ch, uint32_t *w)
{
    if (ak_on && akb_sport_rx(&akb, sp * 2 + ch, w)) {
        return true;
    }
    if (scope_on && ((sp == 3 && ch == 0) || (sp == 4 && ch == 1))) {
        int i = sp == 3 ? 0 : 1;
        int lr = scif_lr[i]++ & 1;
        if (i == 0 && lr == 0) scif_frame(&scif, scif_w);
        *w = i == 0 ? scif_w[lr] : (lr ? scif_w[2] : 0);
        scif_tn++;
        return true;
    }
    static unsigned slot_n[16];
    unsigned slot = slot_n[sp * 2 + ch]++ & 1;
    if (tone_lr >= 0 && (sp * 2 + ch == tone_sp) && (int)slot != tone_lr) {
        *w = 0;
        return true;
    }
    if ((tone_all || (tone_sp < 0 ? (sp == 4 && ch == 0) : (sp * 2 + ch == tone_sp))) && tone_amp > 0) {
        uint64_t k = tone_n / 2;
        double ph = 2 * M_PI * tone_hz * k / 48000.0;
        double v = tone_amp * ((tone_n & 1) ? cos(ph) : sin(ph));   /* L = Q, R = I */
        tone_n++;
        *w = (uint32_t)(int32_t)(v * 2147483648.0) & 0xFFFFFF00u;
        return true;
    }
    return false;
}

/* --txdump NET:FILE: every word the board net NET (sp*2+ch) receives, as int32 LE (L/R
 * interleaved), for offline analysis of a program's output (tools/sharc/examples) */
static int txdump_net = -1;
static FILE *txdump_f;

static void run_sport_tx(void *opaque, int sp, int ch, uint32_t w)
{
    int i = sp * 2 + ch;
    double v = (int32_t)(w & 0xFFFFFF00u) / 2147483648.0;
    if (i == txdump_net && txdump_f) fwrite(&w, 4, 1, txdump_f);
    if (ak_on) akb_sport_tx(&akb, i, w);
    if (scope_on && sp == 6 && ch == 1 && (tx_cnt[i] & 1)) scope_fmt_word(w);
    if (tx_cnt[i] < 64) tx_snap[i][tx_cnt[i]] = w;
    tx_sum2_lr[i][tx_cnt[i] & 1] += v * v;
    tx_cnt[i]++;
    tx_sum2[i] += v * v;
    tx_last[i] = v;
}

/* bare-metal test stimulus (tools/sharc/sharc_hw.py): --feed NET:w,w,.. queues words for a board
 * net (Icom slot sp*2+ch), --at CYCLE:psvs:L | CYCLE:flag:N:L (AMI flag input) |
 * CYCLE:pin:N:L (dedicated FLAG0-3 ball, IRQ2-0) | CYCLE:spis:HEXWORD (one word into the SPI
 * slave, wire order) | CYCLE:uart:BYTE applies a pin or
 * UART event at that core cycle, --wait keeps a --prog run going while it idles with
 * interrupts enabled (the run ends at -n cycles or in IDLE with IRPTEN off) */
#pragma weak sharc_iop_psvs          /* absent in older IOPs (ref_check.sh with a reference IOP) */
#pragma weak sharc_iop_uart_rx
#pragma weak sharc_iop_set_flag_pin
#define SR_MAXAT 64
static struct { uint64_t cyc; int kind, a, b; } sr_at[SR_MAXAT];
static int sr_nat, sr_atpos;
static bool sr_wait;

static void sr_apply_at(SharcCore *c, SharcIop *iop)
{
    while (sr_atpos < sr_nat && sr_at[sr_atpos].cyc <= c->cycles) {
        int k = sr_atpos++;
        if (sr_at[k].kind == 0) { sharc_iop_set_flag_in(iop, 0, sr_at[k].a); if (sharc_iop_psvs) sharc_iop_psvs(iop, sr_at[k].a); }
        else if (sr_at[k].kind == 1) sharc_iop_set_flag_in(iop, sr_at[k].a, sr_at[k].b);
        else if (sr_at[k].kind == 3) { if (sharc_iop_set_flag_pin) sharc_iop_set_flag_pin(iop, sr_at[k].a, sr_at[k].b); }
        else if (sr_at[k].kind == 4) sharc_iop_spi_slave_word(iop, (uint32_t)sr_at[k].a);
        else if (sharc_iop_uart_rx) sharc_iop_uart_rx(iop, (uint32_t)sr_at[k].a);
    }
}

static void dump_regs(SharcCore *c)
{
    for (int k = 0; k < 16; k++) printf("R%d=%08x%s", k, c->r[0][k], (k % 8 == 7) ? "\n" : " ");
    for (int k = 0; k < 16; k++) printf("S%d=%08x%s", k, c->r[1][k], (k % 8 == 7) ? "\n" : " ");
    for (int k = 0; k < 16; k++) printf("I%d=%08x%s", k, c->i[k], (k % 8 == 7) ? "\n" : " ");
    for (int k = 0; k < 16; k++) printf("M%d=%08x%s", k, c->m[k], (k % 8 == 7) ? "\n" : " ");
    printf("ASTATX=%08x ASTATY=%08x STKYX=%08x STKYY=%08x MODE1=%08x MODE2=%08x\n",
           sharc_get_ureg(c, 0x76), sharc_get_ureg(c, 0x77), c->stky[0], c->stky[1], c->mode1, c->mode2);
    printf("IRPTL=%08x IMASK=%08x IMASKP=%08x LIRPTL=%08x PC=%06x PCSP=%d LSP=%d SSP=%d LCNTR=%08x CURLCNTR=%08x\n",
           c->irptl, c->imask, c->imaskp, c->lirptl, c->pc, c->pcsp, c->lsp, c->ssp, c->lcntr, c->curlcntr);
    printf("MRF=%04x%016llx MRB=%04x%016llx MSF=%04x%016llx PX=%016llx USTAT1=%08x\n",
           c->mrf2[0], (unsigned long long)c->mrf[0], c->mrb2[0], (unsigned long long)c->mrb[0],
           c->mrf2[1], (unsigned long long)c->mrf[1], (unsigned long long)c->px, c->ustat[0]);
    printf("CYCLES=%llu INSNS=%llu UNIMPL=%u\n", (unsigned long long)c->cycles,
           (unsigned long long)c->insns, c->unimpl_count);
}

/* (v04) --stall P:MAX: after a run slice, with probability 1/P the core is frozen 1..MAX cycles while the peripherals run on (late
 * service / a chip slower than this model); also in the cosim loop (src/pin_hook.h cs_run_to) */
long sr_stall_p, sr_stall_max;
unsigned long long sr_stall_rng = 0xD1B54A32D192ED03ull, sr_stall_n, sr_stall_cyc;
/* (25K) --slow PCT: a chip PCT % slower than this model, deterministically: after every run slice of r cycles the core is frozen
 * r x PCT / 100 more cycles while the peripherals run on (EMUCLK counts them, as the chip's does). Radio 20261215v04: the longest
 * transmit frame pass (E6B) 4057 cycles against 2061..2396 in the model (cosim txpoll): about 70..100 %. In the cosim loop only
 * between the script's `stall on` / `stall off` (src/pin_hook.h cs_run_to), like --stall */
long sr_slow_pct;
unsigned long long sr_slow_acc, sr_slow_cyc;

int main(int argc, char **argv)
{
    uint64_t n = 1000000;
    long ntrace = 0, trace_from = 0;
    uint32_t trace_pc = 0;
    long trace_hit = 1;
    const char *image = NULL, *prog = NULL, *dumpmem = NULL, *memdump = NULL;
    bool rom_boot = false;
    uint32_t stop_pc = 0;
    const uint8_t *rb_img = NULL;           /* --rom-boot: the stream the host shifts in */
    bool quiet = false, first = false, ring = false, cpu = false, prof = false, tailmix = false;
    const char *pclist = NULL, *dwlist = NULL, *sprof = NULL;
    int flag0 = -1;
    bool flagpins = true, spib_cs_word = false;
    const char *feed[16];
    int nfeed = 0;
    const char *aot_out = NULL;
    const char *profin[8];
    int nprofin = 0;
    double aot_cover = 0.95;
    long jitter = -1;
    bool kick = false;
    uint64_t jit_rng = 0;
    for (int a = 1; a < argc; a++) {
        if (!strcmp(argv[a], "-n")) n = strtoull(argv[++a], NULL, 0);
        else if (!strcmp(argv[a], "-t")) ntrace = strtol(argv[++a], NULL, 0);
        else if (!strcmp(argv[a], "-T")) trace_from = strtol(argv[++a], NULL, 0);
        else if (!strcmp(argv[a], "-q")) quiet = true;
        else if (!strcmp(argv[a], "-R")) ring = true;
        else if (!strcmp(argv[a], "--cpu")) cpu = true;
        else if (!strcmp(argv[a], "-H")) trace_hit = strtol(argv[++a], NULL, 0);
        else if (!strcmp(argv[a], "-P")) { trace_pc = strtoul(argv[++a], NULL, 0); trace_from = 1L << 60; }
        else if (!strcmp(argv[a], "-F")) { first = true; ntrace = 1L << 40; }
        else if (!strcmp(argv[a], "--image")) image = argv[++a];
        else if (!strcmp(argv[a], "--prog")) prog = argv[++a];
        else if (!strcmp(argv[a], "--dump")) dumpmem = argv[++a];
        /* --rom-boot: SPI-slave boot (the ROM's set-up, the kernel from the stream, words at the
         * CPU's RSPI4 rate); --stop-pc X: single-step until PC X; --memdump F: all internal
         * memory (raw shorts) to F at the end. With --stop-pc: SR_RBPACE=1 (the host waits while
         * the slave cannot take a word), SR_STOPRING=1 (the last 48 instructions), SR_STEPTRACE=N
         * (the first N), SR_PCTRACE=lo:hi:n (n instructions in [lo, hi)), SR_WATCH48=pc:addr
         * (the 48-bit word at addr around each execution of pc) */
        else if (!strcmp(argv[a], "--rom-boot")) rom_boot = true;
        else if (!strcmp(argv[a], "--wait")) sr_wait = true;
        else if (!strcmp(argv[a], "--at") && sr_nat < SR_MAXAT) {
            char *e3, *q = argv[++a];
            sr_at[sr_nat].cyc = strtoull(q, &e3, 0);
            if (!strncmp(e3, ":psvs:", 6)) { sr_at[sr_nat].kind = 0; sr_at[sr_nat].a = atoi(e3 + 6); }
            else if (!strncmp(e3, ":flag:", 6)) { sr_at[sr_nat].kind = 1; sr_at[sr_nat].a = strtol(e3 + 6, &e3, 0); sr_at[sr_nat].b = atoi(e3 + 1); }
            else if (!strncmp(e3, ":spis:", 6)) { sr_at[sr_nat].kind = 4; sr_at[sr_nat].a = (int)strtoul(e3 + 6, NULL, 16); }
            else if (!strncmp(e3, ":pin:", 5)) { sr_at[sr_nat].kind = 3; sr_at[sr_nat].a = strtol(e3 + 5, &e3, 0); sr_at[sr_nat].b = atoi(e3 + 1); }
            else if (!strncmp(e3, ":uart:", 6)) { sr_at[sr_nat].kind = 2; sr_at[sr_nat].a = strtol(e3 + 6, NULL, 0); }
            else { fprintf(stderr, "bad --at %s\n", q); return 2; }
            sr_nat++;
        }
        else if (!strcmp(argv[a], "--feed")) { if (nfeed < 16) feed[nfeed++] = argv[++a]; else a++; }
        else if (!strcmp(argv[a], "--ak")) ak_on = true;
        else if (!strcmp(argv[a], "--straps")) straps = (int)strtol(argv[++a], NULL, 0) & 3;   /* (open705 26A) bit 0 FLAG11, bit 1 FLAG12 */
        else if (!strcmp(argv[a], "--ain") && ak_ntone < 8) {
            static const char *pins[AK_NAIN] = { "LIN1", "RIN1", "LIN2", "RIN2", "LIN3", "RIN3" };
            char pin[8] = "";
            int cod = 0;
            double hz = 0, amp = 0;
            if (sscanf(argv[++a], "%d:%7[A-Z0-9]:%lf:%lf", &cod, pin, &hz, &amp) != 4) { fprintf(stderr, "bad --ain\n"); return 2; }
            ak_tone[ak_ntone].codec = cod == 301;
            ak_tone[ak_ntone].pin = -1;
            for (int p = 0; p < AK_NAIN; p++) if (!strcmp(pin, pins[p])) ak_tone[ak_ntone].pin = p;
            if (ak_tone[ak_ntone].pin < 0) { fprintf(stderr, "bad --ain pin %s\n", pin); return 2; }
            ak_tone[ak_ntone].hz = hz;
            ak_tone[ak_ntone].amp = amp;
            ak_ntone++;
            ak_on = true;
        }
        else if (!strcmp(argv[a], "--akwin") && nakw < 16) {
            char *q = argv[++a], *e2 = strchr(q, ':');
            int cod;
            if (!e2 || e2 - q >= 32) { fprintf(stderr, "bad --akwin\n"); return 2; }
            memcpy(akw[nakw].name, q, e2 - q);
            cod = strtol(e2 + 1, &e2, 10);
            akw[nakw].codec = cod == 301;
            if (e2[0] == ':' && e2[1] == '*') { akw[nakw].anchor = 0; akw[nakw].reg = -1; e2 += 2; }
            else {
                akw[nakw].reg = strtol(e2 + 1, &e2, 16);
                akw[nakw].val = strtol(e2 + 1, &e2, 16);
                akw[nakw].anchor = -1;
            }
            akw[nakw].from = strtoll(e2 + 1, &e2, 0);
            akw[nakw].to = strtoll(e2 + 1, &e2, 0);
            nakw++;
            ak_on = true;
        }
        else if (!strcmp(argv[a], "--stop-pc")) stop_pc = strtoul(argv[++a], NULL, 0);
        else if (!strcmp(argv[a], "--memdump")) memdump = argv[++a];
        else if (!strcmp(argv[a], "--prof")) prof = true;
        else if (!strcmp(argv[a], "--tailmix")) { tailmix = true; prof = true; }
        else if (!strcmp(argv[a], "--prof-in")) { if (nprofin < 8) profin[nprofin++] = argv[++a]; else a++; }
        else if (!strcmp(argv[a], "--aot-gen")) { aot_out = argv[++a]; aot_cover = atof(argv[++a]); prof = true; }
        else if (!strcmp(argv[a], "--kick")) kick = true;
        else if (!strcmp(argv[a], "--slow")) { sr_slow_pct = atol(argv[++a]); if (sr_slow_pct <= 0) { fprintf(stderr, "bad --slow\n"); return 2; } }
        else if (!strcmp(argv[a], "--stall-seed")) {   /* (25W) another stall sequence: the default one is seed 0 */
            unsigned long long sd = strtoull(argv[++a], NULL, 0);
            sr_stall_rng = 0xD1B54A32D192ED03ull ^ (sd * 0x9E3779B97F4A7C15ull);
            if (!sr_stall_rng) sr_stall_rng = 1;
        }
        else if (!strcmp(argv[a], "--stall")) { if (sscanf(argv[++a], "%ld:%ld", &sr_stall_p, &sr_stall_max) != 2 || sr_stall_p <= 0 || sr_stall_max <= 0) { fprintf(stderr, "bad --stall\n"); return 2; } }
        else if (!strcmp(argv[a], "--jitter")) { jitter = atol(argv[++a]); jit_rng = 0x9E3779B97F4A7C15ull ^ (uint64_t)jitter; }
        else if (!strcmp(argv[a], "--sprof")) sprof = argv[++a];
        else if (!strcmp(argv[a], "--pc")) pclist = argv[++a];
        else if (!strcmp(argv[a], "--dw")) dwlist = argv[++a];
        else if (!strcmp(argv[a], "--flag0")) flag0 = atoi(argv[++a]);
        else if (!strcmp(argv[a], "--no-flagpins")) flagpins = false;
        else if (!strcmp(argv[a], "--spib-cs-word")) spib_cs_word = true;
        else if (!strcmp(argv[a], "--txdump")) {
            char *e4;
            txdump_net = strtol(argv[++a], &e4, 0);
            txdump_f = *e4 == ':' ? fopen(e4 + 1, "wb") : NULL;
        }
        else if (!strcmp(argv[a], "--tone-all")) tone_all = true;
        else if (!strcmp(argv[a], "--tone-on")) tone_sp = atoi(argv[++a]);
        else if (!strcmp(argv[a], "--tone-lr")) tone_lr = atoi(argv[++a]);
        else if (!strcmp(argv[a], "--watch-halt")) { extern bool sharc_watch_halt; sharc_watch_halt = true; }
        else if (!strcmp(argv[a], "--watch")) { extern uint32_t sharc_watch_lo, sharc_watch_hi; char *e3; sharc_watch_lo = strtoul(argv[++a], &e3, 16); sharc_watch_hi = strtoul(e3 + 1, NULL, 16); }
        else if (!strcmp(argv[a], "--cmds")) {
            char *q = argv[++a];
            while (*q && n_extra < 32) {
                extra_cmds[n_extra++] = strtoul(q, &q, 16);
                if (*q == ',') q++;
            }
        }
        else if (!strcmp(argv[a], "--scope")) {
            char *e2;
            scope_on = true;
            scope_off = strtod(argv[++a], &e2);
            scope_amp = pow(10, strtod(e2 + 1, &e2) / 20);
            if (*e2 == ':') scope_span = strtoul(e2 + 1, &e2, 0);
            if (*e2 == ':') scope_swap = atoi(e2 + 1);
            scif.render = scope_render;
            scif.fs = scif_fs_for_span(scope_span);
            scif_init(&scif, 0);
        }
        else if (!strcmp(argv[a], "--tone")) { char *e2; tone_hz = strtod(argv[++a], &e2); tone_amp = pow(10, strtod(e2 + 1, NULL) / 20); }
        else { fprintf(stderr, "bad arg %s\n", argv[a]); return 2; }
    }
    static SharcCore core;
    static SharcIop iop;
    SharcCore *c = &core;
    if (prof || pclist) {
        /* profiling is enabled after sharc_core_init below */
    }
    sharc_core_init(c);
    {   /* (24C) SR_RAMFILL=hex: the data RAM of blocks 1..3 as silicon leaves it after power-up (not zero) before the program loads:
         * every word the loader does not write holds this pattern (e.g. 7FC00000 = a NaN), so a program that reads memory it never
         * wrote fails here as on the radio (the model's RAM otherwise starts at zero) */
        const char *e = getenv("SR_RAMFILL");
        if (e && *e) {
            uint32_t v = (uint32_t)strtoul(e, NULL, 16);
            static const uint32_t rg[][2] = { { 0xB2000, 0xBA000 }, { 0xC0000, 0xC4000 }, { 0xE0000, 0xE3FE8 } };
            for (unsigned k = 0; k < 3; k++)
                for (uint32_t a = rg[k][0]; a < rg[k][1]; a++) sharc_mem_write32(c, a, v);
        }
    }
    if (prof || pclist) c->prof = calloc(0x200000, 4);
#ifdef SHARC_HAS_PROF_SIMD
    if (prof || pclist) c->prof_simd = calloc(0x200000, 4);
#endif
    sharc_iop_init(&iop, c);
    iop.verbose = !quiet;
    iop.host.sport_rx = run_sport_rx;
    iop.host.sport_tx = run_sport_tx;
    if (ak_on) {
        if (!akb_init) { fprintf(stderr, "--ak: built without ak4951.c\n"); return 2; }
        akb_init(&akb, &iop);
        akb.ain = ak_ain;
        akb.aout = ak_aout;
        for (int k = 0; k < 2; k++) {
            akb.c[k].log = ak_logmsg;
            akb.c[k].on_write = ak_onwrite;
            akb.c[k].ti18 = !(straps & (k ? 2 : 1));     /* (open705 26A) a low strap = ICOM's 0x18 codec (IC251 = c[0], IC301 = c[1]) */
        }
        iop.host.twi_byte = run_twi_byte;
        iop.host.flags_changed = run_flags_changed;
    }
    uint32_t entry = 0;

    if (image) {
        size_t len;
        uint8_t *b = slurp(image, &len);
        if (len < 0x80000) { fprintf(stderr, "image too small\n"); return 1; }
        unsigned nw = (0x40000 - 8) / 4;
        uint32_t *w = malloc(nw * 4);
        for (unsigned k = 0; k < nw; k++) {
            const uint8_t *p = b + 0x40008 + 4 * k;
            w[k] = rev32(((uint32_t)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]);
        }
        iop.spi_flash = b;
        iop.spi_flash_len = len;
        if (rom_boot) {
            rb_img = b;
            entry = 0x8C004;
        } else {
            int nb = sharc_boot_blocks(c, w, nw, &entry);
            printf("boot: %d blocks, entry %06x\n", nb, entry);
            if (nb < 0) return 1;
        }
    } else if (prog) {
        size_t len;
        uint8_t *b = slurp(prog, &len);
        if (len < 8 || memcmp(b, "SHT1", 4)) { fprintf(stderr, "not a SHT1 file\n"); return 1; }
        size_t p = 4;
        entry = b[p] | (b[p + 1] << 8) | (b[p + 2] << 16) | ((uint32_t)b[p + 3] << 24);
        p += 4;
#ifdef SHARC_HAS_ANOM
        c->ext_write = true;                    /* a loader (anomaly 15000024) */
#endif
        while (p + 12 <= len) {
            uint32_t kind = b[p] | (b[p + 1] << 8) | (b[p + 2] << 16) | ((uint32_t)b[p + 3] << 24);
            uint32_t addr = b[p + 4] | (b[p + 5] << 8) | (b[p + 6] << 16) | ((uint32_t)b[p + 7] << 24);
            uint32_t cnt = b[p + 8] | (b[p + 9] << 8) | (b[p + 10] << 16) | ((uint32_t)b[p + 11] << 24);
            p += 12;
            for (uint32_t k = 0; k < cnt; k++) {
                if (kind == 48) {
                    uint64_t v = 0;
                    for (int q = 0; q < 6; q++) v |= (uint64_t)b[p + q] << (8 * q);
                    sharc_mem_write48(c, addr + k, v);
                    p += 6;
                } else if (kind == 16) {
                    sharc_mem_write16(c, addr + k, b[p] | (b[p + 1] << 8));
                    p += 2;
                } else {
                    sharc_mem_write32(c, addr + k, b[p] | (b[p + 1] << 8) | (b[p + 2] << 16) | ((uint32_t)b[p + 3] << 24));
                    p += 4;
                }
            }
        }
#ifdef SHARC_HAS_ANOM
        c->ext_write = false;
#endif
    } else {
        fprintf(stderr, "need --image or --prog\n");
        return 2;
    }
    sharc_core_reset(c, entry);
    sharc_iop_reset(&iop);
    /* FLAGS pin model of the IC-705 board (sharc_core.c FLAGS write; --no-flagpins = the old stored-value model): every flag
     * is an input after reset and reads its pin. Levels while the DSP does not drive a pin: the AMI balls DATA15-0 / ADDR23-0
     * that carry FLAG15-0 (EPDATA = 011) have internal pull-ups [D ADSP-21478 data sheet rev. E table 11: "ADDR23-0 I/O/T
     * (ipu)", "DATA15-0 I/O/T (ipu)"]; on top: HSK0 (DATA2, ball A13) R331 220 k and HSK1 (DATA1, A12) R332 220 k to the
     * rail [C SM p81 crops 410 250 60 100 and 960 470 130 110]; AFOS (FLAG13 = ADDR5, ball E3) R204 4.7 k to GND [C SM p81
     * crop 140 380 110 60] = low. PSVS (FLAG0) and the codec straps (FLAG11 / 12) are set below. */
    /* the CPU link's DSPCS framing (sharc_iop.c sharc_iop_spib_byte); SHARC_SPIB_CS_WORD=1 = --spib-cs-word, for the example
     * programs dsp_min / dsp_radio (tools/sharc/examples/ic705_dsp.inc: 32-bit SPIB words, which the radio's link cannot carry) */
    { const char *e = getenv("SHARC_SPIB_CS_WORD"); if (e && *e == '1') spib_cs_word = true; }
    iop.spib_cs_word = spib_cs_word;
    if (flagpins) {
        c->flags_pins = true;
        c->flags_ext = 0x55555555u & ~(1u << 26);
        c->flags = c->flags_ext;
    }
    if (flag0 >= 0) sharc_iop_set_flag_in(&iop, 0, flag0);
    sharc_iop_set_flag_in(&iop, 11, straps & 1);     /* straps: AK4951 codecs fitted (as sharc.c); (open705 26A) --straps 0..3 */
    sharc_iop_set_flag_in(&iop, 12, (straps >> 1) & 1);
    for (int k = 0; k < nfeed; k++) {
        char *e3;
        int net = strtol(feed[k], &e3, 0);
        while (*e3 == ':' || *e3 == ',') {
            uint32_t w = strtoul(e3 + 1, &e3, 16);
            sharc_iop_sport_rx(&iop, net >> 1, net & 1, w);
        }
    }
    sr_apply_at(c, &iop);
#ifdef SHARC_HAS_AOT_STATS
    if (rb_img) {
        /* as sharc.c: the boot ROM's state, then the region-1 stream one word per 1.92 us (RSPI4
         * at 16.67 MHz: 471 CCLK), wire order, from cycle 1000 on */
        sharc_iop_boot_spi_slave(&iop);
        c->imask |= 1u << SH_INT_P1;
        c->mode1 |= M1_IRPTEN;
        c->idle = true;
        c->irq_dirty = true;
    }
#endif
    if (stop_pc) {
        uint64_t k = 0, nextw = 1000;
        unsigned wi = 0;
        /* the last 48 instructions before the stop (printed with SR_STOPRING) */
        static uint32_t sr_pc[48], sr_i8[48], sr_db[48];
        static uint64_t sr_op[48], sr_px[48], sr_cy[48];
        unsigned sr_n = 0;
        while (c->pc != stop_pc && k < n && !c->halted) {
            /* SR_RBPACE: a host that waits while the slave cannot take a word (functional check
             * of the kernel path; the CPU's RSPI4 does not wait) */
            static int pace = -1;
            if (pace < 0) pace = getenv("SR_RBPACE") != NULL;
#ifdef SHARC_HAS_AOT_STATS
            bool can = !pace || (iop.spi_dma.active && iop.reg[IOP_IISPI + 2]) || iop.spi_rxfifo_n < 4;
#else
            bool can = true;
#endif
            if (rb_img && c->cycles >= nextw && wi < (0x40000 - 8) / 4 && can) {
                const uint8_t *p = rb_img + 0x40008 + 4 * wi++;
#ifdef SHARC_HAS_AOT_STATS
                sharc_iop_spi_slave_word(&iop, ((uint32_t)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]);
#endif
                nextw += 471;
            }
            uint64_t c0 = c->cycles;
            if (!c->idle) {
                int l;
                unsigned e = sr_n++ % 48;
                sr_pc[e] = c->pc; sr_op[e] = sharc_fetch(c, c->pc, &l); sr_px[e] = c->px;
                sr_i8[e] = c->i[8]; sr_db[e] = c->db_slots; sr_cy[e] = c->cycles;
            }
            static long pct_lo = -1, pct_hi, pct_n;
            if (pct_lo < 0) {
                pct_lo = 0;
                if (getenv("SR_PCTRACE")) sscanf(getenv("SR_PCTRACE"), "%li:%li:%li", &pct_lo, &pct_hi, &pct_n);
            }
            if ((getenv("SR_STEPTRACE") && !c->idle && c->insns < (uint64_t)atol(getenv("SR_STEPTRACE"))) ||
                (pct_n > 0 && !c->idle && c->pc >= (uint32_t)pct_lo && c->pc < (uint32_t)pct_hi && pct_n--)) {
                int l;
                uint64_t op = sharc_fetch(c, c->pc, &l);
                printf("S %8llu %06x %012llx SPICTL=%04x DMAC=%04x II=%05x C=%u STAT=%02x R0=%08x I0=%05x\n",
                       (unsigned long long)c->cycles, c->pc, (unsigned long long)op, iop.reg[IOP_SPICTL],
                       iop.reg[IOP_SPIDMAC], iop.reg[IOP_IISPI], iop.reg[IOP_IISPI + 2], iop.reg[IOP_SPISTAT],
                       c->r[0][0], c->i[0]);
            }
            /* SR_WATCH48=pc:addr: the 48-bit word at addr around each execution of pc (after insn 100) */
            static long w48pc = -1, w48a;
            if (w48pc < 0) {
                w48pc = 0;
                if (getenv("SR_WATCH48")) sscanf(getenv("SR_WATCH48"), "%li:%li", &w48pc, &w48a);
            }
            bool w48 = w48pc && c->pc == (uint32_t)w48pc && c->insns > 100 && !c->idle;
            uint64_t w48v = w48 ? sharc_mem_read48(c, (uint32_t)w48a) : 0;
            sharc_core_step(c);
            if (w48) printf("W48 pc %06x: [%05lx] %012llx -> %012llx (PX %016llx I8 %05x I4 %05x M5 %x I12 %05x M13 %x R9 %08x R11 %08x SYSCTL %08x)\n",
                            (uint32_t)w48pc, w48a,
                            (unsigned long long)w48v, (unsigned long long)sharc_mem_read48(c, (uint32_t)w48a),
                            (unsigned long long)c->px, c->i[8], c->i[4], c->m[5], c->i[12], c->m[13], c->r[0][9],
                            c->r[0][11], iop.reg[IOP_SYSCTL]);
            sharc_iop_tick(&iop, c->cycles - c0);
            k++;
        }
        if (getenv("SR_STOPRING")) {
            for (unsigned q = 0; q < 48 && q < sr_n; q++) {
                unsigned e = (sr_n - (sr_n < 48 ? sr_n : 48) + q) % 48;
                printf("RING %10llu %06x %012llx PX=%012llx I8=%05x db=%u\n", (unsigned long long)sr_cy[e],
                       sr_pc[e], (unsigned long long)sr_op[e], (unsigned long long)sr_px[e], sr_i8[e], sr_db[e]);
            }
        }
        printf("stop: lsp %d arith_loops %d mode2 %08x\n", c->lsp, c->arith_loops, c->mode2);
        printf("stop: pc %06x after %llu steps, %llu cycles, %llu insns, %u stream words\n", c->pc,
               (unsigned long long)k, (unsigned long long)c->cycles, (unsigned long long)c->insns, wi);
#ifdef SHARC_HAS_AOT_STATS
        if (rb_img)
            printf("spi slave: %u words, %u by DMA, %u overflows, %u lost\n", iop.spi_slave_words,
                   iop.spi_slave_dma, iop.spi_slave_ovf, iop.spi_slave_lost);
#endif
        n = 0;
    }

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    if (sprof) sprof_start();
#ifdef SHARC_HWC
    hwc_start();
#endif
    if (ntrace && !cpu) {
        for (uint64_t k = 0; k < n && !c->halted; k++) {
            static uint8_t *seen;
            if (!seen) seen = calloc(0x200000, 1);
            if (trace_pc && c->pc == trace_pc && trace_from > (long)k && --trace_hit == 0) trace_from = k;
            bool show = (long)k >= trace_from && (long)k < trace_from + ntrace;
            if (first && show) {
                show = c->pc < 0x200000 && !seen[c->pc];
                if (c->pc < 0x200000) seen[c->pc] = 1;
            }
            if (show) {
                int l;
                uint64_t op = sharc_fetch(c, c->pc, &l);
                printf("T %8llu %06x %0*llx  R0=%08x R1=%08x R2=%08x R4=%08x R8=%08x LIR=%08x I3=%08x I5=%08x I4=%08x I6=%08x I7=%08x AST=%08x\n",
                       (unsigned long long)k, c->pc, c->pc < 0x100000 ? 12 : l * 4, (unsigned long long)(c->pc < 0x100000 ? op : op >> (48 - 16 * l)),
                       c->r[0][0], c->r[0][1], c->r[0][2], c->r[0][4], c->r[0][8], c->lirptl, c->i[3], c->i[5], c->i[4], c->i[6], c->i[7], c->astat[0]);
            }
            sharc_core_step(c);
            sharc_iop_tick(&iop, 1);
            if (c->idle && prog) break;
        }
    } else if (ring) {
        /* run with a ring of the last 256 instructions; stop when PC leaves the code */
        static uint32_t rpc[256], rr2[256], ri7[256], rm1[256];
        static uint64_t rop[256];
        unsigned rp = 0;
        for (uint64_t k = 0; k < n && !c->halted; k++) {
            int l;
            uint32_t pc = c->pc;
            bool okpc = (pc >= 0x8C000 && pc < 0x8C200) || (pc >= 0x90740 && pc < 0x90760) ||
                        (pc >= 0x124000 && pc < 0x131600);
            if (trace_pc && pc == trace_pc && --trace_hit == 0) okpc = false;
            if (!okpc) {
                printf("PC left code at insn %llu: %06x\n", (unsigned long long)k, pc);
                for (unsigned q = 0; q < 256; q++) {
                    unsigned e = (rp + q) & 255;
                    printf("R %06x %012llx R2=%08x I7=%08x M1=%08x\n", rpc[e], (unsigned long long)rop[e], rr2[e], ri7[e], rm1[e]);
                }
                break;
            }
            rpc[rp] = pc; rop[rp] = sharc_fetch(c, pc, &l); rr2[rp] = c->r[0][2]; ri7[rp] = c->i[7]; rm1[rp] = c->pcsp;
            rp = (rp + 1) & 255;
            sharc_core_step(c);
            if ((k & 1023) == 0) sharc_iop_tick(&iop, 1024);
        }
    } else {
        uint64_t done = 0;
        /* --cpu: the main CPU's RSPI3 link FSM (fw 1.40 FUN_20118e68/FUN_2011913c): command
         * words only while HSK0 (FLAG2) is low; a read is FFFFFFFF frames while HSK0 is high,
         * otherwise 80000000 and a re-check later. One 32-bit frame every 12000 cycles (~47 us). */
        static uint32_t cmds[] = { 0x01000200, 0x020000a0, 0x11000000, 0x13000000, 0x20000000,
            0x22000000, 0x2300ff00, 0x24000000, 0x25000000, 0x27000000, 0x4007bdef, 0x41000000,
            0x42000000, 0x43000000, 0x44000000, 0x45000000, 0x46000000, 0x50000000, 0x51000000,
            0x52000000, 0x57000000, 0x58000000, 0x59000000, 0x61000000, 0x62000000, 0x71000000,
            0xe0000002, 0xe0000003, 0xe0000000, 0xe0000001, 0xe0000004, 0xe0000005,
            /* fw 1.40 after the identity: setup, then tuning 14.100 MHz USB (from a QEMU run) */
            0x12000000, 0x30000500, 0x3100cb33, 0x020001a0, 0x01000201, 0x01001201, 0x00400306,
            0x020001a4, 0x130226c8, 0x2082986c, 0x22000013, 0x2300ff07, 0x24078080, 0x27003700,
            0x4201c222, 0x43003c00, 0x44640000, 0x45800000, 0x50808033, 0x51808064, 0x52808033,
            0x572b2b00, 0x30000502, 0x01841651, 0x01841650, 0x44000000, 0x01841e50, 0x01845e50,
            0x12000000, 0x30000000, 0x31000000,
            /* --cmds: extra words appended here */
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
        static unsigned ncmds;
        if (!ncmds) {
            ncmds = sizeof(cmds) / 4 - 32;
            for (int k = 0; k < n_extra && k < 32; k++) cmds[ncmds++] = extra_cmds[k];
        }
        static bool patched;
        if (scope_on && !patched) {
            unsigned *cm = (unsigned *)cmds, nc = sizeof(cmds) / 4;
            patched = true;
            cm[nc - 2] = 0x30000000 | (3u << 20) | (scope_span << 8);
            unsigned dd = 1536 / scope_span;   /* CPU FUN_2011fa44: D, round(10 log2 D) + 18, D == 1 */
            cm[nc - 1] = 0x31000000 | ((dd == 1) << 16) | (((unsigned)lround(10 * log2(dd)) + 18) << 9) | dd;
            printf("scope: span %u kHz fs %.1f Hz, words %08x %08x\n", scope_span, scif.fs, cm[nc - 2], cm[nc - 1]);
        }
        unsigned ci = 0, nreads = 0;
        uint64_t next_frame = 40000000;     /* after the DSP's init */
        int reads_left = 0, id_tries = 0;
        bool id_wait = false;
        while (done < n && !c->halted) {
            uint64_t s = n - done > 1000 ? 1000 : n - done;
            if (sr_atpos < sr_nat) {
                uint64_t d = sr_at[sr_atpos].cyc > c->cycles ? sr_at[sr_atpos].cyc - c->cycles : 1;
                if (d < s) s = d;
            }
            uint64_t ev = sharc_iop_cycles_to_next_event(&iop);
            if (ev && ev < s) s = ev;
            /* --cpu: the CPU model's frames exactly at their cycle (not at whatever slice end comes
             * after them: the IOP may end slices early when it schedules an event) */
            if (cpu && next_frame > c->cycles && next_frame - c->cycles < s) s = next_frame - c->cycles;
            if (jitter >= 0) {
                /* --jitter: runs cut at random lengths (the result must not depend on the cuts:
                 * the DSP thread relies on it) */
                if (jitter > 0) {
                    jit_rng ^= jit_rng << 13; jit_rng ^= jit_rng >> 7; jit_rng ^= jit_rng << 17;
                    uint64_t j = 1 + jit_rng % 3000;
                    if (j < s) s = j;
                }
            }
            uint64_t r;
            if (trace_pc) {
                /* single-step with a trace armed at the Nth hit of trace_pc (-P, -H, -t) */
                static long armed;
                uint64_t c0 = c->cycles;
                static uint32_t rg_pc[8192], rg_sp[8192], rg_le[8192];
                static unsigned rgp;
                while (c->cycles - c0 < s && !c->halted) {
                    if (!armed && c->pc == trace_pc && --trace_hit == 0) {
                        armed = ntrace ? ntrace : 200;
                        for (unsigned q = 0; q < 8192; q++) {
                            unsigned e = (rgp + q) & 8191;
                            printf("RING %06x pcsp/lsp %04x lend %06x\n", rg_pc[e], rg_sp[e], rg_le[e]);
                        }
                    }
                    rg_pc[rgp & 8191] = c->pc;
                    rg_sp[rgp & 8191] = (c->pcsp << 8) | c->lsp;
                    rg_le[rgp & 8191] = c->i[2];
                    rgp++;
                    if (armed > 0 && getenv("SR_FULLTRACE")) {
                        int l;
                        uint64_t op = sharc_fetch(c, c->pc, &l);
                        printf("X %06x %0*llx", c->pc, l * 4, (unsigned long long)(op >> (48 - 16 * l)));
                        for (int q = 0; q < 16; q++) printf(" R%d=%08x", q, c->r[0][q]);
                        for (int q = 2; q < 6; q++) printf(" I%d=%05x", q, c->i[q]);
                        for (int q = 2; q < 5; q++) printf(" M%d=%x", q, c->m[q]);
                        printf(" B4=%05x lc=%u\n", c->b[4], c->curlcntr);
                        if (--armed == 0) armed = -1;
                    } else if (armed > 0) {
                        int l;
                        uint64_t op = sharc_fetch(c, c->pc, &l);
                        printf("T %10llu %06x %0*llx R0=%08x R1=%08x R2=%08x R4=%08x I4=%08x I5=%08x I12=%08x M12=%08x R5=%08x R6=%08x R7=%08x R9=%08x R10=%08x R13=%08x M3=%08x M4=%08x I7=%08x LSP=%d PCSP=%d top=%06x lend=%06x cnt=%u\n",
                               (unsigned long long)c->cycles, c->pc, l * 4,
                               (unsigned long long)(op >> (48 - 16 * l)), c->r[0][0], c->r[0][1],
                               c->r[0][2], c->r[0][4], c->i[4], c->i[5], c->i[12], c->m[12],
                               c->r[0][5], c->r[0][6], c->r[0][7], c->r[0][9], c->r[0][10], c->r[0][13], c->m[3], c->m[4], c->i[7],
                               c->lsp, c->pcsp, c->pcsp ? c->pcstk[c->pcsp - 1] : 0,
                               c->lsp ? c->lstk_addr[c->lsp - 1] : 0, c->curlcntr);
                        if (--armed == 0) armed = -1;
                    }
                    sharc_core_step(c);
                }
                r = c->cycles - c0;
                if (c->halted) {
                    for (unsigned q = 0; q < 8192; q++) {
                        unsigned e = (rgp + q) & 8191;
                        printf("RING %06x pcsp/lsp %04x db %06x\n", rg_pc[e], rg_sp[e], rg_le[e]);
                    }
                }
            } else {
                if (kick) c->irq_dirty = true;     /* --kick: a spurious re-test at every cut (thread mode kicks) */
                r = sharc_core_run(c, s);
            }
            sharc_iop_tick(&iop, r);
            done += r;
            sr_apply_at(c, &iop);
            if (sr_stall_p > 0 && done < n) {
                sr_stall_rng ^= sr_stall_rng << 13; sr_stall_rng ^= sr_stall_rng >> 7; sr_stall_rng ^= sr_stall_rng << 17;
                if (sr_stall_rng % (unsigned long long)sr_stall_p == 0) {
                    uint64_t k = 1 + (sr_stall_rng >> 20) % (unsigned long long)sr_stall_max;
                    if (k > n - done) k = n - done;
                    c->cycles += k;
                    sharc_iop_tick(&iop, k);
                    done += k;
                    sr_stall_n++; sr_stall_cyc += k;
                }
            }
            if (c->idle && prog && !sharc_core_irq_pending(c) && !(sr_wait && (c->mode1 & M1_IRPTEN))) break;
            if (cpu && c->cycles >= next_frame) {
                bool hsk0 = (c->flags >> 4) & 1;
                uint32_t mosi;
                if (reads_left && hsk0) { mosi = 0xFFFFFFFF; reads_left--; }
                else if (!hsk0 && !id_wait && ci < ncmds) {
                    mosi = cmds[ci++];
                    if ((mosi >> 24) == 0xe0) { reads_left = 7; id_wait = true; id_tries = 0; }
                }
                else if (!hsk0) {
                    mosi = 0x80000000; reads_left = 7;
                    if (id_wait && ++id_tries > 18) { id_wait = false; printf("CPU identity timeout\n"); }
                }
                else { mosi = 0xFFFFFFFF; }
                uint32_t miso = 0;
                for (int k = 3; k >= 0; k--) {
                    miso = (miso << 8) | sharc_iop_spib_byte(&iop, mosi >> (8 * k), k == 3, k == 0);
                }
                if (mosi == 0xFFFFFFFF && (miso >> 28) == 0xF) id_wait = false;
                if (miso || nreads < 60) printf("CPU %10llu hsk0=%d mosi %08x miso %08x\n",
                                                (unsigned long long)c->cycles, hsk0, mosi, miso);
                nreads++;
                next_frame = c->cycles + (mosi == 0x80000000 ? 46000 : 12000);
            }
        }
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    if (sprof) sprof_stop(sprof);
#ifdef SHARC_HWC
    hwc_stop(c->insns);
#endif
    double dt = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) * 1e-9;
    dump_regs(c);
    {
        /* state hash (regression: identical runs must give identical hashes) */
        uint64_t h = 1469598103934665603ull;
#define HB(ptr, n) do { const uint8_t *q_ = (const uint8_t *)(ptr); for (size_t k_ = 0; k_ < (size_t)(n); k_++) { h ^= q_[k_]; h *= 1099511628211ull; } } while (0)
        for (int k = 0; k < SHARC_NBLK; k++) HB(c->blk[k], SHARC_BLK_SHORTS * 2);
        HB(c->r, sizeof(c->r)); HB(c->r_alt, sizeof(c->r_alt)); HB(c->i, sizeof(c->i)); HB(c->m, sizeof(c->m));
        HB(c->l, sizeof(c->l)); HB(c->b, sizeof(c->b)); HB(c->astat, sizeof(c->astat)); HB(c->stky, sizeof(c->stky));
        HB(c->mrf, sizeof(c->mrf)); HB(c->mrb, sizeof(c->mrb)); HB(&c->px, 8); HB(&c->mode1, 4); HB(&c->pc, 4);
        HB(&c->cycles, 8); HB(&c->insns, 8); HB(c->pcstk, sizeof(c->pcstk)); HB(&c->lsp, 4); HB(&c->irptl, 4); HB(&c->lirptl, 4);
#undef HB
        printf("STATEHASH %016llx cycles %llu insns %llu pc %06x\n", (unsigned long long)h,
               (unsigned long long)c->cycles, (unsigned long long)c->insns, c->pc);
    }
    {
        struct timespec cp;
        clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &cp);
        double cpu = cp.tv_sec + cp.tv_nsec * 1e-9;
        printf("HOST %.3f s, %.1f Minsn/s, CPU %.3f s, %.1f Minsn/CPU-s\n", dt, c->insns / dt / 1e6, cpu,
               c->insns / cpu / 1e6);
#ifdef SHARC_HAS_AOT_STATS
        if (c->aot_entries)
            printf("HOST aot %llu entries, %.1f %% of the instructions, %.2f per entry\n",
                   (unsigned long long)c->aot_entries, 100.0 * c->aot_insns / (c->insns ? c->insns : 1),
                   (double)c->aot_insns / c->aot_entries);
#endif
#ifdef SHARC_HAS_ANOM
        printf("HOST anom 15000005 %llu, 15000023 %llu, 15000024 stale %llu arms %llu\n",
               (unsigned long long)c->anom_cnt[0], (unsigned long long)c->anom_cnt[1],
               (unsigned long long)c->anom_cnt[2], (unsigned long long)c->anom_cnt[3]);
#endif
    }
    if (sharc_core_aot_blkstat) sharc_core_aot_blkstat(stderr);
    sharc_iop_report(&iop);
    if (scope_on) printf("SCOPE sweeps %u header words %llu data words %llu scif periods %llu samples %llu\n", sw_count,
                         (unsigned long long)sw_hdr_words, (unsigned long long)sw_data_words,
                         (unsigned long long)scif.periods, (unsigned long long)scif.samples);
    for (int i = 0; i < 16; i++) {
        if (tx_cnt[i]) {
            printf("TXSTREAM SP%d%c words %llu rms %.1f dBFS (L %.1f R %.1f) first:", i / 2, 'A' + (i & 1),
                   (unsigned long long)tx_cnt[i], 10 * log10(tx_sum2[i] / tx_cnt[i] + 1e-30),
                   10 * log10(2 * tx_sum2_lr[i][0] / tx_cnt[i] + 1e-30),
                   10 * log10(2 * tx_sum2_lr[i][1] / tx_cnt[i] + 1e-30));
            for (int k = 0; k < 8 && k < (int)tx_cnt[i]; k++) printf(" %08x", tx_snap[i][k]);
            printf("\n");
        }
    }
    if (ak_on) {
        static const char *pn[AK_NAOUT] = { "HPL", "HPR", "P19", "P20" };
        for (int w = 0; w < nakw; w++) {
            for (int p = 0; p < AK_NAOUT; p++) {
                double n = akw[w].n ? akw[w].n : 1;
                printf("AKWIN %s %s n %.0f rms %.6g mean %.6g min %.6g max %.6g\n", akw[w].name, pn[p],
                       akw[w].n, sqrt(akw[w].sum2[p] / n), akw[w].sum[p] / n, akw[w].mn[p], akw[w].mx[p]);
            }
        }
        for (int k = 0; k < 2; k++) {
            printf("AKREG %s state %d frames %llu 00..4f:", akb.c[k].name, akb.c[k].state,
                   (unsigned long long)ak_frm[k]);
            for (int r = 0; r < AK_NREG; r++) printf(" %02x", ak4951_read(&akb.c[k], r));
            printf("\n");
        }
    }
    if (tailmix && sharc_core_tail_mix && nprofin && !aot_out) {
        /* the mix of a QEMU profile (--prof-in, e.g. the dv scenario) instead of the replay's */
        static uint32_t pin[0x200000];
        FILE *pf = fopen(profin[0], "rb");
        if (!pf || fread(pin, 4, 0x200000, pf) != 0x200000) { fprintf(stderr, "bad profile %s\n", profin[0]); return 2; }
        fclose(pf);
        sharc_core_tail_mix(c, pin, stdout);
    } else if (tailmix && sharc_core_tail_mix) sharc_core_tail_mix(c, c->prof, stdout);
    if (aot_out) {
        /* merge profiles of other workloads (QEMU RZA1H_SHARC_PROF dumps), each scaled to the
         * replay's total so that every workload weighs the same */
        uint64_t own = 0;
        for (uint32_t pc = 0; pc < 0x200000; pc++) own += c->prof[pc];
        for (int k = 0; k < nprofin; k++) {
            FILE *pf = fopen(profin[k], "rb");
            static uint32_t pin[0x200000];
            if (!pf || fread(pin, 4, 0x200000, pf) != 0x200000) { fprintf(stderr, "bad profile %s\n", profin[k]); return 2; }
            fclose(pf);
            uint64_t tot = 0;
            for (uint32_t pc = 0; pc < 0x200000; pc++) tot += pin[pc];
            double sc = tot ? (double)own / tot : 0;
            for (uint32_t pc = 0; pc < 0x200000; pc++) {
                double v = c->prof[pc] + pin[pc] * sc;
                c->prof[pc] = v > 4e9 ? 4000000000u : (uint32_t)v;
            }
#ifdef SHARC_HAS_PROF_SIMD
            /* FILE.simd (RZA1H_SHARC_PROF): its SIMD executions, scaled alike */
            char sn[1024];
            snprintf(sn, sizeof(sn), "%s.simd", profin[k]);
            pf = fopen(sn, "rb");
            if (pf && fread(pin, 4, 0x200000, pf) == 0x200000 && c->prof_simd) {
                for (uint32_t pc = 0; pc < 0x200000; pc++) {
                    double v = c->prof_simd[pc] + pin[pc] * sc;
                    c->prof_simd[pc] = v > 4e9 ? 4000000000u : (uint32_t)v;
                }
            } else {
                fprintf(stderr, "note: no SIMD profile %s\n", sn);
            }
            if (pf) fclose(pf);
#endif
        }
        FILE *af = fopen(aot_out, "w");
        int nb = af && sharc_core_aot_gen ? sharc_core_aot_gen(c, c->prof, aot_cover, 64, af) : -1;
        if (af) fclose(af);
        printf("AOT %d blocks -> %s\n", nb, aot_out);
    }
    if (pclist) {
        char *dup = strdup(pclist);
        for (char *t = strtok(dup, ","); t; t = strtok(NULL, ",")) {
            uint32_t pc = strtoul(t, NULL, 16);
            printf("PCHITS %06x %u\n", pc, pc < 0x200000 ? c->prof[pc] : 0);
        }
    }
    if (sr_stall_p > 0) printf("STALL %llu stalls, %llu cycles\n", (unsigned long long)sr_stall_n, (unsigned long long)sr_stall_cyc);
    if (sr_slow_pct > 0) printf("SLOW %ld %%, %llu cycles\n", sr_slow_pct, sr_slow_cyc);
    if (dwlist) {
        /* dump data words: "addr:count,addr:count" (hex) */
        char *dup = strdup(dwlist);
        for (char *t = strtok(dup, ","); t; t = strtok(NULL, ",")) {
            uint32_t a = strtoul(t, NULL, 16), cnt = 8;
            char *col = strchr(t, ':');
            if (col) cnt = strtoul(col + 1, NULL, 16);
            printf("DW %05x:", a);
            for (uint32_t k = 0; k < cnt; k++) printf(" %08x", sharc_mem_read32(c, a + k));
            printf("\n");
        }
    }
    if (prof) {
        /* top 40 PCs by count, and the instruction mix cost */
        uint64_t total = 0;
        for (uint32_t pc = 0; pc < 0x200000; pc++) total += c->prof[pc];
        {
            /* code footprint: distinct PCs, and how many cover 90 / 99 % of the executions */
            static uint32_t cnts[0x200000];
            unsigned np = 0;
            for (uint32_t pc = 0; pc < 0x200000; pc++) if (c->prof[pc]) cnts[np++] = c->prof[pc];
            for (unsigned i = 1; i < np; i++) {      /* insertion sort is too slow: use qsort */
                (void)i;
                break;
            }
            qsort(cnts, np, 4, cmp_desc_u32);
            uint64_t acc = 0;
            unsigned n90 = 0, n99 = 0;
            for (unsigned k = 0; k < np; k++) {
                acc += cnts[k];
                if (!n90 && acc * 10 >= total * 9) n90 = k + 1;
                if (!n99 && acc * 100 >= total * 99) n99 = k + 1;
            }
            printf("FOOTPRINT %u pcs, 90%% in %u, 99%% in %u\n", np, n90, n99);
        }
        /* instruction mix by top opcode bits (47..40) and length */
        static uint64_t mix[256][4];
        for (uint32_t pc = 0; pc < 0x200000; pc++) {
            if (!c->prof[pc]) continue;
            int l;
            uint64_t op = sharc_fetch(c, pc, &l);
            mix[(op >> 40) & 0xFF][l] += c->prof[pc];
        }
        {
            /* compute-field mix: key = instruction type (top 3 / top 8 bits) and compute op */
            static uint64_t cmix[1 << 16];
            for (uint32_t pc = 0; pc < 0x200000; pc++) {
                if (!c->prof[pc]) continue;
                int l;
                uint64_t op = sharc_fetch(c, pc, &l);
                int top3 = (op >> 45) & 7, ty;
                uint32_t cf = op & 0x7FFFFF;
                bool visa = pc >= 0x100000;
                if (visa && l == 2 && ((op >> 16) & 0x7F) == 0x3F) cf = 0;
                if (top3 == 1) ty = 1; else if (top3 == 2) ty = 3; else if (top3 == 3) ty = (op >> 44) & 1 ? 5 : 4;
                else if (top3 == 6 && visa && !((op >> 44) & 1)) { ty = 0xC; cf = 0x800000 | ((op >> 32) & 0xFFF); }
                else if (top3 == 0 && ((op >> 40) & 0x1F) == 1) ty = 2;
                else { ty = 0xF; cf = 0xFFFFFF; }
                uint32_t key;
                if (cf == 0) key = 0;
                else if (cf == 0xFFFFFF) key = 0xFF;
                else if (cf & 0x800000) key = 0xC00 | ((cf >> 8) & 15);
                else if (cf & 0x400000) key = 0x400 | ((cf >> 16) & 0x3F);
                else key = 0x800 | (((cf >> 20) & 3) << 8) | ((cf >> 12) & 0xFF);
                cmix[(ty << 12) | key] += c->prof[pc];
            }
            for (int k = 0; k < 40; k++) {
                uint64_t best = 0; int bk = 0;
                for (int q = 0; q < (1 << 16); q++) if (cmix[q] > best) { best = cmix[q]; bk = q; }
                if (!best) break;
                printf("CMIX type %x comp %03x %5.2f%%\n", bk >> 12, bk & 0xFFF, 100.0 * best / total);
                cmix[bk] = 0;
            }
        }
        for (int t = 0; t < 256; t++)
            for (int l = 0; l < 4; l++)
                if (mix[t][l] * 200 > total)
                    printf("MIX top8=%02x len=%d %5.2f%%\n", t, l, 100.0 * mix[t][l] / total);
        for (int k = 0; k < 40; k++) {
            uint32_t best = 0, bpc = 0;
            for (uint32_t pc = 0; pc < 0x200000; pc++) if (c->prof[pc] > best) { best = c->prof[pc]; bpc = pc; }
            if (!best) break;
            printf("PROF %06x %10u %5.2f%%\n", bpc, best, 100.0 * best / total);
            c->prof[bpc] = 0;
        }
    }
    if (memdump) {
        FILE *f = fopen(memdump, "wb");
        for (int k = 0; k < SHARC_NBLK; k++) fwrite(c->blk[k], 2, SHARC_BLK_SHORTS, f);
        fclose(f);
    }
    if (dumpmem) {
        /* dump block 1 normal words 0xB2000..0xBFFFF as text for inspection */
        FILE *f = fopen(dumpmem, "w");
        for (uint32_t a = 0xB2000; a < 0xC0000; a++) fprintf(f, "%05x %08x\n", a, sharc_mem_read32(c, a));
        fclose(f);
    }
    return 0;
}
