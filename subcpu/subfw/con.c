/* open705 sub diagnostic firmware - text console on USART2 (PA2 SUBTXD / PA3 SUBRXD, CP901),
 * 115200 8N1. Output goes through a ring buffer drained by the main loop; nothing blocks. */
#include <stdarg.h>
#include "fw.h"

static uint8_t ring[512];
static volatile uint16_t head, tail;
static uint8_t up;

void con_init(void)
{
    RCC_APB1ENR |= 1u << 17;
    USART2->CR1 = 0;
    USART2->BRR = 139;                                          /* 16 MHz / 115200 */
    USART2->CR1 = 0x0D;                                         /* UE, RE, TE */
    GPIOA->AFRL = (GPIOA->AFRL & ~0xFF00u) | 0x4400u;           /* PA2, PA3 = AF4 */
    GPIOA->MODER = (GPIOA->MODER & ~0xF0u) | 0xA0u;
    up = 1;
}

void con_off(void)
{
    con_flush();
    USART2->CR1 = 0;
    RCC_APB1ENR &= ~(1u << 17);
    GPIOA->MODER = (GPIOA->MODER & ~0xF0u) | 0x10u;             /* as stock: PA2 output low, PA3 input */
    up = 0;
}

static void putc_(char c)
{
    unsigned n = (head + 1u) % sizeof ring;
    if (n == tail) return;                                      /* full: drop */
    ring[head] = (uint8_t)c;
    head = (uint16_t)n;
}

void con_poll(void)
{
    if (!up) { tail = head; return; }
    while (tail != head && (USART2->ISR & 0x80)) {
        USART2->TDR = ring[tail];
        tail = (uint16_t)((tail + 1u) % sizeof ring);
    }
}

void con_flush(void)
{
    for (unsigned guard = 0; up && tail != head && guard < 2000000; guard++) con_poll();
    for (unsigned guard = 0; up && !(USART2->ISR & 0x40) && guard < 20000; guard++) { }
}

int con_getc(void)
{
    if (!up) return -1;
    if (USART2->ISR & 0x08) USART2->ICR = 0x08;                 /* overrun */
    if (!(USART2->ISR & 0x20)) return -1;
    return (int)(USART2->RDR & 0xFF);
}

void con_printf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    for (; *fmt; fmt++) {
        unsigned width = 0, zero = 0;
        if (*fmt != '%') { if (*fmt == '\n') putc_('\r'); putc_(*fmt); continue; }
        fmt++;
        if (*fmt == '0') { zero = 1; fmt++; }
        while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (unsigned)(*fmt++ - '0');
        if (*fmt == 's') { const char *s = va_arg(ap, const char *); while (*s) putc_(*s++); }
        else if (*fmt == 'u' || *fmt == 'x' || *fmt == 'd') {
            unsigned base = *fmt == 'x' ? 16 : 10, v = va_arg(ap, unsigned), n = 0;
            char tmp[12];
            if (*fmt == 'd' && (int)v < 0) { putc_('-'); v = 0u - v; }
            do { tmp[n++] = "0123456789abcdef"[v % base]; v /= base; } while (v);
            while (n < width) tmp[n++] = zero ? '0' : ' ';
            while (n) putc_(tmp[--n]);
        } else putc_(*fmt);
    }
    va_end(ap);
}
