/* open705 module DV-DSP: co-simulation link to ICOM's own DV-DSP program (IC553 region 0) running on the
 * C55x core + C5517 peripheral model of the project's QEMU machine (sources: <qemu7300>/
 * qemu-machine/src/c55x_{core,dec,periph}.c, compiled in unchanged by build.sh; this file is the board glue,
 * modelled on tools/c55x/c55x_run.c --master of that tree). The Unicorn harness (emu/diag/m_dvdsp_model.py,
 * class RefDv) starts one process per reset release and talks lines on stdin / stdout:
 *     X <hh> <t_ns>     run the DSP to time t (ns since the reset release), exchange one McSPI byte  -> "<miso> <req> <demp>"
 *     Q <t_ns>          run to t                                                                  -> "<req> <demp>"
 *     P <0|1> <t_ns>    DSP_PD level (GP16; INT0 on the falling edge, as c55x.c rza1h_c55_pd)       -> "<req> <demp>"
 *     M <hz> <amp>      I2S0 RX (DDX_DVI, both channels): sine, amp 0..1 (0 = silence, the default) -> "ok"
 *     S                 statistics                                                                -> one line
 * Nothing of ICOM's program is copied or changed: the image is read from the file given on the command
 * line (the IC553 content decoded from the user's own .dat) and executed.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "c55x_core.h"
#include "c55x_periph.h"

static uint8_t *img; static size_t img_len;
static int fl_st, fl_cmd; static uint32_t fl_addr;
static void fl_cs(void *o, int cs, bool act) { (void)o; (void)cs; (void)act; fl_st = 0; }
static uint8_t fl_xfer(void *o, int cs, uint8_t mosi)       /* IS25LP016D: READ 03, FAST READ 0B, RDSR 05 (c55x_run.c) */
{
    (void)o;
    if (cs != 0) return 0xFF;
    switch (fl_st) {
    case 0: fl_cmd = mosi; fl_addr = 0; fl_st = (mosi == 0x03 || mosi == 0x0B) ? 1 : mosi == 0x05 ? 10 : 9; return 0xFF;
    case 1: case 2: case 3: fl_addr = (fl_addr << 8) | mosi; fl_st = fl_st == 3 ? (fl_cmd == 0x0B ? 4 : 5) : fl_st + 1; return 0xFF;
    case 4: fl_st = 5; return 0xFF;
    case 5: { uint8_t v = img[fl_addr % img_len]; fl_addr = (fl_addr + 1) & 0x1FFFFF; return v; }
    case 10: return 0x00;
    default: return 0xFF;
    }
}
static void plog(void *o, const char *m) { (void)o; if (getenv("C55LINK_LOG")) fprintf(stderr, "c55: %s\n", m); }

static double tone_hz = 1000.0, tone_amp = 0.0, tx_sum[2];
static uint64_t i2s_n, tx_nz[2];
static void i2s_cb(void *o, int n, const uint32_t tx[2], uint32_t rx[2])
{
    (void)o;
    if (n != 0) return;
    double x = tone_amp * sin(2 * 3.14159265358979 * tone_hz * (double)i2s_n / 48000.0);
    rx[0] = rx[1] = (uint32_t)(int32_t)(x * 2147483647.0);
    for (int ch = 0; ch < 2; ch++) { double v = (int32_t)tx[ch] / 2147483648.0; tx_sum[ch] += v * v; if (tx[ch]) tx_nz[ch]++; }
    i2s_n++;
}
static uint32_t gpio_lv;
static void gpio_cb(void *o, uint32_t lv, uint32_t dir) { (void)o; gpio_lv = lv & dir; }

static C55Core cpu; static C55Periph per;
static double t_ns;                         /* DSP time reached */
static void run_to(double t)
{
    while (t_ns < t && !cpu.halted) {
        double hz = c55p_sysclk_hz(&per); if (hz < 1000.0) hz = 1000.0;
        double want = (t - t_ns) * hz / 1e9;
        uint64_t n = want > 11059.0 ? 11059 : want < 1.0 ? 1 : (uint64_t)want, c0 = cpu.cycles;
        c55_core_run(&cpu, n);
        if (cpu.idle) cpu.cycles += n;      /* (c55x_run.c: an idling core still lets time pass) */
        if (cpu.cycles == c0) cpu.cycles += n;
        t_ns += (double)(cpu.cycles - c0) * 1e9 / hz;
    }
}
int main(int argc, char **argv)
{
    char ln[128];
    if (argc < 2) { fprintf(stderr, "usage: c55link <IC553 image>\n"); return 2; }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 2; }
    fseek(f, 0, SEEK_END); img_len = (size_t)ftell(f); fseek(f, 0, SEEK_SET);
    img = malloc(img_len);
    if (fread(img, 1, img_len, f) != img_len) return 2;
    fclose(f);
    c55_core_init(&cpu);
    C55Host h = { 0 };
    h.spi_cs = fl_cs; h.spi_xfer = fl_xfer; h.log = plog; h.gpio_out = gpio_cb; h.i2s_frame = i2s_cb;
    c55p_init(&per, &cpu, &h);
    c55p_i2s_set_ext_fs(&per, 0, 48000.0);  /* FPGA frame clock MCLK / 256 (c55x.c 813-815) */
    cpu.log = plog;
    c55_core_reset(&cpu, 0, 0);
    uint32_t bcyc = 0;
    int32_t entry = c55p_boot_rom(&per, &bcyc);
    if (entry < 0) { printf("boot-fail\n"); fflush(stdout); return 1; }
    cpu.pc = (uint32_t)entry; cpu.cycles += bcyc;
    printf("boot %06x %u\n", (unsigned)entry, (unsigned)bcyc); fflush(stdout);
    while (fgets(ln, sizeof ln, stdin)) {
        unsigned v = 0; double t = 0, a = 0, b = 0;
        if (ln[0] == 'X' && sscanf(ln + 1, "%x %lf", &v, &t) == 2) {
            run_to(t);
            unsigned r = (unsigned)c55p_mcspi_slave_xfer(&per, v) & 0xFFu;
            printf("%02x %u %u\n", r, (gpio_lv >> 15) & 1, (gpio_lv >> 17) & 1);
        } else if (ln[0] == 'Q' && sscanf(ln + 1, "%lf", &t) == 1) {
            run_to(t); printf("%u %u\n", (gpio_lv >> 15) & 1, (gpio_lv >> 17) & 1);
        } else if (ln[0] == 'P' && sscanf(ln + 1, "%u %lf", &v, &t) == 2) {
            run_to(t);
            c55p_gpio_set_in(&per, 1u << 16, v ? 1u << 16 : 0);
            if (!v) c55_core_irq(&cpu, 2);
            printf("%u %u\n", (gpio_lv >> 15) & 1, (gpio_lv >> 17) & 1);
        } else if (ln[0] == 'M' && sscanf(ln + 1, "%lf %lf", &a, &b) == 2) {
            tone_hz = a; tone_amp = b; printf("ok\n");
        } else if (ln[0] == 'S') {
            printf("t_ms %.3f i2s %llu txrmsL %.4f txrmsR %.4f nzL %llu nzR %llu sysclk %.0f halted %d pc %06x %s\n", t_ns / 1e6,
                   (unsigned long long)i2s_n, i2s_n ? sqrt(tx_sum[0] / (double)i2s_n) : 0.0, i2s_n ? sqrt(tx_sum[1] / (double)i2s_n) : 0.0,
                   (unsigned long long)tx_nz[0], (unsigned long long)tx_nz[1], c55p_sysclk_hz(&per), cpu.halted, cpu.pc, cpu.errbuf);
        } else printf("?\n");
        fflush(stdout);
    }
    return 0;
}
