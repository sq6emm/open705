/* vcoro.h - a minimal coroutine for the open705 main loop (GPL-3.0-or-later, own code): long work (the H.264 decoder) runs on
 * its own stack and gives the CPU back at points it chooses (vcoro_yield), so the main loop never waits for a whole picture.
 * One coroutine runs at a time; resume / yield are plain function calls (no interrupts involved), ARM only (vswitch.S). */
#ifndef VCORO_H
#define VCORO_H
#include <stddef.h>
#include <stdint.h>
#define VCORO_CTX_WORDS 28                  /* r4-r11, sp, lr, fpscr + d8-d15 (vswitch.S) */
typedef struct vcoro {
    uint32_t self[VCORO_CTX_WORDS] __attribute__((aligned(8)));     /* the coroutine while it is suspended */
    uint32_t caller[VCORO_CTX_WORDS] __attribute__((aligned(8)));   /* the resumer while the coroutine runs */
    uint8_t *stack; size_t stack_bytes;
    volatile uint8_t running, done;
    uint32_t resumes, yields;
} vcoro_t;
/* fn(arg) is started by the first vcoro_resume; the stack is filled with a pattern (vcoro_stack_used measures the depth) */
void vcoro_init(vcoro_t *c, void *stack, size_t bytes, void (*fn)(void *), void *arg);
int  vcoro_resume(vcoro_t *c);              /* runs it until it yields or returns: 1 = suspended, 0 = finished */
void vcoro_yield(void);                     /* inside a coroutine: back to the vcoro_resume that runs it (no-op outside) */
int  vcoro_inside(void);                    /* 1 while a coroutine runs */
size_t vcoro_stack_used(const vcoro_t *c);
#endif
