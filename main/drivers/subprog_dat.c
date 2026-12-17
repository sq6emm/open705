/* open705 - take the sub-CPU parts out of ICOM's IC-705 .dat update container at run time.
 * Format: docs/RELEASE_PACKAGES.md and tools/icom_format.py. Header 0x64 bytes (magic 44 00 77 55),
 * LE32 fields: 0x38 main stored size, 0x44/0x48 aux1 stored/decoded, 0x4C/0x50 aux2 stored/decoded.
 * The aux group follows the main domain and its 16-byte MD5; it is one autokey domain
 * (plain = stored ^ (prev_plain + counter), counter from 0x4B, first plain byte 0xFF), followed by
 * MD5(stored aux bytes). aux1 and aux2 are separate LZSS streams (4096-byte lz_ring of zeros,
 * cursor 0xFEE, flag bits LSB first, 1 = literal, 0 = (lo, hi): offset lo | (hi & 0xF0) << 4,
 * length (hi & 15) + 3). */
#include "subprog.h"
#include "subprog_md5.h"

static uint32_t le32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static uint8_t lz_ring[4096];

static int lzss(const uint8_t *in, uint32_t nin, uint8_t *out, uint32_t nout)
{
    uint32_t ip = 0, op = 0, r = 0xFEE, flags = 0;
    for (uint32_t i = 0; i < sizeof lz_ring; i++) lz_ring[i] = 0;
    while (op < nout) {
        flags >>= 1;
        if (!(flags & 0x100)) {
            if (ip >= nin) return -1;
            flags = in[ip++] | 0xFF00u;
        }
        if (flags & 1) {
            if (ip >= nin) return -1;
            out[op++] = lz_ring[r] = in[ip++];
            r = (r + 1) & 0xFFF;
        } else {
            uint32_t lo, hi, pos, len;
            if (ip + 1 >= nin) return -1;
            lo = in[ip++]; hi = in[ip++];
            pos = lo | ((hi & 0xF0u) << 4);
            len = (hi & 15u) + 3;
            for (uint32_t k = 0; k < len && op < nout; k++) {
                uint8_t v = lz_ring[(pos + k) & 0xFFF];
                out[op++] = lz_ring[r] = v;
                r = (r + 1) & 0xFFF;
            }
        }
    }
    return 0;
}

int subdat_extract(subdat_read_fn rd, void *ctx, uint8_t *work, uint32_t work_size,
                   uint8_t *aux1, uint32_t aux1_max, uint32_t *aux1_len, uint8_t *aux2)
{
    uint8_t hdr[0x64], want[16], got[16], prev, ctr = 0x4B;
    uint32_t main_len, s1, d1, s2, d2, off, total;
    if (!rd || !work || !aux1 || !aux1_len || !aux2) return SUBPROG_E_ARG;
    if (rd(ctx, 0, hdr, sizeof hdr)) return SUBDAT_E_READ;
    if (hdr[0] != 0x44 || hdr[1] != 0x00 || hdr[2] != 0x77 || hdr[3] != 0x55) return SUBDAT_E_MAGIC;
    main_len = le32(hdr + 0x38);
    s1 = le32(hdr + 0x44); d1 = le32(hdr + 0x48); s2 = le32(hdr + 0x4C); d2 = le32(hdr + 0x50);
    if (s1 == 0 || s2 == 0) return SUBDAT_E_NOAUX;                    /* J files carry no sub image */
    if (d2 != 0x10000u || d1 < 8 || d1 > aux1_max || s1 > 0x1000u || s2 > 0x10000u) return SUBDAT_E_SIZE;
    total = s1 + s2;
    if (total > work_size || main_len > 0x4000000u) return SUBDAT_E_SIZE;
    off = 0x64u + main_len + 16u;
    if (rd(ctx, off, work, total) || rd(ctx, off + total, want, 16)) return SUBDAT_E_READ;
    subprog_md5(work, total, got);
    for (int i = 0; i < 16; i++) if (got[i] != want[i]) return SUBDAT_E_MD5;
    prev = (uint8_t)((work[0] ^ 0xFFu) - 0x4Bu);
    for (uint32_t i = 0; i < total; i++) {
        prev = (uint8_t)(work[i] ^ (uint8_t)(prev + ctr));
        work[i] = prev;
        ctr++;
    }
    if (lzss(work, s1, aux1, d1) || lzss(work + s1, s2, aux2, d2)) return SUBDAT_E_LZSS;
    /* plausibility: stub entry inside the stub, sub image vectors inside its boot block */
    if ((le32(aux1) & 1u) == 0 || le32(aux1) < 0x20000008u || le32(aux1) >= 0x20000008u + d1) return SUBDAT_E_SANITY;
    if (le32(aux2) != 0x20002000u || le32(aux2 + 4) < 0x08000000u || le32(aux2 + 4) >= 0x08002000u) return SUBDAT_E_SANITY;
    *aux1_len = d1;
    return SUBPROG_OK;
}
