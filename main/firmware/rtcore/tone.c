/* open705 product firmware - CTCSS / DCS tone tokens of the RT-core keys txtone / rxtone (20261218, PMR446 and FM tones, docs/PMR.md,
 * docs/API.md 22). One token syntax for both keys:
 *   0              no tone
 *   c<Hz x 10>     a CTCSS tone of the IF-DSP's table (51 tones 67.0 .. 254.1 Hz incl. 150.0 at index 24, the order of word 61 bits 23..16 / dsp
 *                  src/gen_tx_tables.py TXCTCSS): c670, c885, c2503 ...
 *   d<ooo>n|i      a DCS (DTCS) code, three octal digits, normal / inverted polarity: d023n, d754i
 * tone_parse() gives kind 0 off / 1 CTCSS (val = the table index) / 2 DCS normal / 3 DCS inverted (val = the 9-bit code). */
#include "rt.h"

static const uint16_t ctcss_dhz[TONE_NCTCSS] = {
    670, 693, 719, 744, 770, 797, 825, 854, 885, 915, 948, 974, 1000, 1035, 1072, 1109, 1148, 1188, 1230, 1273, 1318, 1365, 1413, 1462,
    1500, 1514, 1567, 1598, 1622, 1655, 1679, 1713, 1738, 1773, 1799, 1835, 1862, 1899, 1928, 1966, 1995, 2035, 2065, 2107, 2181, 2257, 2291,
    2336, 2418, 2503, 2541 };
int tone_ctcss_dhz(int idx) { return idx >= 0 && idx < TONE_NCTCSS ? ctcss_dhz[idx] : 0; }
int tone_parse(const char *s, int *kind, int *val)
{
    if (s[0] == '0' && !s[1]) { *kind = 0; *val = 0; return 0; }
    if (s[0] == 'c') {
        int v = 0, n = 0;
        for (s++; *s >= '0' && *s <= '9' && n < 5; s++, n++) v = v * 10 + (*s - '0');
        if (*s || !n) return -1;
        for (int i = 0; i < TONE_NCTCSS; i++) if (ctcss_dhz[i] == v) { *kind = 1; *val = i; return 0; }
        return -1;
    }
    if (s[0] == 'd') {
        int v = 0;
        for (int k = 1; k <= 3; k++) { if (s[k] < '0' || s[k] > '7') return -1; v = v * 8 + (s[k] - '0'); }
        if ((s[4] != 'n' && s[4] != 'i') || s[5]) return -1;
        *kind = s[4] == 'n' ? 2 : 3; *val = v; return 0;
    }
    return -1;
}
int tone_text(char *o, int cap, int kind, int val)
{
    if (kind == 1) return snprintf_(o, cap, "c%d", tone_ctcss_dhz(val));
    if (kind == 2 || kind == 3) return snprintf_(o, cap, "d%d%d%d%c", (val >> 6) & 7, (val >> 3) & 7, val & 7, kind == 2 ? 'n' : 'i');
    return snprintf_(o, cap, "0");
}
