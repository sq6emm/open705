/* open705 bootloader - GDB Remote Serial Protocol stub on the console link (USB CDC).
 *
 * Entered automatically when a '$' arrives at the start of a console line (or with `gdb`);
 * left by D (detach), k (kill) or Ctrl-D outside a packet.
 *   qSupported qXfer:features:read (target.xml: org.gnu.gdb.arm.core) QStartNoAckMode qAttached qC
 *   qfThreadInfo qRcmd (console commands: `monitor <cmd>`)  ?  g G p P  m M X  c s C S  Z0 z0  k D  vKill H T
 * Registers: r0-r12 sp lr pc (0..15), cpsr (25; 16 also accepted). The debuggee always runs in SYS
 * mode with IRQ/FIQ masked; breakpoints are permanently-undefined instructions written to RAM.
 * Stop replies: T05 breakpoint/step/return-to-monitor, T04 undefined instruction, T0b data/prefetch
 * abort (fault registers go to the log and to `monitor regs`), T02 interrupt.
 * All memory access is guarded (bad address -> E14) and writes obey addr_write_allowed() (-> E0d). */
#include "mon.h"
#include "usb/usb0.h"

#define PKT 2048
#define NBP 32
int gdb_active;
static char in[PKT + 4], obuf[PKT + 8];
#define out (obuf + 1)                      /* room for '$' in front and "#xx" behind: one write per packet */
static int in_len, st, noack, last_len;
static uint8_t ck, ckrx;
static uint8_t membuf[PKT / 2];
static struct { uint32_t addr, save; uint8_t len, used; } bp[NBP];
static int last_sig = 5;

static const char target_xml[] =
    "<?xml version=\"1.0\"?><!DOCTYPE target SYSTEM \"gdb-target.dtd\"><target version=\"1.0\">"
    "<architecture>arm</architecture><feature name=\"org.gnu.gdb.arm.core\">"
    "<reg name=\"r0\" bitsize=\"32\"/><reg name=\"r1\" bitsize=\"32\"/><reg name=\"r2\" bitsize=\"32\"/><reg name=\"r3\" bitsize=\"32\"/>"
    "<reg name=\"r4\" bitsize=\"32\"/><reg name=\"r5\" bitsize=\"32\"/><reg name=\"r6\" bitsize=\"32\"/><reg name=\"r7\" bitsize=\"32\"/>"
    "<reg name=\"r8\" bitsize=\"32\"/><reg name=\"r9\" bitsize=\"32\"/><reg name=\"r10\" bitsize=\"32\"/><reg name=\"r11\" bitsize=\"32\"/>"
    "<reg name=\"r12\" bitsize=\"32\"/><reg name=\"sp\" bitsize=\"32\" type=\"data_ptr\"/><reg name=\"lr\" bitsize=\"32\"/>"
    "<reg name=\"pc\" bitsize=\"32\" type=\"code_ptr\"/><reg name=\"cpsr\" bitsize=\"32\" regnum=\"25\"/></feature></target>";

static const char hexd[] = "0123456789abcdef";
static int hv(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }
static const char *gethex(const char *p, uint32_t *v) { uint32_t r = 0; while (hv(*p) >= 0) r = r << 4 | (uint32_t)hv(*p++); *v = r; return p; }

static int hex2bin_n(const char *s, uint8_t *o, int n)
{
    for (int i = 0; i < n; i++) { int a = hv(s[2 * i]), b = a < 0 ? -1 : hv(s[2 * i + 1]); if (b < 0) return -1; o[i] = (uint8_t)(a << 4 | b); }
    return 0;
}

static void raw_write(const void *p, int n)
{
    void (*s)(const void *, int) = con_sink;
    con_sink = 0; con_write(p, n); con_sink = s;
}

static void send_n(const char *d, int n)
{
    uint8_t c = 0;
    char t[3];
    if (d != out) memcpy(out, d, (size_t)n);
    last_len = n;
    for (int i = 0; i < n; i++) c = (uint8_t)(c + (uint8_t)out[i]);
    obuf[0] = '$';
    t[0] = '#'; t[1] = hexd[c >> 4]; t[2] = hexd[c & 15];
    memcpy(out + n, t, 3);
    raw_write(obuf, n + 4);
    con_flush(1000);
}
static void send(const char *s) { send_n(s, (int)strlen(s)); }
static void send_err(int e) { char b[4] = { 'E', hexd[(e >> 4) & 15], hexd[e & 15], 0 }; send(b); }

/* qRcmd output -> 'O' packets */
static void rcmd_sink(const void *p, int n)
{
    static char o[2 * 96 + 2];
    const uint8_t *b = p;
    while (n > 0) {
        int k = n > 96 ? 96 : n;
        o[0] = 'O';
        bin2hex(b, k, o + 1);
        send_n(o, 1 + 2 * k);
        b += k; n -= k;
    }
}

static void stop_reply(void)
{
    char b[64];
    uint8_t r[4];
    int n = snprintf_(b, sizeof b, "T%02x0f:", last_sig);
    memcpy(r, &dbg.pc, 4); bin2hex(r, 4, b + n); n += 8;
    memcpy(b + n, ";0d:", 4); n += 4;
    memcpy(r, &dbg.sp, 4); bin2hex(r, 4, b + n); n += 8;
    b[n++] = ';';
    send_n(b, n);
}

static void resume(int step)
{
    int k = step ? mon_step() : mon_run();
    if (k == 0) last_sig = 5;                                                   /* step complete */
    else if (k < 0) { send_err(0x0d); return; }
    else if (k == EXC_UNDEF) last_sig = mon_is_bkpt(dbg.pc, dbg.cpsr) ? 5 : 4;
    else if (k == EXC_SVC) last_sig = 5;
    else if (k == EXC_DABT || k == EXC_PABT) last_sig = 11;
    else if (k == EXC_IRQ || k == EXC_FIQ) last_sig = 2;
    else last_sig = 7;
    if (last_sig != 5 || k == EXC_SVC)
        log_printf("gdb: debuggee stopped: %s pc=%08x lr=%08x cpsr=%08x DFAR=%08x DFSR=%08x IFAR=%08x IFSR=%08x%s", exc_name(k), dbg.pc, dbg.lr, dbg.cpsr,
                   mon_last_fault.dfar, mon_last_fault.dfsr, mon_last_fault.ifar, mon_last_fault.ifsr,
                   (k == EXC_SVC && dbg.pc == (uint32_t)user_return) ? " (returned to the monitor)" : "");
    stop_reply();
}

static int bp_set(uint32_t a, uint32_t kind)
{
    uint32_t insn = kind == 4 ? BKPT_ARM : BKPT_THUMB, len = kind == 4 ? 4 : 2, old = 0;
    int f = -1, r;
    for (int i = 0; i < NBP; i++) { if (bp[i].used && bp[i].addr == a) return 0; if (!bp[i].used && f < 0) f = i; }
    if (f < 0) return 0x1c;
    if (mon_mem_read(a, &old, len, 1)) return 0x0e;
    if ((r = mon_mem_write(a, &insn, len, 1)) != 0) return r == -2 ? 0x0d : 0x0e;
    icache_flush();
    bp[f].addr = a; bp[f].save = old; bp[f].len = (uint8_t)len; bp[f].used = 1;
    return 0;
}
static int bp_clr(uint32_t a)
{
    for (int i = 0; i < NBP; i++) if (bp[i].used && bp[i].addr == a) {
        bp[i].used = 0;
        if (mon_mem_write(a, &bp[i].save, bp[i].len, 1)) return 0x0e;
        icache_flush();
        return 0;
    }
    return 0;
}
static void bp_clr_all(void) { for (int i = 0; i < NBP; i++) if (bp[i].used) bp_clr(bp[i].addr); }

static uint32_t *regp(uint32_t n) { return n < 16 ? &((uint32_t *)&dbg)[n] : (n == 16 || n == 25) ? &dbg.cpsr : 0; }

static void handle(char *p, int len)
{
    uint32_t a, n, v;
    const char *q;
    int r;
    switch (p[0]) {
    case '?': stop_reply(); return;
    case 'g':
        bin2hex((const uint8_t *)&dbg, 17 * 4, out);
        send_n(out, 17 * 8); return;
    case 'G':
        if (len - 1 < 17 * 8 || hex2bin_n(p + 1, (uint8_t *)&dbg, 17 * 4)) { send_err(1); return; }
        send("OK"); return;
    case 'p': {
        uint32_t *rp; uint8_t b[4];
        gethex(p + 1, &n); rp = regp(n);
        if (!rp) { send("xxxxxxxx"); return; }
        memcpy(b, rp, 4); bin2hex(b, 4, out); send_n(out, 8); return;
    }
    case 'P': {
        uint32_t *rp; uint8_t b[4];
        q = gethex(p + 1, &n); rp = regp(n);
        if (!rp || *q != '=' || hex2bin_n(q + 1, b, 4)) { send_err(1); return; }
        memcpy(rp, b, 4); send("OK"); return;
    }
    case 'm':
        q = gethex(p + 1, &a); if (*q != ',') { send_err(1); return; }
        gethex(q + 1, &n);
        if (n > sizeof membuf) n = sizeof membuf;
        if (mon_mem_read(a, membuf, n, 0)) { send_err(0x0e); return; }
        bin2hex(membuf, (int)n, out); send_n(out, (int)(2 * n)); return;
    case 'M': case 'X': {
        q = gethex(p + 1, &a); if (*q != ',') { send_err(1); return; }
        q = gethex(q + 1, &n); if (*q != ':' || n > sizeof membuf) { send_err(1); return; }
        q++;
        if (p[0] == 'M') { if ((int)(2 * n) > len - (int)(q - p) || hex2bin_n(q, membuf, (int)n)) { send_err(1); return; } }
        else {
            const char *e = p + len; uint32_t k = 0;
            while (q < e && k < n) { uint8_t c = (uint8_t)*q++; if (c == 0x7d && q < e) c = (uint8_t)(*q++ ^ 0x20); membuf[k++] = c; }
            if (k != n) { send_err(1); return; }
        }
        r = n ? mon_mem_write(a, membuf, n, 0) : 0;
        if (r) { send_err(r == -2 ? 0x0d : 0x0e); return; }
        if (n) icache_flush();
        send("OK"); return;
    }
    case 'c': case 's':
        if (p[1]) { gethex(p + 1, &a); dbg.pc = a; }
        resume(p[0] == 's'); return;
    case 'C': case 'S':                                     /* continue/step "with signal": the signal is dropped */
        q = gethex(p + 1, &n);
        if (*q == ';') { gethex(q + 1, &a); dbg.pc = a; }
        resume(p[0] == 'S'); return;
    case 'Z': case 'z':
        if (p[1] != '0') { send(""); return; }
        q = gethex(p + 3, &a); n = 4; if (*q == ',') gethex(q + 1, &n);
        r = p[0] == 'Z' ? bp_set(a, n) : bp_clr(a);
        if (r) send_err(r); else send("OK");
        return;
    case 'H': case 'T': send("OK"); return;
    case 'D': bp_clr_all(); send("OK"); gdb_active = 0; log_printf("gdb: detached"); return;
    case 'k': bp_clr_all(); gdb_active = 0; mon_dbg_reset(); log_printf("gdb: kill -> console"); return;
    case 'v':
        if (!strncmp(p, "vKill", 5)) { bp_clr_all(); mon_dbg_reset(); send("OK"); return; }
        send(""); return;
    case 'Q':
        if (!strncmp(p, "QStartNoAckMode", 15)) { send("OK"); noack = 1; return; }
        send(""); return;
    case 'q':
        if (!strncmp(p, "qSupported", 10)) { send("PacketSize=7f0;qXfer:features:read+;QStartNoAckMode+"); return; }
        if (!strncmp(p, "qXfer:features:read:target.xml:", 31)) {
            q = gethex(p + 31, &a); n = 0; if (*q == ',') gethex(q + 1, &n);
            v = sizeof target_xml - 1;
            if (a >= v) { send("l"); return; }
            if (n > v - a) n = v - a;
            if (n > PKT - 16) n = PKT - 16;
            out[0] = (a + n >= v) ? 'l' : 'm';
            memcpy(out + 1, target_xml + a, n);
            send_n(out, (int)(1 + n)); return;
        }
        if (!strncmp(p, "qAttached", 9)) { send("1"); return; }
        if (!strncmp(p, "qC", 2) && (p[2] == 0)) { send("QC1"); return; }
        if (!strncmp(p, "qfThreadInfo", 12)) { send("m1"); return; }
        if (!strncmp(p, "qsThreadInfo", 12)) { send("l"); return; }
        if (!strncmp(p, "qRcmd,", 6)) {
            static char cmd[200];
            n = (uint32_t)(len - 6) / 2; if (n > sizeof cmd - 1) n = sizeof cmd - 1;
            for (uint32_t i = 0; i < n; i++) cmd[i] = (char)(hv(p[6 + 2 * i]) << 4 | hv(p[7 + 2 * i]));
            cmd[n] = 0;
            con_sink = rcmd_sink;
            gdb_active = 2;                                  /* a command must not re-enter the stub */
            mon_exec(cmd);
            con_sink = 0;
            if (gdb_active == 2) gdb_active = 1;
            send("OK"); return;
        }
        send(""); return;
    default: send(""); return;
    }
}

void gdb_enter(void)
{
    if (!gdb_active) log_printf("gdb: remote session started");
    gdb_active = 1; st = 0; in_len = 0; noack = 0;
}

/* a fault inside the stub itself (not the debuggee): answer the pending request with an error */
void gdb_fault_abort(void) { st = 0; in_len = 0; con_sink = 0; gdb_active = 1; send_err(0x0e); }

void gdb_rx(uint8_t c)
{
    switch (st) {
    case 0:
        if (c == '$') { st = 1; in_len = 0; ck = 0; }
        else if (c == '-') { if (last_len) send_n(out, last_len); }
        else if (c == 0x04) { gdb_active = 0; log_printf("gdb: left by Ctrl-D"); }
        /* '+', 0x03 (interrupt while stopped) and anything else: ignored */
        return;
    case 1:
        if (c == '#') { st = 2; return; }
        if (c == '$') { in_len = 0; ck = 0; return; }
        ck = (uint8_t)(ck + c);
        if (in_len < PKT) in[in_len++] = (char)c; else in_len = PKT + 1;
        return;
    case 2: ckrx = (uint8_t)(hv((char)c) << 4); st = 3; return;
    default:
        ckrx |= (uint8_t)hv((char)c);
        st = 0;
        if (in_len > PKT || ckrx != ck) { if (!noack) raw_write("-", 1); return; }
        if (!noack) raw_write("+", 1);
        in[in_len] = 0;
        handle(in, in_len);
        return;
    }
}
