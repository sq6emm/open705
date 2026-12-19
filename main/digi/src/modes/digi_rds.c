/* digi_rds.c - RDS decoder (digi_rds.h). GPL-3.0-or-later. open705, 20261218.
 *
 * DESIGN
 *   The input is the RDS subcarrier at complex baseband, 12 kS/s (57 kHz at 0 Hz). RDS (IEC 62106) sends 1187.5 bit/s, each bit
 *   differentially coded (e_k = e_k-1 xor d_k) and bi-phase: +s for the first half bit, -s for the second (s = +-1 by e_k),
 *   shaped to about 2.4 kHz. The subcarrier is locked to the station's pilot, so after our 57 kHz mixer it sits within a few Hz of
 *   0 Hz with an unknown phase.
 *   1. low pass: 49-tap Hamming-windowed sinc, cut-off 2.6 kHz (the L-R signal reaches 4 kHz below the subcarrier).
 *   2. bi-phase matched filter: y = (sum of the newest half bit) - (sum of the half bit before), half bit = 5 samples
 *      (exactly 5.05): running sums over a 10-sample ring, recomputed every 4096 samples against float drift.
 *   3. symbol timing: the bit is 12000 / 1187.5 = 10.105 samples, 1187.5 / 12000 = 19 / 192 of a bit per sample. A phase ph
 *      advances by that per sample; |y|^2 is averaged into 16 bins of ph (leaky, 0.01 a visit). At the bit's centre |y| is
 *      full for every bit; half a bit off it is full only when two bits are equal: the largest bin (refined by a parabola
 *      over its neighbours) is the decision phase theta, followed slowly (5 % a bit) for the clock difference. In each window
 *      of one bit around theta the sample nearest to theta is the symbol. eye_db = largest / smallest bin.
 *   4. differential detection: d_k = 1 when Re(y_k conj(y_k-1)) < 0. No carrier recovery (the phase moves < 1 deg a bit).
 *   5. block sync: 26-bit blocks (16 data + 10 check bits xor an offset word: A 0FC, B 198, C 168, C' 350, D 1B4). Searching:
 *      every bit position whose block matches an offset is remembered; a second match a multiple of 26 bits later with the
 *      offset that belongs there (A B C D A ...) gives sync. In sync every 26th bit closes a block of the expected position;
 *      it counts only if its check word is right (no error correction: a mis-correction would show wrong characters). Sync
 *      is lost after 10 bad blocks in a row or more than 25 bad of the last 50.
 *   6. groups (block D closes one): PI (taken when two in a row agree; a new PI forgets the station data), group type, TP,
 *      PTY; 0A / 0B: TA, MS, PS 2 characters a group (a name is complete when segments 0, 1, 2, 3 came in one cycle);
 *      2A / 2B: RadioText 4 (2) characters a group, the A/B flag clears it, 0x0D ends it; 4A: modified Julian day, UTC hour
 *      and minute, local offset in half hours. */
#include <string.h>
#include "digi_rds.h"
#include "digi_math.h"

#define STEP     (1187.5f / 12000.0f)
#define ALPHA    0.01f
#define WARMUP   1200u              /* samples before the first decision phase (0.1 s, ~120 bits) */
#define SETTLE   64u                /* samples after a gap before decisions again (the filter refills) */

static const uint16_t OFS[5] = { 0x0FC, 0x198, 0x168, 0x350, 0x1B4 };    /* A B C C' D */
static const uint8_t POS[5] = { 0, 1, 2, 2, 3 };

uint16_t digi_rds_check(uint16_t info)
{
    uint32_t r = 0;
    for (int i = 15; i >= 0; i--) {                     /* info x^10 mod g, g = x^10 + x^8 + x^7 + x^5 + x^4 + x^3 + 1 */
        uint32_t fb = ((info >> i) & 1u) ^ ((r >> 9) & 1u);
        r = (r << 1) & 0x3FFu;
        if (fb) r ^= 0x1B9u;
    }
    return (uint16_t)r;
}
uint32_t digi_rds_block(uint16_t info, int offset)
{
    return (uint32_t)info << 10 | ((digi_rds_check(info) ^ OFS[offset < 0 || offset > 4 ? 0 : offset]) & 0x3FFu);
}
static int which(uint32_t w)                            /* the offset word of a 26-bit block, -1 = none */
{
    uint16_t s = (uint16_t)((w & 0x3FFu) ^ digi_rds_check((uint16_t)(w >> 10)));
    for (int k = 0; k < 5; k++) if (s == OFS[k]) return k;
    return -1;
}

static const char *const PTY[32] = { "None", "News", "Current Affairs", "Information", "Sport", "Education", "Drama", "Culture",
    "Science", "Varied", "Pop Music", "Rock Music", "Easy Listening", "Light Classical", "Serious Classical", "Other Music",
    "Weather", "Finance", "Children's", "Social Affairs", "Religion", "Phone-in", "Travel", "Leisure", "Jazz Music",
    "Country Music", "National Music", "Oldies Music", "Folk Music", "Documentary", "Alarm Test", "Alarm" };
const char *digi_rds_pty_name(int pty) { return pty >= 0 && pty < 32 ? PTY[pty] : "?"; }

static char chr(uint8_t c) { return c >= 0x20 && c < 0x7F ? (char)c : c < 0x20 ? ' ' : '?'; }

static void front_reset(digi_rds_t *r)
{
    memset(r->dl, 0, sizeof r->dl); memset(r->hs, 0, sizeof r->hs);
    r->dp = 0; r->hp = 0;
    r->s1[0] = r->s1[1] = r->s2[0] = r->s2[1] = 0.0f;
    r->have_prev = 0; r->best_d = 9.0f; r->psi_prev = 0.0f;
}
static void sync_lost(digi_rds_t *r)
{
    r->info.sync = 0; r->ncand = 0; r->nbits = 0; r->blk_bits = 0;
}
void digi_rds_forget(digi_rds_t *r)
{
    digi_rds_info_t *i = &r->info;
    i->have_pi = 0; i->pi = 0; i->have_pty = 0; i->pty = 0; i->tp = i->ta = i->ms = 0;
    memset(i->ps, 0, sizeof i->ps); i->ps_full = 0;
    memset(i->rt, 0, sizeof i->rt); i->rt_ab = 0; i->rt_seen = 0;
    i->ct_valid = 0;
    memset(r->ps_buf, ' ', sizeof r->ps_buf); r->ps_seen = 0;
    memset(r->rt_buf, ' ', sizeof r->rt_buf);
    r->pi_last = 0xFFFFu; r->rt_ver = 0xFF; r->rt_done = 0;
}
void digi_rds_init(digi_rds_t *r, digi_rds_group_fn on_group, void *user)
{
    const int n = DIGI_RDS_NTAP;
    float sum = 0.0f;
    memset(r, 0, sizeof *r);
    for (int k = 0; k < n; k++) {
        float t = (float)k - (float)(n - 1) / 2.0f, w = 0.54f - 0.46f * dm_cosf(DM_2PI * (float)k / (float)(n - 1));
        float x = DM_2PI * 2600.0f / 12000.0f * t;
        r->h[k] = w * (t == 0.0f ? 1.0f : dm_sinf(x) / x);
        sum += r->h[k];
    }
    for (int k = 0; k < n; k++) r->h[k] /= sum;
    r->on_group = on_group; r->user = user;
    front_reset(r);
    digi_rds_forget(r);
}
const digi_rds_info_t *digi_rds_info(const digi_rds_t *r) { return &r->info; }

/* ---- groups ---------------------------------------------------------------------------------------------------------------- */
static void ps_put(digi_rds_t *r, int seg, uint16_t d)
{
    digi_rds_info_t *i = &r->info;
    r->ps_buf[2 * seg] = chr((uint8_t)(d >> 8)); r->ps_buf[2 * seg + 1] = chr((uint8_t)d);
    r->ps_seen = seg == 0 ? 1u : (uint8_t)(r->ps_seen | 1u << seg);
    if (r->ps_seen == 0x0Fu) { memcpy(i->ps, r->ps_buf, 8); i->ps[8] = 0; i->ps_full = 1; i->ps_names++; r->ps_seen = 0; }
    else if (!i->ps_full) { memcpy(i->ps, r->ps_buf, 8); i->ps[8] = 0; }
}
static void rt_put(digi_rds_t *r, int ver, int ab, int seg, const uint16_t *w, int nw)
{
    digi_rds_info_t *i = &r->info;
    int per = 2 * nw, max = ver ? 32 : 64, end, k;
    if (ab != i->rt_ab || ver != r->rt_ver) {                           /* a new text */
        memset(r->rt_buf, ' ', sizeof r->rt_buf); i->rt_seen = 0; i->rt_ab = (uint8_t)ab; r->rt_ver = (uint8_t)ver; r->rt_done = 0;
        memset(i->rt, 0, sizeof i->rt);
    }
    for (k = 0; k < nw; k++) { r->rt_buf[per * seg + 2 * k] = (char)(w[k] >> 8); r->rt_buf[per * seg + 2 * k + 1] = (char)(w[k] & 0xFF); }
    i->rt_seen |= (uint16_t)(1u << seg);
    for (end = 0; end < max && r->rt_buf[end] != 0x0D; end++) { }
    for (k = 0; k < end; k++) i->rt[k] = chr((uint8_t)r->rt_buf[k]);
    while (end > 0 && i->rt[end - 1] == ' ') end--;
    i->rt[end] = 0;
    if (!r->rt_done) {                                                   /* complete: every segment up to the end mark came */
        int last = 0;
        for (last = 0; last < max && r->rt_buf[last] != 0x0D; last++) { }
        int nseg = last < max ? last / per + 1 : max / per;
        if ((i->rt_seen & ((1u << nseg) - 1u)) == ((1u << nseg) - 1u)) { r->rt_done = 1; i->rt_texts++; }
    }
}
static void ct_put(digi_rds_t *r, uint16_t b, uint16_t c, uint16_t d)
{
    digi_rds_info_t *i = &r->info;
    int32_t mjd = (int32_t)((uint32_t)(b & 3u) << 15 | (uint32_t)c >> 1);
    int hour = (int)((c & 1u) << 4 | d >> 12), min = (int)((d >> 6) & 63u), off = (int)(d & 31u);
    if (hour > 23 || min > 59 || mjd < 40587 || off > 24) return;
    /* civil date from days since 1970-01-01 (H. Hinnant's algorithm) */
    int32_t z = mjd - 40587 + 719468, era = z / 146097, doe = z - era * 146097;
    int32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, y = yoe + era * 400, doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int32_t mp = (5 * doy + 2) / 153, dd = doy - (153 * mp + 2) / 5 + 1, mm = mp < 10 ? mp + 3 : mp - 9;
    i->ct_year = (uint16_t)(y + (mm <= 2)); i->ct_month = (uint8_t)mm; i->ct_day = (uint8_t)dd;
    i->ct_hour = (uint8_t)hour; i->ct_min = (uint8_t)min; i->ct_offset = (int8_t)((d & 0x20u) ? -off : off);
    i->ct_valid = 1; i->ct_count++;
}
static void group(digi_rds_t *r)
{
    digi_rds_info_t *i = &r->info;
    const uint16_t *bk = r->blk;
    uint8_t ok = r->ok;
    int pi = -1;
    if (r->on_group) { digi_rds_group_t g; memcpy(g.blk, bk, sizeof g.blk); g.ok = ok; g.cp = r->cp; r->on_group(r->user, &g); }
    if (ok & 1u) pi = bk[0];
    else if (r->cp && (ok & 4u)) pi = bk[2];
    if (pi >= 0) {
        if ((uint16_t)pi == r->pi_last && (!i->have_pi || i->pi != (uint16_t)pi)) {
            if (i->have_pi) digi_rds_forget(r);                           /* another station */
            i->have_pi = 1; i->pi = (uint16_t)pi;
        }
        r->pi_last = (uint16_t)pi;
    }
    if (!(ok & 2u)) return;
    {
        uint16_t b = bk[1];
        int gt = b >> 12, ver = (b >> 11) & 1;
        i->groups++; i->gtype[2 * gt + ver]++;
        i->tp = (uint8_t)((b >> 10) & 1u); i->pty = (uint8_t)((b >> 5) & 31u); i->have_pty = 1;
        if (gt == 0) {
            i->ta = (uint8_t)((b >> 4) & 1u); i->ms = (uint8_t)((b >> 3) & 1u);
            if (ok & 8u) ps_put(r, b & 3, bk[3]);
        } else if (gt == 2) {
            if (!ver && (ok & 12u) == 12u) { uint16_t w[2] = { bk[2], bk[3] }; rt_put(r, 0, (b >> 4) & 1, b & 15, w, 2); }
            else if (ver && (ok & 8u)) rt_put(r, 1, (b >> 4) & 1, b & 15, &bk[3], 1);
        } else if (gt == 4 && !ver && (ok & 12u) == 12u) ct_put(r, b, bk[2], bk[3]);
    }
}

/* ---- blocks ---------------------------------------------------------------------------------------------------------------- */
static void block(digi_rds_t *r, uint32_t w, int pos, int cp, int good)
{
    digi_rds_info_t *i = &r->info;
    if (pos == 0) { r->ok = 0; r->cp = 0; }
    r->blk[pos] = (uint16_t)(w >> 10);
    if (good) r->ok |= (uint8_t)(1u << pos);
    if (pos == 2) r->cp = (uint8_t)cp;
    if (good) i->blocks_ok++; else i->blocks_bad++;
    r->hist = ((r->hist << 1) | (good ? 0u : 1u)) & ((1ull << 50) - 1u);
    if (r->hist_n < 50) r->hist_n++;
    r->bad_run = good ? 0 : (uint8_t)(r->bad_run + 1);
    if (pos == 3) group(r);
    r->blk_i = (uint8_t)((pos + 1) & 3);
    {
        int nbad = 0; uint64_t h = r->hist;
        while (h) { nbad += (int)(h & 1u); h >>= 1; }
        if (r->bad_run >= 10 || (r->hist_n >= 50 && nbad > 25)) sync_lost(r);
    }
}
static void bit(digi_rds_t *r, int b)
{
    digi_rds_info_t *i = &r->info;
    i->bits++;
    r->reg = ((r->reg << 1) | (uint32_t)(b & 1)) & 0x3FFFFFFu;
    r->nbits++;
    if (i->sync) {
        if (++r->blk_bits < 26) return;
        r->blk_bits = 0;
        int o = which(r->reg), pos = r->blk_i;
        block(r, r->reg, pos, o == 3, o >= 0 && POS[o] == pos);
        return;
    }
    if (r->nbits < 26) return;
    int o = which(r->reg);
    if (o < 0) return;
    int pos = POS[o];
    for (int c = 0; c < r->ncand && c < 8; c++) {
        uint32_t dist = r->nbits - r->cand_pos[c];
        if (dist && dist % 26u == 0 && dist / 26u <= 8u && (r->cand_ofs[c] + dist / 26u) % 4u == (uint32_t)pos) {
            i->sync = 1; i->syncs++; r->blk_bits = 0; r->hist = 0; r->hist_n = 0; r->bad_run = 0; r->ok = 0;
            block(r, r->reg, pos, o == 3, 1);
            return;
        }
    }
    r->cand_pos[r->ncand % 8u] = r->nbits; r->cand_ofs[r->ncand % 8u] = (uint8_t)pos;
    r->ncand = (uint8_t)(r->ncand + 1u);
    if (r->ncand >= 16u) r->ncand = 8u;                                  /* (the ring is full: keep it full) */
}

/* ---- samples --------------------------------------------------------------------------------------------------------------- */
static void timing_update(digi_rds_t *r)
{
    float emax = r->e[0], emin = r->e[0];
    int m = 0;
    for (int k = 1; k < DIGI_RDS_NBIN; k++) {
        if (r->e[k] > emax) { emax = r->e[k]; m = k; }
        if (r->e[k] < emin) emin = r->e[k];
    }
    r->info.level_db = 10.0f * dm_log10f(emax + 1e-30f);
    r->info.eye_db = 10.0f * dm_log10f((emax + 1e-30f) / (emin + 1e-30f));
    if (r->nsamp < WARMUP) return;
    {
        float a = r->e[(m + DIGI_RDS_NBIN - 1) % DIGI_RDS_NBIN], c = r->e[(m + 1) % DIGI_RDS_NBIN], den = a - 2.0f * emax + c;
        float d = den < -1e-30f ? 0.5f * (a - c) / den : 0.0f, t;
        if (d > 0.5f) d = 0.5f;
        if (d < -0.5f) d = -0.5f;
        t = ((float)m + 0.5f + d) / (float)DIGI_RDS_NBIN;
        if (!r->theta_set) { r->theta = t; r->theta_set = 1; }
        else {
            float e = t - r->theta;
            e -= dm_floorf(e + 0.5f);
            r->theta += 0.05f * e;
            r->theta -= dm_floorf(r->theta);
        }
    }
}
static void sample(digi_rds_t *r, float xi, float xq)
{
    const int n = DIGI_RDS_NTAP;
    float zi = 0.0f, zq = 0.0f, yi, yq, ph, psi, d;
    r->dp = r->dp ? r->dp - 1u : (uint32_t)n - 1u;
    r->dl[r->dp][0] = r->dl[r->dp + n][0] = xi;
    r->dl[r->dp][1] = r->dl[r->dp + n][1] = xq;
    for (int k = 0; k < n; k++) { zi += r->h[k] * r->dl[r->dp + k][0]; zq += r->h[k] * r->dl[r->dp + k][1]; }
    {
        uint32_t p5 = (r->hp + 5u) % 10u;
        r->s1[0] += zi - r->hs[p5][0]; r->s1[1] += zq - r->hs[p5][1];
        r->s2[0] += r->hs[p5][0] - r->hs[r->hp][0]; r->s2[1] += r->hs[p5][1] - r->hs[r->hp][1];
        r->hs[r->hp][0] = zi; r->hs[r->hp][1] = zq;
        r->hp = (r->hp + 1u) % 10u;
        if ((r->nsamp & 4095u) == 0u) {                                  /* exact sums again (float drift) */
            r->s1[0] = r->s1[1] = r->s2[0] = r->s2[1] = 0.0f;
            for (uint32_t k = 0; k < 10u; k++) {
                uint32_t q = (r->hp + k) % 10u;                          /* k = 0: the oldest */
                float *s = k < 5u ? r->s2 : r->s1;
                s[0] += r->hs[q][0]; s[1] += r->hs[q][1];
            }
        }
    }
    yi = r->s1[0] - r->s2[0]; yq = r->s1[1] - r->s2[1];
    r->nsamp++;
    ph = r->ph;
    {
        int b = (int)(ph * (float)DIGI_RDS_NBIN);
        if (b >= DIGI_RDS_NBIN) b = DIGI_RDS_NBIN - 1;
        r->e[b] += ALPHA * (yi * yi + yq * yq - r->e[b]);
    }
    r->ph += STEP;
    if (r->ph >= 1.0f) { r->ph -= 1.0f; timing_update(r); }
    if (!r->theta_set || r->settle) { if (r->settle) r->settle--; return; }
    psi = ph - r->theta + 0.5f;
    psi -= dm_floorf(psi);
    if (psi < r->psi_prev && r->best_d < 1.0f) {                         /* a window ended: its symbol */
        float bi = r->best[0], bq = r->best[1];
        if (r->have_prev) bit(r, bi * r->prev[0] + bq * r->prev[1] < 0.0f);
        r->prev[0] = bi; r->prev[1] = bq; r->have_prev = 1;
        r->best_d = 9.0f;
    }
    r->psi_prev = psi;
    d = dm_fabsf(psi - 0.5f);
    if (d < r->best_d) { r->best_d = d; r->best[0] = yi; r->best[1] = yq; }
}
void digi_rds_feed(digi_rds_t *r, const int32_t *iq, uint32_t npairs)
{
    const float k = 1.0f / 2147483648.0f;
    if (!r || !iq) return;
    for (uint32_t n = 0; n < npairs; n++) sample(r, (float)iq[2 * n] * k, (float)iq[2 * n + 1] * k);
}
void digi_rds_drop(digi_rds_t *r, uint32_t npairs)
{
    if (!r || !npairs) return;
    {   /* the phase reference goes on as if the pairs had come (the station's bit clock did): theta stays valid */
        uint32_t m = npairs % 192u;                                       /* STEP = 19 / 192: periodic in 192 pairs */
        r->ph += (float)m * STEP;
        r->ph -= dm_floorf(r->ph);
    }
    r->nsamp += npairs;
    front_reset(r);
    sync_lost(r);
    r->settle = SETTLE;
}
