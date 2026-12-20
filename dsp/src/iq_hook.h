/* Stimulus and capture for the patched runner copy out/ifdsp/sharc_run_iq (build.sh patches a COPY of
 * tools/sharc/sharc_run.c; the copy under tools/ stays as it is). Without these options nothing changes.
 *
 *   --iq SPEC            synthetic receive IF on DFR_RXIF (net 8 = SPORT4 A); same as --netin 8:SPEC
 *   --netin NET:SPEC     synthetic input on any receive net (NET = sport * 2 + channel: 8 DFR_RXIF,
 *                        7 DAR_MIC1 (SPORT3 B, IC251 SDTO), 0 DAR_MIC2 (SPORT0 A, IC301 SDTO),
 *                        11 DCR_PLAY (SPORT5 B, from the main CPU)); 48 kHz stereo frames, L slot first
 *   --netdump NET:FILE   every word the board net NET receives from the DSP, int32 LE, L / R interleaved
 *                        (up to 8 nets at once; 4 DFX_TXIF, 5 DAX_DET1, 2 DAX_DET2, 12 DCX_LAN,
 *                        13 DCX_FMT, 15 DCX_REC, 14 DDX_DVI)
 *   --tcmd MS:HEX,...    command words sent by the CPU-link model (--cpu) at model time MS (milliseconds,
 *                        1 ms = 245760 core cycles) or as soon after as the link is free; in order
 *
 * SPEC = components joined with ';', their samples are added. Complex kinds put re on the R slot and
 * im on the L slot (as the FPGA: L = Q, R = I):
 *     t:OFF:DB                  complex tone at OFF Hz (negative = below the dial), DB dBFS peak
 *     am:DB:FM:M[:OFF]          carrier a (1 + M cos(2 pi FM t)) at OFF Hz
 *     fm:DB:FM:DEV[:OFF]        carrier with phase (DEV / FM) sin(2 pi FM t), peak deviation DEV Hz
 *     f2:DB:F1:DEV1:F2:DEV2[:OFF]  (PMR) carrier FM-modulated by two tones at once (peak deviations DEV1, DEV2 Hz): a CTCSS tone + voice
 *     dcs:DB:WORD:DEV[:OFF[:VF:VDEV]]  (PMR) carrier FM-modulated by a DCS word: NRZ 134.4 bit/s, the 23 bits of WORD LSB first,
 *                               repeated; a 1 = -DEV, a 0 = +DEV (src/tx.inc tx_dtcs sign); optional voice tone VF Hz at VDEV Hz
 *     n:DB                      complex white Gaussian noise, DB = rms of |sample| in dBFS (deterministic)
 *     p:PERIOD_MS:DB[:WIDTH]    impulses of amplitude DB on I, every PERIOD_MS, WIDTH samples wide (default 1)
 *     l:HZ:DB   r:HZ:DB         real tone on the L slot only / the R slot only (HZ 0 = DC)
 *     ln:DB     rn:DB           real white Gaussian noise (rms DB) on the L / R slot only
 *     file:PATH               (26R) float32 LE pairs (I, Q) per 48 kHz frame from a file (I on the R slot, Q on L), 0 after its end
 *     e:DB:TAU_MS               (23Y) a decaying step on the R slot: DB x exp(-(t - T0) / TAU) from T0 of its @T0[:T1] window on
 *                               (a mic-bias / supply step through a coupling capacitor; the word clips at full scale as the ADC)
 * Low byte of the words (the FPGA's side channels; the sample bits above are masked to 24 bit as before):
 *     sb:BYTE                   constant low byte BYTE (0..255, 0x.. allowed) of the L slot (slot 0): on DFR_WFM (net 9)
 *                               0xFF = ADC overload (ICOM 1257d7); last active component wins, 0 when none is active
 *     lv:LEVEL[:P]              FPGA level channel on the low byte of the L slot (slot 0) of DFR_RXIF (net 8): the 24 bit
 *                               number N = LEVEL x 2^24 (LEVEL 0..1) as nibbles, byte = index << 4 | nibble, index 0 = top
 *                               nibble (bits 23..20) .. 5, then the latch index 6 and 7 (ICOM 125820). P = 0: indices
 *                               0..7 in turn, 1: 0..5 then 7 only, 2: 0..5 only (never latches)
 *     lw:LEVEL[:P]              the same on the R slot (slot 1): ICOM does not read it (negative test)
 *     y:HZ                    no signal: the LOW BYTE of every word of the frame (the FPGA's side channel, ICOM masks it) is 0xFF
 *                               while cos(2 pi HZ t) > 0, else 0
 * Any component may end in @T0:T1 = active only for T0 <= t < T1, t in milliseconds of STREAM time
 * (counted from the first frame the DSP fetches from that net; the runner prints
 * "STIM net N first word at cycle C" at the end so that stream time can be related to model time).
 * Samples are 24 bits left-justified, like the FPGA's.
 */
#ifndef IQ_HOOK_H
#define IQ_HOOK_H
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IQ_MAX 64
#define STIM_NETS 16
struct iq_comp { int net; char kind; double a, f1, f2, off, t0, t1; uint64_t rng; double f3, f4, acc; uint32_t word; };
static struct iq_comp iq_c[IQ_MAX];
static float *stim_file[IQ_MAX];            /* (26R) file: components, (I, Q) float pairs per frame */
static uint64_t stim_file_n[IQ_MAX];
static int iq_n;
static uint64_t stim_k[STIM_NETS];          /* words handed out per net */
static uint64_t stim_first[STIM_NETS];      /* core cycle of the first word + 1 */
static int stim_used[STIM_NETS];
static double stim_l[STIM_NETS], stim_r[STIM_NETS];
static uint32_t stim_lb[STIM_NETS], stim_rb[STIM_NETS];     /* low bytes of the L / R slot of this frame (sb / lv / lw / y) */
static const uint64_t *stim_cycles;         /* set by the patched runner: &core->cycles */

static void stim_parse(int net, const char *spec)
{
    char *s = strdup(spec), *save = NULL;
    if (net < 0 || net >= STIM_NETS) { fprintf(stderr, "bad stimulus net %d\n", net); exit(2); }
    stim_used[net] = 1;
    for (char *p = strtok_r(s, ";", &save); p && iq_n < IQ_MAX; p = strtok_r(NULL, ";", &save)) {
        struct iq_comp *c = &iq_c[iq_n];
        double v[6] = { 0, 0, 0, 0, 0, 0 };
        char *at = strchr(p, '@'), *q;
        int nv = 0;
        memset(c, 0, sizeof *c);
        c->net = net;
        c->t0 = -1e300; c->t1 = 1e300;
        c->rng = 0x9E3779B97F4A7C15ull * (uint64_t)(iq_n + 1);
        if (at) {
            char *e;
            *at = 0;
            c->t0 = strtod(at + 1, &e) / 1000.0;
            if (*e == ':') c->t1 = strtod(e + 1, NULL) / 1000.0;
        }
        q = strchr(p, ':');
        if (!q) { fprintf(stderr, "bad stimulus component %s\n", p); exit(2); }
        if (!strncmp(p, "am:", 3)) c->kind = 'a';
        else if (!strncmp(p, "fm:", 3)) c->kind = 'f';
        else if (!strncmp(p, "f2:", 3)) c->kind = 'g';     /* (PMR) f2:DB:F1:DEV1:F2:DEV2[:OFF]  FM by two tones (a CTCSS tone + a voice tone) */
        else if (!strncmp(p, "dcs:", 4)) c->kind = 'D';    /* (PMR) dcs:DB:WORD:DEV[:OFF[:VF:VDEV]]  FM by a DCS word, see stim_rx */
        else if (!strncmp(p, "ln:", 3)) c->kind = 'L';
        else if (!strncmp(p, "rn:", 3)) c->kind = 'R';
        else if (!strncmp(p, "sb:", 3)) c->kind = 'S';
        else if (!strncmp(p, "c:", 2)) c->kind = 'c';        /* c:SEED  raw 32-bit pattern words (wide IQ pass-through check): word k = (k + SEED) x 2654435761 */
        else if (!strncmp(p, "sc:", 3)) c->kind = 'Z';     /* (22) sc:HZ:DB:FS  OWN15 wide-scope link on nets 6 (SP3A) and 9 (SP4B R) */
        else if (!strncmp(p, "lv:", 3)) c->kind = 'V';
        else if (!strncmp(p, "lw:", 3)) c->kind = 'W';
        else if (!strncmp(p, "file:", 5)) {      /* (26R) file:PATH  float32 LE (I, Q) per 48 kHz frame, added (I on R, Q on L); 0 after its end */
            FILE *fp = fopen(p + 5, "rb"); long nb;
            if (!fp) { perror(p + 5); exit(2); }
            fseek(fp, 0, SEEK_END); nb = ftell(fp); fseek(fp, 0, SEEK_SET);
            stim_file[iq_n] = malloc((size_t)nb + 8); stim_file_n[iq_n] = (uint64_t)nb / 8u;
            if (fread(stim_file[iq_n], 1, (size_t)nb, fp) != (size_t)nb) { perror(p + 5); exit(2); }
            fclose(fp); c->kind = 'F'; iq_n++; continue;
        }
        else if (!strncmp(p, "t:", 2) || !strncmp(p, "n:", 2) || !strncmp(p, "p:", 2) ||
                 !strncmp(p, "l:", 2) || !strncmp(p, "r:", 2) || !strncmp(p, "y:", 2) || !strncmp(p, "e:", 2)) c->kind = p[0];
        else { fprintf(stderr, "bad stimulus kind %s\n", p); exit(2); }
        while (q && nv < 6) { v[nv++] = strtod(q + 1, NULL); q = strchr(q + 1, ':'); }
        switch (c->kind) {
        case 't': case 'l': case 'r': c->off = v[0]; c->a = pow(10, v[1] / 20); break;
        case 'a': case 'f': c->a = pow(10, v[0] / 20); c->f1 = v[1]; c->f2 = v[2]; c->off = v[3]; break;
        case 'g': c->a = pow(10, v[0] / 20); c->f1 = v[1]; c->f2 = v[2]; c->f3 = v[3]; c->f4 = v[4]; c->off = v[5]; break;
        case 'D': c->a = pow(10, v[0] / 20); c->word = (uint32_t)v[1] & 0x7FFFFFu; c->f2 = v[2]; c->off = v[3]; c->f3 = v[4]; c->f4 = v[5]; break;
        case 'y': c->f1 = v[0]; break;
        case 'e': c->a = pow(10, v[0] / 20); c->f1 = v[1] > 0 ? v[1] / 1000.0 : 0.001; break;   /* (23Y) tau in s */
        case 'Z': c->f1 = v[0]; c->a = pow(10, v[1] / 20); c->f2 = v[2] > 0 ? v[2] : 3072000; break;           /* side-channel low byte, see the head: no signal, only the low 8 bits */
        case 'n': case 'L': case 'R': c->a = pow(10, v[0] / 20); break;
        case 'p': c->f1 = v[0]; c->a = pow(10, v[1] / 20); c->f2 = v[2] > 0 ? v[2] : 1; break;
        case 'S': case 'c': c->a = v[0]; break;
        case 'V': case 'W': c->a = v[0]; c->f1 = v[1]; break;
        }
        iq_n++;
    }
    free(s);
}

static void iq_parse(const char *spec) { stim_parse(8, spec); }

static void netin_parse(const char *arg)
{
    char *e;
    int net = (int)strtol(arg, &e, 0);
    if (*e != ':') { fprintf(stderr, "bad --netin %s\n", arg); exit(2); }
    stim_parse(net, e + 1);
}

static double stim_gauss(uint64_t *s)
{
    double u1, u2;
    *s ^= *s << 13; *s ^= *s >> 7; *s ^= *s << 17;
    u1 = ((*s >> 11) + 1.0) / 9007199254740993.0;
    *s ^= *s << 13; *s ^= *s >> 7; *s ^= *s << 17;
    u2 = (*s >> 11) / 9007199254740992.0;
    return sqrt(-2 * log(u1)) * cos(2 * M_PI * u2);
}

/* one word for net; false when the net has no stimulus */
static int stim_rx(int net, uint32_t *w)
{
    if (net < 0 || net >= STIM_NETS || !stim_used[net]) return 0;
    if (!stim_first[net] && stim_cycles) stim_first[net] = *stim_cycles + 1;
    for (int i = 0; i < iq_n; i++)              /* c:SEED  raw pattern: every word of the net, all 32 bits */
        if (iq_c[i].net == net && iq_c[i].kind == 'c') { *w = (uint32_t)((stim_k[net]++ + (uint64_t)iq_c[i].a) * 2654435761u); return 1; }
    for (int i = 0; i < iq_n; i++) {            /* (22) OWN15 scope link: bursts of 2048 complex samples (x = Q, y = I, 24 bit),
                                                   then a trigger pair, filler to the end of the 1600-frame period; two samples a
                                                   frame packed as model/ic705model.py sc_pack: SP3A L, SP3A R, SP4B R */
        struct iq_comp *c = &iq_c[i];
        if (c->net != net || c->kind != 'Z') continue;
        uint64_t k = stim_k[net] / 2;
        int slot = (int)(stim_k[net] & 1);
        uint32_t px[2], py[2];
        stim_k[net]++;
        for (int h = 0; h < 2; h++) {
            uint64_t pos = (k % 1600) * 2 + (uint64_t)h;
            if (pos < 2048) {
                uint64_t n = (k / 1600) * 2048 + pos;
                double ph = 2 * M_PI * c->f1 * (double)n / c->f2;
                long ii = lround(c->a * 8388607.0 * cos(ph)), qq = lround(c->a * 8388607.0 * sin(ph));
                if (ii > 0x7FFFFE) ii = 0x7FFFFE; if (ii < -0x7FFFFE) ii = -0x7FFFFE;
                if (qq > 0x7FFFFE) qq = 0x7FFFFE; if (qq < -0x7FFFFE) qq = -0x7FFFFE;
                px[h] = (uint32_t)qq & 0xFFFFFF; py[h] = (uint32_t)ii & 0xFFFFFF;
            } else if (pos == 2048) { px[h] = py[h] = 0x7FFFFF; }
            else { px[h] = py[h] = 0x800000; }
        }
        if (net == 6) *w = slot ? (py[0] << 8 | ((py[1] >> 8) & 0xFF)) : (px[0] << 8 | (py[1] >> 16));
        else *w = slot ? (px[1] << 8 | (py[1] & 0xFF)) : 0;
        return 1;
    }
    if (!(stim_k[net] & 1)) {                   /* L slot: compute the frame */
        uint64_t k = stim_k[net] / 2;
        double t = k / 48000.0, l = 0, r = 0;
        stim_lb[net] = stim_rb[net] = 0;
        for (int i = 0; i < iq_n; i++) {
            struct iq_comp *c = &iq_c[i];
            double ph, a = c->a, g;
            if (c->net != net) continue;
            if (c->kind == 'S' || c->kind == 'V' || c->kind == 'W') {   /* side channels in the low byte */
                uint32_t b;
                if (t < c->t0 || t >= c->t1) continue;
                if (c->kind == 'S') { stim_lb[net] = (uint32_t)c->a & 0xFF; continue; }
                {
                    double lv = c->a < 0 ? 0 : c->a > 0.99999994 ? 0.99999994 : c->a;
                    uint32_t n24 = (uint32_t)(lv * 16777216.0 + 0.5) & 0xFFFFFF;
                    int per = c->f1 == 2 ? 6 : c->f1 == 1 ? 7 : 8, idx = (int)(k % (uint64_t)per);
                    if (c->f1 == 1 && idx == 6) idx = 7;
                    b = (uint32_t)idx << 4 | (idx < 6 ? (n24 >> (20 - 4 * idx)) & 0xF : 0);
                }
                if (c->kind == 'V') stim_lb[net] = b; else stim_rb[net] = b;
                continue;
            }
            if (c->kind == 'F') { if (k < stim_file_n[i]) { r += stim_file[i][2 * k]; l += stim_file[i][2 * k + 1]; } continue; }
            if (c->kind == 'y') {               /* y:HZ  low byte 0xFF of both words while cos(2 pi HZ t) > 0, else 0 (ICOM's FPGA side channel) */
                if (t >= c->t0 && t < c->t1 && cos(2 * M_PI * c->f1 * t) > 0) stim_lb[net] = stim_rb[net] = 0xFF;
                continue;
            }
            if (c->kind == 'n') {               /* keep the sequence independent of the window */
                double gi = stim_gauss(&c->rng), gq = stim_gauss(&c->rng);
                if (t < c->t0 || t >= c->t1) continue;
                r += a * gi * M_SQRT1_2; l += a * gq * M_SQRT1_2;
                continue;
            }
            if (c->kind == 'L' || c->kind == 'R') {
                g = stim_gauss(&c->rng);
                if (t < c->t0 || t >= c->t1) continue;
                if (c->kind == 'L') l += a * g; else r += a * g;
                continue;
            }
            if (t < c->t0 || t >= c->t1) continue;
            if (c->kind == 'p') {
                uint64_t per = (uint64_t)llround(c->f1 * 48.0);
                if (per < 1) per = 1;
                if (k % per < (uint64_t)c->f2) r += a;
                continue;
            }
            ph = 2 * M_PI * c->off * t;
            if (c->kind == 'l') { l += a * cos(ph); continue; }
            if (c->kind == 'r') { r += a * cos(ph); continue; }
            if (c->kind == 'e') { r += a * exp(-(t - c->t0) / c->f1); continue; }
            if (c->kind == 'a') a *= 1 + c->f2 * cos(2 * M_PI * c->f1 * t);
            else if (c->kind == 'f') ph += (c->f2 / c->f1) * sin(2 * M_PI * c->f1 * t);
            else if (c->kind == 'g') ph += (c->f1 > 0 ? (c->f2 / c->f1) * sin(2 * M_PI * c->f1 * t) : 0) + (c->f3 > 0 ? (c->f4 / c->f3) * sin(2 * M_PI * c->f3 * t) : 0);
            else if (c->kind == 'D') {     /* (PMR) NRZ at 134.4 bit/s, bit (floor(134.4 t) mod 23) of WORD (LSB first): -DEV for a 1, +DEV for a 0 (the
                                                 * sign of our encoder, src/tx.inc tx_dtcs: the output is the NEGATED level); + an optional voice tone */
                int bit = (int)((c->word >> (unsigned)((uint64_t)floor(t * 134.4) % 23u)) & 1u);
                c->acc += 2 * M_PI * (bit ? -c->f2 : c->f2) / 48000.0;
                if (c->acc > M_PI) c->acc -= 2 * M_PI; else if (c->acc < -M_PI) c->acc += 2 * M_PI;
                ph += c->acc + (c->f3 > 0 ? (c->f4 / c->f3) * sin(2 * M_PI * c->f3 * t) : 0);
            }
            r += a * cos(ph);
            l += a * sin(ph);
        }
        stim_l[net] = l; stim_r[net] = r;
    }
    double v = (stim_k[net] & 1) ? stim_r[net] : stim_l[net];
    stim_k[net]++;
    if (v > 0.9999999) v = 0.9999999;
    if (v < -1) v = -1;
    *w = ((uint32_t)(int32_t)(v * 2147483648.0) & 0xFFFFFF00u) | ((stim_k[net] & 1) ? stim_lb[net] : stim_rb[net]);
    return 1;
}

/* ---- capture: --netdump NET:FILE ------------------------------------------------------------- */
#define NETDUMP_MAX 8
static struct { int net; FILE *f; } netdump[NETDUMP_MAX];
static int netdump_n;

static void netdump_parse(const char *arg)
{
    char *e;
    int net = (int)strtol(arg, &e, 0);
    if (*e != ':' || netdump_n >= NETDUMP_MAX) { fprintf(stderr, "bad --netdump %s\n", arg); exit(2); }
    netdump[netdump_n].net = net;
    netdump[netdump_n].f = fopen(e + 1, "wb");
    if (!netdump[netdump_n].f) { perror(e + 1); exit(2); }
    netdump_n++;
}

static void fz_net(int net, uint32_t w);        /* src/fz_hook.h: statistics of the words the DSP sends */
static void stim_tx(int net, uint32_t w)
{
    fz_net(net, w);
    for (int i = 0; i < netdump_n; i++)
        if (netdump[i].net == net) fwrite(&w, 4, 1, netdump[i].f);
}

/* ---- timed command words: --tcmd MS:HEX,MS:HEX,... ------------------------------------------- */
#define TCMD_MAX 1024
static struct { uint64_t cyc; uint32_t w; } tcmd[TCMD_MAX];
static int tcmd_n, tcmd_i;

static void tcmd_parse(const char *arg)
{
    const char *p = arg;
    while (*p && tcmd_n < TCMD_MAX) {
        char *e;
        double ms = strtod(p, &e);
        if (*e != ':') { fprintf(stderr, "bad --tcmd %s\n", arg); exit(2); }
        tcmd[tcmd_n].cyc = (uint64_t)(ms * 245760.0);
        tcmd[tcmd_n].w = (uint32_t)strtoul(e + 1, &e, 16);
        tcmd_n++;
        p = *e == ',' ? e + 1 : e;
    }
}

/* the next timed word if its time has come */
static int tcmd_due(uint64_t cycles, uint32_t *w)
{
    if (tcmd_i >= tcmd_n || cycles < tcmd[tcmd_i].cyc) return 0;
    *w = tcmd[tcmd_i++].w;
    printf("TCMD %llu %08x\n", (unsigned long long)cycles, *w);
    return 1;
}

static void stim_report(void)
{
    for (int i = 0; i < STIM_NETS; i++)
        if (stim_first[i]) printf("STIM net %d first word at cycle %llu\n", i, (unsigned long long)(stim_first[i] - 1));
    for (int i = 0; i < netdump_n; i++) fclose(netdump[i].f);
}

/* (14) the receive images poll from their main loop (no interrupt on the radio): an idle pass of the loop is IDLE_K instructions
 * and counted by the program in DM(IDLE_N) (src/dsp_rx.asm main); the INSNS line reports the instructions minus the idle passes,
 * so every "instructions per frame" budget of tools/ keeps meaning work. Only when DM(IDLE_MAGIC) holds 0x1D1E00nn (nn = K). */
#define IDLE_MAGIC 0xB2437u
#define IDLE_N 0xB243Fu
static uint64_t idle_insns(SharcCore *c)
{
    uint32_t m = sharc_mem_read32(c, IDLE_MAGIC);
    if ((m & 0xFFFFFF00u) != 0x1D1E0000u) return 0;
    uint64_t v = (uint64_t)(m & 0xFF) * sharc_mem_read32(c, IDLE_N);
    return v < c->insns ? v : 0;
}
#endif
