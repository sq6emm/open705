/* open705 - sub-CPU application updater, main-CPU side. See subprog.h for the protocol. */
#include "subprog.h"

#define T_ENTER_MS    2500u     /* per attempt (stock: 0x32 timer ticks) */
#define T_MAGIC_MS    300u      /* stock: "ICOM4075S" again every 3 ticks */
#define T_A1_MS       50u       /* application: time to enter mode 0 before A2 */
#define T_ANSWER_MS   1000u
#define T_UPLOAD_MS   15000u    /* erase of up to 448 pages at 3.2 ms + scan */
#define T_BLOCK_MS    3000u     /* 64 words at 3.2 ms = 205 ms */
#define T_SUM_MS      2000u
#define T_RXDATA_MS   200u
#define TX_RETRY      200u      /* x 1 ms, only when nothing was driven yet */
#define BLOCK_RETRY   2u

struct ctx {
    const struct subprog_hal *h;
    uint8_t prev, ctr;
    int txerr;
};

#define LOG(...) do { if (c->h->log) c->h->log(__VA_ARGS__); } while (0)

uint32_t subprog_crc32(uint32_t crc, const uint8_t *p, uint32_t n)
{
    crc = ~crc;
    while (n--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

const char *subprog_strerror(int e)
{
    switch (e) {
    case SUBPROG_OK: return "ok";
    case SUBPROG_E_ARG: return "bad argument";
    case SUBPROG_E_RANGE: return "image outside 0x2000..0xFFFF (boot block is never written)";
    case SUBPROG_E_IMAGE: return "image has no boot block hand-over marker";
    case SUBPROG_E_STUBSIZE: return "stub too large";
    case SUBPROG_E_ENTER: return "no 0x55 from the boot block";
    case SUBPROG_E_SYNC: return "00 not echoed";
    case SUBPROG_E_SYNC55: return "55 not answered with AA";
    case SUBPROG_E_KEY: return "key byte refused";
    case SUBPROG_E_VERSION: return "version refused";
    case SUBPROG_E_LENGTH: return "stub length not echoed";
    case SUBPROG_E_UPLOAD: return "stub not acknowledged";
    case SUBPROG_E_IDENT: return "open stub did not identify";
    case SUBPROG_E_BOOTREAD: return "boot block read-back failed";
    case SUBPROG_E_PROGRAM: return "block not programmed";
    case SUBPROG_E_VERIFY: return "read-back differs";
    case SUBPROG_E_CHECKSUM: return "checksum refused";
    case SUBPROG_E_BOOTCHANGED: return "boot block changed";
    case SUBPROG_E_BOOTUNKNOWN: return "unknown boot block (nothing programmed)";
    case SUBPROG_E_TX: return "byte not sent (SCACK handshake)";
    }
    return "?";
}

/* one byte, one transaction (stock FUN_2006b498). Retried only while nothing was driven. */
static int send1(struct ctx *c, uint8_t b)
{
    int r = -1;
    for (unsigned i = 0; i < TX_RETRY; i++) {
        r = c->h->tx(&b, 1);
        if (r != -1) break;
        c->h->delay_us(1000);
    }
    if (r) c->txerr = r;
    return r;
}

static int send(struct ctx *c, const uint8_t *p, unsigned n)
{
    for (unsigned i = 0; i < n; i++) if (send1(c, p[i])) return -1;
    return 0;
}

/* 0 = byte, -1 = timeout */
static int recv(struct ctx *c, uint8_t *b, uint32_t timeout_ms)
{
    uint32_t t0 = c->h->ms();
    for (;;) {
        if (c->h->rx_byte(b) == 0) return 0;
        if (c->h->ms() - t0 >= timeout_ms) return -1;
        c->h->delay_us(100);
    }
}

static int expect(struct ctx *c, uint8_t want, uint32_t timeout_ms)
{
    uint8_t b;
    if (recv(c, &b, timeout_ms)) return -1;
    return b == want ? 0 : -2;
}

static void encipher(struct ctx *c, uint8_t *p, unsigned n)     /* stock FUN_2006af70 */
{
    for (unsigned i = 0; i < n; i++) {
        uint8_t plain = p[i];
        p[i] = (uint8_t)((uint8_t)(c->prev + c->ctr) ^ plain);
        c->prev = plain;
        c->ctr++;
    }
}

static unsigned escape(uint8_t *out, const uint8_t *p, unsigned n)   /* stock FUN_2006afb8 */
{
    unsigned k = 0;
    for (unsigned i = 0; i < n; i++) {
        if (p[i] < 0xFA) out[k++] = p[i];
        else { out[k++] = 0xFF; out[k++] = p[i] & 0x0F; }
    }
    return k;
}

/* FE FE cmd <escaped head> <escaped data> FD, enciphered, byte by byte (stock FUN_2006b01c) */
static int command(struct ctx *c, uint8_t cmd, const uint8_t *head, unsigned nhead,
                   const uint8_t *data, unsigned ndata)
{
    static uint8_t f[3 + 2 * (3 + 256) + 1];
    unsigned k = 0;
    f[k++] = 0xFE; f[k++] = 0xFE; f[k++] = cmd;
    k += escape(f + k, head, nhead);
    k += escape(f + k, data, ndata);
    f[k++] = 0xFD;
    encipher(c, f, k);
    return send(c, f, k);
}

static void addr3(uint8_t a[3], uint32_t off) { a[0] = (uint8_t)(off >> 16); a[1] = (uint8_t)(off >> 8); a[2] = (uint8_t)off; }

static int is_zero(const uint8_t *p, unsigned n)
{
    for (unsigned i = 0; i < n; i++) if (p[i]) return 0;
    return 1;
}

static const uint8_t zero_block[256];

/* the 256 bytes that belong at flash offset off */
static const uint8_t *block_of(const struct subprog_job *j, uint32_t off)
{
    if (off >= j->image_base && off < j->image_base + j->image_len) return j->image + (off - j->image_base);
    return zero_block;
}

static int range_ok(const struct subprog_job *j)
{
    if (!j->image || j->image_len == 0) return 0;
    if (j->image_base < SUBPROG_APP_LO || (j->image_base & 0xFF) || (j->image_len & 0xFF)) return 0;
    if (j->image_base > SUBPROG_FLASH_END || j->image_len > SUBPROG_FLASH_END - j->image_base) return 0;
    return 1;
}

static uint32_t le32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* boot block 0x080004F8: 8 characters -> 32-bit value, 4 bits per character */
static int version_value(const uint8_t *s, uint32_t *v)
{
    uint32_t r = 0;
    for (int i = 0; i < 8; i++) {
        uint8_t ch = s[i];
        r <<= 4;
        if (ch >= '0' && ch <= '9') r += (uint32_t)(ch - '0');
        else if (ch != '-' && ch != '.' && ch != 'A' && ch != 'J' && ch != 'E') { *v = 0; return 0; }
    }
    *v = r;
    return 0;
}

int subprog_check_image(const struct subprog_job *j)
{
    static const char mark[8] = { 'I', 'c', 'o', 'm', ' ', 'I', 'n', 'c' };
    uint32_t end, p, v;
    if (!j) return SUBPROG_E_ARG;
    if (!range_ok(j)) return SUBPROG_E_RANGE;
    end = j->image_base + j->image_len;
    if (end != SUBPROG_FLASH_END || j->image_base > 0xFF00u) return SUBPROG_E_IMAGE;
#define IMG(off) (j->image + ((off) - j->image_base))
    p = le32(IMG(0xFFFCu));
    if (p != 0x08000F4Cu) {                               /* not the boot block's own text */
        p -= 0x08000000u;
        if (p < j->image_base || p + 8 > end) return SUBPROG_E_IMAGE;
        for (int i = 0; i < 8; i++) if (IMG(p)[i] != (uint8_t)mark[i]) return SUBPROG_E_IMAGE;
    }
    p = le32(IMG(0xFFF4u));
    if (p != 0x08000EF8u) {                               /* not the boot block's "0.00-000" */
        p -= 0x08000000u;
        if (p < j->image_base || p + 8 > end) return SUBPROG_E_IMAGE;
        version_value(IMG(p), &v);
        if (v != 0) return SUBPROG_E_IMAGE;               /* the stock main could never replace it */
    }
#undef IMG
    return SUBPROG_OK;
}

/* FB A1 A1 FE (the stock application takes A2 only in mode 0: its 0x08004184), then FB A2 A2 FE */
static void ask_application(struct ctx *c)
{
    static const uint8_t a1[4] = { 0xFB, 0xA1, 0xA1, 0xFE }, a2[4] = { 0xFB, 0xA2, 0xA2, 0xFE };
    int r1, r2;
    r1 = c->h->tx(a1, 4);
    c->h->delay_us(T_A1_MS * 1000u);
    r2 = c->h->tx(a2, 4);
    LOG("subprog: FB A1 A1 FE (%u), FB A2 A2 FE (%u) sent", (unsigned)-r1, (unsigned)-r2);
}

static int enter(struct ctx *c, const struct subprog_job *j)
{
    static const uint8_t magic[9] = { 'I', 'C', 'O', 'M', '4', '0', '7', '5', 'S' };
    uint32_t t0 = c->h->ms();
    unsigned round = 0;
    uint8_t b;
    for (;;) {
        if (!(j->flags & SUBPROG_F_NO_A2) && (round++ & 3) == 0) ask_application(c);
        if (recv(c, &b, T_MAGIC_MS) == 0 && b == 0x55) return 0;
        if (c->h->ms() - t0 >= T_ENTER_MS) return -1;
        for (unsigned i = 0; i < sizeof magic; i++) {
            if (c->h->tx(&magic[i], 1)) break;            /* not fatal here: the sub may be busy */
            c->h->delay_us(100);
        }
    }
}

/* open stub: read one block back */
static int readback(struct ctx *c, uint32_t off, uint8_t *buf)
{
    uint8_t a[3];
    addr3(a, off);
    if (command(c, 0x09, a, 3, 0, 0) || expect(c, 0xFB, T_ANSWER_MS)) return -1;
    for (unsigned i = 0; i < 256; i++) if (recv(c, &buf[i], T_RXDATA_MS)) return -1;
    return 0;
}

static int read_boot(struct ctx *c, uint32_t *crc, uint16_t *sum, const uint8_t *ref, uint8_t *matches)
{
    uint8_t buf[256];
    *crc = 0; *sum = 0;
    if (ref) *matches = 1;
    for (uint32_t off = 0; off < SUBPROG_APP_LO; off += 256) {
        if (readback(c, off, buf)) return -1;
        *crc = subprog_crc32(*crc, buf, 256);
        for (unsigned i = 0; i < 256; i++) {
            *sum = (uint16_t)(*sum + buf[i]);
            if (ref && buf[i] != ref[off + i]) *matches = 0;
        }
    }
    return 0;
}

static int program(struct ctx *c, const struct subprog_job *j, struct subprog_result *r, uint32_t off)
{
    const uint8_t *blk = block_of(j, off);
    uint8_t a[3];
    if (is_zero(blk, 256)) return 0;                      /* erased already (stock FUN_2006b198) */
    addr3(a, off);
    for (unsigned attempt = 0; ; attempt++) {
        if (command(c, 0x00, a, 3, blk, 256)) return SUBPROG_E_TX;
        if (expect(c, 0xFB, T_BLOCK_MS) == 0) { r->blocks_programmed++; return 0; }
        /* ICOM's stub hangs after FA: no second attempt possible */
        if (j->stub_kind != SUBPROG_STUB_OPEN || attempt >= BLOCK_RETRY) break;
        r->retries++;
        LOG("subprog: block %04x refused, retry %u", (unsigned)off, attempt + 1);
    }
    r->fail_addr = off;
    return SUBPROG_E_PROGRAM;
}

static int verify(struct ctx *c, const struct subprog_job *j, struct subprog_result *r, uint32_t off)
{
    uint8_t buf[256];
    const uint8_t *blk = block_of(j, off);
    if (readback(c, off, buf)) { r->fail_addr = off; return SUBPROG_E_VERIFY; }
    for (unsigned i = 0; i < 256; i++) if (buf[i] != blk[i]) { r->fail_addr = off; return SUBPROG_E_VERIFY; }
    r->blocks_verified++;
    return 0;
}

static int update(struct ctx *c, const struct subprog_job *j, struct subprog_result *r)
{
    static const uint8_t ver[8] = { '0', '.', '0', '0', '-', '0', '0', '0' };
    const int open = j->stub_kind == SUBPROG_STUB_OPEN;
    uint8_t key = j->key ? j->key : SUBPROG_KEY_705;
    uint8_t b, len[2], sum2[2];
    uint16_t sum = 0, bsum = 0;
    uint32_t off;
    int e;

    LOG("subprog: enter updater");
    if (enter(c, j)) {
        /* a boot block that gave up an earlier handshake, or a stub left waiting, sits in an
         * endless loop until reset (boot 0x08000286): one SCRES pulse, then once more */
        if ((j->flags & SUBPROG_F_NO_RETRY) || !c->h->reset) return SUBPROG_E_ENTER;
        LOG("subprog: no answer, SCRES pulse and second attempt");
        c->h->reset();
        c->h->delay_us(20000);
        if (enter(c, j)) return SUBPROG_E_ENTER;
    }
    LOG("subprog: boot block answered 55");
    if (send1(c, 0x00)) return SUBPROG_E_TX;
    if (expect(c, 0x00, T_ANSWER_MS)) return SUBPROG_E_SYNC;
    if (send1(c, 0x55)) return SUBPROG_E_TX;
    if (expect(c, 0xAA, T_ANSWER_MS)) return SUBPROG_E_SYNC55;
    if (send1(c, key)) return SUBPROG_E_TX;
    if (expect(c, 0xAA, T_ANSWER_MS)) return SUBPROG_E_KEY;
    c->prev = (uint8_t)(key ^ 0x55);                      /* stock FUN_2006af60(key ^ 0x55, 0x4b) */
    c->ctr = 0x4B;
    if (send(c, ver, 8)) return SUBPROG_E_TX;
    if (expect(c, 0xAA, T_ANSWER_MS)) return SUBPROG_E_VERSION;
    len[0] = (uint8_t)(j->stub_len >> 8); len[1] = (uint8_t)j->stub_len;
    if (send(c, len, 2)) return SUBPROG_E_TX;
    if (expect(c, len[0], T_ANSWER_MS) || expect(c, len[1], T_ANSWER_MS)) return SUBPROG_E_LENGTH;
    LOG("subprog: handshake ok, key %02x, stub %u bytes", key, j->stub_len);
    for (unsigned i = 0; i < j->stub_len; i++) {
        b = j->stub[i];
        encipher(c, &b, 1);
        if (send1(c, b)) return SUBPROG_E_TX;
    }
    if (expect(c, 0xAA, T_UPLOAD_MS)) return SUBPROG_E_UPLOAD;
    LOG("subprog: stub running, application region erased");

    if (open) {
        uint8_t id[3];
        if (command(c, 0x0A, 0, 0, 0, 0) || expect(c, 0xFB, T_ANSWER_MS)) return SUBPROG_E_IDENT;
        for (int i = 0; i < 3; i++) if (recv(c, &id[i], T_RXDATA_MS)) return SUBPROG_E_IDENT;
        if (id[0] != 'O' || id[1] != 'S') return SUBPROG_E_IDENT;
        r->stub_version = id[2];
        if (read_boot(c, &r->boot_crc_before, &bsum, j->boot_ref, &r->boot_matches_ref)) return SUBPROG_E_BOOTREAD;
        LOG("subprog: open stub v%u, boot block crc %08x, matches reference: %u",
            id[2], (unsigned)r->boot_crc_before, r->boot_matches_ref);
        if (j->n_boot_crcs && j->boot_crcs) {
            uint32_t k;
            for (k = 0; k < j->n_boot_crcs && j->boot_crcs[k] != r->boot_crc_before; k++) { }
            if (k == j->n_boot_crcs) {
                LOG("subprog: boot block crc %08x is not on the list of %u known boot blocks - nothing programmed",
                    (unsigned)r->boot_crc_before, (unsigned)j->n_boot_crcs);
                return SUBPROG_E_BOOTUNKNOWN;
            }
        }
    } else {
        for (off = 0; off < SUBPROG_APP_LO; off++) bsum = (uint16_t)(bsum + j->boot_ref[off]);
    }

    /* everything except the last block (it holds the marker the boot block tests at 0xFFFC) */
    for (off = SUBPROG_APP_LO; off < 0xFF00u; off += 256) {
        if ((e = program(c, j, r, off)) != 0) return e;
        if ((off & 0xFFF) == 0) LOG("subprog: programmed up to %04x", (unsigned)off);
    }
    if (open)
        for (off = SUBPROG_APP_LO; off < 0xFF00u; off += 256)
            if ((e = verify(c, j, r, off)) != 0) return e;
    if ((e = program(c, j, r, 0xFF00u)) != 0) return e;
    if (open && (e = verify(c, j, r, 0xFF00u)) != 0) return e;
    LOG("subprog: %u blocks programmed, %u verified, %u retries", r->blocks_programmed, r->blocks_verified, r->retries);

    if (open) {
        uint16_t s2;
        uint8_t m = 2;
        if (read_boot(c, &r->boot_crc_after, &s2, 0, &m)) return SUBPROG_E_BOOTREAD;
        if (r->boot_crc_after != r->boot_crc_before) return SUBPROG_E_BOOTCHANGED;
    }
    sum = bsum;
    for (off = SUBPROG_APP_LO; off < SUBPROG_FLASH_END; off += 256) {
        const uint8_t *blk = block_of(j, off);
        for (unsigned i = 0; i < 256; i++) sum = (uint16_t)(sum + blk[i]);
    }
    sum2[0] = (uint8_t)(sum >> 8); sum2[1] = (uint8_t)sum;
    if (command(c, 0x01, sum2, 2, 0, 0)) return SUBPROG_E_TX;       /* stock FUN_2006b0e8 */
    if (expect(c, 0xFB, T_SUM_MS)) return SUBPROG_E_CHECKSUM;
    LOG("subprog: checksum %04x ok", sum);

    b = 0;
    if (command(c, 0x0F, &b, 1, 0, 0)) return SUBPROG_E_TX;         /* stock FUN_2006b158 */
    c->h->delay_us(5000);
    if (!(j->flags & SUBPROG_F_NO_RESET)) {
        if (open && command(c, 0x10, 0, 0, 0, 0) == 0) (void)expect(c, 0xFB, T_ANSWER_MS);
        if (c->h->reset) c->h->reset();                   /* stock FUN_2006c2bc */
        LOG("subprog: sub reset");
    }
    return SUBPROG_OK;
}

int subprog_run(const struct subprog_hal *h, const struct subprog_job *j, struct subprog_result *r)
{
    struct ctx cx = { h, 0, 0, 0 }, *c = &cx;
    struct subprog_result dummy;
    int e;
    if (!r) r = &dummy;
    r->err = SUBPROG_E_ARG; r->fail_addr = 0; r->blocks_programmed = r->blocks_verified = r->retries = 0;
    r->boot_crc_before = r->boot_crc_after = 0; r->boot_matches_ref = 2; r->stub_version = 0;
    if (!h || !j || !h->tx || !h->rx_byte || !h->delay_us || !h->ms || !j->stub) return r->err;
    if (j->stub_kind != SUBPROG_STUB_OPEN && j->stub_kind != SUBPROG_STUB_ICOM) return r->err;
    if (j->stub_kind == SUBPROG_STUB_ICOM && !j->boot_ref) return r->err;
    if (!range_ok(j)) return r->err = SUBPROG_E_RANGE;
    if (j->stub_len < 8 || j->stub_len > SUBPROG_STUB_MAX) return r->err = SUBPROG_E_STUBSIZE;
    if (!(j->flags & SUBPROG_F_FORCE) && (e = subprog_check_image(j)) != 0) return r->err = e;
    e = update(c, j, r);
    if (e && c->txerr && e != SUBPROG_E_TX) LOG("subprog: note: a byte send failed with %u", (unsigned)-c->txerr);
    LOG("subprog: result %u (%s) block %04x", (unsigned)-e, subprog_strerror(e), (unsigned)r->fail_addr);
    return r->err = e;
}
