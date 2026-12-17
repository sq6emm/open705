/* open705 product firmware - the settings store: block S of the radio's EEPROM (milestone M1.4), exactly as
 * docs/EEPROM_PRODUCT_SETTINGS.md 4-5 and docs/API.md 6 describe it.
 *
 *   where      logical 0x3E800..0x3F7FF = copy A on device 0x51 (IC705) and copy B on device 0x53 (IC706), memory 0xF400..0xFBFF
 *              each, 8 physical 256-byte pages per copy (20261216v04, owner-approved: 2 KiB; 1 KiB = 0xF400..0xF7FF before - a copy of
 *              that era loads as it is: the length is in its header, the bytes after it were 0xFF and are not looked at). Stock 1.40 / 1.41 never accesses logical 0x3D470..0x3FB3F.
 *   format     16-byte header struct o705_eep_cfg_hdr ("O7CF", version 1, flags bit 0 = EEPORIG saved, payload length <= 2032 (1008 before v04),
 *              sequence +1 per commit, CRC-32 over header bytes 0..11 + payload), then the RADIO.CFG text, 0xFF after it.
 *   reading    both copies; the valid one with the higher sequence (serial arithmetic) is current. A copy that cannot be read
 *              is "unknown", never "empty": with the other one not valid the store is UNREADABLE (built-in defaults, no write).
 *   commit     nothing when the text is unchanged; else the OTHER copy with sequence + 1: payload pages first (only those that
 *              differ), page 0 (header) last, every page read back; a bad read-back stops it and the old copy stays current
 *              (power-cut safe: the new copy fails its CRC until page 0 is in). At most 32 commits per power-up (then EBUSY:
 *              kept in RAM). 20261216v03: deferred (eepcfg_put marks, eepcfg_poll commits 500 ms after the last change) and
 *              incremental: a state machine, one short bus step per main-loop pass (see "the commit" below).
 *   EEPORIG    before the first-ever write block S of both chips (2 x 2 KiB = memory 0xF400..0xFBFF, the same 4 KiB as "S + V" before v04) go to \OPEN705\EEPORIG.BIN and their CRC-32 into the
 *              key eeporig=; best effort since 2026-12-16 (no card / a write error / a different file: logged, written anyway).
 *   writer     ONE static routine, eep_blk_write(): devices 0x51 / 0x53 only, whole aligned 256-byte pages inside S only, only
 *              inside a commit step (an internal token); it has its own RIIC0 start / byte / stop (not exported). main/drivers/i2c.c
 *              i2c_write() keeps refusing channel 0 and devices 0x50..0x57 for everybody else; reads go through i2c_read().
 *
 * EEP_WRITE_ENABLE (build switch, default 0 = every image that may go to the radio): the store is RAM-only with the built-in
 * defaults; the EEPROM is neither read nor written by this file, a change is kept in RAM and the log says "EEPROM write
 * disabled". The raw RIIC write path is not even compiled in then. Only the coordinator enables writes (=1). */
#include "rt.h"
#include "i2c.h"
#include "fatfs/ff.h"

#ifndef EEP_WRITE_ENABLE
#define EEP_WRITE_ENABLE 0
#endif

/* ---- layout, derived from the logical constants of o705api.h with ICOM's mapping (EEPROM_PRODUCT_SETTINGS 1.1):
 * phys = (L & 0x3f) + ((L >> 6) & 1) * 0x20000 + (L >> 7) * 0x40; device 0x50 | phys >> 16, memory phys & 0xFFFF */
#define PHYS(L)    (((L) & 0x3Fu) + (((L) >> 6) & 1u) * 0x20000u + ((L) >> 7) * 0x40u)
#define DEV(L)     (0x50u | (PHYS(L) >> 16))
#define MEM(L)     (PHYS(L) & 0xFFFFu)
#define MEM_EVEN(L) MEM((L) & ~0x40u)                   /* the even logical page's chip (0x51) */
#define S_LO       MEM_EVEN(O705_EEP_CFG_LO)            /* 0xF400 */
#define S_HI       (MEM_EVEN(O705_EEP_CFG_HI) + 1u)     /* 0xFC00 */
#define PAGE       O705_EEP_PAGE
#define COPY       O705_EEP_CFG_COPY
#define NPAGE      (COPY / PAGE)
#define CFG_MAX    (COPY - sizeof(struct o705_eep_cfg_hdr))
#define MAX_COMMITS 32
_Static_assert(S_LO == 0xF400u && S_HI == 0xFC00u && S_LO == O705_EEP_MEM_CFG && S_HI == O705_EEP_MEM_CFG + COPY, "S = memory 0xF400..0xFBFF");
_Static_assert(DEV(O705_EEP_CFG_LO) == O705_EEP_DEV_A && DEV(O705_EEP_CFG_LO + 0x40u) == O705_EEP_DEV_B, "copy A on 0x51, copy B on 0x53");
_Static_assert(DEV(O705_EEP_CFG_HI) == O705_EEP_DEV_B && MEM(O705_EEP_CFG_HI) == S_HI - 1u, "the block's last byte");
_Static_assert((S_LO % PAGE) == 0 && (S_HI % PAGE) == 0 && NPAGE == 8 && CFG_MAX == 2032, "whole pages, 2032-byte payload");
/* nothing of ICOM's (or the owner's TRV7 record) shares memory 0xF400..0xFBFF on 0x51 / 0x53 (mapping is monotonic per chip):
 * ICOM's other data starts at memory 0xFD80 on 0x53 and 0xFE40 on 0x51, the calibration (logical 0x3FD00..0x3FE93) at 0xFE80 */
_Static_assert(S_HI <= 0xFD80u && MEM_EVEN(O705_EEP_STOCK_FREE_HI + 1u) >= S_HI && MEM(O705_EEP_STOCK_FREE_HI + 1u - 0x40u) >= S_HI, "S below 0xFD80: below every ICOM record on both chips");
_Static_assert(MEM_EVEN(O705_EEP_ICOM_CAL_LO) >= S_HI && MEM_EVEN(O705_EEP_ICOM_ID_LO) >= S_HI, "calibration / chip-ID above S");
_Static_assert(MEM_EVEN(O705_EEP_TRV7_HI) < S_LO && MEM_EVEN(O705_EEP_STOCK_FREE_LO - 1u) < S_LO, "TRV7 and stock's range below S");
_Static_assert(MEM_EVEN(O705_EEP_ICOM_CAL_HI) >= S_HI && MEM(O705_EEP_ICOM_CAL_HI) >= S_HI && MEM(O705_EEP_ICOM_ID_LO + 0x40u) >= S_HI, "both chips: calibration / chip-ID above S");
_Static_assert(O705_EEP_CFG_LO >= O705_EEP_STOCK_FREE_LO && O705_EEP_CFG_HI <= O705_EEP_STOCK_FREE_HI, "S in the stock-free range");

/* ---- the RAM text (what SETTINGS_GET / PUT see) */
static char text[CFG_MAX + 1];
static int len;
static const char defaults[] = "cfgver=1\n";
enum { ST_RAM = 0, ST_EEPROM, ST_DEFAULTS, ST_UNREADABLE };
static int store = ST_RAM;                              /* where the text came from */
#if EEP_WRITE_ENABLE
static int commits, cur = -1;                           /* commits this power-up; current copy 0 = A, 1 = B, -1 none */
static uint32_t seq_cur;
static uint8_t flags_cur;
#endif
uint32_t eep_refused, eep_pages_written, eep_commits_done;     /* (tests) */
int eep_write_enable = EEP_WRITE_ENABLE;                       /* (tests: which build this is) */

static void set_text(const char *t, int n) { for (len = 0; len < n && len < (int)CFG_MAX; len++) text[len] = t[len]; text[len] = 0; }

#if EEP_WRITE_ENABLE
/* ================================================================== EEPROM side (only in an EEP_WRITE_ENABLE build) */
static uint8_t raw[2][COPY];                            /* what each copy holds (read at start, kept up to date by the writer) */
static int readable[2];
static const uint8_t devs[2] = { O705_EEP_DEV_A, O705_EEP_DEV_B };

static int rd(uint8_t dev, uint32_t mem, uint8_t *b, int n)
{
    int r = I2C_OK;
    for (int o = 0; o < n && r == I2C_OK; o += 256) r = i2c_read(0, dev, mem + (uint32_t)o, 2, b + o, n - o > 256 ? 256 : n - o);
    return r;
}
static int valid(const uint8_t *c, uint32_t *seq, uint8_t *flags)
{
    const struct o705_eep_cfg_hdr *h = (const void *)c;
    uint32_t crc;
    if (h->magic[0] != 'O' || h->magic[1] != '7' || h->magic[2] != 'C' || h->magic[3] != 'F' || h->version != 1 || h->length > CFG_MAX) return 0;
    crc = crc32_upd(crc32_upd(0, c, 12), c + sizeof *h, h->length);
    if (crc != h->crc) return 0;
    for (unsigned i = 0; i < h->length; i++) { char ch = (char)c[sizeof *h + i]; if (ch != '\n' && (ch < 0x20 || ch > 0x7E)) return 0; }
    *seq = h->sequence; *flags = h->flags;
    return 1;
}

/* ---- the one writer. A private RIIC0 master path (the start / byte / stop of main/drivers/i2c.c, its own copy here: not exported) */
#define RB(o)   REG8(0xFCFEE000u + (o))
#define CR1 RB(0x00)
#define CR2 RB(0x04)
#define MR3 RB(0x10)
#define SR2 RB(0x24)
#define DRT RB(0x3C)
#define ICDISPR(n) REG32(0xE8201200u + 4u * (n))
#define ICDICPR(n) REG32(0xE8201280u + 4u * (n))
enum { TDRE = 0x80, TEND = 0x40, NACKF = 0x10, STOPF = 0x08, STARTF = 0x04, REQ = 0x100 };
#define T_EVT (CPU_HZ / 50u)
static uint8_t req0;                                    /* the channel shows TDRE / TEND only as interrupt requests (QEMU's RIIC0) */
static int pend(int q) { uint32_t id = 189u + (uint32_t)q; return (int)((ICDISPR(id >> 5) >> (id & 31u)) & 1u); }
static void pdrop(int q) { uint32_t id = 189u + (uint32_t)q; ICDICPR(id >> 5) = 1u << (id & 31u); }
static void flags_off(uint8_t f) { (void)SR2; SR2 = (uint8_t)~f; }
static int waitf(uint8_t mask, int q, uint32_t cyc)
{
    uint32_t t0 = ccnt_read(), cap = 400000;
    for (;;) {
        uint8_t s = SR2 & mask;
        if (s) return s;
        if (q && req0 && pend(q)) { pdrop(q); return REQ; }
        if (ccnt_read() - t0 > cyc || !cap--) return -1;
    }
}
static void reset_bus(void)                             /* after a time-out: stop request, RIIC internal reset */
{
    if (CR2 & 0x80) { CR2 = 0x08; (void)RB(0x40); waitf(STOPF, 0, CPU_HZ / 500u); }
    MR3 = (uint8_t)(MR3 | 0x10); MR3 = 0x10; MR3 = 0x00;
    CR1 = 0xC0; CR1 = 0x80;
    flags_off(NACKF | STOPF | STARTF | TEND);
    if (req0) for (int q = 0; q < 6; q++) pdrop(q);
}
static int w_stop(void)
{
    int s;
    flags_off(STOPF | TEND);
    CR2 = 0x08;
    s = waitf(STOPF, 0, T_EVT);
    if (s >= 0 && req0) waitf(0, 3, T_EVT);
    flags_off(NACKF | STOPF | STARTF | TEND);
    if (req0) for (int q = 0; q < 6; q++) pdrop(q);
    if (s < 0) { reset_bus(); return -1; }
    return 0;
}
static int w_byte(uint8_t v)                            /* 0 ACK, 1 NACK, -1 time-out */
{
    int s;
    if (!req0 && waitf(TDRE, 0, T_EVT) < 0) { reset_bus(); return -1; }
    DRT = v;
    if ((s = waitf(TEND | NACKF, 2, T_EVT)) < 0) { reset_bus(); return -1; }
    return (s & NACKF) ? 1 : 0;
}
static int w_start(uint8_t ab)                          /* 0 = address ACKed (bus held), 1 = NACK (bus released), -1 */
{
    uint32_t t0 = ccnt_read(), cap = 400000;
    int r;
    while (CR2 & 0x80) if (ccnt_read() - t0 > T_EVT || !cap--) { reset_bus(); return -1; }
    flags_off(NACKF | STOPF | STARTF | TEND);
    CR2 = 0x02;
    if (waitf(STARTF, 0, T_EVT) < 0) { reset_bus(); return -1; }
    if (SR2 & TDRE) req0 = 0;
    else if (!req0 && waitf(TDRE, 0, CPU_HZ / 4000u) < 0) { req0 = 1; for (int q = 0; q < 6; q++) pdrop(q); }
    r = w_byte(ab);
    if (r < 0) return r;
    flags_off(STARTF);
    if (r) { w_stop(); return 1; }
    return 0;
}

static uint32_t commit_token;                           /* TOKEN only while a page write is in progress (eep_blk_write .. its stop) */
#define TOKEN 0x4F37434Du
#define WCHUNK 64                                       /* data bytes per commit step (the emulated RIIC0: ~105 us a byte) */
#define RCHUNK 128                                      /* bytes read per commit step (~55 us a byte) */
#define EEP_MORE (-1)
static struct { const uint8_t *buf; uint16_t pos; uint8_t open; } W;   /* the page being written: the bus held between steps */
/* open the write of one whole page of block S: start, device, memory address (the chip's address counter is the page's first
 * byte). 0 = the transaction is open, its 256 data bytes follow in eep_blk_more() steps; O705_EDENIED (refused: counted, nothing
 * on the bus), O705_EIO. 20261216v03: incremental - between two steps the bus stays held (SCL low: I2C has no minimum clock),
 * the stop after the 256th byte starts the write cycle; the ACK polling and the read-back are the commit's next steps */
__attribute__((noipa)) static int eep_blk_write(uint8_t dev, uint32_t mem, const uint8_t *buf, uint32_t n)
{
    if ((dev != O705_EEP_DEV_A && dev != O705_EEP_DEV_B) || (mem % PAGE) || mem < S_LO || mem >= S_HI || n != PAGE || commit_token != TOKEN || W.open) {
        eep_refused++;
        log_printf("eepcfg: REFUSED write dev %02x mem %04x n %u (only whole pages of block S on 0x51 / 0x53, inside a commit)", dev, mem, n);
        return O705_EDENIED;
    }
    if (w_start((uint8_t)(dev << 1))) return O705_EIO;
    if (w_byte((uint8_t)(mem >> 8)) || w_byte((uint8_t)mem)) { w_stop(); return O705_EIO; }
    W.buf = buf; W.pos = 0; W.open = 1;
    return 0;
}
/* the next <= WCHUNK data bytes of the page eep_blk_write() opened (never more than its 256: the counter cannot leave the page);
 * after the last one the stop. O705_OK = page sent (write cycle running), EEP_MORE = bytes left (bus held), O705_EIO (bus released),
 * O705_EDENIED (no page open / no token: counted, nothing on the bus) */
static int eep_blk_more(void)
{
    int r = 0;
    uint32_t e;
    if (!W.open || commit_token != TOKEN) { eep_refused++; log_printf("eepcfg: REFUSED page data (no page write open in a commit)"); return O705_EDENIED; }
    e = (uint32_t)W.pos + WCHUNK > PAGE ? PAGE : (uint32_t)W.pos + WCHUNK;
    while (W.pos < e && !r) r = w_byte(W.buf[W.pos++]);
    if (r) { W.open = 0; if (r > 0) w_stop(); return O705_EIO; }       /* (a time-out: reset_bus done) */
    if (W.pos < PAGE) return EEP_MORE;
    W.open = 0;
    if (w_stop()) return O705_EIO;
    eep_pages_written++;
    return O705_OK;
}

/* ---- EEPORIG.BIN: block S of both chips as it was before our first write (EEPROM_PRODUCT_SETTINGS 2). 20261216v03: read
 * in 32 steps of RCHUNK bytes (eepcfg_poll), the card part (save_orig) in two steps */
static uint8_t orig[2 * COPY];                          /* 20261216v04: block S of 0x51 then of 0x53 (2 x 2 KiB = memory 0xF400..0xFBFF): byte for byte the
                                                         * 4096 bytes of the 1 KiB era ("S + V" of 0x51, then of 0x53) */
_Static_assert(sizeof orig == 4096, "EEPORIG.BIN stays 4096 bytes");
uint32_t eep_orig_crc;
#define ORIG_STEPS ((int)(sizeof orig / RCHUNK))
static int orig_rd(int c)                               /* chunk c of 0x51 S, then 0x53 S; I2C_OK or an error */
{
    int i = c * RCHUNK / COPY, o = c * RCHUNK % COPY, r;
    i2c_open(0);
    r = rd(devs[i], S_LO + (uint32_t)o, orig + c * RCHUNK, RCHUNK);
    i2c_close(0);
    return r;
}
_Static_assert(COPY % RCHUNK == 0 && PAGE % RCHUNK == 0 && PAGE % WCHUNK == 0, "whole chunks");
/* the card part in two steps: 0 = the CRC, the folder, does the file exist (-> 1 more step wanted, 0 done); 1 = the file read and
 * compared, or written (-> 0) */
static int save_orig(int step)
{
    static int exists;
    FIL f; UINT bw; FILINFO fi; FRESULT fr;
    if (step == 0) {
        eep_orig_crc = crc32_upd(0, orig, sizeof orig);
        /* owner 2026-12-16: "Krytyczne jest zeby nie dotykac danych kalibracyjnych.... reszta nie ma znaczenia": the copy on the card is
         * best effort now - no card / another file / a card error: logged, the settings are written anyway (block S only, as always) */
        if (!sd_mounted) { log_printf("eepcfg: EEPORIG: no card - the original block not saved (best effort): writing anyway"); return 0; }
        f_mkdir("/OPEN705");
        exists = f_stat("/OPEN705/EEPORIG.BIN", &fi) == FR_OK;
        return 1;
    }
    if (exists) {                                       /* an earlier attempt: it must be these very bytes */
        static uint8_t old[2 * COPY];
        fr = f_open(&f, "/OPEN705/EEPORIG.BIN", FA_READ);
        if (fr == FR_OK) { fr = f_read(&f, old, sizeof old, &bw); f_close(&f); }
        if (fr != FR_OK || bw != sizeof old || memcmp(old, orig, sizeof old)) {
            log_printf("eepcfg: EEPORIG: \\OPEN705\\EEPORIG.BIN exists and differs from the block now: kept, writing anyway"); return 0;
        }
        log_printf("eepcfg: EEPORIG: \\OPEN705\\EEPORIG.BIN already holds these 4096 bytes (crc32 %08x)", eep_orig_crc);
        return 0;
    }
    fr = f_open(&f, "/OPEN705/EEPORIG.BIN", FA_WRITE | FA_CREATE_NEW);
    if (fr == FR_OK) { fr = f_write(&f, orig, sizeof orig, &bw); if (f_close(&f) != FR_OK) fr = FR_DISK_ERR; }
    if (fr != FR_OK || bw != sizeof orig) { log_printf("eepcfg: EEPORIG: write to the card failed (%d): writing anyway", fr); return 0; }
    log_printf("eepcfg: EEPORIG: block S of both chips saved to \\OPEN705\\EEPORIG.BIN (4096 bytes, crc32 %08x)", eep_orig_crc);
    return 0;
}


/* ---- the commit (20261216v03): a state machine, one short step per eepcfg_poll() (the synchronous commit held the main loop
 * ~80 ms, the first one of all ~0.5 s, and the panel input of that time was lost). Steps (each <= ~8 ms on the emulated bus):
 *   ORIG    (first write ever) RCHUNK bytes of EEPORIG's 4 KiB per step, then the card part (save_orig) in two steps
 *   (snapshot: the text as it is now -> img, the pages to write: payload pages 1..7 where they differ, page 0 LAST)
 *   WR      eep_blk_write (start + address, the token set) + WCHUNK data bytes, then WCHUNK bytes a step with the bus held; the
 *           stop after the 256th byte (the token cleared): the write cycle runs
 *   ACK     one ACK poll per step: the write cycle (tWR 5 ms); a NACK more than 10 ms after the stop = EIO
 *   RB      the page read back (RCHUNK a step) and compared; a bad page stops the commit (the old copy stays current)
 * A change during a commit is in RAM (eep_deferred again): committed by the next commit, 500 ms after it. Keying during a commit
 * does not stop it (every step is short); a commit only STARTS unkeyed. eep_commit_runs + 1 when a commit ends (eep_last_rc). */
enum { C_IDLE = 0, C_ORIG, C_WR, C_ACK, C_RB, C_SD };
static struct { uint8_t st, t, fl, n, i, c; uint8_t pg[NPAGE]; uint32_t t0; } C;
static uint8_t img[COPY];                               /* the copy being written (the text at the snapshot) */
static uint8_t back[PAGE];                              /* the page read back */
extern uint8_t eep_deferred;                            /* (these defined with eepcfg_poll: in every build) */
extern uint32_t eep_commit_runs;
extern int eep_last_rc;

static void c_end(int rc) { eep_last_rc = rc; eep_commit_runs++; C.st = C_IDLE; }
static int put_line(const char *k, const char *v);
static void c_fail(int r)
{
    int k = C.pg[C.i];
    if (W.open) { W.open = 0; w_stop(); }               /* (cannot happen: every error path closes the page itself) */
    commit_token = 0;
    if (C.st == C_WR) i2c_close(0);                     /* (WR: the channel open; ACK / RB close it themselves) */
    for (unsigned j = 0; j < PAGE; j++) raw[C.t][k * PAGE + j] = (uint8_t)~img[k * PAGE + j];   /* (unknown now: never compares equal again) */
    log_printf("eepcfg: commit into copy %c FAILED: copy %c (sequence %u) stays current", 'A' + C.t, cur < 0 ? '-' : 'A' + cur, seq_cur);
    c_end(r == O705_EDENIED ? r : O705_EIO);
}
static void c_snapshot(void)                            /* the text now -> img; the pages to write; then WR */
{
    struct o705_eep_cfg_hdr *h = (void *)img;
    if (!(C.fl & 1)) {                                  /* our first write ever: EEPORIG done */
        char v[12];
        snprintf_(v, sizeof v, "%08x", eep_orig_crc);
        if (put_line("eeporig", v) != O705_OK) { eep_deferred = 0; c_end(O705_ENOSPC); return; }
        C.fl |= 1;
    }
    eep_deferred = 0;                                   /* (every change so far is in this snapshot) */
    memset(img, 0xFF, sizeof img);
    memcpy(img + sizeof *h, text, (unsigned)len);
    memcpy(h->magic, O705_EEP_CFG_MAGIC, 4); h->version = 1; h->flags = C.fl; h->length = (uint16_t)len; h->sequence = seq_cur + 1;
    h->crc = crc32_upd(crc32_upd(0, img, 12), img + sizeof *h, (uint32_t)len);
    C.n = 0; C.i = 0;
    for (int k = 1; k < (int)NPAGE; k++)                /* payload pages 1..7 (where they differ), then page 0 (power-cut safe) */
        if (memcmp(raw[C.t] + k * PAGE, img + k * PAGE, PAGE)) C.pg[C.n++] = (uint8_t)k;
    C.pg[C.n++] = 0;
    C.st = C_WR;
}
static void c_begin(void)
{
    extern const uint8_t *cal_get(void);
    (void)cal_get();            /* RIIC0's only other user (cal.c, reads ICOM's calibration ONCE): done before any commit holds the bus mid-page */
    eep_deferred = 0;
    if (commits >= MAX_COMMITS) { c_end(O705_EBUSY); return; }
    if (store == ST_UNREADABLE) { log_printf("eepcfg: settings unreadable at start: NO write (kept in RAM)"); c_end(O705_EIO); return; }
    C.t = (uint8_t)(cur < 0 ? 0 : 1 - cur); C.fl = flags_cur; C.c = 0;
    if (!(C.fl & 1)) C.st = C_ORIG;                     /* our first write ever: EEPORIG.BIN first */
    else c_snapshot();
}
static void c_step(void)
{
    int k = C.pg[C.i], r;
    uint8_t dev = devs[C.t];
    uint32_t mem = S_LO + (uint32_t)k * PAGE;
    switch (C.st) {
    case C_ORIG:
        if ((r = orig_rd(C.c)) != I2C_OK) { log_printf("eepcfg: EEPORIG: read failed (%s)", i2c_err(r)); c_end(O705_EIO); return; }
        if (++C.c == ORIG_STEPS) { C.st = C_SD; C.c = 0; }
        return;
    case C_SD:
        if (save_orig(C.c++)) return;
        c_snapshot();
        return;
    case C_WR:
        if (!W.open) {                                  /* the page's first step */
            i2c_open(0);
            commit_token = TOKEN;
            if ((r = eep_blk_write(dev, mem, img + k * PAGE, PAGE)) != 0) { c_fail(r); return; }
        }
        r = eep_blk_more();
        if (r == EEP_MORE) return;                      /* (the bus held, the token too: the page's next bytes next step) */
        if (r != O705_OK) { c_fail(r); return; }
        commit_token = 0;
        i2c_close(0);
        C.t0 = ms_now(); C.c = 0; C.st = C_ACK;
        return;
    case C_ACK: {                                       /* ACK polling: the write cycle (tWR 5 ms), at most 10 ms */
        uint32_t el = ms_now() - C.t0;
        i2c_open(0);
        r = w_start((uint8_t)(dev << 1));
        if (r == 0) w_stop();
        i2c_close(0);
        if (r == 0) C.st = C_RB;
        else if (r < 0 || el > 10u) c_fail(O705_EIO);
        return;
    }
    case C_RB:
        i2c_open(0); r = rd(dev, mem + (uint32_t)C.c * RCHUNK, back + C.c * RCHUNK, RCHUNK); i2c_close(0);
        if (r != I2C_OK) { c_fail(O705_EIO); return; }
        if (++C.c < PAGE / RCHUNK) return;
        for (unsigned j = 0; j < PAGE; j++) if (back[j] != img[k * PAGE + j]) { log_printf("eepcfg: page %02x:%04x read back wrong at +%u", dev, mem, j); c_fail(O705_EIO); return; }
        memcpy(raw[C.t] + k * PAGE, img + k * PAGE, PAGE);
        if (++C.i < C.n) { C.st = C_WR; return; }
        cur = C.t; seq_cur++; flags_cur = C.fl; store = ST_EEPROM; commits++; eep_commits_done++;
        log_printf("eepcfg: committed %d bytes into copy %c (device %02x), sequence %u", ((struct o705_eep_cfg_hdr *)img)->length, 'A' + C.t, dev, seq_cur);
        c_end(O705_OK);
        return;
    default: C.st = C_IDLE; return;
    }
}

static void load(void)
{
    uint32_t sq[2]; uint8_t fl[2]; int ok[2];
    i2c_open(0);
    for (int i = 0; i < 2; i++) {
        readable[i] = rd(devs[i], S_LO, raw[i], COPY) == I2C_OK;
        ok[i] = readable[i] && valid(raw[i], &sq[i], &fl[i]);
    }
    i2c_close(0);
    if (ok[0] && ok[1]) cur = (int32_t)(sq[1] - sq[0]) > 0 ? 1 : 0;
    else cur = ok[0] ? 0 : ok[1] ? 1 : -1;
    if (cur >= 0) {
        const struct o705_eep_cfg_hdr *h = (const void *)raw[cur];
        set_text((const char *)raw[cur] + sizeof *h, h->length);
        seq_cur = sq[cur]; flags_cur = fl[cur]; store = ST_EEPROM;
        log_printf("eepcfg: block S: copy %c current (sequence %u, %d bytes)%s", 'A' + cur, seq_cur, len,
                   ok[1 - cur] ? "" : readable[1 - cur] ? "; the other copy is not valid" : "; the other copy is UNREADABLE");
    } else {
        set_text(defaults, (int)sizeof defaults - 1);
        seq_cur = 0; flags_cur = 0;
        store = (!readable[0] || !readable[1]) ? ST_UNREADABLE : ST_DEFAULTS;
        log_printf("eepcfg: block S: %s - built-in defaults", store == ST_UNREADABLE ? "a copy is UNREADABLE and none is valid: settings unreadable (no write)" : "no valid copy");
    }
}
#endif /* EEP_WRITE_ENABLE */

/* ================================================================== the text */
static int key_char(char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'; }
static int find(const char *k, int kn)                  /* offset of the line "k=...", -1 none */
{
    for (int o = 0; o < len; ) {
        int e = o;
        while (e < len && text[e] != '\n') e++;
        if (e - o > kn && text[o + kn] == '=') { int i = 0; while (i < kn && text[o + i] == k[i]) i++; if (i == kn) return o; }
        o = e + 1;
    }
    return -1;
}
static int line_end(int o) { while (o < len && text[o] != '\n') o++; return o; }
static int set_line(const char *k, int kn, const char *v, int vn)     /* the line out and in again at the end; O705_ENOSPC */
{
    int o = find(k, kn), e, nl = kn + 1 + vn + 1, old = len;
    static char keep[CFG_MAX + 1];                      /* (static: 2 KiB off the stack; main loop only) */
    for (int i = 0; i <= len; i++) keep[i] = text[i];
    if (o >= 0) { e = line_end(o) + 1; if (e > len) e = len; for (int i = e; i < len; i++) text[o + i - e] = text[i]; len -= e - o; }
    if (len + nl > (int)CFG_MAX) { for (int i = 0; i <= old; i++) text[i] = keep[i]; len = old; return O705_ENOSPC; }
    for (int i = 0; i < kn; i++) text[len++] = k[i];
    text[len++] = '=';
    for (int i = 0; i < vn; i++) text[len++] = v[i];
    text[len++] = '\n'; text[len] = 0;
    return O705_OK;
}
#if EEP_WRITE_ENABLE
static int put_line(const char *k, const char *v) { int kn = 0, vn = 0; while (k[kn]) kn++; while (v[vn]) vn++; return set_line(k, kn, v, vn); }
#endif

void eepcfg_init(void)
{
#if EEP_WRITE_ENABLE
    log_printf("settings: EEPROM store ENABLED in this build (EEP_WRITE_ENABLE=1): block S on 0x51 / 0x53, memory %04x..%04x", S_LO, S_HI - 1u);
    load();
#else
    set_text(defaults, (int)sizeof defaults - 1);
    store = ST_RAM;
    log_printf("settings: built-in defaults, RAM only (EEP_WRITE_ENABLE=0: the EEPROM is not used by this build)");
#endif
}
int eepcfg_source(void) { return store == ST_EEPROM ? O705_SET_EEPROM : O705_SET_DEFAULTS; }
int eepcfg_active(void) { return EEP_WRITE_ENABLE && store != ST_UNREADABLE; }

int eepcfg_get(struct o705_setting *s)
{
    int kn = 0, o, e, n;
    while (kn < O705_SETTING_MAX - 2 && s->kv[kn] && s->kv[kn] != '=') { if (!key_char(s->kv[kn])) return O705_EINVAL; kn++; }
    if (!kn || kn > 31) return O705_EINVAL;
    o = find(s->kv, kn);
    s->kv[kn] = '='; n = kn + 1;
    if (o >= 0) { e = line_end(o); for (int i = o + kn + 1; i < e && n < O705_SETTING_MAX - 1; i++) s->kv[n++] = text[i]; }
    while (n < O705_SETTING_MAX) s->kv[n++] = 0;
    return O705_OK;
}

/* keys the RT-core owns or keeps read-only (API.md 6.2): the TX-ban state and the protection thresholds are never stored as
 * writable keys; cfgver / eeporig are the store's own */
static const char *const ro_keys[] = { "cfgver", "eeporig", "txban", "swrlimit", "vdlimit", "thmllimit", "idlimit" };
static int is(const char *k, int kn, const char *w) { int i = 0; while (i < kn && w[i] && k[i] == w[i]) i++; return i == kn && !w[i]; }

extern uint8_t tx_dbg_state;                            /* tx.c: 2 = keyed */
extern int bl_confirm_result;                           /* boot.c: -100 until confirm() was called */
uint8_t eep_deferred;                                   /* 20261216v03: changes in RAM, not yet committed (eepcfg_poll) */
static uint32_t eep_t_last;                             /* ms_now() of the last change */
int eep_last_rc;                                        /* the last commit: O705_OK / EIO / ... (tests, status) */
uint32_t eep_commit_runs;                               /* commits ended (tests) */
uint32_t eep_poll_us_max, eep_step_us_max[6];           /* (tests) the longest eepcfg_poll() with a commit step / per kind: begin orig wr ack rb sd, us */
uint32_t ms_now(void);
void eepcfg_poll(void)                                  /* main loop: one step of a commit; a commit starts unkeyed only */
{
#if EEP_WRITE_ENABLE
    uint32_t u0, us; int kind;
    if (C.st == C_IDLE) {
        if (!(eep_deferred && tx_dbg_state != 2 && bl_confirm_result != -100 && ms_now() - eep_t_last >= 500u)) return;
        kind = C_IDLE; u0 = rt_us_now();
        c_begin();
    } else {
        kind = C.st; u0 = rt_us_now();
        c_step();
    }
    us = rt_us_now() - u0;
    if (us > eep_poll_us_max) eep_poll_us_max = us;
    if (us > eep_step_us_max[kind]) eep_step_us_max[kind] = us;
#endif
}
int eepcfg_put(const char *kv, int *detail)
{
    int kn = 0, vn = 0, r, o, e, same;
    (void)detail;
    while (kn < O705_SETTING_MAX && kv[kn] && kv[kn] != '=') { if (!key_char(kv[kn])) return O705_EINVAL; kn++; }
    if (!kn || kn > 31 || kv[kn] != '=') return O705_EINVAL;
    while (kn + 1 + vn < O705_SETTING_MAX && kv[kn + 1 + vn]) { char c = kv[kn + 1 + vn]; if (c < 0x20 || c > 0x7E) return O705_EINVAL; vn++; }
    if (kn + 1 + vn >= O705_SETTING_MAX) return O705_EINVAL;
    for (unsigned i = 0; i < sizeof ro_keys / sizeof ro_keys[0]; i++) if (is(kv, kn, ro_keys[i])) return O705_EDENIED;
    if (is(kv, kn, "dialdiv") && !(vn == 1 && kv[kn + 1] >= '1' && kv[kn + 1] <= '8')) return O705_ERANGE;     /* RT-core owned: 1..8 */
    o = find(kv, kn);                                   /* unchanged: nothing to do (no commit) */
    if (o >= 0) { e = line_end(o); same = e - o == kn + 1 + vn; for (int i = 0; same && i < vn; i++) same = text[o + kn + 1 + i] == kv[kn + 1 + i]; if (same) return O705_OK; }
    if ((r = set_line(kv, kn, kv + kn + 1, vn)) != O705_OK) return r;
#if EEP_WRITE_ENABLE
    if (commits >= MAX_COMMITS) { log_printf("eepcfg: %d commits this power-up: kept in RAM until the next start", MAX_COMMITS); return O705_EBUSY; }
    /* 20261216v03: one commit per burst of changes (the MENU sends every changed key on leaving: one commit each would take ~80 ms
     * apiece and reach the 32-commit limit at once), written by eepcfg_poll 500 ms after the last change, never before confirm(),
     * a commit never STARTS while keyed; it runs in short steps (eepcfg_poll) */
    eep_deferred = 1; eep_t_last = ms_now();
    return O705_OK;
#else
    eep_refused++;
    if (detail) *detail = 1;                            /* ACK detail 1: RAM only */
    log_printf("eepcfg: EEPROM write disabled in this build (EEP_WRITE_ENABLE=0): '%.*s' kept in RAM only", kn, kv);
    return O705_OK;
#endif
}
