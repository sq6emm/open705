/* open705 diagnostic firmware - RIIC0..3 master, polled, CPU interrupts masked.
 *
 * Seen on the radio (2026-12-07): ICMR3.ACKBT is written only when ACKWP was already 1 - `MR3 = 0x58` straight from
 * 0x00 left ACKBT 0, a 1-byte read ACKed its only byte and the slave kept SDA low (bus dead until 2-3 extra clocks).
 * ACKWP is therefore set by a write of its own before every ACKBT write, and recover() clocks a stuck slave free.
 *
 * Register sequence = the stock interrupt driver's (RIIC0: FUN_2005bbc4 read / FUN_2005bb18 write and its
 * handlers FUN_2005b7e8 STI, FUN_2005b8b0 TI, FUN_2005b9f0 RI), done in line instead of in handlers:
 *   wait BBSY = 0, CR2 = ST                        START flag  -> DRT = address|W          (DRT only with TDRE = 1)
 *   address / pointer byte through                 TEND|NACKF  -> DRT = next byte
 *   last pointer byte through (read)               TEND        -> TEND off, CR2 = RS
 *                                                  START flag  -> DRT = address|R
 *   address through, ICDRR holds it                RDRF|NACKF  -> MR3 for a 1/2 byte read, dummy read of DRR
 *   byte n-3 / n-2 received                        RDRF        -> MR3 = 50 (WAIT) / 58 (WAIT, NACK next), read DRR
 *   last byte received                             RDRF        -> CR2 = SP, read DRR, MR3 = 10
 *                                                  STOP flag   -> flags off
 * This is also the bare-metal driver tools/baremetal/riic.c of the QEMU machine tree (not published) that runs on the QEMU machine
 * on RIIC2 (KX123), same init values. Every wait is bounded (20 ms): a missing flag ends in I2C_TIMEOUT.
 *
 * Where an event comes from. The RIIC has every event as a flag in ICSR2 (TDRE TEND RDRF NACKF STOP START) and
 * this driver reads those: ICIER stays 0, no interrupt request ever leaves a real RIIC, the interrupt controller
 * is not touched. The QEMU machine's RIIC0/RIIC1 in its default configuration run a model written around the
 * stock handlers that shows START, STOP, NACKF and TEND in ICSR2 but has "transmit data empty" and "receive
 * data full" only as the interrupt request lines INTIICTIn / INTIICRIn (qemu-machine/src/riic.c). Such a channel
 * is recognised at the first START of a session - ICSR2.TDRE, which a RIIC sets together with START, stays 0 -
 * and from then on (req[ch]) the two missing events, and the stop request so it can be acknowledged, are read
 * as "request pending" in the interrupt controller's ICDISPR (IDs 189 + 8 ch: TEI RI TI SPI STI NAKI), which
 * shows a request whether or not the ID is enabled or the CPU takes interrupts. Nothing is enabled there; a
 * latched request is dropped through ICDICPR when it has been seen.
 *
 * HARD RULE: i2c_write() refuses the calibration EEPROMs (channel 0, any address) and the charger
 * BQ25703A (0x6B). The only data writes this image makes are RTC control register 0x1E (update
 * interrupt enable, restored) and KX123 configuration registers. */
#include "diag.h"
#include "i2c.h"
#include "m_power.h"

#define B(ch)   (0xFCFEE000u + 0x400u * (uint32_t)(ch))
#define CR1(ch) REG8(B(ch) + 0x00)
#define CR2(ch) REG8(B(ch) + 0x04)
#define MR1(ch) REG8(B(ch) + 0x08)
#define MR2(ch) REG8(B(ch) + 0x0C)
#define MR3(ch) REG8(B(ch) + 0x10)
#define FER(ch) REG8(B(ch) + 0x14)
#define SER(ch) REG8(B(ch) + 0x18)
#define IER(ch) REG8(B(ch) + 0x1C)
#define SR2(ch) REG8(B(ch) + 0x24)
#define BRL(ch) REG8(B(ch) + 0x34)
#define BRH(ch) REG8(B(ch) + 0x38)
#define DRT(ch) REG8(B(ch) + 0x3C)
#define DRR(ch) REG8(B(ch) + 0x40)
#define STBCR9  0xFCFE0438u
#define ICDISPR(n) REG32(0xE8201200u + 4u * (n))           /* interrupt controller: pending, read */
#define ICDICPR(n) REG32(0xE8201280u + 4u * (n))           /* pending latch clear (write 1) */
enum { TDRE = 0x80, TEND = 0x40, RDRF = 0x20, NACKF = 0x10, STOPF = 0x08, STARTF = 0x04 };
enum { Q_RI = 1, Q_TI = 2, Q_SPI = 3 };                    /* INTIICTEIn = 189 + 8n, then RI TI SPI STI NAKI */
enum { REQ = 0x100 };                                      /* waitf(): the event was seen as an interrupt request */
#define T_EVT  (CPU_HZ / 50u)                              /* 20 ms: any bus event */
#define T_TDRE (CPU_HZ / 4000u)                            /* 250 us: TDRE after START before the channel counts as request-only */

static uint8_t req[4];
/* debug (m_dbg.c, `i2c stat`): where the last timeout happened and what the channel showed at that moment */
struct i2c_dbg i2c_dbg;
static uint8_t dbg_step;
#define STEP(n) (dbg_step = (n))
uint8_t i2c_req_mode(int ch) { return req[ch]; }
uint8_t i2c_cfg[4][3] = { { 0x18, 19, 16 }, { 0x18, 19, 16 }, { 0x18, 19, 16 }, { 0x18, 19, 16 } };   /* MR1, BRL, BRH per channel (`i2c rate`) */                                     /* 1: this channel shows TDRE/RDRF only as interrupt requests */

const char *i2c_err(int e)
{
    return e == I2C_OK ? "ok" : e == I2C_NACK ? "no ACK to the address" : e == I2C_TIMEOUT ? "RIIC flag timeout" :
           e == I2C_NACK_DATA ? "NACK on a data byte" : e == I2C_DENIED ? "write refused by the firmware" : "?";
}

static void rmw16(uint32_t a, uint16_t clr, uint16_t set) { REG16(a) = (uint16_t)((REG16(a) & (uint16_t)~clr) | set); }

static int req_pending(int ch, int q)
{
    uint32_t id = 189u + 8u * (uint32_t)ch + (uint32_t)q;
    return (int)((ICDISPR(id >> 5) >> (id & 31u)) & 1u);
}
static void req_drop(int ch, int q)
{
    uint32_t id = 189u + 8u * (uint32_t)ch + (uint32_t)q;
    ICDICPR(id >> 5) = 1u << (id & 31u);
}
static void req_drop_all(int ch) { for (int q = 0; q < 6; q++) req_drop(ch, q); }
static void flags_off(int ch, uint8_t f) { (void)SR2(ch); SR2(ch) = (uint8_t)~f; }      /* cleared by 0 after a read */

int i2c_open(int ch)
{
    uint16_t m = (uint16_t)(3u << (2 * ch));
    REG8(STBCR9) = REG8(STBCR9) & (uint8_t)~(0x80u >> ch); (void)REG8(STBCR9);
    rmw16(GPIO_PFC(1), m, 0); rmw16(GPIO_PFCE(1), m, 0); rmw16(GPIO_PFCAE(1), m, 0);
    rmw16(GPIO_PBDC(1), 0, m); rmw16(GPIO_PIPC(1), 0, m); rmw16(GPIO_PMC(1), 0, m);
    CR1(ch) = 0x00; CR1(ch) = 0x40; CR1(ch) = 0xC0;
    MR1(ch) = i2c_cfg[ch][0]; BRL(ch) = 0xE0 | i2c_cfg[ch][1]; BRH(ch) = 0xE0 | i2c_cfg[ch][2]; MR2(ch) = 0x06; MR3(ch) = 0x00;
    FER(ch) = 0x72; SER(ch) = 0x00; IER(ch) = 0x00;
    CR1(ch) = 0x80;
    req[ch] = 0;
    return 0;
}

void i2c_close(int ch)
{
    uint16_t m = (uint16_t)(3u << (2 * ch));
    CR1(ch) = 0xC0; CR1(ch) = 0x00;
    rmw16(GPIO_PMC(1), m, 0); rmw16(GPIO_PIPC(1), m, 0); rmw16(GPIO_PBDC(1), m, 0);
    REG8(STBCR9) = REG8(STBCR9) | (uint8_t)(0x80u >> ch); (void)REG8(STBCR9);
}

/* wait for any of the ICSR2 flags in `mask`; on a request-only channel also for interrupt request `q` (0: none).
 * -> the flags, or REQ (the request is dropped), or -1 after `cyc` CPU cycles */
static int waitf(int ch, uint8_t mask, int q, uint32_t cyc)
{
    uint32_t t0 = ccnt_read(), cap = 400000;
    for (;;) {
        uint8_t s = SR2(ch) & mask;
        if (s) return s;
        if (q && req[ch] && req_pending(ch, q)) { req_drop(ch, q); return REQ; }
        if (ccnt_read() - t0 > cyc || !cap--) return -1;
    }
}

/* STOP flag after CR2 = SP; on a request-only channel the stop request is waited for too, so that clearing
 * the flag takes the request away with it and no line of the channel is left asserted */
static int stopped(int ch, uint32_t cyc)
{
    int s = waitf(ch, STOPF, 0, cyc);
    if (s >= 0 && req[ch]) waitf(ch, 0, Q_SPI, cyc);
    flags_off(ch, NACKF | STOPF | STARTF | TEND);
    if (req[ch]) req_drop_all(ch);                          /* edge-configured IDs keep a latch of every request */
    return s < 0 ? I2C_TIMEOUT : I2C_OK;
}

/* after a timeout: give the bus back (STOP request; in receive mode the ICDRR read releases SCL), then the
 * RIIC internal reset (ICCR1.IICRST with ICE = 1: bus lines released, flags cleared, settings kept) */
static void recover(int ch)
{
    i2c_dbg.n++; i2c_dbg.ch = (uint8_t)ch; i2c_dbg.step = dbg_step; i2c_dbg.sr2 = SR2(ch); i2c_dbg.sr1 = REG8(B(ch) + 0x20);
    i2c_dbg.cr1 = CR1(ch); i2c_dbg.cr2 = CR2(ch); i2c_dbg.mr3 = MR3(ch); i2c_dbg.req = req[ch];
    if (CR2(ch) & 0x80) {
        CR2(ch) = 0x08; (void)DRR(ch);
        stopped(ch, CPU_HZ / 500u);
    }
    MR3(ch) = (uint8_t)(MR3(ch) | 0x10); MR3(ch) = 0x10; MR3(ch) = 0x00;            /* (ACKWP first: ACKBT is taken only if ACKWP was 1 before the write - a NACKed read must not leave ACKBT 1) */
    CR1(ch) = 0xC0; CR1(ch) = 0x80;
    /* a slave left in the middle of a byte holds SDA low: extra SCL clocks (ICCR1.CLO) until it lets go, at most 9 */
    for (int k = 0; k < 9 && !(CR1(ch) & 0x01); k++) {
        uint32_t cap = 200000;
        CR1(ch) = (uint8_t)(CR1(ch) | 0x20);
        while ((CR1(ch) & 0x20) && cap--) { }
        i2c_dbg.unstuck++;
    }
    flags_off(ch, NACKF | STOPF | STARTF | TEND);
    if (req[ch]) req_drop_all(ch);
}

static int stop(int ch)                                     /* STOP in transmit mode */
{
    flags_off(ch, STOPF | TEND);
    CR2(ch) = 0x08;
    STEP(1);
    if (stopped(ch, T_EVT)) { recover(ch); return I2C_TIMEOUT; }
    return I2C_OK;
}

/* one byte out and through: TEND (ACKed, transmit buffer empty) or NACKF; a request-only channel has the next
 * transmit request instead of TEND for all but the last pointer byte. -> I2C_OK, 1 = NACKed, I2C_TIMEOUT */
static int tx(int ch, uint8_t v)
{
    int s;
    STEP(2);
    if (!req[ch] && waitf(ch, TDRE, 0, T_EVT) < 0) { recover(ch); return I2C_TIMEOUT; }
    DRT(ch) = v;
    STEP(3);
    if ((s = waitf(ch, TEND | NACKF, Q_TI, T_EVT)) < 0) { recover(ch); return I2C_TIMEOUT; }
    return (s & NACKF) ? 1 : I2C_OK;
}

/* START + address|W; -> I2C_OK when the address was ACKed (bus held), else the bus is released */
static int start(int ch, uint8_t ab)
{
    uint32_t t0 = ccnt_read(), cap = 400000;
    int r;
    bg_poll();
    STEP(4);
    while (CR2(ch) & 0x80) if (ccnt_read() - t0 > T_EVT || !cap--) { recover(ch); return I2C_TIMEOUT; }
    flags_off(ch, NACKF | STOPF | STARTF | TEND);
    CR2(ch) = 0x02;
    STEP(5);
    if (waitf(ch, STARTF, 0, T_EVT) < 0) { recover(ch); return I2C_TIMEOUT; }
    if (SR2(ch) & TDRE) req[ch] = 0;                        /* a RIIC: START comes with TDRE */
    else if (!req[ch] && waitf(ch, TDRE, 0, T_TDRE) < 0) {  /* no TDRE at all: events as interrupt requests */
        req[ch] = 1;
        req_drop_all(ch);
    }
    r = tx(ch, ab);
    if (r < 0) return r;
    flags_off(ch, STARTF);
    if (r) { stop(ch); return I2C_NACK; }
    return I2C_OK;
}

int i2c_probe(int ch, uint8_t addr)
{
    int r = start(ch, (uint8_t)(addr << 1));
    if (r) return r;
    return stop(ch);
}

int i2c_read(int ch, uint8_t addr, uint32_t reg, int reglen, uint8_t *buf, int n)
{
    int r, s;
    if (n < 1) return I2C_OK;
    if ((r = start(ch, (uint8_t)(addr << 1)))) return r;
    for (int i = reglen - 1; i >= 0; i--) {
        if ((r = tx(ch, (uint8_t)(reg >> (8 * i)))) < 0) return r;
        if (r) { stop(ch); return I2C_NACK_DATA; }
    }
    flags_off(ch, TEND | STARTF);
    CR2(ch) = 0x04;                                         /* repeated START */
    STEP(6);
    if (waitf(ch, STARTF, 0, T_EVT) < 0 || (!req[ch] && waitf(ch, TDRE, 0, T_EVT) < 0)) { recover(ch); return I2C_TIMEOUT; }
    DRT(ch) = (uint8_t)(addr << 1 | 1);
    STEP(7);
    s = waitf(ch, RDRF | NACKF, Q_RI, T_EVT);
    if (s < 0) { recover(ch); return I2C_TIMEOUT; }
    flags_off(ch, STARTF);
    if (s & NACKF) { stop(ch); return I2C_NACK; }
    if (n == 1) { MR3(ch) = (uint8_t)(MR3(ch) | 0x10); MR3(ch) = 0x58; } else if (n == 2) MR3(ch) = 0x50;
    (void)DRR(ch);                                          /* dummy read: starts the first reception */
    for (int i = 0; i < n; i++) {
        STEP((uint8_t)(8 + (i == n - 1)));
        if (waitf(ch, RDRF, Q_RI, T_EVT) < 0) { recover(ch); return I2C_TIMEOUT; }
        if (i == n - 2) { MR3(ch) = (uint8_t)(MR3(ch) | 0x10); MR3(ch) = 0x58; }
        if (i == n - 3) MR3(ch) = 0x50;
        if (i == n - 1) {
            flags_off(ch, STOPF);
            CR2(ch) = 0x08;
            buf[i] = DRR(ch);
            MR3(ch) = (uint8_t)(MR3(ch) | 0x10); MR3(ch) = 0x10;        /* ACKBT back to 0 (ACKWP was not necessarily 1 before: see the top) */
            STEP(10);
            if (stopped(ch, T_EVT)) { recover(ch); return I2C_TIMEOUT; }
        } else buf[i] = DRR(ch);
    }
    MR3(ch) = 0x00;
    return I2C_OK;
}

int i2c_write(int ch, uint8_t addr, uint8_t reg, const uint8_t *buf, int n)
{
    int r;
    if (ch == 0 || (addr == 0x6B && !(ch == 1 && power_charger_write_allowed(reg, buf, n))) || (addr >= 0x50 && addr <= 0x57)) return I2C_DENIED;     /* EEPROMs, charger: never */
    if ((r = start(ch, (uint8_t)(addr << 1)))) return r;
    for (int i = -1; i < n; i++) {
        if ((r = tx(ch, i < 0 ? reg : buf[i])) < 0) return r;
        if (r) { stop(ch); return I2C_NACK_DATA; }
    }
    return stop(ch);
}
