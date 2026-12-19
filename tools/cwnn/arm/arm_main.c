/* open705 tools/cwnn/arm: instruction-count image of the neural CW reader (main/modules/cwnn/cwnn*.c, built with the
 * firmware's dg flags: softfp + NEON, -O2). The harness (icount.py) writes the audio (8 kS/s s16) and its length into RAM,
 * _start runs main, which feeds it as the firmware does (50 ms sets, cwnn_step(4) until idle) and parks at done().
 * icount_mark() brackets the measured part. Layout: test/arm/link.ld of main/digi (image 0x20100000, arena 0x20500000). */
#include <stdint.h>
#include <string.h>
#include "cwnn.h"
#include "digi_cw.h"

struct job { uint32_t nsamp, max_st, flags, results, stations, net_frames, frames, mem; char text[2048]; };
volatile struct job icount_job;
#define AUDIO ((const int16_t *)0x20700000)
static uint8_t arena[1600u * 1024u] __attribute__((section(".arena"), aligned(8)));
static uint32_t tl;

/* (freestanding: the firmware takes these from main/bootloader/core/util.c) */
void *memcpy(void *d, const void *s, size_t n) { uint8_t *a = d; const uint8_t *b = s; if (!(((uintptr_t)a | (uintptr_t)b | n) & 3u)) { uint32_t *x = d; const uint32_t *y = s; for (n >>= 2; n; n--) *x++ = *y++; return d; } while (n--) *a++ = *b++; return d; }
void *memmove(void *d, const void *s, size_t n) { uint8_t *a = d; const uint8_t *b = s; if (a < b) while (n--) *a++ = *b++; else { a += n; b += n; while (n--) *--a = *--b; } return d; }
void *memset(void *d, int c, size_t n) { uint8_t *a = d; while (n--) *a++ = (uint8_t)c; return d; }
int memcmp(const void *x, const void *y, size_t n) { const uint8_t *a = x, *b = y; for (; n; n--, a++, b++) if (*a != *b) return *a - *b; return 0; }

void icount_mark(void);
__attribute__((noinline)) void icount_mark(void) { __asm__ volatile(""); }
void icount_call(void);                                   /* around each cwnn_step call: the longest call */
__attribute__((noinline)) void icount_call(void) { __asm__ volatile(""); }
static void on_res(void *u, const digi_result_t *r)
{
    uint32_t i;
    (void)u;
    for (i = 0; r->text[i] && tl + 1u < sizeof icount_job.text; i++) icount_job.text[tl++] = r->text[i];
    icount_job.results++;
}

int main(void)
{
    cwnn_cfg_t c;
    cwnn_t *d;
    uint32_t i;
    struct cwnn_stat s;
    if (icount_job.flags & 0x100u) {                  /* the skimmer's cheap channels alone: max_st classic decoders (digi_cw, f_fixed) */
        static digi_cw_t cw[16];
        uint32_t k, n = icount_job.max_st > 16u ? 16u : icount_job.max_st;
        for (k = 0; k < n; k++) {
            digi_cw_cfg_t cc; memset(&cc, 0, sizeof cc);
            cc.f_fixed = 500.0f + 150.0f * (float)k; cc.max_signals = 1; cc.flags = DIGI_CW_NO_WIDE; cc.on_result = on_res;
            if (digi_cw_init(&cw[k], &cc, arena + k * ((DIGI_CW_ARENA_BYTES + 63u) & ~63u), DIGI_CW_ARENA_BYTES)) { icount_job.results = 0xFFFFFFFFu; return 1; }
        }
        icount_mark();
        for (i = 0; i + 400u <= icount_job.nsamp; i += 400u)
            for (k = 0; k < n; k++) { digi_cw_feed(&cw[k], AUDIO + i, 400u); while (digi_cw_step(&cw[k], 4) == DIGI_BUSY) ; }
        icount_mark();
        icount_job.frames = icount_job.nsamp / 160u; icount_job.stations = n;
        return 0;
    }
    memset(&c, 0, sizeof c);
    c.max_stations = icount_job.max_st; c.flags = icount_job.flags; c.on_result = on_res;
    icount_job.mem = cwnn_bytes();
    if (cwnn_init(arena, sizeof arena, &c)) { icount_job.results = 0xFFFFFFFFu; return 1; }
    d = cwnn_of(arena);
    icount_mark();
    for (i = 0; i + 400u <= icount_job.nsamp; i += 400u) {
        cwnn_feed(d, AUDIO + i, 400u);
        for (;;) { int rc; icount_call(); rc = cwnn_step(d, 4); icount_call(); if (rc != DIGI_BUSY) break; }
    }
    icount_mark();
    cwnn_flush(d);
    cwnn_stats(d, &s);
    icount_job.stations = s.stations; icount_job.net_frames = s.net_frames; icount_job.frames = s.frames;
    return 0;
}

void done(void);
__attribute__((noinline)) void done(void) { for (;;) { } }

__attribute__((naked, section(".head"))) void _start(void)
{
    __asm__ volatile(
        "ldr sp, =__stack_top\n"
        "mrc p15, 0, r0, c1, c0, 2\n orr r0, r0, #0x00f00000\n mcr p15, 0, r0, c1, c0, 2\n"     /* CPACR: cp10/cp11 full access */
        "mov r0, #0x40000000\n vmsr fpexc, r0\n"                                                /* FPEXC.EN */
        "bl main\n bl done\n");
}
