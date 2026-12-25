/* open705 product firmware - the accelerometer (20261220): IC753 Kionix KX123 for the MOTION / LEVEL screen, the console's `accel` and
 * MSG_ACCEL (docs/API.md 30).
 *
 * Hardware (IC-705 service manual p.85, checked 20261220; p.77 block diagram "IC753 ACCELERO"): SCLK/SCL (pin 4) = MO_SCL = P1_4 (ball B17),
 * SDI/SDA (pin 6) = MO_SDA = P1_5 (C16): RIIC2, 4.7 k pull-ups R756 / R757 to 3R3V; SDO/ADDR (pin 7) and nCS (pin 8) on 3R3V = I2C mode,
 * 7-bit address 0x1F; INT1 (pin 11) = MO_INT = P7_12 (ball M1) with the 100 k pull-down R759; TRIG (pin 13) to ground through R758 (0 ohm);
 * INT2 (pin 9) only to the test point CP751; Vdd / IO Vdd = 3R3V through EP751 (the 3R3V that comes from the PA-A unit: p.94 J101 pin 32
 * -> p.80 J51 pin 9 - not the hold rail H3R3V; its regulator was not traced: the chip is only used while the radio is on).
 * Stock 1.40 never uses the chip (docs/HW_INVENTORY.md): after power-up it stays in its own stand-by (CNTL1.PC1 = 0) - and so it does here
 * until somebody holds it (holders: the MOTION screen through MSG_ACCEL, the console's `accel on`, an external client); with no holder left
 * the chip goes back to stand-by (CNTL1 = 0) and RIIC2 is stopped (STBCR9, the pins back to port mode).
 *
 * Configuration (KX123 datasheet register map): CNTL1 = 0 (stand-by: the others are writable only then), ODCNTL = 0x02 (OSA 50 Hz),
 * INC1 = 0x30 (IEN1 | IEA1: INT1 enabled, active high, latched), INC4 = 0x10 (DRDYI1: data ready on INT1), CNTL1 = 0xE0 (PC1 | RES high
 * resolution | DRDYE, GSEL +-2 g = 16384 counts a g). A sample = XOUT_L .. ZOUT_H (6 bytes from 06h), read when P7_12 is high (DRDY;
 * reading the data clears it) or, if the pin never rises, every 25 ms (then O705_ACC_F_DRDY is clear).
 *
 * The bus: RIIC2 runs the generic RIIC engine (TDRE / RDRF flags in ICSR2; main/drivers/i2c.c is the blocking driver of the same register
 * sequence). This driver never waits for the bus inside a pass for long: a transfer is a small state machine (start, address, register,
 * repeated start, bytes, stop); each call of accel_poll() advances it as far as the flags allow, waits at most 40 us for one flag (a byte at
 * ~400 kHz is 22 us) and at most 400 us in all, then returns - the main loop (the 3D waterfall: 4.4 ms a frame) is never held up. A flag
 * missing for 20 ms = a bus error: the RIIC internal reset (ICCR1.IICRST), counted, the transfer given up; 5 errors in a row = FAILED.
 *
 * Filters (per sample, 50 Hz, Q4 mg): fast low-pass 1/4 (~70 ms: the screen's values, smooth but responsive), slow 1/32 (~0.6 s). MOVED =
 * the two more than 40 mg apart, SHAKEN = a sample more than 300 mg from the fast one; each held 2 s. The zero (ZERO) is the fast vector
 * at that moment, stored as accelzero=x,y,z (mg) in the settings store (EEPROM block S); the angles are relative to it. */
#include "rt.h"
#include "mstamp.h"                     /* 20261225: ms_stamp_of (no timestamp in the future) */
#include "hw.h"
#include "plat.h"

int eepcfg_get(struct o705_setting *s);
int eepcfg_put(const char *kv, int *detail);

#define CH       2
#define KX_ADDR  0x1Fu
#define RB       (0xFCFEE000u + 0x400u * CH)
#define CR1      REG8(RB + 0x00)
#define CR2      REG8(RB + 0x04)
#define MR1      REG8(RB + 0x08)
#define MR2      REG8(RB + 0x0C)
#define MR3      REG8(RB + 0x10)
#define FER      REG8(RB + 0x14)
#define SER      REG8(RB + 0x18)
#define IER      REG8(RB + 0x1C)
#define SR2      REG8(RB + 0x24)
#define BRL      REG8(RB + 0x34)
#define BRH      REG8(RB + 0x38)
#define DRT      REG8(RB + 0x3C)
#define DRR      REG8(RB + 0x40)
#define STBCR9   0xFCFE0438u
enum { TDRE = 0x80, TEND = 0x40, RDRF = 0x20, NACKF = 0x10, STOPF = 0x08, STARTF = 0x04 };
enum { R_XOUT = 0x06, R_WAI = 0x0F, R_CNTL1 = 0x18, R_ODCNTL = 0x1B, R_INC1 = 0x1C, R_INC4 = 0x1F };
#define US(n)        ((uint32_t)(n) * (CPU_HZ / 1000000u))
#define FLAG_WAIT    US(40)         /* the longest wait for one flag inside a call */
#define CALL_BUDGET  US(400)        /* the longest call */
#define STEP_TIMEOUT 20u            /* ms: a flag missing that long = a bus error */
#define TRACE_N      128            /* 25 Hz: 5.1 s */

/* ---- the transfer state machine */
enum { X_IDLE, X_DONE, X_FAIL };
static struct {
    uint8_t busy, res, rd, n, i, pc, reg, val, nack;
    uint8_t buf[8];
    uint32_t t_step;                /* ms_now() when the current step began (the 20 ms time-out) */
} X;
static void flags_off(uint8_t f) { (void)SR2; SR2 = (uint8_t)~f; }
static void x_begin_write(uint8_t reg, uint8_t val) { X.busy = 1; X.rd = 0; X.reg = reg; X.val = val; X.pc = 0; X.nack = 0; X.t_step = ms_now(); }
static void x_begin_read(uint8_t reg, int n) { X.busy = 1; X.rd = 1; X.reg = reg; X.n = (uint8_t)n; X.i = 0; X.pc = 0; X.nack = 0; X.t_step = ms_now(); }
static void x_recover(void)         /* RIIC internal reset: lines released, flags cleared, settings kept (i2c.c recover, without its long waits) */
{
    if (CR2 & 0x80) { CR2 = 0x08; (void)DRR; }
    MR3 = (uint8_t)(MR3 | 0x10); MR3 = 0x10; MR3 = 0x00;
    CR1 = 0xC0; CR1 = 0x80;
    flags_off(NACKF | STOPF | STARTF | TEND);
}
/* one step if its condition holds: 1 = advanced, 0 = waiting. pc: 0 bus free -> ST, 1 START -> address|W, 2 sent -> register, 3 sent ->
 * (write) value / (read) RS, 4 (write) value sent -> SP / (read) START -> address|R, 5 (read) address sent -> first reception,
 * 6 (read) bytes, 7 STOP seen -> done; 20 NACK: SP, then 7 */
static int x_step(void)
{
    uint8_t s = SR2;
    switch (X.pc) {
    case 0: if (CR2 & 0x80) return 0; flags_off(NACKF | STOPF | STARTF | TEND); CR2 = 0x02; X.pc = 1; return 1;
    case 1: if (!(s & STARTF) || !(s & TDRE)) return 0; DRT = (uint8_t)(KX_ADDR << 1); X.pc = 2; return 1;
    case 2: case 3: case 4:
        if (X.rd && X.pc == 4) {                                    /* the repeated START is out: the address with R */
            if (!(s & STARTF) || !(s & TDRE)) return 0;
            DRT = (uint8_t)(KX_ADDR << 1 | 1); X.pc = 5; return 1;
        }
        if (!(s & (TEND | NACKF))) return 0;
        if (s & NACKF) { X.nack = 1; flags_off(STOPF); CR2 = 0x08; X.pc = 20; return 1; }
        if (X.pc == 2) { flags_off(STARTF); DRT = X.reg; X.pc = 3; return 1; }
        if (X.pc == 3 && !X.rd) { DRT = X.val; X.pc = 4; return 1; }
        if (X.pc == 3) { flags_off(TEND | STARTF); CR2 = 0x04; X.pc = 4; return 1; }
        flags_off(STOPF | TEND); CR2 = 0x08; X.pc = 7; return 1;   /* (write: the value is through) */
    case 5:
        if (!(s & (RDRF | NACKF))) return 0;
        flags_off(STARTF);
        if (s & NACKF) { X.nack = 1; flags_off(STOPF); CR2 = 0x08; X.pc = 20; return 1; }
        if (X.n == 1) { MR3 = (uint8_t)(MR3 | 0x10); MR3 = 0x58; } else if (X.n == 2) MR3 = 0x50;
        (void)DRR; X.pc = 6; return 1;                              /* dummy read: the first reception starts */
    case 6:
        if (!(s & RDRF)) return 0;
        if (X.i == X.n - 2) { MR3 = (uint8_t)(MR3 | 0x10); MR3 = 0x58; }
        if (X.i == X.n - 3) MR3 = 0x50;
        if (X.i == X.n - 1) {
            flags_off(STOPF); CR2 = 0x08; X.buf[X.i++] = DRR;
            MR3 = (uint8_t)(MR3 | 0x10); MR3 = 0x10; X.pc = 7; return 1;
        }
        X.buf[X.i++] = DRR; return 1;
    case 7: case 20:
        if (!(s & STOPF)) return 0;
        flags_off(NACKF | STOPF | STARTF | TEND); MR3 = 0x00;
        X.busy = 0; X.res = X.nack ? X_FAIL : X_DONE; return 1;
    }
    return 0;
}
/* advance the transfer within the call's budget: 1 = finished (X.res), 0 = still running */
static int x_run(uint32_t c_call)
{
    uint32_t c_wait = ccnt_read();
    while (X.busy) {
        if (x_step()) {
            X.t_step = ms_now(); c_wait = ccnt_read();
            if (X.busy && c_wait - c_call > CALL_BUDGET) return 0;  /* (the call's budget: the transfer goes on in the next call) */
            continue;
        }
        if (ms_now() - X.t_step > STEP_TIMEOUT) { x_recover(); X.busy = 0; X.res = X_FAIL; X.nack = 2; return 1; }
        if (ccnt_read() - c_wait > FLAG_WAIT || ccnt_read() - c_call > CALL_BUDGET) return 0;
    }
    return 1;
}
static void bus_open(void)          /* i2c.c i2c_open(2): module clock, P1_4 / P1_5 function 1, the same bus set-up (~400 kHz) */
{
    uint16_t m = (uint16_t)(3u << (2 * CH));
    REG8(STBCR9) = REG8(STBCR9) & (uint8_t)~(0x80u >> CH); (void)REG8(STBCR9);
    REG16(GPIO_PFC(1)) &= (uint16_t)~m; REG16(GPIO_PFCE(1)) &= (uint16_t)~m; REG16(GPIO_PFCAE(1)) &= (uint16_t)~m;
    REG16(GPIO_PBDC(1)) |= m; REG16(GPIO_PIPC(1)) |= m; REG16(GPIO_PMC(1)) |= m;
    CR1 = 0x00; CR1 = 0x40; CR1 = 0xC0;
    MR1 = 0x18; BRL = 0xE0 | 19; BRH = 0xE0 | 16; MR2 = 0x06; MR3 = 0x00;
    FER = 0x72; SER = 0x00; IER = 0x00;
    CR1 = 0x80;
    /* MO_INT P7_12: an input (port mode, input buffer on) */
    REG16(GPIO_PMC(7)) &= (uint16_t)~0x1000u; REG16(GPIO_PM(7)) |= 0x1000u; REG16(GPIO_PIBC(7)) |= 0x1000u;
}
static void bus_close(void)
{
    uint16_t m = (uint16_t)(3u << (2 * CH));
    CR1 = 0xC0; CR1 = 0x00;
    REG16(GPIO_PMC(1)) &= (uint16_t)~m; REG16(GPIO_PIPC(1)) &= (uint16_t)~m; REG16(GPIO_PBDC(1)) &= (uint16_t)~m;
    REG8(STBCR9) = REG8(STBCR9) | (uint8_t)(0x80u >> CH); (void)REG8(STBCR9);
}
static int drdy_pin(void) { return (REG16(GPIO_PPR(7)) >> 12) & 1; }

/* ---- integer trigonometry: atan2 in 0.1 degree (CORDIC, vectoring), sqrt */
static uint32_t isqrt32(uint32_t v) { uint32_t r = 0, b = 1u << 30; while (b > v) b >>= 2; while (b) { if (v >= r + b) { v -= r + b; r = (r >> 1) + b; } else r >>= 1; b >>= 2; } return r; }
static int atan2_d10(int32_t y, int32_t x)
{
    static const int32_t ang[14] = { 450000, 265651, 140362, 71250, 35763, 17899, 8952, 4476, 2238, 1119, 560, 280, 140, 70 };   /* 1e-4 deg */
    int32_t a = 0, t;
    if (!x && !y) return 0;
    while (x >= (1 << 21) || x <= -(1 << 21) || y >= (1 << 21) || y <= -(1 << 21)) { x /= 2; y /= 2; }   /* (the CORDIC gain 1.65: below 2^31) */
    while (x < (1 << 20) && x > -(1 << 20) && y < (1 << 20) && y > -(1 << 20)) { x *= 2; y *= 2; }       /* (resolution) */
    if (x < 0) { t = x; if (y >= 0) { x = y; y = -t; a = 900000; } else { x = -y; y = t; a = -900000; } }
    for (int i = 0; i < 14; i++) {
        int32_t xn;
        if (y > 0) { xn = x + (y >> i); y -= x >> i; a += ang[i]; }
        else { xn = x - (y >> i); y += x >> i; a -= ang[i]; }
        x = xn;
    }
    return (int)((a + (a >= 0 ? 500 : -500)) / 1000);
}
static int wrap1800(int d) { while (d > 1800) d -= 3600; while (d <= -1800) d += 3600; return d; }
/* 20261222v94 (owner, measured on the radio standing naturally, front panel vertical, facing the operator: chip X -0.009, Y -0.997, Z -0.008 g;
 * tilted right: X falls to -0.5; the top tilted away: Z falls): the chip frame -> the RADIO frame, right = +X, up = -Y, front (towards the
 * operator) = -Z (a rotation: X x (-Y) = -Z). Everything the API reports is in the radio frame: x_mg = Right, y_mg = Up, z_mg = Front. roll = atan2(-right, up)
 * (positive tilted right), pitch = atan2(front, up) (positive with the top tilted away), tilt = the angle from the up axis. The stored zero (accelzero=,
 * chip mg) stays in the chip frame and is mapped when used. */
static int pitch_of(int32_t front, int32_t up) { return atan2_d10(front, up); }
static int roll_of(int32_t right, int32_t up) { return atan2_d10(-right, up); }

/* ---- the driver */
enum { A_OFF, A_OPEN, A_WAI, A_CFG, A_RUN, A_STOP, A_FAIL };
static const uint8_t cfg_seq[][2] = { { R_CNTL1, 0x00 }, { R_ODCNTL, 0x02 }, { R_INC1, 0x30 }, { R_INC4, 0x10 }, { R_CNTL1, 0xE0 } };
#define N_CFG (int)(sizeof cfg_seq / sizeof cfg_seq[0])
static struct {
    uint8_t st, ci, holders, who, flags, err_run, have, stop_w, drop;
    int32_t f[3], sl[3];            /* fast / slow low-pass, mg x 16 */
    int16_t raw[3];
    int16_t zero[3]; uint8_t zero_set, zero_loaded;
    uint32_t t_moved, t_shaken, t_last, t_rate, n_rate, rate10, shake_pk, t_shake_pk, t_start; uint8_t rate_armed;
    uint32_t samples, errors, moves, shakes, seq;
    int16_t tr[TRACE_N][3]; uint32_t tr_n; uint8_t tr_half;
} A;
volatile uint32_t accel_state;      /* O705_ACC_* (tests) */
uint32_t accel_us_max, accel_us_st[7];  /* the longest accel_poll(), microseconds, and per driver state (interrupts that fall into a call count too) */
uint32_t accel_us_hist[4];          /* calls by length: < 250, < 500, < 1000, >= 1000 us (tests) */
static char logd[100];              /* a log line of a step, written at the start of the next call (outside the timed part) */
static uint8_t in_poll;

static void zero_load(void)
{
    struct o705_setting s; const char *v; int k = 0; int32_t z[3] = { 0, 0, 0 };
    memset(&s, 0, sizeof s); memcpy(s.kv, "accelzero", 9);
    A.zero_loaded = 1; A.zero_set = 0;
    if (eepcfg_get(&s) != O705_OK) return;
    v = s.kv + 10;
    while (*v && k < 3) {
        int neg = *v == '-', n = 0; int32_t x = 0;
        if (neg) v++;
        while (*v >= '0' && *v <= '9' && n < 5) { x = x * 10 + (*v++ - '0'); n++; }
        if (!n) return;
        z[k++] = neg ? -x : x;
        if (*v == ',') v++; else break;
    }
    if (k != 3 || (!z[0] && !z[1] && !z[2])) return;
    for (int i = 0; i < 3; i++) A.zero[i] = (int16_t)z[i];
    A.zero_set = 1;
}
static void set_state(int st) { A.st = (uint8_t)st; accel_state = st == A_RUN ? O705_ACC_RUNNING : st == A_FAIL ? O705_ACC_FAILED : st == A_OFF || st == A_STOP ? O705_ACC_STANDBY : O705_ACC_STARTING; }
static void bus_error(void)
{
    A.errors++; A.err_run++;
    if (A.err_run >= 5) { snprintf_(logd, sizeof logd, "accel: KX123 not answering on RIIC2 (0x1F): %u errors - FAILED", A.errors); bus_close(); set_state(A_FAIL); }
}
static void sample(const uint8_t *b)
{
    uint32_t now = ms_now();
    int32_t mg[3], hp = 0, mv = 0;
    for (int i = 0; i < 3; i++) {
        int16_t c = (int16_t)(b[2 * i] | b[2 * i + 1] << 8);
        mg[i] = ((int32_t)c * 1000 + (c >= 0 ? 8192 : -8192)) / 16384;          /* +-2 g: 16384 counts a g */
        A.raw[i] = (int16_t)mg[i];
    }
    if (!A.have) { for (int i = 0; i < 3; i++) A.f[i] = A.sl[i] = mg[i] * 16; A.have = 1; }
    for (int i = 0; i < 3; i++) {
        int32_t d;
        A.f[i] += (mg[i] * 16 - A.f[i]) / 4;
        A.sl[i] += (mg[i] * 16 - A.sl[i]) / 32;
        d = mg[i] - A.f[i] / 16; hp += d < 0 ? -d : d;
        d = (A.f[i] - A.sl[i]) / 16; mv += d < 0 ? -d : d;
    }
    if (now - A.t_shake_pk > 1000u) { A.shake_pk = 0; A.t_shake_pk = now; }
    if ((uint32_t)hp > A.shake_pk) A.shake_pk = (uint32_t)hp;
    if (hp > 300) { if (!(A.t_shaken && now - A.t_shaken < 2000u)) A.shakes++; A.t_shaken = ms_stamp_of(now); }
    if (mv > 40) { if (!(A.t_moved && now - A.t_moved < 2000u)) A.moves++; A.t_moved = ms_stamp_of(now); }
    A.samples++; A.seq++;
    if (!A.rate_armed) { A.rate_armed = 1; A.t_rate = now; A.n_rate = 0; }   /* (20261220v79: the window from the first sample, not from `accel on`:
                                                                     * the sensor's start-up before its first DRDY read 47.7 Hz for 50) */
    else A.n_rate++;
    if (now - A.t_rate >= 1000u) { A.rate10 = A.n_rate * 10000u / (now - A.t_rate); A.n_rate = 0; A.t_rate = now; }
    if ((A.tr_half ^= 1) != 0) {                                    /* every second sample: 25 Hz */
        int16_t *t = A.tr[A.tr_n % TRACE_N];
        for (int i = 0; i < 3; i++) t[i] = (int16_t)(A.f[i] / 16);
        A.tr_n++;
    }
    A.t_last = now; A.err_run = 0;
}
static void start(void)
{
    if (A.st != A_OFF && A.st != A_FAIL && A.st != A_STOP) return;
    if (!A.zero_loaded) zero_load();
    if (A.st != A_STOP) bus_open();                              /* (stopping: RIIC2 still open, maybe mid-transfer) */
    A.have = 0; A.rate10 = 0; A.n_rate = 0; A.rate_armed = 0; A.t_rate = ms_now(); A.err_run = 0; A.ci = 0; A.flags = 0; A.drop = X.busy;   /* (a transfer of the stand-by in flight: finished and dropped first) */
    if (!X.busy) X.res = 0;
    A.t_start = ms_now();
    set_state(A_WAI);
    log_printf("accel: KX123 on (RIIC2 0x1F, 50 Hz, +-2 g)");
}
static void stop(void)
{
    if (A.st == A_OFF) return;
    if (A.st == A_FAIL) { set_state(A_OFF); return; }
    A.stop_w = 0;                                                   /* (a transfer in flight finishes first: A_STOP) */
    set_state(A_STOP);                                              /* CNTL1 = 0 (stand-by), then RIIC2 off */
}
void accel_hold(int who, int on)
{
    uint8_t h = A.holders;
    if (on) A.holders |= (uint8_t)(1u << who); else A.holders &= (uint8_t)~(1u << who);
    if (A.holders && !h) start();
    else if (A.holders && A.st == A_FAIL && on) start();            /* (again on a new request) */
    else if (!A.holders && h) stop();
}
static void poll_once(uint32_t c0);
void accel_poll(void)
{
    uint32_t c0, us; int st0 = A.st;
    if (logd[0]) { log_printf("%s", logd); logd[0] = 0; }
    if (A.st == A_OFF || A.st == A_FAIL || in_poll) return;
    if (A.st == A_RUN && !X.busy && !X.res && !drdy_pin() && ((A.flags & O705_ACC_F_DRDY) || ms_now() - A.t_last < 20u) && ms_now() - A.t_last < 200u) return;   /* (nothing to do: the cheap path) */
    in_poll = 1; c0 = ccnt_read();
    poll_once(c0);
    us = (ccnt_read() - c0) / (CPU_HZ / 1000000u);
    in_poll = 0;
    if (us > accel_us_max) accel_us_max = us;
    if (us > accel_us_st[st0]) accel_us_st[st0] = us;
    accel_us_hist[us < 250u ? 0 : us < 500u ? 1 : us < 1000u ? 2 : 3]++;
}
/* 20261220: also from the application's sampling hook (api_sample: inside its long drawing loops; never from the interrupt): a sample
 * that is ready is read there too, so a long pass (the MOTION screen's drawing in the emulator) does not cost samples */
void accel_sample(void) { if (A.st == A_RUN && !in_poll) accel_poll(); }
static void poll_once(uint32_t c0)
{
    if (A.drop) { if (X.busy && !x_run(c0)) return; X.res = 0; A.drop = 0; }
    switch (A.st) {
    case A_WAI:
        if (!X.busy && !X.res) x_begin_read(R_WAI, 1);
        if (!x_run(c0)) break;
        if (X.res == X_DONE) { A.who = X.buf[0]; X.res = 0; A.ci = 0; set_state(A_CFG); snprintf_(logd, sizeof logd, "accel: WHO_AM_I 0x%02x%s", A.who, A.who == 0x20 ? " (KX123)" : " (not 0x20: not a KX123?)"); }
        else { X.res = 0; bus_error(); }
        break;
    case A_CFG:
        if (!X.busy && !X.res) x_begin_write(cfg_seq[A.ci][0], cfg_seq[A.ci][1]);
        if (!x_run(c0)) break;
        if (X.res == X_DONE) { X.res = 0; if (++A.ci >= N_CFG) { set_state(A_RUN); A.t_last = ms_now(); } }
        else { X.res = 0; bus_error(); }
        break;
    case A_RUN:
        if (!X.busy && !X.res) {
            int pin = drdy_pin();
            uint32_t age = ms_now() - A.t_last;
            if (pin) A.flags |= O705_ACC_F_DRDY;
            else if (age >= 200u) A.flags &= (uint8_t)~O705_ACC_F_DRDY;   /* (200 ms without the pin: reads on the time-out) */
            if (!pin && ((A.flags & O705_ACC_F_DRDY) || age < 20u)) break;
            x_begin_read(R_XOUT, 6);
        }
        if (!x_run(c0)) break;
        if (X.res == X_DONE) sample(X.buf); else bus_error();
        X.res = 0;
        break;
    case A_STOP:                                                    /* the transfer in flight to its end (result dropped), then CNTL1 = 0, up to 3 tries */
        if (!A.stop_w) { if (X.busy && !x_run(c0)) break; X.res = 0; x_begin_write(R_CNTL1, 0x00); A.stop_w = 1; }
        if (!x_run(c0)) break;
        if (X.res != X_DONE && A.stop_w < 3) { A.stop_w++; A.errors++; X.res = 0; x_begin_write(R_CNTL1, 0x00); break; }
        X.res = 0; bus_close(); set_state(A_OFF); A.rate10 = 0;
        snprintf_(logd, sizeof logd, "accel: KX123 stand-by (CNTL1 0), RIIC2 off");
        break;
    }
}
static int zero_now(void)
{
    char kv[48]; int d = 0;
    if (A.st != A_RUN || !A.have) return O705_ESTATE;
    for (int i = 0; i < 3; i++) A.zero[i] = (int16_t)(A.f[i] / 16);
    if (!A.zero[0] && !A.zero[1] && !A.zero[2]) return O705_ESTATE;
    A.zero_set = 1;
    snprintf_(kv, sizeof kv, "accelzero=%d,%d,%d", A.zero[0], A.zero[1], A.zero[2]);
    eepcfg_put(kv, &d);
    log_printf("accel: zero set %d, %d, %d mg (%s)", A.zero[0], A.zero[1], A.zero[2], kv);
    return O705_OK;
}
static int zero_clear(void) { int d = 0; A.zero_set = 0; A.zero[0] = A.zero[1] = A.zero[2] = 0; A.zero_loaded = 1; eepcfg_put("accelzero=", &d); return O705_OK; }
void api_accel_get(struct o705_accel *o)
{
    uint32_t now = ms_now();
    int32_t x, y, z;
    memset(o, 0, sizeof *o);
    o->state = (uint8_t)accel_state; o->who_am_i = A.who; o->holders = A.holders;
    o->flags = (uint8_t)((A.zero_set ? O705_ACC_F_ZERO : 0) | (A.flags & O705_ACC_F_DRDY));
    o->samples = A.samples; o->errors = A.errors; o->moves = A.moves; o->shakes = A.shakes;
    o->zx_mg = A.zero_set ? A.zero[0] : 0; o->zy_mg = A.zero_set ? (int16_t)-A.zero[1] : 0; o->zz_mg = A.zero_set ? (int16_t)-A.zero[2] : 0;   /* (radio frame: right, up, front) */
    if (A.st != A_RUN || !A.have) return;
    if (A.t_moved && now - A.t_moved < 2000u) o->flags |= O705_ACC_F_MOVED;
    if (A.t_shaken && now - A.t_shaken < 2000u) o->flags |= O705_ACC_F_SHAKEN;
    x = A.f[0] / 16; y = -(A.f[1] / 16); z = -(A.f[2] / 16);       /* the radio frame: x = right, y = up, z = front */
    o->x_mg = (int16_t)x; o->y_mg = (int16_t)y; o->z_mg = (int16_t)z;
    o->g_mg = (uint16_t)isqrt32((uint32_t)(x * x + y * y + z * z));
    o->rate_hz10 = (uint16_t)A.rate10; o->shake_mg = (uint16_t)(now - A.t_shake_pk > 1000u ? 0 : A.shake_pk);
    o->pitch_d10 = (int16_t)pitch_of(z, y); o->roll_d10 = (int16_t)roll_of(x, y);
    if (A.zero_set) {
        int32_t zx = A.zero[0], zy = -A.zero[1], zz = -A.zero[2];
        int32_t dot = x * zx + y * zy + z * zz;                    /* (mg^2: |v|, |z| < 2900 -> < 2^31 / 4) */
        int32_t cx = y * zz - z * zy, cy = z * zx - x * zz, cz = x * zy - y * zx;      /* v x z */
        uint32_t cr = isqrt32((uint32_t)((cx / 256) * (cx / 256) + (cy / 256) * (cy / 256) + (cz / 256) * (cz / 256))) * 256u;   /* |v x z| */
        o->pitch_d10 = (int16_t)wrap1800(o->pitch_d10 - pitch_of(zz, zy)); o->roll_d10 = (int16_t)wrap1800(o->roll_d10 - roll_of(zx, zy));
        o->tilt_d10 = (int16_t)atan2_d10((int32_t)cr, dot);
    } else o->tilt_d10 = (int16_t)atan2_d10((int32_t)isqrt32((uint32_t)(x * x + z * z)), y);
}
int api_accel_trace(int16_t *xyz, int max)
{
    uint32_t n = A.tr_n < TRACE_N ? A.tr_n : TRACE_N, k0 = A.tr_n - n;
    if ((int)n > max) { k0 += n - (uint32_t)max; n = (uint32_t)max; }
    for (uint32_t k = 0; k < n; k++) for (int i = 0; i < 3; i++) { int16_t v = A.tr[(k0 + k) % TRACE_N][i]; xyz[3 * k + i] = i ? (int16_t)-v : v; }   /* (20261222v94: the radio frame, right / up / front) */
    return (int)n;
}
uint32_t api_accel_seq(void) { return A.seq; }
/* MSG_ACCEL (rtcore.c): who = 0 the application, 2 an external session */
int accel_command(int who, uint8_t op)
{
    switch (op) {
    case O705_ACC_OP_STANDBY: accel_hold(who, 0); return O705_OK;
    case O705_ACC_OP_RUN: accel_hold(who, 1); return O705_OK;
    case O705_ACC_OP_ZERO: return zero_now();
    case O705_ACC_OP_CLEAR: return zero_clear();
    case O705_ACC_OP_GET: return O705_OK;
    }
    return O705_EINVAL;
}
/* console `accel [on|off|zero|clear]` */
static int sfix(char *o, int cap, int v, int div, int dec)          /* "+1.000" / "-0.5" */
{
    int a = v < 0 ? -v : v;
    if (dec == 3) return snprintf_(o, cap, "%c%d.%03d", v < 0 ? '-' : '+', a / div, a % div);
    return snprintf_(o, cap, "%c%d.%d", v < 0 ? '-' : '+', a / div, a % div);
}
int accel_console(const char *a, char *o, int cap)
{
    struct o705_accel s; int n = 0; char t[3][12], p[12], r[12];
    if (streq(a, "on")) accel_hold(1, 1);
    else if (streq(a, "off")) accel_hold(1, 0);
    else if (streq(a, "zero")) { int st = zero_now(); return snprintf_(o, cap, "accel: %s", st == O705_OK ? "zero set (stored as accelzero)" : "not running: no zero (accel on)"); }
    else if (streq(a, "clear")) { zero_clear(); return snprintf_(o, cap, "accel: zero cleared"); }
    else if (a[0]) return snprintf_(o, cap, "usage: accel [on|off|zero|clear]");
    api_accel_get(&s);
    if (s.state == O705_ACC_STANDBY) return snprintf_(o, cap, "accel: standby (KX123 CNTL1.PC1 = 0, RIIC2 off; `accel on` to run), samples %u, errors %u", s.samples, s.errors);
    if (s.state == O705_ACC_FAILED) return snprintf_(o, cap, "accel: FAILED - no answer from the KX123 at 0x1F on RIIC2, errors %u", s.errors);
    if (s.state == O705_ACC_STARTING) return snprintf_(o, cap, "accel: starting (WHO_AM_I 0x%02x)", s.who_am_i);
    sfix(t[0], 12, s.x_mg, 1000, 3); sfix(t[1], 12, s.y_mg, 1000, 3); sfix(t[2], 12, s.z_mg, 1000, 3);
    sfix(p, 12, s.pitch_d10, 10, 1); sfix(r, 12, s.roll_d10, 10, 1);
    n = snprintf_(o, cap, "accel: running, WHO_AM_I 0x%02x, Right %s Up %s Front %s g, pitch %s roll %s tilt %d.%d deg, rate %u.%u Hz (%s), samples %u, errors %u",
                  s.who_am_i, t[0], t[1], t[2], p, r, s.tilt_d10 / 10, (s.tilt_d10 < 0 ? -s.tilt_d10 : s.tilt_d10) % 10, s.rate_hz10 / 10u, s.rate_hz10 % 10u,
                  (s.flags & O705_ACC_F_DRDY) ? "DRDY" : "time-out", s.samples, s.errors);
    n += snprintf_(o + n, cap - n, "\naccel: %s%s%s, shake %u mg, moves %u shakes %u, zero %s, holders %x, longest step %u us",
                   (s.flags & O705_ACC_F_MOVED) ? "MOVED" : "", (s.flags & O705_ACC_F_SHAKEN) ? " SHAKEN" : "", (s.flags & (O705_ACC_F_MOVED | O705_ACC_F_SHAKEN)) ? "" : "still",
                   s.shake_mg, s.moves, s.shakes, (s.flags & O705_ACC_F_ZERO) ? "set" : "none", s.holders, accel_us_max);
    return n;
}
