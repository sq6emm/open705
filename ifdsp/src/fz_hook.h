/* Fuzz / audit hooks of the patched runner copy out/ifdsp/sharc_run_iq (tools/fuzzcheck.py, check.sh step "fuzz").
 * Included by build.sh's patched copy of tools/sharc/sharc_run.c after iq_hook.h and pin_hook.h; the runner source
 * under tools/ and qemu-machine/src/* stay as they are (the core copy gets the write hook, see build.sh). Without
 * the options below nothing changes.
 *
 *   --fuzz FILE     the CPU link (needs --cpu) is driven by the script in FILE instead of the model's fixed word
 *                   list. One op per line; one SPI frame (4 bytes, the model's 12000-cycle spacing) per op unless noted:
 *                     c HEX     command word, sent only while HSK0 is low (as the CPU does); while HSK0 is high the
 *                               model reads (FFFFFFFF); after 300 reads in a row the word is sent anyway ("FZ stall")
 *                     f HEX     forced: sent now, whatever HSK0 is        h HEX   sent while HSK0 is HIGH (waits for it,
 *                                                                          20 frames, then sent anyway)
 *                     r         forced read frame FFFFFFFF                p       forced poll frame 80000000
 *                     n HEX NB  forced frame of NB bytes (1..64): the first four bytes are HEX (MSB first), the
 *                               rest repeat them rotated; NB != 4 is a "malformed length" (the SPI slave model of
 *                               sharc_iop.c takes bytes with CS framing: a short frame is dropped, a long one starts
 *                               another word with its tail)
 *                     g CYC     idle gap (no frame) of CYC cycles          s CYC   frame spacing from now on
 *                     v 0|1     log every frame ("FZF cycle hsk0 mosi miso nbytes")     m N     mark: "FZ mark cycle N unf U" (U = SPORT underflows so far)
 *                     q         status poll: 80000000 (when HSK0 is low), then read until HSK0 rises: "FZ status MISO"
 *                               or "FZ status timeout"
 *                     i N       identity query E000000N, then reads: "FZ id N MISO" or "FZ id N timeout"
 *                     e         end of the run (the runner stops; -n is only an upper bound)
 *                   First frame at core cycle 40000000, like the model. Report at the end: "FZSUM ..." line.
 *
 *   --fzmem LO:HI,...   (needs --fuzz or --cpu) data-memory write audit. Ranges in normal-word addresses (hex), the
 *                       memory the program owns; every CORE write (not DMA, not the loader) of the program to memory
 *                       outside them is logged "FZWR cycle pc kind addr phys n" (first 40) and counted. Hook: the
 *                       patched core copy calls sharc_wr_hook for every write16 / write32 / write48 / LW write64 path;
 *                       sharc_watch_hi is set so that the core takes its logging paths (every write passes the hook).
 *   --fzcode LO:HI      the code range in 48-bit addresses: a write that touches it is counted "code" too.
 *   Report: "FZMEM writes N bad B code K iop-regs R" and "FZSTACK maxpcsp P maxlsp L stky S", "FZIOPW a a a ..." (every IOP
 *   register written, hex) at the end.
 *
 *   Output streams (always, with --fuzz): per net "FZNET n words W first C last C maxgap G maxabs A maxz Z rail R over O railjump J (O: cycle + 1 of the first pair with z > 0.7001, else 0; J: rail words whose predecessor in the same slot was below half scale, i.e. a jump to the rail rather than a smooth saturation)", for the
 *   words the board nets receive from the DSP (stim_tx): maxgap = longest distance in core cycles between two
 *   words, maxabs = largest |word|, maxz = largest sqrt(L^2 + R^2) / 2^31 over L / R pairs, rail = words at +-full
 *   scale ((w & 0xFFFFFF00) = 0x7FFFFF00 or 0x80000000). Flags: "PINSUM n states S low-driven C pc P high-driven C" with
 *   --pinsum (see pin_hook.h). */
#ifndef FZ_HOOK_H
#define FZ_HOOK_H
#include <stdlib.h>
#include <string.h>

extern void (*sharc_wr_hook)(SharcCore *, uint32_t, int);
extern int fz_dma;
extern uint32_t sharc_watch_lo, sharc_watch_hi;

/* ---- memory audit ------------------------------------------------------------------------------ */
static int fz_mem_on;
#define FZ_NOK 8
static struct { uint32_t lo, hi; } fz_ok[FZ_NOK];          /* physical short offsets [lo, hi) */
static int fz_nok;
static uint32_t fz_code_lo, fz_code_hi;                    /* physical short offsets of the code */
static uint64_t fz_nwr, fz_nbad, fz_ncode, fz_log;
static uint32_t *fz_iopw;                                   /* writes per IOP register */
static int fz_maxpc, fz_maxls;
static uint64_t fz_nbad_iop;

static uint32_t fz_phys_nw(uint32_t a) { uint32_t o = a - 0x80000u; return ((o >> 17) & 3) * 0x40000u + (o & 0x1FFFF) * 2; }
static uint32_t fz_phys_nw48(uint32_t a) { uint32_t o = a - 0x80000u; return ((o >> 17) & 3) * 0x40000u + (o & 0x1FFFF) * 3; }

static void fz_sample(SharcCore *c)
{
    if (c->pcsp > fz_maxpc) fz_maxpc = c->pcsp;
    if (c->lsp > fz_maxls) fz_maxls = c->lsp;
}

static void fz_wr(SharcCore *c, uint32_t a, int kind)
{
    uint32_t g = 0, n = 0;
    if (fz_dma || !c->insns) return;
    fz_sample(c);
    switch (kind) {
    case 16:
        if (a < 0x100000u) return;
        { uint32_t o = a - 0x100000u; g = ((o >> 18) & 3) * 0x40000u + (o & 0x3FFFF); n = 1; }
        break;
    case 32:
        if (a < 0x40000u) { if (fz_iopw) fz_iopw[a]++; return; }
        if (a < 0x80000u) { uint32_t o = a - 0x40000u; g = ((o >> 16) & 3) * 0x40000u + (o & 0xFFFF) * 4; n = 2; }
        else if (a < 0x100000u) { g = fz_phys_nw(a); n = 2; }
        else return;                                        /* short word: the write16 call counts it */
        break;
    case 48:
        if (a < 0x80000u || a >= 0x100000u) return;
        g = fz_phys_nw48(a); n = 3;
        if (g % 0x40000u + n > 0x40000u) return;
        break;
    case 64:
        if (a < 0x40000u || a >= 0x80000u) return;
        { uint32_t o = a - 0x40000u; g = ((o >> 16) & 3) * 0x40000u + (o & 0xFFFF) * 4; n = 4; }
        break;
    default: return;
    }
    fz_nwr++;
    int ok = 0;
    for (int i = 0; i < fz_nok; i++) if (g >= fz_ok[i].lo && g + n <= fz_ok[i].hi) ok = 1;
    int code = fz_code_hi > fz_code_lo && g < fz_code_hi && g + n > fz_code_lo;
    if (code) fz_ncode++;
    if (!ok || code) {
        fz_nbad++;
        if (fz_log++ < 40)
            printf("FZWR %llu %06x kind %d addr %06x phys %06x n %u%s\n", (unsigned long long)c->cycles, c->pc, kind, a, g, n,
                   code ? " CODE" : "");
    }
}

static void fz_range_parse(const char *arg)
{
    const char *p = arg;
    while (*p && fz_nok < FZ_NOK) {
        char *e;
        uint32_t lo = strtoul(p, &e, 16), hi;
        if (*e != ':') { fprintf(stderr, "bad --fzmem %s\n", arg); exit(2); }
        hi = strtoul(e + 1, &e, 16);
        fz_ok[fz_nok].lo = fz_phys_nw(lo);
        fz_ok[fz_nok].hi = fz_phys_nw(hi - 1) + 2;
        fz_nok++;
        p = *e == ',' ? e + 1 : e;
    }
    fz_mem_on = 1;
}

static void fz_code_parse(const char *arg)
{
    char *e;
    uint32_t lo = strtoul(arg, &e, 16), hi = *e == ':' ? strtoul(e + 1, NULL, 16) : lo;
    fz_code_lo = fz_phys_nw48(lo);
    fz_code_hi = fz_phys_nw48(hi - 1) + 3;
}

/* ---- output stream statistics ---------------------------------------------------------------- */
static struct {
    uint64_t n, first, last, maxgap, rail, railjump;
    int32_t prev[2];
    int64_t maxabs;
    double maxz;
    uint64_t over;                             /* cycle + 1 of the first pair with |z| > 0.7001 (full drive of DFX_TXIF) */
    int32_t l;
} fz_net_s[16];
static int fz_on;
static SharcCore *fz_core;
static uint32_t fz_dump_a, fz_dump_n;

static void fz_net(int i, uint32_t w)
{
    if (!fz_on || i < 0 || i > 15 || !stim_cycles) return;
    uint64_t cy = *stim_cycles;
    int32_t s = (int32_t)w;
    int64_t a = s < 0 ? -(int64_t)s : s;
    if (fz_net_s[i].n) { if (cy - fz_net_s[i].last > fz_net_s[i].maxgap) fz_net_s[i].maxgap = cy - fz_net_s[i].last; }
    else fz_net_s[i].first = cy;
    fz_net_s[i].last = cy;
    if (a > fz_net_s[i].maxabs) fz_net_s[i].maxabs = a;
    if ((w & 0xFFFFFF00u) == 0x7FFFFF00u || (w & 0xFFFFFF00u) == 0x80000000u) {
        fz_net_s[i].rail++;
        if (fz_net_s[i].n >= 2 && llabs((int64_t)fz_net_s[i].prev[fz_net_s[i].n & 1]) < 0x40000000ll) fz_net_s[i].railjump++;   /* a jump to the rail, not a smooth saturation */
    }
    fz_net_s[i].prev[fz_net_s[i].n & 1] = s;
    if (fz_net_s[i].n & 1) {
        double l = fz_net_s[i].l / 2147483648.0, r = s / 2147483648.0, z = sqrt(l * l + r * r);
        if (z > fz_net_s[i].maxz) fz_net_s[i].maxz = z;
        if (z > 0.7001 && !fz_net_s[i].over) {
            fz_net_s[i].over = cy + 1;
            if (fz_dump_n && fz_core) {                /* --fzdump ADDR:N: memory at the first over-range pair, for reproductions */
                printf("FZOVER net %d at %llu z %.4f dump %05x:", i, (unsigned long long)cy, z, fz_dump_a);
                for (unsigned k = 0; k < fz_dump_n; k++) printf(" %08x", sharc_mem_read32(fz_core, fz_dump_a + k));
                printf("\n");
            }
        }
    } else fz_net_s[i].l = s;
    fz_net_s[i].n++;
}

/* ---- scripted CPU link --------------------------------------------------------------------------- */
struct fz_op { char k; uint32_t w, a; };
static struct fz_op *fz_ops;
static size_t fz_nops, fz_opi;
static int fz_sub, fz_tries, fz_verbose, fz_end, fz_stallwarn;
static uint64_t fz_spacing = 12000, fz_frames, fz_short, fz_long, fz_forced_hi, fz_stalls, fz_replies, fz_polls, fz_reads;
static uint64_t fz_hsk_high_frames;

static void fz_parse(const char *file)
{
    FILE *f = fopen(file, "r");
    char line[256];
    size_t cap = 0;
    if (!f) { perror(file); exit(2); }
    while (fgets(line, sizeof line, f)) {
        struct fz_op o = { line[0], 0, 0 };
        unsigned w = 0, a = 0;
        if (line[0] == '#' || line[0] == '\n' || !line[0]) continue;
        if (o.k == 'n') sscanf(line + 1, "%x %u", &w, &a);
        else if (o.k == 'g' || o.k == 's') sscanf(line + 1, "%u", &a);
        else if (o.k == 'v' || o.k == 'i' || o.k == 'm') sscanf(line + 1, "%u", &a);
        else if (o.k == 'c' || o.k == 'f' || o.k == 'h') sscanf(line + 1, "%x", &w);
        o.w = w; o.a = a;
        if (fz_nops == cap) { cap = cap ? cap * 2 : 4096; fz_ops = realloc(fz_ops, cap * sizeof *fz_ops); }
        fz_ops[fz_nops++] = o;
    }
    fclose(f);
    fz_on = 1;
}

static uint32_t fz_send(SharcIop *iop, uint64_t cyc, int hsk0, uint32_t w, int nb)
{
    uint8_t b[64];
    uint32_t miso = 0;
    for (int k = 0; k < nb; k++) b[k] = k < 4 ? (w >> (24 - 8 * k)) & 0xFF : (w >> (8 * ((k + 1) & 3))) & 0xFF;
    for (int k = 0; k < nb; k++) {
        uint8_t m = sharc_iop_spib_byte(iop, b[k], k == 0, k == nb - 1);
        if (k < 4) miso = (miso << 8) | m;
    }
    if (nb < 4) miso <<= 8 * (4 - nb);
    fz_frames++;
    if (nb < 4) fz_short++;
    if (nb > 4) fz_long++;
    if (miso) fz_replies++;
    if (fz_verbose) printf("FZF %llu %d %08x %08x %d\n", (unsigned long long)cyc, hsk0, w, miso, nb);
    return miso;
}

static void fz_frame(SharcCore *c, SharcIop *iop, uint64_t *next)
{
    int hsk0 = (c->flags >> 4) & 1;
    uint64_t cyc = c->cycles;
    uint32_t miso;
    fz_sample(c);
    if (hsk0) fz_hsk_high_frames++;
    for (;;) {
        struct fz_op *o;
        if (fz_opi >= fz_nops) { *next = ~0ull >> 1; return; }
        o = &fz_ops[fz_opi];
        switch (o->k) {
        case 'g': *next = cyc + o->a; fz_opi++; return;
        case 's': fz_spacing = o->a; fz_opi++; continue;
        case 'v': fz_verbose = o->a; fz_opi++; continue;
        case 'm': printf("FZ mark %llu %u unf %u\n", (unsigned long long)cyc, o->a, iop->sp_err_unf); fz_opi++; continue;
        case 'e': fz_end = 1; fz_opi++; *next = ~0ull >> 1; return;
        case 'c':
            if (hsk0 && fz_tries < 300) { fz_tries++; fz_send(iop, cyc, hsk0, 0xFFFFFFFFu, 4); fz_reads++; break; }
            if (hsk0) fz_stalls++;
            fz_tries = 0;
            fz_send(iop, cyc, hsk0, o->w, 4);
            fz_opi++;
            break;
        case 'f': fz_send(iop, cyc, hsk0, o->w, 4); fz_opi++; break;
        case 'h':
            if (!hsk0 && fz_tries < 20) { fz_tries++; break; }            /* wait for HSK0 high: no frame */
            if (hsk0) fz_forced_hi++;
            fz_tries = 0;
            fz_send(iop, cyc, hsk0, o->w, 4);
            fz_opi++;
            break;
        case 'r': fz_send(iop, cyc, hsk0, 0xFFFFFFFFu, 4); fz_reads++; fz_opi++; break;
        case 'p': fz_send(iop, cyc, hsk0, 0x80000000u, 4); fz_polls++; fz_opi++; break;
        case 'n': fz_send(iop, cyc, hsk0, o->w, (int)(o->a < 1 ? 1 : o->a > 64 ? 64 : o->a)); fz_opi++; break;
        case 'q':
            if (fz_sub == 0) {
                if (hsk0 && fz_tries < 300) { fz_tries++; fz_send(iop, cyc, hsk0, 0xFFFFFFFFu, 4); break; }
                fz_tries = 0;
                fz_send(iop, cyc, hsk0, 0x80000000u, 4);
                fz_polls++;
                fz_sub = 1;
                break;
            }
            if (hsk0) {
                miso = fz_send(iop, cyc, hsk0, 0xFFFFFFFFu, 4);
                printf("FZ status %llu %08x\n", (unsigned long long)cyc, miso);
                fz_sub = fz_tries = 0; fz_opi++;
                break;
            }
            if (++fz_tries > 120) {
                printf("FZ status %llu timeout\n", (unsigned long long)cyc);
                fz_sub = fz_tries = 0; fz_opi++;
                break;
            }
            fz_send(iop, cyc, hsk0, 0x80000000u, 4);
            fz_polls++;
            break;
        case 'i':
            if (fz_sub == 0) {
                if (hsk0 && fz_tries < 300) { fz_tries++; fz_send(iop, cyc, hsk0, 0xFFFFFFFFu, 4); break; }
                fz_tries = 0;
                fz_send(iop, cyc, hsk0, 0xE0000000u | o->a, 4);
                fz_sub = 1;
                break;
            }
            if (hsk0) {
                miso = fz_send(iop, cyc, hsk0, 0xFFFFFFFFu, 4);
                if ((miso >> 28) == 0xF) {
                    printf("FZ id %u %llu %08x\n", o->a, (unsigned long long)cyc, miso);
                    fz_sub = fz_tries = 0; fz_opi++;
                    break;
                }
            }
            if (++fz_tries > 120) {
                printf("FZ id %u %llu timeout\n", o->a, (unsigned long long)cyc);
                fz_sub = fz_tries = 0; fz_opi++;
                break;
            }
            if (!hsk0) { fz_send(iop, cyc, hsk0, 0x80000000u, 4); fz_polls++; }    /* the DSP counts frames: the reply is ready at the 3rd */
            break;
        default: fprintf(stderr, "bad fuzz op %c\n", o->k); exit(2);
        }
        *next = cyc + fz_spacing;
        return;
    }
}

/* ---- install / report --------------------------------------------------------------------------- */
static void fz_dump_parse(const char *arg)
{
    char *e;
    fz_dump_a = strtoul(arg, &e, 16);
    fz_dump_n = *e == ':' ? strtoul(e + 1, NULL, 0) : 1;
}

static void fz_init(SharcCore *c)
{
    fz_core = c;
    if (fz_mem_on) {
        fz_iopw = calloc(0x40000, sizeof *fz_iopw);
        sharc_wr_hook = fz_wr;
        sharc_watch_lo = 0xFFFFFFF0u;           /* a range nothing writes to: only makes the core take its logging paths */
        sharc_watch_hi = 0xFFFFFFF8u;
    }
}

static void fz_report(SharcCore *c)
{
    if (fz_on) {
        printf("FZSUM frames %llu short %llu long %llu reads %llu polls %llu replies %llu stalls %llu forced-high %llu hsk0-high-frames %llu ops %zu of %zu\n",
               (unsigned long long)fz_frames, (unsigned long long)fz_short, (unsigned long long)fz_long,
               (unsigned long long)fz_reads, (unsigned long long)fz_polls, (unsigned long long)fz_replies,
               (unsigned long long)fz_stalls, (unsigned long long)fz_forced_hi, (unsigned long long)fz_hsk_high_frames, fz_opi, fz_nops);
        for (int i = 0; i < 16; i++)
            if (fz_net_s[i].n)
                printf("FZNET %d words %llu first %llu last %llu maxgap %llu maxabs %lld maxz %.6f rail %llu over %llu railjump %llu\n", i,
                       (unsigned long long)fz_net_s[i].n, (unsigned long long)fz_net_s[i].first,
                       (unsigned long long)fz_net_s[i].last, (unsigned long long)fz_net_s[i].maxgap,
                       (long long)fz_net_s[i].maxabs, fz_net_s[i].maxz, (unsigned long long)fz_net_s[i].rail, (unsigned long long)fz_net_s[i].over, (unsigned long long)fz_net_s[i].railjump);
    }
    fz_sample(c);
    if (fz_mem_on) {
        unsigned nio = 0;
        for (uint32_t a = 0; a < 0x40000; a++) nio += fz_iopw[a] != 0;
        printf("FZMEM writes %llu bad %llu code %llu iop-regs %u\n", (unsigned long long)fz_nwr, (unsigned long long)fz_nbad,
               (unsigned long long)fz_ncode, nio);
        printf("FZIOPW");
        for (uint32_t a = 0; a < 0x40000; a++) if (fz_iopw[a]) printf(" %05x", a);
        printf("\n");
    }
    if (fz_mem_on || fz_on)
        printf("FZSTACK maxpcsp %d maxlsp %d stky %08x\n", fz_maxpc, fz_maxls, c->stky[0]);
    pin_report();
}
#endif
