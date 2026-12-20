/* open705 DV-DSP phase 1: our own C55x program (dsp-dv/) on the C55x core + C5517 peripheral model
 * (dsp-dv/qemu-machine/src, a copy of the project's QEMU machine sources, see dsp-dv/README.md).
 *
 * The board around IC602 as far as the program sees it (docs/DVDSP.md section 1):
 *   - boot: the C5517 ROM reads a 09AA table through SPI_CS0 (straps BootMode 010110 = SPI boot, SM p84).
 *     On the radio the bytes come from the FPGA's DV boot buffer (fpga/rtl/dvboot.v, image OWN21D), which
 *     the main CPU fills over RSPI3; here they come from the file given on the command line (= that buffer).
 *     The ROM model reads with READ 03 + 24-bit address, as from a real serial flash.
 *   - McSPI slave = the RSPI0 link (DSP_CK / DSP_STB / DSP_SO / DSP_SI), GP15 = DSP_REQ, GP17 = DSP_DEMP
 *     (our program: RDY), GP16 + INT0 = DSP_PD.
 * Line protocol on stdin / stdout (times in ns since the reset release, monotonic):
 *     X <hh> <t>      run to t, exchange one McSPI byte                 -> "<miso hh> <req> <rdy>" (MISO one word late, as the chip)
 *     Q <t>           run to t                                          -> "<req> <rdy>"
 *     P <0|1> <t>     run to t, DSP_PD level (GP16; INT0 on the falling edge) -> "<req> <rdy>"
 *     S               statistics                                        -> "key value ..." on one line
 * Other use:
 *     dvsim --dis <image>     disassembly of every section of a boot image (byte address, bytes, syntax)
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "c55x_core.h"
#include "c55x_periph.h"

static uint8_t *img;
static size_t img_len;
static int fl_st, fl_cmd;
static uint32_t fl_addr;
static uint64_t fl_reads;                   /* data bytes served (the FPGA buffer's "served" counter) */

static void fl_cs(void *o, int cs, bool act) { (void)o; (void)cs; (void)act; fl_st = 0; }
static uint8_t fl_xfer(void *o, int cs, uint8_t mosi)   /* a 24-bit serial flash: READ 03, FAST READ 0B, RDSR 05 */
{
    (void)o;
    if (cs != 0) return 0xFF;
    switch (fl_st) {
    case 0: fl_cmd = mosi; fl_addr = 0; fl_st = (mosi == 0x03 || mosi == 0x0B) ? 1 : mosi == 0x05 ? 10 : 9; return 0xFF;
    case 1: case 2: case 3:
        fl_addr = (fl_addr << 8) | mosi;
        fl_st = fl_st == 3 ? (fl_cmd == 0x0B ? 4 : 5) : fl_st + 1;
        return 0xFF;
    case 4: fl_st = 5; return 0xFF;
    case 5: {                               /* beyond the buffer: 00 (dvboot.v: a zero word ends the section list) */
        uint8_t v = fl_addr < img_len ? img[fl_addr] : 0x00;
        fl_addr++; fl_reads++;
        return v;
    }
    case 10: return 0x00;
    default: return 0xFF;
    }
}

static int quiet = 1;
static void plog(void *o, const char *m) { (void)o; if (!quiet) fprintf(stderr, "c55: %s\n", m); }

static uint32_t gpio_lv, gpio_dir;
static void gpio_cb(void *o, uint32_t lv, uint32_t dir) { (void)o; gpio_lv = lv; gpio_dir = dir; }
static unsigned req(void) { return (gpio_dir >> 15 & 1) ? (gpio_lv >> 15) & 1 : 0; }     /* DSP_REQ: 100k pull-down (SM p84) */
static unsigned rdy(void) { return (gpio_dir >> 17 & 1) ? (gpio_lv >> 17) & 1 : 0; }     /* DSP_DEMP: pull-down (SM p84) */

static C55Core cpu;
static C55Periph per;
static double t_ns;                         /* DSP time reached */
static uint64_t idle_cyc, xfers, pd_edges;
static int latency = 1;
static unsigned pipe = 0x00;                /* (radio run 3 read 00 as the stale first byte) */
static void run_to(double t)
{
    while (t_ns < t && !cpu.halted) {
        double hz = c55p_sysclk_hz(&per);
        if (hz < 1000.0) hz = 1000.0;
        double want = (t - t_ns) * hz / 1e9;
        uint64_t n = want > 20000.0 ? 20000 : want < 1.0 ? 1 : (uint64_t)want, c0 = cpu.cycles;
        bool was_idle = cpu.idle;
        c55_core_run(&cpu, n);
        if (cpu.idle) { uint64_t d = cpu.cycles - c0; if (d < n) cpu.cycles = c0 + n; if (was_idle) idle_cyc += cpu.cycles - c0; }
        if (cpu.cycles == c0) cpu.cycles += n;
        t_ns += (double)(cpu.cycles - c0) * 1e9 / hz;
    }
}

static int load(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); return -1; }
    fseek(f, 0, SEEK_END); img_len = (size_t)ftell(f); fseek(f, 0, SEEK_SET);
    img = malloc(img_len ? img_len : 1);
    if (fread(img, 1, img_len, f) != img_len) { fclose(f); return -1; }
    fclose(f);
    return 0;
}

static unsigned be16(size_t o) { return o + 1 < img_len ? ((unsigned)img[o] << 8) | img[o + 1] : 0; }

static int dis(void)
{
    size_t o = 0;
    if (be16(0) != 0x09AA) { printf("no 09AA signature\n"); return 1; }
    printf("entry %06x\n", (be16(2) << 16) | be16(4));
    unsigned nreg = be16(6);
    o = 8 + 4u * nreg;
    for (;;) {
        unsigned n = be16(o);
        if (!n) break;
        uint32_t wa = ((uint32_t)be16(o + 2) << 16) | be16(o + 4);
        size_t d = o + 6;
        printf("section: %u words at word %06x (byte %06x)\n", n, wa, wa * 2);
        if (wa * 2 >= 0x10000) {            /* code (SARAM): decode */
            uint32_t pc = wa * 2, end = pc + 2 * n;
            if (pc == 0x10000) {            /* our layout: 32 interrupt vectors (24-bit ISR address in bytes 1..3) first */
                for (int v = 0; v < 32; v++) {
                    size_t q = d + 8u * (unsigned)v;
                    printf("vector %2d -> %06x\n", v, ((unsigned)img[q + 1] << 16) | ((unsigned)img[q + 2] << 8) | img[q + 3]);
                }
                pc += 256;
            }
            while (pc < end) {
                uint8_t b[16] = { 0 };
                for (int i = 0; i < 16 && d + (pc - wa * 2) + i < img_len; i++) b[i] = img[d + (pc - wa * 2) + i];
                C55Insn in;
                int len = c55_decode(b, 16, &in);
                char s[200];
                if (len <= 0) { printf("%06x  %02x  (invalid)\n", pc, b[0]); pc++; continue; }
                c55_disas(&in, pc, s, sizeof s);
                printf("%06x  ", pc);
                for (int i = 0; i < 8; i++) printf(i < len ? "%02x" : "  ", b[i]);
                printf("  %s\n", s);
                pc += (uint32_t)len;
            }
        }
        o += 2 + 4 + 2 * (((n + 2 + 3) & ~3u) - 2);
    }
    return 0;
}

int main(int argc, char **argv)
{
    char ln[128];
    if (argc == 3 && !strcmp(argv[1], "--dis")) { if (load(argv[2])) return 2; return dis(); }
    if (argc < 2) { fprintf(stderr, "usage: dvsim <boot image> | dvsim --dis <boot image>\n"); return 2; }
    if (getenv("DVSIM_LOG")) quiet = 0;
    if (getenv("DVSIM_NOLATENCY")) latency = 0;
    if (load(argv[1])) return 2;
    c55_core_init(&cpu);
    C55Host h = { 0 };
    h.spi_cs = fl_cs; h.spi_xfer = fl_xfer; h.log = plog; h.gpio_out = gpio_cb;
    c55p_init(&per, &cpu, &h);
    cpu.log = plog;
    c55_core_reset(&cpu, 0, 0);
    uint32_t bcyc = 0;
    int32_t entry = c55p_boot_rom(&per, &bcyc);
    if (entry < 0) { printf("boot-fail\n"); fflush(stdout); return 1; }
    cpu.pc = (uint32_t)entry;
    cpu.cycles += bcyc;
    t_ns = (double)bcyc * 1e9 / c55p_sysclk_hz(&per);
    printf("boot %06x %.3f %llu\n", (unsigned)entry, t_ns / 1e6, (unsigned long long)fl_reads);
    fflush(stdout);
    while (fgets(ln, sizeof ln, stdin)) {
        unsigned v = 0;
        double t = 0;
        if (ln[0] == 'X' && sscanf(ln + 1, "%x %lf", &v, &t) == 2) {
            run_to(t);
            unsigned r = (unsigned)c55p_mcspi_slave_xfer(&per, v & 0xFFu) & 0xFFu;
            /* the real McSPI slave (radio run 3, 2026-12-19): the word shifted out is what its shift register took at the END of
             * the previous word, so whatever the program writes into TX appears one word later than in the model: modelled here
             * as a one-word pipeline on MISO (DVSIM_NOLATENCY=1: the model alone, TX at the exchange itself) */
            if (latency) { unsigned o = pipe; pipe = r; r = o; }
            xfers++;
            printf("%02x %u %u\n", r, req(), rdy());
        } else if (ln[0] == 'Q' && sscanf(ln + 1, "%lf", &t) == 1) {
            run_to(t);
            printf("%u %u\n", req(), rdy());
        } else if (ln[0] == 'P' && sscanf(ln + 1, "%u %lf", &v, &t) == 2) {
            run_to(t);
            uint32_t old = per.gpio_in >> 16 & 1;
            c55p_gpio_set_in(&per, 1u << 16, v ? 1u << 16 : 0);
            if (old && !v) c55_core_irq(&cpu, 2);           /* INT0: falling edge of DSP_PD (SM p84: DSP_PD -> INT0 + GP16) */
            pd_edges++;
            printf("%u %u\n", req(), rdy());
        } else if (ln[0] == 'S') {
            printf("t_ms %.3f sysclk %.0f cycles %llu idle_cycles %llu idle %d halted %d pc %06x xfers %llu pd_edges %llu boot_bytes %llu err %s\n",
                   t_ns / 1e6, c55p_sysclk_hz(&per), (unsigned long long)cpu.cycles, (unsigned long long)idle_cyc, cpu.idle,
                   cpu.halted, cpu.pc, (unsigned long long)xfers, (unsigned long long)pd_edges, (unsigned long long)fl_reads,
                   cpu.errbuf[0] ? cpu.errbuf : "-");
        } else printf("?\n");
        fflush(stdout);
    }
    return 0;
}
