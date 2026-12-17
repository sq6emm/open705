/* --pinlog: print every change of the core FLAGS register (the 16 flag pins: value bit 2n, output
 * enable bit 2n + 1) and every write to SRU2_PIN0 / SRU2_PBEN0 (the DPI_P01..P05 sources and pin
 * enables) with the cycle count and the pc of the writing instruction, for tools/pincheck.py:
 *     PIN <cycle> FLAGS=<hex> SYSCTL=<hex> PC=<hex>
 *     PIN <cycle> SRU2_PIN0=<hex> PC=<hex>
 *     PIN <cycle> SRU2_PBEN0=<hex> PC=<hex>
 * Included into the PATCHED COPY of tools/sharc/sharc_run.c that build.sh makes (out/ifdsp/sharc_run_iq,
 * next to iq_hook.h); the copied runner under tools/ stays as it is. The SRU2 writes are seen by
 * wrapping the core's iop_write callback (pin_wr_hook, called from the patched runner after
 * sharc_iop_init); the IOP sources are not touched. With --ak the codec model's AKLOG lines appear in
 * the same stream, in order. Without --pinlog nothing changes.
 *
 * --pincmd MS:HEX,...   command words sent by the CPU-link model (--cpu) at model time MS (1 ms =
 *                       245760 core cycles) or as soon after as the link is free, AHEAD of the model's
 *                       fixed word list (unlike --tcmd, which waits until that list is exhausted): to
 *                       change the route (word 02) while the converter routine is running. Prints
 *                       "PCMD <cycle> <word>". Used by the conv group of tools/pincheck.py.
 *
 * --pinsum              like --pinlog, but no FLAGS line is printed (the SRU2 lines are); a summary at the end instead
 *                       (pin_report): per flag pin how often each state was seen (input low / input high / driven low /
 *                       driven high, counted only with SYSCTL EPDATA = 011 and after the first instruction) and the cycle / pc
 *                       of the first driven-low / driven-high state. For the minutes-long fuzz runs of tools/fuzzcheck.py. */
#ifndef PIN_HOOK_H
#define PIN_HOOK_H
static int pin_log;
static int pin_sum;             /* --pinsum: no FLAGS lines, only the summary PINSUM lines at the end (long runs) */
static SharcCore *pin_core;
static SharcIop *pin_iop;
static void (*pin_wr_next)(void *, uint32_t, uint32_t);
/* per flag pin n (AMI balls: SYSCTL EPDATA = 011 only, as pincheck.py): how often each state was seen
 * (index = value + 2 * output enable) and the first cycle / pc of "driven low" and "driven high" */
static struct { uint64_t seen[4], first[4]; uint32_t pc[4]; } pin_st[16];
static uint64_t pin_nflags;
/* Direction-write states (2026-12-08, FLAGS pin model of sharc_core.c): a FLAGS write that changes output enables leaves
 * each new output at its pin level until the program's value write ([D] PGR rev 2.4 p.A-12: two writes). If the next
 * FLAGS change follows within PIN_DIR_CYC core cycles with the same enables, the short state is printed as
 *     PINDIR <cycle> FLAGS=<hex> SYSCTL=<hex> PC=<hex> LEN=<cycles>
 * (not as PIN, and not counted in the --pinsum states): tools/pincheck.py group flags checks these states on their own
 * (board_init's pair, <= 8 cycles); every other state is a PIN line as before. */
#define PIN_DIR_CYC 8
static int pin_dpend;
static uint32_t pin_dflags, pin_dsys, pin_dpc, pin_prev;
static uint64_t pin_dcyc;
static void pin_flags_out(uint32_t flags, uint64_t cyc, uint32_t sys, uint32_t pc)
{
    if (((sys >> 21) & 7) == 3 && pin_core->insns) {
        pin_nflags++;
        for (int n = 0; n < 16; n++) {
            int s = ((flags >> (2 * n)) & 1) | (((flags >> (2 * n + 1)) & 1) << 1);
            if (!pin_st[n].seen[s]++) { pin_st[n].first[s] = cyc; pin_st[n].pc[s] = pc; }
        }
    }
    if (pin_sum) return;
    printf("PIN %llu FLAGS=%08x SYSCTL=%08x PC=%06x\n", (unsigned long long)cyc, flags, sys, pc);
}
static void pin_dflush(void)
{
    if (pin_dpend) { pin_dpend = 0; pin_flags_out(pin_dflags, pin_dcyc, pin_dsys, pin_dpc); }
}
static void pin_flags_raw(uint32_t flags);
static void pin_flags(uint32_t flags)
{
    if (!pin_log || !pin_core || !pin_iop) return;
    if (pin_dpend) {
        if (pin_core->cycles - pin_dcyc <= PIN_DIR_CYC && !((flags ^ pin_dflags) & 0xAAAAAAAAu)) {
            pin_dpend = 0;
            if (!pin_sum)
                printf("PINDIR %llu FLAGS=%08x SYSCTL=%08x PC=%06x LEN=%llu\n", (unsigned long long)pin_dcyc, pin_dflags,
                       pin_dsys, pin_dpc, (unsigned long long)(pin_core->cycles - pin_dcyc));
        } else pin_dflush();
    }
    if ((flags ^ pin_prev) & 0xAAAAAAAAu & ~(pin_prev & 0xAAAAAAAAu)) {      /* new outputs: hold it, it may be a direction state */
        pin_prev = flags;
        pin_dpend = 1; pin_dflags = flags; pin_dcyc = pin_core->cycles; pin_dsys = pin_iop->reg[IOP_SYSCTL]; pin_dpc = pin_core->pc;
        return;
    }
    pin_prev = flags;
    pin_flags_raw(flags);
}
static void pin_flags_raw(uint32_t flags)
{
    pin_flags_out(flags, pin_core->cycles, pin_iop->reg[IOP_SYSCTL], pin_core->pc);
}
static void pin_wr(void *opaque, uint32_t a, uint32_t v)
{
    pin_wr_next(opaque, a, v);
    a &= 0x3FFFF;
    if ((a == 0x1C10 || a == 0x1C20) && pin_log) pin_dflush();     /* keep the lines in time order */
    if (a == 0x1C10 || a == 0x1C20)
        printf("PIN %llu SRU2_%s=%08x PC=%06x\n", (unsigned long long)pin_core->cycles,
               a == 0x1C10 ? "PIN0" : "PBEN0", v, pin_core->pc);
}
static void pin_wr_hook(SharcCore *c)
{
    pin_wr_next = c->iop_write;
    c->iop_write = pin_wr;
}
/* --pinlog / --pinsum, at the end of the run: "PINSUM FLAGS-states N" and per flag n one line
 *   PINSUM n in0 in1 low high lowfirst lowpc highfirst highpc     (in = input states, low / high = driven states: counts) */
static void pin_report(void)
{
    if (!pin_log) return;
    if (pin_core && pin_iop) pin_dflush();
    printf("PINSUM FLAGS-states %llu\n", (unsigned long long)pin_nflags);
    for (int n = 0; n < 16; n++)
        printf("PINSUM %d %llu %llu %llu %llu %llu %06x %llu %06x\n", n, (unsigned long long)pin_st[n].seen[0],
               (unsigned long long)pin_st[n].seen[1], (unsigned long long)pin_st[n].seen[2],
               (unsigned long long)pin_st[n].seen[3], (unsigned long long)pin_st[n].first[2], pin_st[n].pc[2],
               (unsigned long long)pin_st[n].first[3], pin_st[n].pc[3]);
}
#define PCMD_MAX 64
static struct { uint64_t cyc; uint32_t w; } pcmd[PCMD_MAX];
static int pcmd_n, pcmd_i;
static void pcmd_parse(const char *arg)
{
    const char *p = arg;
    while (*p && pcmd_n < PCMD_MAX) {
        char *e;
        double ms = strtod(p, &e);
        if (*e != ':') { fprintf(stderr, "bad --pincmd %s\n", arg); exit(2); }
        pcmd[pcmd_n].cyc = (uint64_t)(ms * 245760.0);
        pcmd[pcmd_n].w = (uint32_t)strtoul(e + 1, &e, 16);
        pcmd_n++;
        p = *e == ',' ? e + 1 : e;
    }
}
static int pcmd_due(uint64_t cycles, uint32_t *w)
{
    if (pcmd_i >= pcmd_n || cycles < pcmd[pcmd_i].cyc) return 0;
    *w = pcmd[pcmd_i++].w;
    printf("PCMD %llu %08x\n", (unsigned long long)cycles, *w);
    return 1;
}
#endif

/* ---- --cosim SCRIPT: the main CPU's link as firmware-main's C code drives it (tools/cosim.py) ----------------
 * The script is a list of operations (one per line, '#' comments); the model runs them in order against the DSP
 * program, counts time in core cycles (245.76 per us; the CPU's 384 MHz timer values of main/diag/ and main/probes/ are
 * converted: US(n) = n us) and prints one result line per operation:
 *     CS <index> <cycle> <operation as written> : <status> [t=<us after the start of the operation>] [rd=<hex> ...]
 *     FR <cycle> <mosi> <miso> hsk0=<before>/<after>        one line per 32-bit frame (not with 'quiet')
 *     CSEND <cycle>
 * Status: OK | BUSY (HSK0 stayed high for 2 ms) | NOREPLY (HSK0 not high 500 us after a poll word) | TIMEOUT | FAIL.
 * The operations are the CPU's routines, copied in their order and timing:
 *   send W     main/probes/audio_common/dsplink.c dl_send: wait HSK0 low (<= 2 ms), 5 us, frame, 30 us
 *   poll       dl_poll: [HSK0 low: 5 us, 80000000, wait HSK0 high <= 500 us], 5 us, FFFFFFFF, then 160 us if HSK0 is
 *              still high else 5 us. rd = the word read
 *   drain      main/diag/m_ifdsp.c drain() (= t_dsp.c dl_drain): up to 16 polls while HSK0 is high
 *   put W      m_ifdsp.c put(): up to 3 x (drain; wait HSK0 low <= 2 ms; 5 us; frame; 30 us)
 *   dlword W   t_dsp.c dl_word(): up to 3 x (drain; dl_send) while the status is BUSY
 *   txword W   m_tx_dsp.c mtx_dsp_word(): drain (<= 16 polls); wait <= 2 ms; 5 us; frame; 30 us
 *   dlident R H   dsplink.c dl_identity: dl_send(E000000(R<<1|H)), then up to 18 x dl_poll until class F
 *   ident R H     m_ifdsp.c ident(): drain; 300 us; up to 3 x (drain; dl_identity) while BUSY
 *   settle     t_dsp.c dl_settle(): drain; 300 us; drain
 *   service    m_ifdsp.c mif_service() link part: 2 x (drain; poll); rd = every word read, in order
 *   us N | ms N   delay
 *   boot RATE FILE   m_boot_glue.h mb_sharc_ram(): the stream (bytes of FILE, then ff) one 32-bit word per RATE core
 *              cycles, HSK1 low ends it, HSK0 low pauses (<= 2 s), at most 0x40000 counted bytes; then waits HSK1 low
 *              <= 500 ms when the byte count ended it. Prints words / paused / t of the first HSK1 low, and "BOOTMSG ..."
 *              = the line `dsp load` prints for it (FAILED: IF-DSP boot: <why>, 0x<n> bytes, <p> pauses), same bounds
 *              (SHARC_BYTES 0x40000, SHARC_MAX_PAUSES 0x4000, 10 s) and the pins read right after each word's last clock
 *   mux2       dspfpga.h df_mux(2, 1): word 020000A0 (no HSK0 check), then wait HSK1 high <= 2 s. t = us until high
 *   hsk1 L MS  wait for HSK1 = L (<= MS ms)
 *   noclk / clk   the FPGA's frame clock (SPORT4 FRM) absent / present (frame_hz of the model)
 *   poke A V   write the data word V at address A (hex): a module of the DSP program publishing a status variable
 *   quiet / loud  FR lines off / on
 * Pin levels: HSK0 = FLAG2 output when driven, else HIGH [G, the boot ROM phase needs the stream to go on]; HSK1 =
 * FLAG1 output when driven, else HIGH (R332 pull-up, SM p81 960 470 150 110). One frame = 18 us on the wire (16 us at
 * 2 Mbit/s [main/probes/audio_common/dsplink.c dl_init comment] + inter-byte time [G]). */
static const char *cosim_file;
static SharcCore *cs_c;
static SharcIop *cs_iop;
static int cs_quiet;
static uint32_t cs_frame_hz;
static int cs_bvalid;                   /* a `boot` was accepted: the next mux2 prints the rest of the dsp load line */
static unsigned long cs_bcount, cs_bpaused;
#define CS_US(n) ((uint64_t)((n) * 245.76))
extern long sr_stall_p, sr_stall_max;              /* (v04) sharc_run.c --stall */
extern unsigned long long sr_stall_rng, sr_stall_n, sr_stall_cyc;
extern long sr_slow_pct;                            /* (25K) sharc_run.c --slow */
extern unsigned long long sr_slow_acc, sr_slow_cyc;
static int cs_stall_on;                            /* (v04) script `stall on` / `stall off`: --stall only from there (the boot needs real timing) */
static void cs_run_to(uint64_t t)
{
    while (cs_c->cycles < t && !cs_c->halted) {
        uint64_t s = t - cs_c->cycles, ev;
        if (s > 1000) s = 1000;
        ev = sharc_iop_cycles_to_next_event(cs_iop);
        if (ev && ev < s) s = ev;
        uint64_t r = sharc_core_run(cs_c, s);
        sharc_iop_tick(cs_iop, r);
        if (sr_slow_pct > 0 && cs_stall_on) {      /* (25K) a slower chip: r x PCT / 100 more cycles, the core frozen */
            uint64_t k;
            sr_slow_acc += r * (uint64_t)sr_slow_pct;
            k = sr_slow_acc / 100;
            sr_slow_acc -= k * 100;
            if (k) { cs_c->cycles += k; sharc_iop_tick(cs_iop, k); sr_slow_cyc += k; }
        }
        if (sr_stall_p > 0 && cs_stall_on && cs_c->cycles < t) {
            sr_stall_rng ^= sr_stall_rng << 13; sr_stall_rng ^= sr_stall_rng >> 7; sr_stall_rng ^= sr_stall_rng << 17;
            if (sr_stall_rng % (unsigned long long)sr_stall_p == 0) {
                uint64_t k = 1 + (sr_stall_rng >> 20) % (unsigned long long)sr_stall_max;
                cs_c->cycles += k;
                sharc_iop_tick(cs_iop, k);
                sr_stall_n++; sr_stall_cyc += k;
            }
        }
    }
}
static void cs_gap(double us) { cs_run_to(cs_c->cycles + CS_US(us)); }
static int cs_hsk0(void) { uint32_t f = cs_c->flags; return (f >> 5) & 1 ? (f >> 4) & 1 : 1; }
static int cs_hsk1(void) { uint32_t f = cs_c->flags; return (f >> 3) & 1 ? (f >> 2) & 1 : 1; }
static uint32_t cs_xfer(uint32_t tx)
{
    uint64_t t0 = cs_c->cycles;
    uint32_t v = 0;
    int h0 = cs_hsk0();
    for (int k = 0; k < 4; k++) {
        cs_run_to(t0 + CS_US(4.5) * k);
        v = (v << 8) | sharc_iop_spib_byte(cs_iop, (uint8_t)(tx >> (24 - 8 * k)), k == 0, k == 3);
    }
    cs_run_to(t0 + CS_US(18));
    if (!cs_quiet) printf("FR %llu %08x %08x hsk0=%d/%d\n", (unsigned long long)t0, tx, v, h0, cs_hsk0());
    return v;
}
static int cs_wait_hsk0(int level, double us)        /* 1 = reached */
{
    uint64_t t0 = cs_c->cycles;
    while (cs_hsk0() != level) {
        if (cs_c->cycles - t0 > CS_US(us)) return 0;
        cs_gap(1);
    }
    return 1;
}
#define CS_RD 64
static uint32_t cs_rd[CS_RD];
static int cs_nrd;
static void cs_note(uint32_t v) { if (cs_nrd < CS_RD) cs_rd[cs_nrd++] = v; }
static int cs_send(uint32_t w)
{
    if (!cs_wait_hsk0(0, 2000)) return 1;
    cs_gap(5); cs_xfer(w); cs_gap(30);
    return 0;
}
static int cs_poll(uint32_t *v)
{
    if (!cs_hsk0()) {
        cs_gap(5); cs_xfer(0x80000000u);
        if (!cs_wait_hsk0(1, 500)) return 3;
    }
    cs_gap(5); *v = cs_xfer(0xFFFFFFFFu);
    cs_gap(cs_hsk0() ? 160 : 5);
    return 0;
}
static void cs_drain(void)
{
    uint32_t v;
    for (int i = 0; i < 16 && cs_hsk0(); i++) { if (cs_poll(&v)) break; cs_note(v); }
}
static int cs_ident(uint32_t rec, uint32_t half)
{
    uint32_t v = 0;
    int r = cs_send(0xE0000000u | (rec & 3) << 1 | (half & 1));
    if (r) return r;
    for (int i = 0; i < 18; i++)
        if (!cs_poll(&v)) { cs_note(v); if ((v >> 28) == 0xF) return 0; }
    return 3;
}
static int cs_put(uint32_t w)
{
    for (int i = 0; i < 3; i++) {
        uint64_t t0 = cs_c->cycles;
        cs_drain();
        while (cs_hsk0() && cs_c->cycles - t0 < CS_US(2000)) cs_gap(1);
        if (cs_hsk0()) continue;
        cs_gap(5); cs_xfer(w); cs_gap(30);
        return 0;
    }
    return 1;
}
/* (23C) put with the CPU's own latency: the HSK0-low test, then `us` microseconds before the word goes out (the radio's CPU can be
 * held between its test and the transfer: an interrupt, its bg_poll); the race of a DSP-initiated frame (scope) against a word */
static int cs_putd(uint32_t w, double us)
{
    for (int i = 0; i < 3; i++) {
        uint64_t t0 = cs_c->cycles;
        cs_drain();
        while (cs_hsk0() && cs_c->cycles - t0 < CS_US(2000)) cs_gap(1);
        if (cs_hsk0()) continue;
        cs_gap(us); cs_xfer(w); cs_gap(30);
        return 0;
    }
    return 1;
}
static void cosim_main(SharcCore *c, SharcIop *iop, const char *file)
{
    char line[512];
    FILE *f = fopen(file, "r");
    unsigned idx = 0;
    cs_c = c; cs_iop = iop; cs_frame_hz = iop->frame_hz;
    if (!f) { perror(file); exit(2); }
    while (fgets(line, sizeof line, f) && !c->halted) {
        char op[32] = "", a1[400] = "", *nl;
        unsigned long w = 0, w2 = 0;
        const char *st = "OK";
        uint64_t t0;
        if ((nl = strchr(line, '\n'))) *nl = 0;
        if (line[0] == '#' || !line[0]) continue;
        sscanf(line, "%31s %399s", op, a1);
        w = strtoul(a1, NULL, 16);
        { char *p = strchr(line, ' '); if (p) { p = strchr(p + 1, ' '); if (p) w2 = strtoul(p + 1, NULL, 0); } }
        t0 = c->cycles; cs_nrd = 0;
        if (!strcmp(op, "send")) { if (cs_send((uint32_t)w)) st = "BUSY"; }
        else if (!strcmp(op, "fsend")) { cs_gap(5); cs_xfer((uint32_t)w); cs_gap(30); }   /* no HSK0 check (diag `dsp word`) */
        else if (!strcmp(op, "poll")) { uint32_t v; if (cs_poll(&v)) st = "NOREPLY"; else cs_note(v); }
        else if (!strcmp(op, "drain")) cs_drain();
        else if (!strcmp(op, "stall")) cs_stall_on = !strcmp(a1, "on");
        else if (!strcmp(op, "put")) { if (cs_put((uint32_t)w)) st = "BUSY"; }
        else if (!strcmp(op, "putd")) { if (cs_putd((uint32_t)w, (double)w2)) st = "BUSY"; }
        else if (!strcmp(op, "dlword")) {
            int r = 1;
            for (int i = 0; i < 3 && r == 1; i++) { cs_drain(); r = cs_send((uint32_t)w); }
            if (r) st = "BUSY";
        } else if (!strcmp(op, "txword")) {
            for (int i = 0; i < 16 && cs_hsk0(); i++) { uint32_t v; if (cs_poll(&v)) break; cs_note(v); }
            if (cs_send((uint32_t)w)) st = "BUSY";
        } else if (!strcmp(op, "dlident")) { int r = cs_ident((uint32_t)w, (uint32_t)w2); if (r) st = r == 1 ? "BUSY" : "NOREPLY"; }
        else if (!strcmp(op, "ident")) {
            int r = 1;
            cs_drain(); cs_gap(300);
            for (int i = 0; i < 3 && r == 1; i++) { cs_drain(); r = cs_ident((uint32_t)w, (uint32_t)w2); }
            if (r) st = r == 1 ? "BUSY" : "NOREPLY";
        } else if (!strcmp(op, "settle")) { cs_drain(); cs_gap(300); cs_drain(); }
        else if (!strcmp(op, "service")) {
            for (int i = 0; i < 2; i++) { uint32_t v; cs_drain(); if (!cs_poll(&v)) cs_note(v); else st = "NOREPLY"; }
        } else if (!strcmp(op, "us")) cs_gap((double)strtod(a1, NULL));
        else if (!strcmp(op, "ms")) cs_gap((double)strtod(a1, NULL) * 1000);
        else if (!strcmp(op, "poke")) {                     /* poke ADDR VALUE (hex): a module writing its variable (LK_CL0 ...) */
            unsigned long pa = 0, pv = 0;
            sscanf(line, "%*s %lx %lx", &pa, &pv);
            sharc_mem_write32(c, (uint32_t)pa, (uint32_t)pv);
        }
        else if (!strcmp(op, "quiet")) cs_quiet = 1;
        else if (!strcmp(op, "loud")) cs_quiet = 0;
        else if (!strcmp(op, "noclk")) iop->frame_hz = 1;
        else if (!strcmp(op, "clk")) iop->frame_hz = cs_frame_hz;
        else if (!strcmp(op, "hsk1")) {
            uint64_t tl = c->cycles;
            while (cs_hsk1() != (int)w && c->cycles - tl < CS_US(w2 * 1000)) cs_gap(1);
            if (cs_hsk1() != (int)w) st = "TIMEOUT";
        } else if (!strcmp(op, "mux2")) {
            uint64_t tl;
            cs_xfer(0x020000A0u);
            tl = c->cycles;
            while (!cs_hsk1() && c->cycles - tl < CS_US(2000000)) cs_gap(1);
            if (!cs_hsk1()) st = "TIMEOUT";
            t0 = tl;
            /* after an accepted stream: the rest of `dsp load`'s boot line (m_boot_glue.h:204-207 -> t_dsp.c:262) */
            if (cs_bvalid) {
                if (!cs_hsk1()) printf("BOOTMSG FAILED: IF-DSP boot: HSK1 not high within 2 s of boot select 2, 0x%lx bytes, %lu pauses\n",
                                       cs_bcount, cs_bpaused);
                else printf("BOOTMSG OK HSK1 high after boot select 2 (0x%lx boot bytes, %lu pauses)\n", cs_bcount, cs_bpaused);
                cs_bvalid = 0;
            }
        } else if (!strcmp(op, "boot")) {
            char name[300];
            unsigned long rate = strtoul(a1, NULL, 10), pos = 0, count = 0, paused = 0, words = 0;
            long len;
            uint8_t *d;
            int h1low = 0, done = 0, bad = 0;
            const char *why = "no end of the stream within 10 s";     /* m_boot_glue.h:178 */
            FILE *g;
            uint64_t tstart = c->cycles, th1 = 0, it = 0;
            if (sscanf(line, "%*s %*s %299s", name) != 1 || !(g = fopen(name, "rb"))) { perror("boot file"); exit(2); }
            fseek(g, 0, SEEK_END); len = ftell(g); fseek(g, 0, SEEK_SET);
            d = malloc(len); if (fread(d, 1, len, g) != (size_t)len) exit(2);
            fclose(g);
            cs_gap(500);                                    /* reset released, 500 us (m_boot_glue.h:169) */
            for (;;) {
                uint32_t wire = 0;
                for (int i = 0; i < 4; i++, pos++) wire = wire << 8 | (pos < (unsigned long)len ? d[pos] : 0xFF);
                /* m_boot_glue.h:180 + 185: 32 clocks (RATE core cycles), the word is complete at the last rising edge, and
                 * the CPU reads P7 (HSK0 / HSK1) right after it - before the next word, not one word time later (the radio:
                 * the pause of O705RX03A came at the first ff word after the file, 0xb810 bytes counted) */
                cs_run_to(c->cycles + rate);
                sharc_iop_spi_slave_word(iop, wire);
                words++;
                if ((++it & 0xFFu) == 0 && c->cycles - tstart >= CS_US(10000000)) break;  /* m_boot_glue.h:181-184, SHARC_MAX_MS */
                if (!cs_hsk1()) { h1low = 1; th1 = c->cycles; break; }
                if (!cs_hsk0()) {
                    uint64_t tp = c->cycles;
                    if (++paused > 0x4000) { why = "too many HSK0 pauses"; bad = 1; break; }   /* SHARC_MAX_PAUSES */
                    /* t_dsp.c:189-200 hsk_wait(2000): HSK1 low first, then HSK0 high */
                    while (!cs_hsk0() && cs_hsk1() && c->cycles - tp < CS_US(2000000)) cs_gap(1);
                    if (!cs_hsk1()) { h1low = 1; th1 = c->cycles; break; }
                    if (!cs_hsk0()) { why = "HSK0 stayed low for 2 s (HSK1 high)"; bad = 1; break; }
                    continue;                               /* the word after a pause is not counted */
                }
                if (count >= 0x40000) { done = 1; break; }  /* SHARC_BYTES */
                count += 4;
                if (c->halted) { bad = 1; break; }
            }
            if (done && !h1low) {
                uint64_t tp = c->cycles;
                while (cs_hsk1() && c->cycles - tp < CS_US(500000)) cs_gap(10);
                if (!cs_hsk1()) { h1low = 1; th1 = c->cycles; }
            }
            free(d);
            printf("BOOT words=%lu counted=%lu paused=%lu done=%d hsk1_low=%d t_hsk1_low_us=%.1f spi_slave=%u/%u/%u/%u\n", words, count, paused, done, h1low,
                   h1low ? (th1 - tstart) / 245.76 : -1.0, iop->spi_slave_words, iop->spi_slave_dma, iop->spi_slave_ovf, iop->spi_slave_lost);
            /* the line `dsp load` prints for this part (m_boot_glue.h:194-202 -> t_dsp.c:262 "IF-DSP boot: %s, 0x%x bytes, %u
             * pauses"; the boot select 2 / HSK1-high part is the next operation, mux2) */
            if (!done && !h1low) printf("BOOTMSG FAILED: IF-DSP boot: %s, 0x%lx bytes, %lu pauses\n", why, count, paused);
            else if (!count) printf("BOOTMSG FAILED: IF-DSP boot: HSK1 was low before a word was clocked (no boot), 0x0 bytes, %lu pauses\n", paused);
            else {
                printf("BOOTMSG stream accepted: 0x%lx boot bytes, %lu pauses, %s\n", count, paused, done ? "stream complete" : "stream NOT complete");
                cs_bvalid = 1; cs_bcount = count; cs_bpaused = paused;
            }
            if (bad || !h1low) st = "FAIL";
        } else st = "FAIL";
        printf("CS %u %llu %s : %s t=%.1f", idx++, (unsigned long long)t0, line, st, (c->cycles - t0) / 245.76);
        for (int i = 0; i < cs_nrd; i++) printf(" rd=%08x", cs_rd[i]);
        printf("\n");
    }
    printf("CSEND %llu\n", (unsigned long long)c->cycles);
    fclose(f);
}
