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
 *   lazy keys  20261218v25 (owner: "the radio should remember its state"): rstate and rstk0..rstk14, the application's operating state
 *              (docs/API.md 21). A change goes into the RAM text but starts NO commit (the dial would otherwise write the EEPROM
 *              all day and use up the 32 commits in minutes). Lazy changes are committed (a) 60 s after the LAST one (LAZY_MS,
 *              20261221v85: debounced; was 10 min after the first; not counted against the 32: at most 60 an hour by construction), (b)
 *              with any normal commit (the same text), (c) synchronously by eepcfg_flush() at power-off and before a reset of our own
 *              (power.c state_flush), also past the 32. Since 20261221v87 this holds for the band stacks rstk<band> only: rstate and
 *              pmrch are HOT keys (below).
 *   hot ring   20261221v87 (owner: "the state kept about 2 s after the last change", as stock ICOM: 1.3..1.5 s; docs/ICOM_STATE_MEMORY.md).
 *              The hot keys rstate / pmrch (the operating state the dial changes) are ALSO kept in a ring of one-page slots inside
 *              block S: every 256-byte page of S that lies above the text of its chip's copy is a slot (slot i = chip A / B by i & 1,
 *              page 7 - (i >> 1): memory 0xFB00 down to 0xF500, alternating chips; 14 slots with short texts, 8 with a text of up to
 *              1008 bytes, none when both copies are longer than 1776). A slot: the 16-byte header ("O7HS", version 1, length = 4 +
 *              payload, ring sequence, CRC-32 as the text's), u32 tseq = the text sequence current when it was written, then the hot
 *              lines ("rstate=...\npmrch=...\n", <= 236 bytes), 0xFF after. A commit = ONE page write (the next usable slot after the
 *              newest), read back; the newest valid slot wins at start (a torn write fails its CRC: the slot before it, on the other
 *              chip, is current). Every text commit carries the hot lines too (they stay in the text); at start the newest slot is
 *              taken when its tseq >= the current copy's sequence (it is at least as new as that text), else the text's lines (a text
 *              commit after it, or an older image that ignores the ring: v86 reads the text and never looks at those pages; its
 *              commits overwrite them with 0xFF, which only empties the ring). Migration from v86: no valid slot and hot lines in the
 *              text = the text's lines, then the ring is written once. A text commit writes only the pages its text needs, so it
 *              never touches a slot above it; one that grows over the newest slot carries the state itself (its sequence is higher).
 *              When: HOT_REST_MS after the last hot change, at the latest HOT_MAX_MS after the first one not yet in (the dial turned on
 *              and on), never closer than HOT_GAP_MS; at power-off / reboot / bootmenu / REBOOT_BL / low battery by eepcfg_flush. Not
 *              counted against the 32 (own counter eep_hot_commits). Before EEPORIG was saved, or with no usable slot, the hot change
 *              goes with a text commit instead (the first one at once, else the lazy 60 s). Wear: see HOT_REST_MS.
 *   compact    20261222v92 (owner: more hot ring slots): what is STORED is shorter than the RAM text - short key codes, lines that equal the
 *              application's default left out, registers / band stacks shortened (rtcore/eepcfg_keys.h, docs/EEPROM_PRODUCT_SETTINGS.md 4.5).
 *              expand() builds the (long) RAM text from a payload in either form or a mix; compact() makes the payload at every commit; a commit
 *              whose payload equals the current copy's writes nothing. A store of v91 and older is rewritten on its first start: two commits
 *              (the other copy, then this one), see mig_check(). The owner's 1652-byte text is ~690 bytes now: 10 ring slots instead of 2.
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
#define LAZY_MS    60000u                               /* 20261221v85 (owner, field use): a lazy change is committed 60 s after the LAST one
                                                         * (debounced: a dial turned on and on writes nothing until it rests 60 s); 20261218v25
                                                         * had 10 min after the first one. Wear (GT24C1024, page endurance per its data sheet,
                                                         * 1,000,000 cycles typical for the part class - recheck in the data sheet): at most one
                                                         * lazy commit a minute = 60 an hour, alternating copies A / B = 30 a copy, each writing
                                                         * only the pages that differ + page 0: <= 30 writes an hour on any page -> >= 33,000
                                                         * hours of continuous tuning-with-pauses per page (4 h a day: > 20 years) */
#define HOT_REST_MS 1500u                               /* 20261221v87 hot ring: committed 1.5 s after the last hot put (the application puts a change
                                                         * <= 0.25 s after it happened: in the EEPROM <= ~1.8 s after the last change; stock 1.3..1.5 s) */
#define HOT_MAX_MS  5000u                               /* ... at the latest 5 s after the first put not yet committed (the dial turned on and on) */
#define HOT_GAP_MS  2000u                               /* ... never closer than 2 s: at most 1800 commits an hour, whatever the pattern.
 * Wear (GT24C1024 data sheet rev. C9, Giantec, features p.1: "Endurance: 1 Million cycles", "Data retention: 100 years", page 256 bytes):
 * one page write per commit, spread over the usable slots (N = 8 with a text <= 1008 bytes, 14 with <= 240). N = 8:
 *   continuous tuning (a commit every 5 s, 720 an hour): 90 cycles a page an hour -> 1e6 / 90 = 11,100 hours (8 h a day: 3.8 years of
 *   a dial that never rests); the worst pattern (a step every ~2 s, one commit each, 1800 an hour): 225 an hour -> 4,400 hours;
 *   tune-and-listen (one commit a minute): 7.5 an hour -> 133,000 hours. The text pages keep their own budget (normal commits, the
 *   lazy band stacks <= 60 an hour); the ring adds nothing to them. The ring sequence is the wear counter (`state`). */
#define HOT_SLOTS   14
#define HOT_PAY     (PAGE - 16u - 4u)                   /* 236 bytes of hot lines */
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
/* ================================================================== the compact stored form (20261222v92; rtcore/eepcfg_keys.h)
 * RAM text <-> block S payload. compact(): text -> the payload (short key codes, default-valued lines dropped, registers shortened);
 * expand(): a payload (compact, long, or a mix) -> the RAM text. The RAM text itself never changes its form. */
#include "eepcfg_keys.h"
static const struct { const char *l, *s; } kabbr[] = {
#define K(l, s) { l, s },
    KEY_TABLE(K)
#undef K
};
static const struct { const char *k, *v; } kdef[] = {
#define D(k, v) { k, v },
    DEF_TABLE(D)
#undef D
};
static const char *const mnames[] = MODE_NAMES;
static const char mletters[] = MODE_LETTERS;
#define NABBR ((int)(sizeof kabbr / sizeof kabbr[0]))
#define NDEF  ((int)(sizeof kdef / sizeof kdef[0]))
static int seq_eq(const char *a, int an, const char *b) { int i = 0; while (i < an && b[i] && a[i] == b[i]) i++; return i == an && !b[i]; }
static int is_digit(char c) { return c >= '0' && c <= '9'; }
static int rstk_n(const char *k, int kn, int off)       /* "rstk<N>" (off 4, N = 1..2 digits) / "K<N>" (off 1): 1 when the key is such */
{
    int d = kn - off;
    if (d < 1 || d > 2) return 0;
    for (int i = off; i < kn; i++) if (!is_digit(k[i])) return 0;
    return 1;
}
static int is_rstk(const char *k, int kn) { return kn > 4 && k[0] == 'r' && k[1] == 's' && k[2] == 't' && k[3] == 'k' && rstk_n(k, kn, 4); }
static int is_kcode(const char *k, int kn) { return kn > 1 && k[0] == 'K' && rstk_n(k, kn, 1); }
static int reg_key(const char *k, int kn) { return is_rstk(k, kn) || is_kcode(k, kn) || seq_eq(k, kn, "rstate") || seq_eq(k, kn, "Rs"); }
static int tok_start(const char *v, int i) { return i == 0 || v[i - 1] == ';' || v[i - 1] == '='; }
/* registers: "<hz>,<mode>,<fil>" <-> "<hz><letter><fil>", a token starting after ';' / '=' / at the value's start and ending at ';' / the end */
static int reg_enc(const char *v, int vn, char *o, int cap)
{
    int n = 0;
    for (int i = 0; i < vn; ) {
        int j = i, m = -1, q = 0;
        if (tok_start(v, i) && is_digit(v[i])) {
            while (j < vn && is_digit(v[j])) j++;
            if (j < vn && v[j] == ',') {
                for (int k = 0; k < (int)(sizeof mnames / sizeof mnames[0]) && m < 0; k++) {
                    int l = 0; while (mnames[k][l]) l++;
                    q = j + 1 + l;                          /* the ',' after the name; the fil digit is q + 1 */
                    if (q + 2 <= vn && !strncmp(v + j + 1, mnames[k], (size_t)l) && v[q] == ',' && is_digit(v[q + 1]) && (q + 2 == vn || v[q + 2] == ';')) m = k;
                }
            }
            if (m >= 0) {
                if (n + (j - i) + 2 > cap) return -1;
                for (int x = i; x < j; x++) o[n++] = v[x];
                o[n++] = mletters[m]; o[n++] = v[q + 1]; i = q + 2;
                continue;
            }
        }
        if (n + 1 > cap) return -1;
        o[n++] = v[i++];
    }
    return n;
}
static int reg_dec(const char *v, int vn, char *o, int cap)
{
    int n = 0;
    for (int i = 0; i < vn; ) {
        int j = i;
        if (tok_start(v, i) && is_digit(v[i])) {
            while (j < vn && is_digit(v[j])) j++;
            if (j + 2 <= vn && is_digit(v[j + 1]) && (j + 2 == vn || v[j + 2] == ';')) {
                int m = -1;
                for (int k = 0; mletters[k]; k++) if (mletters[k] == v[j]) m = k;
                if (m >= 0) {
                    int l = 0; while (mnames[m][l]) l++;
                    if (n + (j - i) + 1 + l + 2 > cap) return -1;
                    for (int q = i; q < j; q++) o[n++] = v[q];
                    o[n++] = ',';
                    for (int q = 0; q < l; q++) o[n++] = mnames[m][q];
                    o[n++] = ','; o[n++] = v[j + 1]; i = j + 2;
                    continue;
                }
            }
        }
        if (n + 1 > cap) return -1;
        o[n++] = v[i++];
    }
    return n;
}
static int is_default(const char *k, int kn, const char *v, int vn)
{
    for (int i = 0; i < NDEF; i++) if (seq_eq(k, kn, kdef[i].k)) { int l = 0; while (kdef[i].v[l]) l++; return l == vn && !strncmp(v, kdef[i].v, (size_t)vn); }
    return 0;
}
static const char *short_of(const char *k, int kn) { for (int i = 0; i < NABBR; i++) if (seq_eq(k, kn, kabbr[i].l)) return kabbr[i].s; return 0; }
static const char *long_of(const char *k, int kn) { for (int i = 0; i < NABBR; i++) if (seq_eq(k, kn, kabbr[i].s)) return kabbr[i].l; return 0; }
/* band stacks "<pos>;<r0>;<r1>;<r2>": a register that is the band's built-in one is an empty field (eepcfg_keys.h 4.) */
static const struct { uint32_t hz0; const char *m0; uint32_t data, cw; } bdef[] = {
#define B(h, m, d, c) { h, m, d, c },
    BAND_STACKS(B)
#undef B
};
#define NBDEF ((int)(sizeof bdef / sizeof bdef[0]))
static int band_of(const char *k, int kn)               /* rstk<N> / K<N> -> N when it is a band with built-in registers, else -1 */
{
    int off = is_rstk(k, kn) ? 4 : is_kcode(k, kn) ? 1 : 0, b = 0;
    if (!off) return -1;
    for (int i = off; i < kn; i++) b = b * 10 + (k[i] - '0');
    return b < NBDEF ? b : -1;
}
static int def_reg(int band, int slot, char *o)         /* the built-in register text "<hz>,<mode>,<fil>" */
{
    unsigned hz = slot == 0 ? bdef[band].hz0 : slot == 1 ? bdef[band].data : bdef[band].cw;
    return snprintf_(o, 40, "%u,%s,%u", hz, slot == 0 ? bdef[band].m0 : slot == 1 ? "usbd" : "cw", slot == 1 ? 1u : 2u);
}
static int split4(const char *v, int vn, int st[4], int ln[4])      /* exactly 4 fields separated by ';' */
{
    int f = 0, s = 0;
    for (int i = 0; i <= vn; i++) {
        if (i < vn && v[i] != ';') continue;
        if (f >= 4) return 0;
        st[f] = s; ln[f] = i - s; f++; s = i + 1;
    }
    return f == 4;
}
static int stack_elide(int band, const char *v, int vn, char *o)   /* -> n bytes in o (<= vn), -1 = not a stack, -2 = the built-in stack as it is (pos 0) */
{
    int st[4], l[4], n, alldef = 1;
    char d[40];
    if (!split4(v, vn, st, l)) return -1;
    memcpy(o, v, (size_t)l[0]); n = l[0];
    for (int i = 1; i < 4; i++) {
        int dn = def_reg(band, i - 1, d);
        o[n++] = ';';
        if (dn == l[i] && !strncmp(d, v + st[i], (size_t)dn)) continue;
        alldef = 0; memcpy(o + n, v + st[i], (size_t)l[i]); n += l[i];
    }
    return alldef && l[0] == 1 && v[0] == '0' ? -2 : n;
}
static int stack_fill(int band, const char *v, int vn, char *o, int cap)   /* the empty fields filled with the built-in ones; the length, -1 = no */
{
    int st[4], l[4], n = 0;
    char d[40];
    if (!split4(v, vn, st, l)) { if (vn > cap) return -1; memcpy(o, v, (size_t)vn); return vn; }
    for (int i = 0; i < 4; i++) {
        const char *s = v + st[i]; int sn = l[i];
        if (i && !sn) { sn = def_reg(band, i - 1, d); s = d; }
        if (n + sn + 1 > cap) return -1;
        if (i) o[n++] = ';';
        memcpy(o + n, s, (size_t)sn); n += sn;
    }
    return n;
}
/* the text -> o (cap bytes): the payload; -1 = does not fit (cannot happen: every step only shortens) */
static int compact(char *o, int cap)
{
    int n = 0;
    for (int p = 0; p < len; ) {
        int e = p, kn = 0, ln;
        char vb[O705_SETTING_MAX + 8], key[8];
        const char *sk = 0; int skn = 0, vn;
        while (e < len && text[e] != '\n') e++;
        while (p + kn < e && text[p + kn] != '=') kn++;
        ln = e - p;
        if (p + kn < e && kn > 0) {
            const char *k = text + p, *v = text + p + kn + 1;
            vn = e - p - kn - 1;
            if (is_default(k, kn, v, vn)) { p = e + 1; continue; }
            if (is_rstk(k, kn)) { key[0] = 'K'; for (int i = 4; i < kn; i++) key[i - 3] = k[i]; sk = key; skn = kn - 3; }
            else if ((sk = short_of(k, kn)) != 0) { skn = 0; while (sk[skn]) skn++; }
            if (sk && vn < (int)sizeof vb - 8) {
                const char *val = v; int val_n = vn;
                if (reg_key(k, kn)) {                       /* registers shortened - only when it expands back to exactly this value */
                    char chk[sizeof vb + 24], chk2[sizeof vb + 24], tmp[sizeof vb];
                    const char *src = v, *cp = chk; int sn = vn, m, q, band = is_rstk(k, kn) ? band_of(k, kn) : -1;
                    if (band >= 0) {                        /* the band's built-in registers: empty fields (a stack that is entirely built-in: no line) */
                        int r = stack_elide(band, v, vn, tmp);
                        if (r == -2) { p = e + 1; continue; }
                        if (r >= 0) { src = tmp; sn = r; }
                    }
                    m = reg_enc(src, sn, vb, (int)sizeof vb);
                    q = m < 0 ? -1 : reg_dec(vb, m, chk, (int)sizeof chk);
                    if (q >= 0 && src == tmp) { q = stack_fill(band, chk, q, chk2, (int)sizeof chk2); cp = chk2; }
                    if (m >= 0 && q == vn && !strncmp(cp, v, (size_t)vn)) { val = vb; val_n = m; }
                }
                if (n + skn + 1 + val_n + 1 > cap) return -1;
                memcpy(o + n, sk, (size_t)skn); n += skn; o[n++] = '=';
                memcpy(o + n, val, (size_t)val_n); n += val_n; o[n++] = '\n';
                p = e + 1; continue;
            }
        }
        if (n + ln + 1 > cap) return -1;                    /* anything else: as it is */
        memcpy(o + n, text + p, (size_t)ln); n += ln; o[n++] = '\n';
        p = e + 1;
    }
    return n;
}
/* a payload -> the RAM text (len = 0 first). Lines of a long key go in as they are, a short code gets its long key (and its value expanded);
 * a line without a valid key is kept as it is */
static int set_line(const char *k, int kn, const char *v, int vn);
static void expand(const uint8_t *pl, int n)
{
    const char *s = (const char *)pl;
    len = 0; text[0] = 0;
    for (int p = 0; p < n; ) {
        int e = p, kn = 0;
        char lk[32], vb[O705_SETTING_MAX + 24], vb2[O705_SETTING_MAX + 24];
        while (e < n && s[e] != '\n') e++;
        while (p + kn < e && s[p + kn] != '=') kn++;
        if (p + kn < e && kn > 0 && kn < (int)sizeof lk - 4 && e - p - kn - 1 < (int)sizeof vb - 24) {
            const char *k = s + p, *v = s + p + kn + 1; int vn = e - p - kn - 1, lkn = kn;
            const char *lg;
            if (is_kcode(k, kn)) { memcpy(lk, "rstk", 4); memcpy(lk + 4, k + 1, (size_t)kn - 1); lkn = kn + 3; k = lk; }
            else if ((lg = long_of(k, kn)) != 0) { lkn = 0; while (lg[lkn]) { lk[lkn] = lg[lkn]; lkn++; } k = lk; }
            if (k == lk && reg_key(k, lkn)) {
                int m = reg_dec(v, vn, vb, (int)sizeof vb), b = band_of(k, lkn);
                if (m >= 0) { v = vb; vn = m; }
                if (m >= 0 && b >= 0 && (m = stack_fill(b, vb, m, vb2, (int)sizeof vb2)) >= 0) { v = vb2; vn = m; }
            }
            set_line(k, lkn, v, vn);
        } else if (e > p && len + (e - p) + 1 <= (int)CFG_MAX) {     /* (no key: kept as it is) */
            for (int i = p; i < e; i++) text[len++] = s[i];
            text[len++] = '\n'; text[len] = 0;
        }
        p = e + 1;
    }
}
/* 1 = the payload still has an old-format line: a long key that has a short code, or a default-valued line */
static int old_format(const uint8_t *pl, int n)
{
    const char *s = (const char *)pl;
    for (int p = 0; p < n; ) {
        int e = p, kn = 0;
        while (e < n && s[e] != '\n') e++;
        while (p + kn < e && s[p + kn] != '=') kn++;
        if (p + kn < e && kn > 0) {
            if (is_rstk(s + p, kn) || short_of(s + p, kn)) return 1;
            if (is_default(s + p, kn, s + p + kn + 1, e - p - kn - 1)) return 1;
        }
        p = e + 1;
    }
    return 0;
}

static uint8_t raw[2][COPY];                          /* what each copy holds (read at start, kept up to date by the writer) */
static int readable[2];
static uint8_t cvalid[2];                               /* copy i holds a valid text */
static uint8_t mig;                                     /* 20261222v92: copies still to be rewritten in the compact form (0..2), see mig_check() */
uint16_t eep_text_stored, eep_text_ram;                 /* (tests, `state`) the current copy's payload bytes at start / the same as RAM text */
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
        /* owner 2026-12-16: critical - never touch the calibration data; the rest does not matter. So the copy on the card is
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
enum { K_NORMAL = 0, K_LAZY, K_FLUSH, K_HOT };         /* 20261218v25: why a commit runs (only K_NORMAL counts against MAX_COMMITS); v87: K_HOT = one ring slot */
static struct { uint8_t st, t, fl, n, i, c, kind, lz, hc, hs; uint8_t pg[NPAGE]; uint32_t t0; } C;
static uint8_t img[COPY];                               /* the copy being written (the text at the snapshot); a hot commit: its slot page only */
static uint8_t back[PAGE];                              /* the page read back */
extern uint8_t eep_deferred, eep_lazy, eep_hot;         /* (these defined with eepcfg_poll: in every build) */
static uint32_t eep_t_last;                             /* ms_now() of the last change (defined below) */
extern uint32_t eep_commit_runs, eep_lazy_commits, eep_t_commit, eep_hot_first, eep_hot_last, eep_hot_t_commit, eep_hot_commits, eep_hot_seq;
extern int eep_last_rc, eep_hot_rc, eep_hot_slot;

/* ---- 20261221v87: the hot ring (see the top). tlen[c] = the text length of the copy on chip c (0 = none valid): its pages are text */
static uint16_t tlen[2];
static int hot_next;                                    /* the slot to try first at the next hot commit */
static int slot_chip(int i) { return i & 1; }
static int slot_page(int i) { return 7 - (i >> 1); }
static int slot_ok(int i) { return slot_page(i) * (int)PAGE >= (int)sizeof(struct o705_eep_cfg_hdr) + tlen[slot_chip(i)]; }
static int hot_pick(void) { for (int k = 0; k < HOT_SLOTS; k++) { int i = (hot_next + k) % HOT_SLOTS; if (slot_ok(i)) return i; } return -1; }

static void c_end(int rc)
{
    if (C.kind == K_HOT) eep_hot_rc = rc; else { eep_last_rc = rc; eep_commit_runs++; }
    C.st = C_IDLE;
}
static int put_line(const char *k, const char *v);
static void c_fail(int r)
{
    extern uint32_t eep_lazy_t;
    extern uint32_t eep_lazy_last;
    if (C.lz) { eep_lazy = 1; eep_lazy_t = eep_lazy_last = ms_now(); }   /* 20261218v25: the lazy change is still not in the EEPROM: again in LAZY_MS */
    if (C.hc || C.kind == K_HOT) { if (!eep_hot) eep_hot_first = ms_now(); eep_hot = 1; eep_hot_last = ms_now(); }   /* v87: the hot state again */
    int k = C.pg[C.i];
    if (W.open) { W.open = 0; w_stop(); }               /* (cannot happen: every error path closes the page itself) */
    commit_token = 0;
    if (C.st == C_WR) i2c_close(0);                     /* (WR: the channel open; ACK / RB close it themselves) */
    for (unsigned j = 0; j < PAGE; j++) raw[C.t][k * PAGE + j] = (uint8_t)~img[k * PAGE + j];   /* (unknown now: never compares equal again) */
    if (C.kind == K_HOT) {
        hot_next = (C.hs + 1) % HOT_SLOTS;              /* (the next try: the next slot) */
        log_printf("eepcfg: hot ring slot %d (%02x:%04x) FAILED: slot %d (ring sequence %u) stays current", C.hs, devs[C.t], S_LO + (uint32_t)k * PAGE, eep_hot_slot, eep_hot_seq);
    } else
        log_printf("eepcfg: commit into copy %c FAILED: copy %c (sequence %u) stays current", 'A' + C.t, cur < 0 ? '-' : 'A' + cur, seq_cur);
    c_end(r == O705_EDENIED ? r : O705_EIO);
}
static int hot_key(const char *k, int kn);
static int hot_lines(char *o, int cap)                  /* v87: the text's hot lines ("rstate=...\npmrch=...\n") -> o; their length, -1 = too long */
{
    int n = 0;
    for (int p = 0; p < len; ) {
        int e = p, kn = 0;
        while (e < len && text[e] != '\n') e++;
        while (p + kn < e && text[p + kn] != '=') kn++;
        if (p + kn < e && hot_key(text + p, kn)) {
            if (n + e - p + 1 > cap) return -1;
            memcpy(o + n, text + p, (unsigned)(e - p)); n += e - p; o[n++] = '\n';
        }
        p = e + 1;
    }
    return n;
}
static void c_snapshot(void)                            /* the text now -> img; the pages to write; then WR */
{
    struct o705_eep_cfg_hdr *h = (void *)img;
    int need, clen;
    if (!(C.fl & 1)) {                                  /* our first write ever: EEPORIG done */
        char v[12];
        snprintf_(v, sizeof v, "%08x", eep_orig_crc);
        if (put_line("eeporig", v) != O705_OK) { eep_deferred = 0; eep_lazy = 0; c_end(O705_ENOSPC); return; }
        C.fl |= 1;
    }
    eep_deferred = 0;                                   /* (every change so far is in this snapshot) */
    C.lz = eep_lazy; eep_lazy = 0;                      /* 20261218v25: the lazy keys too (the same text) */
    C.hc = eep_hot; eep_hot = 0;                        /* 20261221v87: the hot keys are in the text as well: this commit carries them */
    memset(img, 0xFF, sizeof img);
    clen = compact((char *)img + sizeof *h, (int)CFG_MAX);          /* 20261222v92: the compact stored form of the text */
    if (clen < 0) { log_printf("eepcfg: the text does not fit (%d bytes)", len); c_end(O705_ENOSPC); return; }
    if (!mig && cur >= 0 && C.fl == flags_cur && ((const struct o705_eep_cfg_hdr *)raw[cur])->length == clen
        && !memcmp(raw[cur] + sizeof *h, img + sizeof *h, (unsigned)clen)) {      /* the stored text already is exactly this (a menu "Keep settings" putting the defaults again) */
        c_end(O705_OK);
        return;
    }
    memcpy(h->magic, O705_EEP_CFG_MAGIC, 4); h->version = 1; h->flags = C.fl; h->length = (uint16_t)clen; h->sequence = seq_cur + 1;
    h->crc = crc32_upd(crc32_upd(0, img, 12), img + sizeof *h, (uint32_t)clen);
    C.n = 0; C.i = 0;
    need = ((int)sizeof *h + clen + (int)PAGE - 1) / (int)PAGE;
    if (tlen[C.t] < clen) tlen[C.t] = (uint16_t)clen;   /* v87: from now on these pages are text (a slot there is gone even if this fails) */
    for (int k = 1; k < need; k++)                      /* payload pages (where they differ), then page 0 (power-cut safe); v87: only the
                                                         * pages the text needs - the ones above it are ring slots and are left alone */
        if (memcmp(raw[C.t] + k * PAGE, img + k * PAGE, PAGE)) C.pg[C.n++] = (uint8_t)k;
    C.pg[C.n++] = 0;
    C.st = C_WR;
}
/* v87: a hot commit - the next usable slot, built from the text's hot lines now; 0 = started, -1 = none usable / too long (the caller
 * lets the text carry it) */
static int c_hot_begin(void)
{
    static char pl[HOT_PAY];
    struct o705_eep_cfg_hdr *h;
    int i = hot_pick(), n = hot_lines(pl, (int)HOT_PAY), p;
    uint32_t ts = seq_cur;
    if (i < 0 || n <= 0) return -1;
    p = slot_page(i);
    h = (void *)(img + p * PAGE);
    memset(img + p * PAGE, 0xFF, PAGE);
    memcpy(h->magic, "O7HS", 4); h->version = 1; h->flags = 0; h->length = (uint16_t)(4 + n); h->sequence = eep_hot_seq + 1;
    memcpy(img + p * PAGE + sizeof *h, &ts, 4);
    memcpy(img + p * PAGE + sizeof *h + 4, pl, (unsigned)n);
    h->crc = crc32_upd(crc32_upd(0, (const uint8_t *)h, 12), img + p * PAGE + sizeof *h, (uint32_t)(4 + n));
    eep_hot = 0;                                        /* (every hot change so far is in this slot) */
    C.kind = K_HOT; C.t = (uint8_t)slot_chip(i); C.hs = (uint8_t)i; C.lz = 0; C.hc = 0;
    C.n = 0; C.i = 0; C.pg[C.n++] = (uint8_t)p; C.c = 0;
    C.st = C_WR;
    return 0;
}
static void c_begin(void)
{
    extern const uint8_t *cal_get(void);
    (void)cal_get();            /* RIIC0's only other user (cal.c, reads ICOM's calibration ONCE): done before any commit holds the bus mid-page */
    eep_deferred = 0; C.lz = 0; C.hc = 0;
    if (commits >= MAX_COMMITS && C.kind == K_NORMAL) { c_end(O705_EBUSY); return; }     /* (20261218v25: the lazy / power-off commits are not capped) */
    if (store == ST_UNREADABLE) { eep_lazy = 0; eep_hot = 0; log_printf("eepcfg: settings unreadable at start: NO write (kept in RAM)"); c_end(O705_EIO); return; }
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
        if (C.kind == K_HOT) {                          /* v87: one slot written */
            eep_hot_seq++; eep_hot_slot = C.hs; hot_next = (C.hs + 1) % HOT_SLOTS; eep_hot_commits++; eep_hot_t_commit = ms_now();
            log_printf("eepcfg: hot state into slot %d (%02x:%04x), ring sequence %u", C.hs, dev, mem, eep_hot_seq);
            c_end(O705_OK);
            return;
        }
        tlen[C.t] = ((struct o705_eep_cfg_hdr *)img)->length;
        if (eep_hot_slot >= 0 && !slot_ok(eep_hot_slot)) eep_hot_slot = -1;   /* (the text grew over it: this commit carries the state) */
        cur = C.t; seq_cur++; flags_cur = C.fl; store = ST_EEPROM; eep_commits_done++; eep_t_commit = ms_now();
        if (C.kind == K_NORMAL) commits++; else if (C.kind == K_LAZY) eep_lazy_commits++;
        if (mig && --mig) { eep_deferred = 1; eep_t_last = ms_now() - 500u; }     /* v92: the other copy still holds the long form: rewritten by the next commit, at once */
        log_printf("eepcfg: committed %d bytes into copy %c (device %02x), sequence %u%s", ((struct o705_eep_cfg_hdr *)img)->length, 'A' + C.t, dev, seq_cur,
                   C.kind == K_LAZY ? " (operating state, 60 s after the last change)" : C.kind == K_FLUSH ? " (power-off flush)" : "");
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
        cvalid[i] = (uint8_t)ok[i];
    }
    i2c_close(0);
    if (ok[0] && ok[1]) cur = (int32_t)(sq[1] - sq[0]) > 0 ? 1 : 0;
    else cur = ok[0] ? 0 : ok[1] ? 1 : -1;
    if (cur >= 0) {
        const struct o705_eep_cfg_hdr *h = (const void *)raw[cur];
        expand(raw[cur] + sizeof *h, h->length);        /* 20261222v92: the stored form is compact (or the old long one): the RAM text is always the long one */
        seq_cur = sq[cur]; flags_cur = fl[cur]; store = ST_EEPROM;
        eep_text_stored = h->length; eep_text_ram = (uint16_t)len;
        log_printf("eepcfg: block S: copy %c current (sequence %u, %d bytes stored, %d bytes as text)%s", 'A' + cur, seq_cur, h->length, len,
                   ok[1 - cur] ? "" : readable[1 - cur] ? "; the other copy is not valid" : "; the other copy is UNREADABLE");
    } else {
        set_text(defaults, (int)sizeof defaults - 1);
        seq_cur = 0; flags_cur = 0;
        store = (!readable[0] || !readable[1]) ? ST_UNREADABLE : ST_DEFAULTS;
        log_printf("eepcfg: block S: %s - built-in defaults", store == ST_UNREADABLE ? "a copy is UNREADABLE and none is valid: settings unreadable (no write)" : "no valid copy");
    }
    for (int i = 0; i < 2; i++) tlen[i] = !readable[i] ? (uint16_t)COPY : ok[i] ? ((const struct o705_eep_cfg_hdr *)raw[i])->length : 0;   /* (a silent chip: no slot on it) */
}

/* 20261222v92: a copy that still has the old long form (a store of v91 and before) is rewritten in the compact form: a text commit goes into the
 * other copy (it becomes current), a second one into the first (so both chips have a short text and the hot ring all its slots). Counted
 * as normal commits (2 of the 32), once. A current copy that is compact but an older valid one that is not: one commit */
static void mig_check(void)
{
    mig = 0;
    if (store != ST_EEPROM || cur < 0) return;
    if (old_format(raw[cur] + sizeof(struct o705_eep_cfg_hdr), ((const struct o705_eep_cfg_hdr *)raw[cur])->length)) mig = 2;
    else if (cvalid[1 - cur] && old_format(raw[1 - cur] + sizeof(struct o705_eep_cfg_hdr), ((const struct o705_eep_cfg_hdr *)raw[1 - cur])->length)) mig = 1;
    if (mig) {
        eep_deferred = 1; eep_t_last = ms_now() - 500u;
        log_printf("eepcfg: block S holds the old long text form: %d commit(s) will rewrite it compactly (%d bytes stored)", mig, eep_text_stored);
    }
}

/* ---- v87: the hot ring at start (after load): the newest valid slot above its chip's text; taken when it is not older than the text */
static int set_line(const char *k, int kn, const char *v, int vn);
static int hot_valid(const uint8_t *c, uint32_t *seq, uint32_t *ts)
{
    const struct o705_eep_cfg_hdr *h = (const void *)c;
    if (h->magic[0] != 'O' || h->magic[1] != '7' || h->magic[2] != 'H' || h->magic[3] != 'S' || h->version != 1 || h->length < 4 || h->length > 4 + HOT_PAY) return 0;
    if (crc32_upd(crc32_upd(0, c, 12), c + sizeof *h, h->length) != h->crc) return 0;
    for (unsigned i = 4; i < h->length; i++) { char ch = (char)c[sizeof *h + i]; if (ch != '\n' && (ch < 0x20 || ch > 0x7E)) return 0; }
    memcpy(ts, c + sizeof *h, 4); *seq = h->sequence;
    return 1;
}
static void hot_load(void)
{
    static char tl[HOT_PAY];
    int best = -1, n;
    uint32_t bseq = 0, bts = 0;
    const uint8_t *bp = 0;
    for (int i = 0; i < HOT_SLOTS; i++) {
        const uint8_t *pg = raw[slot_chip(i)] + slot_page(i) * PAGE;
        uint32_t sq, ts;
        if (!slot_ok(i) || !hot_valid(pg, &sq, &ts)) continue;
        if (best < 0 || (int32_t)(sq - bseq) > 0) { best = i; bseq = sq; bts = ts; bp = pg; }
    }
    eep_hot_seq = best >= 0 ? bseq : 0; eep_hot_slot = best;
    hot_next = best >= 0 ? (best + 1) % HOT_SLOTS : 0;
    if (store == ST_UNREADABLE) return;
    n = hot_lines(tl, (int)HOT_PAY);
    if (best >= 0 && (cur < 0 || (int32_t)(bts - seq_cur) >= 0)) {
        const struct o705_eep_cfg_hdr *h = (const void *)bp;
        const char *p = (const char *)bp + sizeof *h + 4, *e = (const char *)bp + sizeof *h + h->length;
        while (p < e) {                                 /* each hot line of the slot into the RAM text */
            const char *q = p; int kn = 0;
            while (q < e && *q != '\n') q++;
            while (p + kn < q && p[kn] != '=') kn++;
            if (p + kn < q && hot_key(p, kn)) set_line(p, kn, p + kn + 1, (int)(q - p - kn - 1));
            p = q + 1;
        }
        log_printf("eepcfg: hot ring: slot %d (%02x:%04x) current, ring sequence %u (text sequence %u)", best, devs[slot_chip(best)], S_LO + (uint32_t)slot_page(best) * PAGE, bseq, bts);
        return;
    }
    if (n > 0 && (best < 0 || ((const struct o705_eep_cfg_hdr *)bp)->length != 4 + n || memcmp(bp + sizeof(struct o705_eep_cfg_hdr) + 4, tl, (unsigned)n))) {
        eep_hot = 1; eep_hot_first = eep_hot_last = ms_now();     /* migration (v86 text) / the text newer: written into the ring once */
        log_printf("eepcfg: hot ring: %s - the text's operating state, into the ring", best < 0 ? "no valid slot" : "the text is newer");
    } else if (best >= 0) log_printf("eepcfg: hot ring: the text is newer than slot %d (same state)", best);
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
    hot_load();                                         /* 20261221v87 */
    mig_check();                                        /* 20261222v92 */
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
/* 20261218v25: the lazy keys (the operating state) */
uint8_t eep_lazy;                                       /* a lazy change in RAM, not yet committed */
uint32_t eep_lazy_t;                                    /* ms_now() of the first lazy change not yet committed (the 10 min count from it) */
uint32_t eep_lazy_last, eep_lazy_puts;                  /* ms_now() of the last lazy change; lazy changes taken (tests, console) */
uint32_t eep_lazy_commits, eep_flushes, eep_t_commit;   /* 10-min commits; power-off flushes; ms_now() of the last commit */
int eep_flush_rc = 1;                                   /* the last eepcfg_flush(): O705_* (1 = none yet) */
/* 20261221v87: the hot ring (see the top) */
uint8_t eep_hot;                                        /* a hot change (rstate / pmrch) not yet in a slot or a text commit */
uint32_t eep_hot_first, eep_hot_last, eep_hot_t_commit; /* ms_now() of the first / last hot change not yet in; of the last slot commit started */
uint32_t eep_hot_commits, eep_hot_seq;                  /* slots written this power-up; the ring sequence of the newest slot (the wear counter) */
int eep_hot_rc = 1, eep_hot_slot = -1;                  /* the last slot commit: O705_*; the newest valid slot, -1 none */
static int hot_key(const char *k, int kn) { return is(k, kn, "rstate") || is(k, kn, "pmrch"); }
static int lazy_key(const char *k, int kn)              /* rstate, pmrch (both HOT since v87), rstk0..rstk99 */
{
    if (hot_key(k, kn)) return 1;                       /* (20261218: + pmrch, the PMR screen's channel: a dial step is no text commit) */
    if (kn < 5 || kn > 6 || k[0] != 'r' || k[1] != 's' || k[2] != 't' || k[3] != 'k') return 0;
    for (int i = 4; i < kn; i++) if (k[i] < '0' || k[i] > '9') return 0;
    return 1;
}
uint32_t ms_now(void);
#if EEP_WRITE_ENABLE
static void hot_start(void)                             /* v87: a hot change due - a slot, or (no EEPORIG yet / no usable slot) a text commit */
{
    if (store == ST_UNREADABLE) { eep_hot = 0; return; }
    if (!(flags_cur & 1)) { C.kind = K_LAZY; c_begin(); return; }        /* (our first write ever: the text commit saves EEPORIG and carries it) */
    if (c_hot_begin() == 0) return;
    eep_hot = 0;                                        /* no usable slot (both texts long): the text carries it, the lazy 60 s */
    if (!eep_lazy) eep_lazy_t = ms_now();
    eep_lazy = 1; eep_lazy_last = eep_hot_last;
}
#endif
void eepcfg_poll(void)                                  /* main loop: one step of a commit; a commit starts unkeyed only */
{
#if EEP_WRITE_ENABLE
    uint32_t u0, us; int kind;
    if (C.st == C_IDLE) {
        uint32_t now = ms_now();
        int due = eep_deferred && now - eep_t_last >= 500u, lz = eep_lazy && now - eep_lazy_last >= LAZY_MS;   /* (v85: after the LAST change) */
        int hot = eep_hot && (now - eep_hot_last >= HOT_REST_MS || now - eep_hot_first >= HOT_MAX_MS) && now - eep_hot_t_commit >= HOT_GAP_MS;
        if (!((due || lz || hot) && tx_dbg_state != 2 && bl_confirm_result != -100)) return;
        kind = C_IDLE; u0 = rt_us_now();
        if (due || lz) {
            C.kind = due ? K_NORMAL : K_LAZY;
            if (C.kind == K_LAZY) eep_lazy_t = eep_lazy_last = now;   /* (a commit that fails: the next try LAZY_MS later, not every pass) */
            c_begin();
        } else {
            eep_hot_t_commit = now;                     /* (HOT_GAP_MS counts from the start; a failed one is tried again that much later) */
            hot_start();
        }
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
    if (is(kv, kn, "micud") && !(vn == 1 && (kv[kn + 1] == '0' || kv[kn + 1] == '1'))) return O705_ERANGE;     /* 20261225: HM-243 UP/DN speed 0 slow, 1 fast */
    o = find(kv, kn);                                   /* unchanged: nothing to do (no commit) */
    if (o >= 0) { e = line_end(o); same = e - o == kn + 1 + vn; for (int i = 0; same && i < vn; i++) same = text[o + kn + 1 + i] == kv[kn + 1 + i]; if (same) return O705_OK; }
    if ((r = set_line(kv, kn, kv + kn + 1, vn)) != O705_OK) return r;
    if (hot_key(kv, kn)) {                              /* 20261221v87: rstate / pmrch - RAM now, a ring slot HOT_REST_MS after the last change */
        if (!eep_hot) { eep_hot = 1; eep_hot_first = ms_now(); }
        eep_hot_last = ms_now(); eep_lazy_puts++;
        if (detail) *detail = EEP_WRITE_ENABLE ? 0 : 1;
        return O705_OK;
    }
    if (lazy_key(kv, kn)) {                             /* 20261218v25: the operating state - RAM now, committed later (see the top) */
        if (!eep_lazy) { eep_lazy = 1; eep_lazy_t = ms_now(); }
        eep_lazy_last = ms_now(); eep_lazy_puts++;
        if (detail) *detail = EEP_WRITE_ENABLE ? 0 : 1;
        return O705_OK;
    }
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

/* ================================================================== 20261218v25: the operating state over power-off */
__attribute__((weak)) void app_state_save(int (*put)(const char *kv)) { (void)put; }   /* (the application's: app/radio.c) */
int eepcfg_lazy_put(const char *kv)                     /* app_state_save's put: the lazy keys only */
{
    int kn = 0, d = 0;
    while (kn < 32 && kv[kn] && kv[kn] != '=') kn++;
    if (kv[kn] != '=' || !lazy_key(kv, kn)) return O705_EDENIED;
    return eepcfg_put(kv, &d);
}

#if EEP_WRITE_ENABLE
static void c_abort(void)                               /* the bound ran out: the new copy stays invalid (page 0 last), the old one current */
{
    if (C.st == C_WR || C.st == C_ACK || C.st == C_RB) c_fail(O705_EIO);
    else { if (C.lz) { eep_lazy = 1; eep_lazy_last = ms_now(); } c_end(O705_ETIMEOUT); }
}
#endif
/* power_off() (power.c), after the application put its state (app_state_save): every change not yet committed, synchronously, before
 * anything is switched off. Past the 32-commit cap (reserved: the last commit of a power-up); never before confirm(); a commit that
 * is running is finished first; one bus step at a time with the watchdog fed; at most max_ms (one page + the header ~0.1 s on the
 * emulated bus, all eight pages ~0.4 s): a commit cut by the bound leaves the old copy current (page 0 is written last) */
int eepcfg_flush(uint32_t max_ms)
{
#if EEP_WRITE_ENABLE
    uint32_t t0 = ms_now(), n = 0;
    int rc;
    if (bl_confirm_result == -100 || store == ST_UNREADABLE) {
        log_printf("eepcfg: power-off flush: not written (%s)", store == ST_UNREADABLE ? "settings unreadable at start" : "before confirm()");
        return eep_flush_rc = O705_EIO;
    }
    while (C.st != C_IDLE && ms_now() - t0 < max_ms && n++ < 2000u) { wdt_feed(); c_step(); }
    if (C.st == C_IDLE && !eep_deferred && !eep_lazy && !eep_hot) { log_printf("eepcfg: power-off flush: nothing to commit"); return eep_flush_rc = O705_OK; }
    if (C.st == C_IDLE) {                               /* v87: only a hot change pending = one ring slot; anything else = the text (it carries the hot keys too) */
        if (eep_deferred || eep_lazy || !(flags_cur & 1) || c_hot_begin() != 0) { C.kind = K_FLUSH; c_begin(); }
    }
    while (C.st != C_IDLE) {
        if (ms_now() - t0 >= max_ms || n++ >= 2000u) { c_abort(); break; }
        wdt_feed(); c_step();
    }
    rc = C.kind == K_HOT ? eep_hot_rc : eep_last_rc; eep_flushes++;
    log_printf("eepcfg: power-off flush: %s (%d) in %u ms%s", rc == O705_OK ? "committed" : "FAILED", rc, ms_now() - t0, C.kind == K_HOT ? " (hot ring slot)" : "");
    return eep_flush_rc = rc;
#else
    (void)max_ms;
    log_printf("eepcfg: power-off flush: EEPROM write disabled in this build (RAM only)");
    return O705_OK;
#endif
}

/* console `state` (the stored operating state, its age, the last commit) and `state save` (the application's state now, then a commit
 * at once: counted against the 32 as a normal one) */
int eepcfg_state_console(const char *a, char *o, int cap)
{
    struct o705_setting s;
    int n = 0, nk = 0;
    uint32_t now = ms_now();
    if (streq(a, "save")) {
        app_state_save(eepcfg_lazy_put);
#if EEP_WRITE_ENABLE
        if (!eep_lazy && !eep_deferred && !eep_hot) return snprintf_(o, cap, "state: nothing changed since the last commit");
        if (commits >= MAX_COMMITS) return snprintf_(o, cap, "state: %d commits this power-up: not now (in RAM; the power-off flush writes it)", MAX_COMMITS);
        eep_deferred = 1; eep_t_last = now - 500u;
        return snprintf_(o, cap, "state: commit requested (%d of %d commits of this power-up used before it)", commits, MAX_COMMITS);
#else
        return snprintf_(o, cap, "state: EEPROM write disabled in this build (RAM only)");
#endif
    }
    if (a[0]) return snprintf_(o, cap, "usage: state [save]   (the operating state kept over power-off: rstate / rstk<band>)");
    memset(&s, 0, sizeof s); memcpy(s.kv, "rstate", 7);
    eepcfg_get(&s);
    n += snprintf_(o + n, cap - n, "state: %s\n", s.kv[7] ? s.kv : "rstate= (none stored: the defaults at start)");
    for (int b = 0; b < 20; b++) { char k[8]; int kn = snprintf_(k, sizeof k, "rstk%d", b); if (find(k, kn) >= 0) nk++; }
    n += snprintf_(o + n, cap - n, "state: band stack keys stored: %d (rstk<band>, only bands that differ from the defaults)\n", nk);
    {
        uint32_t last = (int32_t)(eep_hot_last - eep_lazy_last) > 0 ? eep_hot_last : eep_lazy_last;
        n += snprintf_(o + n, cap - n, "state: last change %s%u s ago, pending %s", eep_lazy_puts ? "" : "(none this power-up) ", (now - (eep_lazy_puts ? last : 0u)) / 1000u,
                       eep_hot || eep_lazy ? "yes" : "no");
    }
    if (eep_hot) n += snprintf_(o + n, cap - n, " (operating state: into the hot ring %u.%u s after the last change)", HOT_REST_MS / 1000u, HOT_REST_MS % 1000u / 100u);
    if (eep_lazy) n += snprintf_(o + n, cap - n, " (band stacks: committed in %u s if nothing changes, or at power-off / reboot)", now - eep_lazy_last >= LAZY_MS ? 0u : (LAZY_MS - (now - eep_lazy_last)) / 1000u);
#if EEP_WRITE_ENABLE
    if (eep_t_commit) n += snprintf_(o + n, cap - n, "\nstate: last commit %u s ago (sequence %u, rc %d)", (now - eep_t_commit) / 1000u, seq_cur, eep_last_rc);
    else n += snprintf_(o + n, cap - n, "\nstate: last commit: none this power-up (sequence %u in the EEPROM)", seq_cur);
    n += snprintf_(o + n, cap - n, "; commits this power-up: %d of %d normal, %u band-stack (60 s after the last change)", commits, MAX_COMMITS, eep_lazy_commits);
    {
        int u = 0;
        for (int i = 0; i < HOT_SLOTS; i++) u += slot_ok(i);
        n += snprintf_(o + n, cap - n, "\nstate: hot ring: %d slots usable, newest slot %d, ring sequence %u (the wear counter), %u slots written this power-up (rc %d)",
                       u, eep_hot_slot, eep_hot_seq, eep_hot_commits, eep_hot_rc);
        n += snprintf_(o + n, cap - n, "\nstate: settings text: copy A %u bytes, copy B %u bytes stored; %d bytes as RAM text; at start %u bytes stored, %u as text; %s",
                       tlen[0], tlen[1], len, eep_text_stored, eep_text_ram, mig ? "old long form: being rewritten" : "compact form");
    }
#else
    n += snprintf_(o + n, cap - n, "\nstate: last commit: none (EEPROM write disabled in this build)");
#endif
    return n;
}
