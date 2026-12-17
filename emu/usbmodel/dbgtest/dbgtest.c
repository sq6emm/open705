/* debuggee for the emulated GDB session: linked into user RAM (0x20100000), entered at `entry`
 * with lr = the monitor's user_return, so a normal return lands back in the monitor. */
volatile unsigned counter = 0x705;
unsigned table[8];

__attribute__((noinline)) unsigned compute(unsigned a, unsigned b)
{
    unsigned s = 0;
    for (unsigned i = 0; i < 8; i++) { table[i] = a * i + b; s += table[i]; }
    return s;
}

__attribute__((noinline, target("thumb"))) unsigned thumb_fn(unsigned x)
{
    x = x * 3 + 1;
    if (x & 1) x += 5;
    return x ^ counter;
}

__attribute__((noinline)) void crash(void)
{
    *(volatile unsigned *)0xFFFFFF00u = 0xDEADu;         /* deliberate data abort */
}

unsigned entry(unsigned a, unsigned b)
{
    unsigned r = compute(a, b);
    r += thumb_fn(r);
    counter = r;
    if (a == 0x666) crash();
    return r;
}
