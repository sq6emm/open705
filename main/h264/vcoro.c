/* vcoro.c - see vcoro.h (open705, GPL-3.0-or-later, own code) */
#include "vcoro.h"
#include "vlibc.h"

void vcoro_switch(uint32_t *save, const uint32_t *load);
void vcoro_entry(void);
void vcoro_finished(vcoro_t *c) __attribute__((noreturn));
static vcoro_t *cur;

void vcoro_init(vcoro_t *c, void *stack, size_t bytes, void (*fn)(void *), void *arg)
{
    uintptr_t top = ((uintptr_t)stack + bytes) & ~(uintptr_t)7u;
    vd_memset(c, 0, sizeof *c);
    vd_memset(stack, 0xA5, bytes);
    c->stack = stack; c->stack_bytes = bytes;
    c->self[0] = (uint32_t)(uintptr_t)fn;      /* r4 */
    c->self[1] = (uint32_t)(uintptr_t)arg;     /* r5 */
    c->self[2] = (uint32_t)(uintptr_t)c;       /* r6 */
    c->self[8] = (uint32_t)top;                /* sp */
    c->self[9] = (uint32_t)(uintptr_t)vcoro_entry;   /* lr */
    c->self[10] = 0x03000000u;                 /* FPSCR: default NaN + flush to zero, as the RunFast mode the libraries assume */
}
int vcoro_resume(vcoro_t *c)
{
    vcoro_t *prev = cur;
    if (c->done || c->running) return !c->done;
    c->running = 1; c->resumes++; cur = c;
    vcoro_switch(c->caller, c->self);
    cur = prev; c->running = 0;
    return !c->done;
}
void vcoro_yield(void)
{
    vcoro_t *c = cur;
    if (!c) return;
    c->yields++;
    vcoro_switch(c->self, c->caller);
}
int vcoro_inside(void) { return cur != 0; }
void vcoro_finished(vcoro_t *c)
{
    c->done = 1;
    vcoro_switch(c->self, c->caller);
    for (;;) ;
}
size_t vcoro_stack_used(const vcoro_t *c)
{
    size_t i = 0;
    while (i < c->stack_bytes && c->stack[i] == 0xA5) i++;
    return c->stack_bytes - i;
}
