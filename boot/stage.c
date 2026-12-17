/* open705 bootloader - start code, part that runs from RAM 0x20004000.
 *
 * Hardware bring-up = ICOM's loader (inputs/bootstrap_stock.bin[0x4000:0x49BC], runs at 0x20004000,
 * entry 0x20004840), register for register, in the same order, with the same reads in between.
 * The address in each comment is the stock instruction that does the access. Nothing is invented;
 * emu/test_bootloader.py (bl_reg_trace) runs both in the same emulator and compares the traces.
 *
 * What is ours (and touches no peripheral): instead of "pick slot A/B by the marker and LZSS it"
 * we check our header in block 0, LZSS the one body at flash 0x010000 to 0x20005000 and compare its
 * CRC-32 with the header. A body that does not check out is never entered: the Power LED then
 * shows "1 s on, N short flashes" forever (N = 1 header, 2 body).
 *
 * Bootloader 0.3: all of it is our own code. ICOM's loader is RE data only - it says WHICH registers
 * are written with WHICH values in WHICH order; the instructions are ours (C, compiled by gcc; the
 * CP15 accesses are inline functions in cp15.h). The set/way cache loop is written from the ARM ARM
 * description, the POWER-key poll is our own bounded loop. tools/icom_scan.py proves that no byte
 * sequence of 16 bytes or more of ICOM's loader / firmware is left in the bootloader.
 *
 * No .data / .bss (asserted by the linker script): only stack and constants. */
#include "blhdr.h"
#include "cp15.h"

#define R8(a)  (*(volatile uint8_t  *)(a))
#define R16(a) (*(volatile uint16_t *)(a))
#define R32(a) (*(volatile uint32_t *)(a))

void     jump_body(uint32_t r0, uint32_t r1) __attribute__((noreturn));
void     pmu_init(void);
uint32_t ccnt(void);

#define SB        0x3FEFA000u
#define CMNCR     R32(SB + 0x00)
#define SSLDR     R32(SB + 0x04)
#define SPBCR     R32(SB + 0x08)
#define DRCR      R32(SB + 0x0C)
#define DRCMR     R32(SB + 0x10)
#define DREAR     R32(SB + 0x14)
#define DRENR     R32(SB + 0x1C)
#define SMCR      R32(SB + 0x20)
#define SMCMR     R32(SB + 0x24)
#define SMENR     R32(SB + 0x30)
#define SMRDR0    R32(SB + 0x38)
#define SMWDR0_B  R8(SB + 0x40)
#define CMNSR     R32(SB + 0x48)
#define SB_50     R32(SB + 0x50)
#define DRDMCR    R32(SB + 0x58)
#define DRDRENR   R32(SB + 0x5C)
#define SB_68     R32(SB + 0x68)

#define DSFR      R16(0xFCFF1808u)
#define P10       R16(0xFCFE3028u)
#define PM10      R16(0xFCFE3328u)
#define PIBC9     R16(0xFCFE7024u)
#define PBDC9     R16(0xFCFE7124u)
#define PIPC9     R16(0xFCFE7224u)
#define PM9       R16(0xFCFE3324u)
#define PMC9      R16(0xFCFE3424u)
#define PFC9      R16(0xFCFE3524u)
#define PFCE9     R16(0xFCFE3624u)
#define PFCAE9    R16(0xFCFE3A24u)

/* ---- register sequences as data (bootloader 0.3) ----
 * WHAT is written (register, bits kept, bits set, width, order) is RE data from the stock loader and
 * lives in the tables below; HOW is this one interpreter. Each row is one access of the stock trace:
 *   RMW32 / RMW16   r = REG; REG = (r & keep) | set      (one read, one write)
 *   W32             REG = set                            (one write)
 *   R32             (void)REG                            (one read)                                   */
enum { RMW32, RMW16, W32, R32_ };
struct rop { uint32_t reg; uint8_t op; uint32_t keep, set; };
static void run_ops(const struct rop *o, uint32_t n)
{
    for (; n; n--, o++) {
        switch (o->op) {
        case RMW32: R32(o->reg) = (R32(o->reg) & o->keep) | o->set; break;
        case RMW16: R16(o->reg) = (uint16_t)((R16(o->reg) & o->keep) | o->set); break;
        case W32:   R32(o->reg) = o->set; break;
        default:    (void)R32(o->reg); break;
        }
    }
}
#define NOPS(t) (sizeof(t) / sizeof((t)[0]))

/* ---- 0x20004644 / 0x20004738: flat 1 MiB-section table at 0x20000000, TTBR0, DACR ---- */
static const struct sec { uint32_t va, n, attr; } secs[] = {
    { 0x00000000u, 0x1000, 0 },                     /* 0x2000473C: everything: fault */
    { 0x18000000u, 0x40, 0x0008DC06u },             /* 0x20004750: SPI flash window */
    { 0x20000000u, 10, 0x00085C06u },               /* 0x20004764: on-chip RAM, 10 MiB */
    { 0x3FE00000u, 1, 0xC12u },                     /* 0x20004778: SPIBSC / L2 cache controller */
    { 0xFCF00000u, 0x31, 0xC12u },                  /* 0x2000478C: peripherals */
};
static void mmu_tables(void)
{
    for (const struct sec *s = secs; s < secs + NOPS(secs); s++) {
        uint32_t *t = (uint32_t *)0x20000000u + (s->va >> 20);
        for (uint32_t i = 0; i < s->n; i++) t[i] = (s->va + (i << 20)) | s->attr;
    }
    ttbr0_wr(0x20000000u | 9u);                     /* 0x200047A0 */
    dacr_wr(1);                                     /* 0x200047B0 */
}

/* ---- data cache maintenance by set/way, every level up to the Level of Coherency ----
 * Own implementation of the procedure in the ARM ARM (ARMv7-A/R, B4.2.1 "set/way" operand format;
 * B4.1.20 CLIDR, B4.1.19 CCSIDR, B4.1.41 CSSELR):
 *   LoC = CLIDR[26:24]; level n (0-based) holds a data or unified cache when Ctype(n+1) = CLIDR[3n+2:3n] >= 2;
 *   CSSELR = n << 1 selects its CCSIDR: LineSize = [2:0] (log2(words) - 2), Associativity = [12:3] (ways - 1),
 *   NumSets = [27:13] (sets - 1);
 *   operand = (way << (32 - A)) | (set << L) | (n << 1), A = ceil(log2(ways)), L = log2(line bytes).
 * Order: sets from the highest down, ways from the highest down inside each set (the order of the
 * ARM ARM example and of the stock loader's trace; emu/test_bootloader.py compares the CP15 writes). */
enum { DC_INVALIDATE, DC_CLEAN };
static void dcache_all(int op)
{
    const uint32_t clidr = clidr_rd();
    const uint32_t loc = (clidr >> 24) & 7u;
    for (uint32_t lvl = 0; lvl < loc; lvl++) {
        if (((clidr >> (3u * lvl)) & 7u) < 2u) continue;        /* none / instruction only */
        csselr_wr(lvl << 1);
        const uint32_t id = ccsidr_rd();
        const uint32_t set_shift = (id & 7u) + 4u;
        const uint32_t max_way = (id >> 3) & 0x3FFu, max_set = (id >> 13) & 0x7FFFu;
        const uint32_t way_shift = max_way ? (uint32_t)__builtin_clz(max_way) : 0u;
        uint32_t set = max_set + 1u;
        while (set--) {
            uint32_t way = max_way + 1u;
            while (way--) {
                const uint32_t sw = (way << way_shift) | (set << set_shift) | (lvl << 1);
                if (op == DC_CLEAN) dccsw(sw); else dcisw(sw);
            }
        }
    }
    dsb();
}

/* ---- 0x20004818: MMU, caches, branch prediction on ---- */
static void cpu_up(void)
{
    mmu_tables();
    tlbiall();                                      /* 0x200046EC */
    iciallu();                                      /* 0x20004714 */
    dcache_all(DC_INVALIDATE);                      /* 0x20004728 */
    bpiall();                                       /* 0x20004700 */
    sctlr_wr((sctlr_rd() & ~0x10000002u) | 0x20000001u); isb();     /* 0x200046D0: AFE, M on; TRE, A off */
    sctlr_wr(sctlr_rd() | 0x1004u);                 /* 0x200046A0: I, C on */
    sctlr_wr(sctlr_rd() | 0x800u); isb();           /* 0x200046B8: Z on */
}

/* ---- 0x20004888..0x20004910: after a wake by the POWER key (DSFR bit 10), is the key still down?
 * PIBC8 bit 7 enables the input buffer of P8_7 (PWRK); PPR8 bit 7 reads the pin: 0 = key down.
 * Own bounded loop: at most PWRK_SAMPLES reads (the sample count is RE data from the stock loader);
 * the first high sample ends it. This bound IS the time-out: the loop cannot run longer than
 * PWRK_SAMPLES pin reads, whatever the pin does. On the radio one read of the GPIO register costs
 * far more than the loop's own arithmetic, so the window is close to the stock one. */
#define PIBC8        R16(0xFCFE7020u)
#define PPR8         R16(0xFCFE3220u)
#define PWRK_SAMPLES 0x4E000u
static int pwrk_still_down(void)
{
    PIBC8 = PIBC8 | 0x80u;
    for (uint32_t left = PWRK_SAMPLES; left; left--)
        if (PPR8 & 0x80u) return 0;                 /* released */
    return 1;
}

static void wait_tend(void) { while ((CMNSR & 1u) != 1u) { } }      /* 0x200041BC callers */

/* ---- 0x200040AC: port 9 pins 2..7 -> SPIBSC0 (16-bit registers) ---- */
#define P9M 0xFFFFFF03u                              /* keep everything but pins 2..7 */
static const struct rop port9[] = {
    { 0xFCFE7024u, RMW16, P9M, 0 },                 /* PIBC9  */
    { 0xFCFE7124u, RMW16, P9M, 0 },                 /* PBDC9  */
    { 0xFCFE3324u, RMW16, P9M, 0xFCu },             /* PM9    */
    { 0xFCFE3424u, RMW16, P9M, 0 },                 /* PMC9   */
    { 0xFCFE7224u, RMW16, P9M, 0 },                 /* PIPC9  */
    { 0xFCFE7124u, RMW16, P9M, 0xF0u },             /* PBDC9  */
    { 0xFCFE3524u, RMW16, P9M, 0xFCu },             /* PFC9   */
    { 0xFCFE3624u, RMW16, P9M, 0 },                 /* PFCE9  */
    { 0xFCFE3A24u, RMW16, P9M, 0 },                 /* PFCAE9 */
    { 0xFCFE7224u, RMW16, P9M, 0xFCu },             /* PIPC9  */
    { 0xFCFE3424u, RMW16, P9M, 0xFCu },             /* PMC9   */
};

/* ---- 0x20004168: SPIBSC0 common setup ---- */
static const struct rop sb_init[] = {
    { SB + 0x00, RMW32, 0xFE000C87u, 0x017F7320u }, /* CMNCR */
    { SB + 0x04, RMW32, 0xFFF8F8F8u, 0 },           /* SSLDR */
    { SB + 0x08, RMW32, ~0xFF03u, 0x200u },         /* SPBCR */
    { SB + 0x50, W32, 0, 0xA508u },
    { SB + 0x68, W32, 0, 0xA5000000u },
};

/* ---- 0x200041CC: leave XIP, manual (SPI) mode: before / after the dummy read ---- */
static const struct rop sb_manual_a[] = {
    { SB + 0x0C, RMW32, ~0x01000000u, 0x01000000u },/* DRCR.SSLN */
    { SB + 0x0C, RMW32, ~0x200u, 0x200u },          /* DRCR.RCF */
    { SB + 0x0C, R32_, 0, 0 },
    { SB + 0x0C, W32, 0, 0 },
};
static const struct rop sb_manual_b[] = {
    { SB + 0x14, W32, 0, 1 },                       /* DREAR */
    { SB + 0x00, W32, 0, 0x81FFF320u },             /* CMNCR: MD = manual */
    { SB + 0x08, RMW32, ~0xFF03u, 0x200u },         /* SPBCR */
};
static void spibsc_manual(void)
{
    run_ops(sb_manual_a, NOPS(sb_manual_a));
    do { (void)R32(BL_XIP_BASE + BL_BODY_OFF); } while ((CMNSR & 1u) != 1u);    /* dummy read until TEND */
    run_ops(sb_manual_b, NOPS(sb_manual_b));
}

/* ---- 0x200042A4: make sure the flash's QE bit is set (status register write only if it is not) ---- */
static uint32_t rdsr(void)
{
    SMCMR = 0x50000u; SMENR = 0x4000u; SMCR = 0x101u; wait_tend();
    SMENR = 8u; SMCR = 5u; wait_tend();
    return SMRDR0;
}
static void flash_qe(void)
{
    if (rdsr() & 0x40u) return;
    SMCMR = 0x60000u; SMENR = 0x4000u; SMCR = 1u; wait_tend();        /* WREN */
    while (!(rdsr() & 2u)) { }                                        /* until WEL */
    SMCMR = 0x10000u; SMWDR0_B = 0x40; SMENR = 0x4008u; SMCR = 3u; wait_tend();   /* WRSR 0x40 */
    while (rdsr() & 1u) { }                                           /* until WIP clears */
}

/* ---- 0x20004428: quad I/O read (0xEB) XIP ---- */
static const struct rop sb_xip[] = {
    { SB + 0x00, RMW32, 0x7F7F7FFCu, 0 },           /* CMNCR: MD = XIP */
    { SB + 0x0C, RMW32, ~0x200u, 0x200u },          /* DRCR.RCF */
    { SB + 0x08, RMW32, ~0xFF03u, 0x100u },         /* SPBCR */
    { SB + 0x0C, RMW32, 0xFFF0FEFEu, 0x000F0101u }, /* DRCR: burst, cache */
    { SB + 0x10, RMW32, ~0x00FF0000u, 0x00EB0000u },/* DRCMR: command EB */
    { SB + 0x1C, RMW32, 0x0CCC200Fu, 0x0202C700u }, /* DRENR */
    { SB + 0x14, RMW32, ~0x00FF0007u, 0 },          /* DREAR */
    { SB + 0x58, RMW32, ~0x00030007u, 0x00020005u },/* DRDMCR */
    { SB + 0x5C, RMW32, ~0x111u, 0 },               /* DRDRENR */
};

/* ---------------- ours: header, LZSS, CRC (memory only) ---------------- */
static uint32_t crc32(const uint8_t *p, uint32_t n)
{
    static const uint32_t t[16] = {
        0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu, 0x76DC4190u, 0x6B6B51F4u, 0x4DB26158u, 0x5005713Cu,
        0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu, 0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu };
    uint32_t c = 0xFFFFFFFFu;
    while (n--) {
        c ^= *p++;
        c = (c >> 4) ^ t[c & 15u];
        c = (c >> 4) ^ t[c & 15u];
    }
    return ~c;
}

/* Okumura LZSS as ICOM's loader decodes it (0x200044DC: 4 KiB window, start 0xFEE, flag byte LSB
 * first, 1 = literal, 0 = 12-bit offset + 4-bit length-3), but bounded on BOTH sides: never reads
 * past src+csz, never writes more than osz bytes. Returns the number of bytes produced. */
static uint32_t lzss(uint8_t *dst, const uint8_t *src, uint32_t csz, uint32_t osz)
{
    uint8_t win[4096];
    const uint8_t *end = src + csz;
    uint32_t out = 0, r = 0xFEE, flags = 0;
    for (uint32_t i = 0; i < sizeof win; i++) win[i] = 0;
    while (out < osz) {
        flags >>= 1;
        if (!(flags & 0x100u)) {
            if (src >= end) break;
            flags = *src++ | 0xFF00u;
        }
        if (flags & 1u) {
            if (src >= end) break;
            uint8_t c = *src++;
            dst[out++] = c; win[r] = c; r = (r + 1u) & 0xFFFu;
        } else {
            if (end - src < 2) break;
            uint32_t pos = src[0] | ((uint32_t)(src[1] & 0xF0u) << 4), len = (src[1] & 0x0Fu) + 3u;
            src += 2;
            for (uint32_t k = 0; k < len && out < osz; k++) {
                uint8_t c = win[(pos + k) & 0xFFFu];
                dst[out++] = c; win[r] = c; r = (r + 1u) & 0xFFFu;
            }
        }
    }
    return out;
}

static int header_ok(const struct blhdr *h)
{
    static const char magic[8] = {'O', 'P', 'E', 'N', '7', '0', '5', 'B'};
    for (int i = 0; i < 8; i++) if (h->magic[i] != magic[i]) return 0;
    if (crc32((const uint8_t *)h, 0x40) != h->hdr_crc) return 0;
    if (h->fmt != BL_HDR_FMT || h->body_off != BL_BODY_OFF || h->load != BL_LOAD) return 0;
    if (h->body_len == 0 || h->body_len > BL_BODY_OSZ_MAX) return 0;
    if (h->body_csz == 0 || h->body_csz > BL_BODY_CSZ_MAX) return 0;
    return 1;
}

/* 0 = body is in RAM at BL_LOAD and matches the header; 1 = header bad; 2 = body bad */
static int load_body(const struct blhdr *h)
{
    const uint32_t *slot = (const uint32_t *)(BL_XIP_BASE + BL_BODY_OFF);
    if (!header_ok(h)) return 1;
    if (slot[0] != h->body_csz || slot[1] != h->body_len) return 2;
    if (lzss((uint8_t *)BL_LOAD, (const uint8_t *)(slot + 2), h->body_csz, h->body_len) != h->body_len) return 2;
    if (crc32((const uint8_t *)BL_LOAD, h->body_len) != h->body_crc) return 2;
    return 0;
}

/* ---- damaged image: never returns, never jumps. Power LED P10_3: 1 s on, then n short flashes ---- */
#define CYC_MS 384000u                               /* 384 MHz CPU clock (FRQCR 0x7035, X701 48 MHz x 8) */
static void delay_ms(uint32_t ms)
{
    uint32_t need = ms * CYC_MS, cap = need, t0 = ccnt();
    while (ccnt() - t0 < need && --cap) { }
}
static void led(int on)
{
    uint16_t v = P10;
    P10 = on ? (v | 8u) : (v & ~8u);
}
static void refuse(int n) __attribute__((noreturn));
static void refuse(int n)
{
    pmu_init();
    led(0);
    PM10 = PM10 & ~8u;                               /* P10_3 output (same RMW as 0x20004904) */
    for (;;) {
        led(1); delay_ms(1000); led(0); delay_ms(500);
        for (int i = 0; i < n; i++) { led(1); delay_ms(100); led(0); delay_ms(300); }
        delay_ms(700);
    }
}

/* ---- 0x20004840 ---- */
void stage_main(void)
{
    const struct blhdr *h = (const struct blhdr *)(BL_XIP_BASE + BL_HDR_OFF);
    int bad;

    cpu_up();                                        /* 0x20004844 */

    /* 0x20004848..0x20004884: remember DSFR.IOKEEP in RAM, then release the pin hold */
    R8(BL_IOKEEP_FLAG) = (uint8_t)(DSFR >> 15);
    if (DSFR & 0x8000u) {
        uint16_t v = DSFR;
        DSFR = v & ~0x8000u;
        (void)DSFR;
    }
    /* 0x20004888..0x20004910: woken by the POWER key and it is still held -> Power LED on */
    if (DSFR & 0x0400u) {
        if (pwrk_still_down()) {
            P10 = P10 | 8u;
            PM10 = PM10 & ~8u;
        }
    }
    wait_tend();                                     /* 0x20004914 */
    run_ops(port9, NOPS(port9));                     /* 0x20004930 */
    run_ops(sb_init, NOPS(sb_init));                 /* 0x20004934 */
    spibsc_manual();                                 /* 0x20004938 */
    flash_qe();                                      /* 0x2000493C */
    run_ops(sb_xip, NOPS(sb_xip));                   /* 0x20004940 */

    bad = load_body(h);                              /* stock: 0x20004944 slot select + LZSS */
    if (bad) refuse(bad);

    vbar_wr(BL_LOAD);                                /* 0x20004948 */
    dcache_all(DC_CLEAN);                            /* 0x2000494C: write the D-cache back to RAM */
    sctlr_wr(sctlr_rd() & ~0x1000u & ~0x4u & ~0x1u & ~0x800u);       /* 0x20004950: I, C, M, Z off */
    dsb(); isb();
    jump_body(BL_HANDOFF, (uint32_t)h);              /* 0x20004970 (stock: r0 = 0x20005000) */
}
