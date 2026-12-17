/* open705 driver - boot images: CRC-32, allow-list look-up, the no-ICOM rule (bootimg.h). */
#include "bootimg.h"
#include "dspfpga.h"                                /* mb_crc() */

const struct img_allow *img_allowed(const struct img_allow *l, unsigned n, uint32_t crc, uint32_t len)
{
    for (unsigned i = 0; i < n; i++) if (l[i].crc == crc && l[i].len == len) return &l[i];
    return 0;
}
uint32_t img_crc(const uint8_t *p, uint32_t n, void (*poll)(void))
{
    uint32_t c = 0xFFFFFFFFu;
    for (uint32_t o = 0; o < n; o += 0x8000u) { c = mb_crc(c, p + o, n - o > 0x8000u ? 0x8000u : n - o); if (poll) poll(); }
    return ~c;
}
int img_icom_refused(const struct img_allow *icom)
{
#ifdef ICOM_CODE
    (void)icom;
    return 0;
#else
    return icom != 0;
#endif
}
