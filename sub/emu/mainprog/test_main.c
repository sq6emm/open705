/* open705 - test program run by emu/rza1.py on an emulated RZ/A1H: it calls the real subprog
 * module through the real register-level HAL (subprog_hal_rza1.c). The harness supplies time,
 * a log sink and the parameter block. */
#include <stdarg.h>
#include "subprog.h"
#include "subbl_job.h"

#define TD(o) (*(volatile uint32_t *)(0xFFF00000u + (o)))     /* harness device */
#define TD_DELAY 0x0
#define TD_MS    0x4
#define TD_PUTC  0x8
#define TD_EXIT  0xC

struct params {                 /* at 0x20200000, written by the harness */
    uint32_t op;                /* 1 = subprog_run, 2 = subdat_extract, 3 = subprog_check_image */
    uint32_t image, image_base, image_len;
    uint32_t stub, stub_len, stub_kind, key, flags, boot_ref;
    uint32_t dat, dat_len, work, work_size, aux1, aux1_max, aux2;
    uint32_t no_open;
    uint32_t boot_crcs, n_boot_crcs;    /* optional list of accepted boot-block CRCs (subprog_job.boot_crcs) */
    /* results */
    int32_t  ret;
    uint32_t aux1_len;
    struct subprog_result res;
};
#define P ((struct params *)0x20200000u)

void subprog_plat_delay_us(uint32_t us) { TD(TD_DELAY) = us; }
uint32_t subprog_plat_ms(void) { return TD(TD_MS); }

static void putc_(char c) { TD(TD_PUTC) = (uint8_t)c; }

void subprog_plat_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    for (; *fmt; fmt++) {
        unsigned width = 0, zero = 0;
        if (*fmt != '%') { putc_(*fmt); continue; }
        fmt++;
        if (*fmt == '0') { zero = 1; fmt++; }
        while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (unsigned)(*fmt++ - '0');
        if (*fmt == 's') { const char *s = va_arg(ap, const char *); while (*s) putc_(*s++); }
        else if (*fmt == 'u' || *fmt == 'x') {
            unsigned base = *fmt == 'u' ? 10 : 16, v = va_arg(ap, unsigned), n = 0;
            char tmp[12];
            do { tmp[n++] = "0123456789abcdef"[v % base]; v /= base; } while (v);
            while (n < width) tmp[n++] = zero ? '0' : ' ';
            while (n) putc_(tmp[--n]);
        } else putc_(*fmt);
    }
    va_end(ap);
    putc_('\n');
}

static int rd_mem(void *ctx, uint32_t off, uint8_t *buf, uint32_t n)
{
    (void)ctx;
    if (off > P->dat_len || n > P->dat_len - off) return -1;
    for (uint32_t i = 0; i < n; i++) buf[i] = ((const uint8_t *)P->dat)[off + i];
    return 0;
}

static void run(void)
{
    struct subprog_job j = { (const uint8_t *)P->image, P->image_base, P->image_len,
                             (const uint8_t *)P->stub, (uint16_t)P->stub_len, (uint8_t)P->stub_kind,
                             (uint8_t)P->key, (uint8_t)P->flags, (const uint8_t *)P->boot_ref,
                             (const uint32_t *)P->boot_crcs, P->n_boot_crcs };
    switch (P->op) {
    case 1:
        if (!P->no_open) subprog_rza1_open();
        P->ret = subprog_run(subprog_rza1_hal(), &j, &P->res);
        break;
    case 2:
        P->ret = subdat_extract(rd_mem, 0, (uint8_t *)P->work, P->work_size,
                                (uint8_t *)P->aux1, P->aux1_max, &P->aux1_len, (uint8_t *)P->aux2);
        break;
    case 3:
        P->ret = subprog_check_image(&j);
        break;
    case 4:                     /* boot-region job: image = BBW code, stub = old region, boot_ref = new, work = out */
        P->ret = subbl_job_build((const uint8_t *)P->image, P->image_len, (const uint8_t *)P->stub,
                                 (const uint8_t *)P->boot_ref, (uint8_t *)P->work);
        break;
    default:
        P->ret = -99;
    }
}

__attribute__((naked, section(".start"))) void _start(void)
{
    __asm__("ldr sp, =0x201F0000\n bl cmain\n b .\n");
}

void cmain(void)
{
    extern char __bss[], __ebss[];
    for (char *p = __bss; p < __ebss; p++) *p = 0;
    run();
    TD(TD_EXIT) = 0;
    for (;;) { }
}
