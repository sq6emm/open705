/* open705 - boot-region replacement job for the sub-CPU, main-CPU side. See subbl_job.h. */
#include "subbl_job.h"
#include "subprog.h"

#define PAGE 128u
#define NPAGE 64u
#define XP 28u
#define JOB_OFF 0xA000u                 /* 0x0800C000 in the application image */
#define NEW_OFF 0xA200u                 /* 0x0800C200 */
#define CRC_OFF 0xDFF0u                 /* 0x0800FFF0 */
#define ICOM_PATH ((1ull << 0) | (1ull << 1) | (1ull << 2) | (1ull << 16) | (1ull << 17) | (1ull << 26) | \
                   (1ull << 27) | (1ull << 28) | (1ull << 29) | (1ull << 30))

static uint32_t rd32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

uint64_t subbl_region_mask(const uint8_t *r, int *err)
{
    *err = SUBBL_OK;
    if (r[0x1FC0] == 'O' && r[0x1FC1] == '7' && r[0x1FC2] == 'S' && r[0x1FC3] == 'B') {
        static const uint8_t zero[4];
        uint32_t c = subprog_crc32(0, r, 0x1FDC);
        c = subprog_crc32(c, zero, 4);
        c = subprog_crc32(c, r + 0x1FE0, 0x20);
        if (c != rd32(r + 0x1FDC)) { *err = SUBBL_E_DESC; return 0; }
        return (uint64_t)rd32(r + 0x1FC8) | (uint64_t)rd32(r + 0x1FCC) << 32;
    }
    if (subprog_crc32(0, r, SUBBL_REGION) == SUBBL_ICOM_CRC) return ICOM_PATH;
    *err = SUBBL_E_UNKNOWN;
    return 0;
}

int subbl_job_build(const uint8_t *code, uint32_t code_len, const uint8_t *old_region,
                    const uint8_t *new_region, uint8_t *out)
{
    uint64_t mo, mn;
    uint8_t *j;
    int e;
    uint32_t i;
    if (code_len != SUBBL_APP_LEN) return SUBBL_E_CODE;
    for (i = JOB_OFF; i < NEW_OFF + SUBBL_REGION; i++) if (code[i]) return SUBBL_E_CODE;
    for (i = CRC_OFF; i < CRC_OFF + 4; i++) if (code[i]) return SUBBL_E_CODE;
    mo = subbl_region_mask(old_region, &e);
    if (e) return e;
    mn = subbl_region_mask(new_region, &e);
    if (e) return e;
    if (mo & mn & ~((1ull << 0) | (1ull << 1) | (1ull << XP))) return SUBBL_E_PATHS;
    if (!(mo >> XP & 1) || !(mn >> XP & 1)) return SUBBL_E_PATHS;
    for (i = 0; i < 0x100; i++) if (old_region[i] != new_region[i]) return SUBBL_E_VECTORS;
    for (i = 0; i < SUBBL_APP_LEN; i++) out[i] = code[i];
    j = out + JOB_OFF;
    wr32(j + 0x00, 0x5742374Fu);                       /* "O7BW" */
    wr32(j + 0x04, 1);
    wr32(j + 0x08, (uint32_t)mo); wr32(j + 0x0C, (uint32_t)(mo >> 32));
    wr32(j + 0x10, (uint32_t)mn); wr32(j + 0x14, (uint32_t)(mn >> 32));
    wr32(j + 0x18, subprog_crc32(0, new_region, SUBBL_REGION));
    wr32(j + 0x1C, subprog_crc32(0, old_region, SUBBL_REGION));
    for (i = 0; i < NPAGE; i++) wr32(j + 0x20 + 4 * i, subprog_crc32(0, old_region + i * PAGE, PAGE));
    for (i = 0; i < SUBBL_REGION; i++) out[NEW_OFF + i] = new_region[i];
    wr32(out + CRC_OFF, subprog_crc32(0, out, CRC_OFF));
    return SUBBL_OK;
}
