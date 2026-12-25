/* open705 product firmware - MENU > Receiver > FM / repeater / memories (20261225, GitHub issue #8; docs/FM_REPEATERS.md). GPL-3.
 *
 * Duplex: Simplex / DUP- / DUP+ (stored: dupdir) with the offset of the band group the dial is in (stored, kHz: dupofshf 100, dupofs50
 * 600 (6 m and 4 m), dupofs144 600, dupofs430 7600 - the IARU Region 1 repeater offsets; change them here for another region). The
 * offset in use ("Offset now", RAM) follows the band group; a memory channel brings its own; editing it stores it as the band's.
 * Reverse (RAM, off at every power-on) listens on the repeater input. Sent to the RT-core as duplex=-600000 / duprev=1 (rtcore/vfo.c:
 * FM / FM-D only, never with split; the transmitter's guards judge the TX frequency). Setting a duplex switches split off (stock).
 * FM squelch (stored: fmsqltype): S-meter (the squelch of every mode, the default) or noise (the IF-DSP's FM noise detector, rx.c fmsql).
 * Tone scan: steps the receive tone (CTCSS: ICOM's 50 tones; DTCS mode: the 104 codes, normal) while a signal opens the squelch, 0.6 s
 * a tone (the detector opens in 170..335 ms, dsp/CONTRACT.md 7E 0B), stops on the tone that opens the tone squelch and makes it the
 * FM tone / DTCS code (stored); 3 rounds without one: not found. TX or another mode stops it.
 * Memory channels 00..99 (rtcore/memch.c, \OPEN705\MEMORY.CSV): Recall / Store / Delete as lists of the 100 channels (OK acts), the name
 * of the next Store, Load / Save the CSV, the status. The rows are read from the RT-core (SETTINGS_GET mem<NN>) when shown; the list is
 * read again when the RT-core's change count moves (memstat, every second while this group is shown). */
#include "ui.h"

#define NCH 100
enum { M_DUP, M_OFS, M_REV, M_TXAT, M_OHF, M_O50, M_O144, M_O430, M_SQL, M_TSCAN, M_RECALL, M_STORE, M_DEL, M_NAME, M_LOAD, M_SAVE, M_STAT, M_N };
static const char *const m_name[M_N] = { "Duplex", "Offset now (kHz)", "Reverse (RX on input)", "Transmit at", "Offset HF (kHz)", "Offset 50 / 70 MHz (kHz)",
                                         "Offset 144 MHz (kHz)", "Offset 430 MHz (kHz)", "FM squelch", "Tone scan", "Recall memory", "Store to memory",
                                         "Delete memory", "Name for Store", "Load MEMORY.CSV", "Save MEMORY.CSV", "Memories" };
/* kinds as menu.c's K_ENUM 0, K_INT 1, K_BOOL 2, K_ACT 3, K_RO 4, K_STR 5, K_NUM 7 */
static const uint8_t m_kind[M_N] = { 0, 7, 2, 4, 7, 7, 7, 7, 0, 3, 0, 0, 0, 5, 3, 3, 4 };
static const char *const k_ofs[4] = { "dupofshf", "dupofs50", "dupofs144", "dupofs430" };

int fmr_dup, fmr_rev, fmr_sqltype, fmr_ofs_khz[4] = { 100, 600, 600, 7600 }, fmr_grp = -1;   /* (tests; the offsets: kHz, IARU R1 10 m FM / 6 m / 2 m / 70 cm) */
int32_t fmr_cur_hz = 600000;                /* the offset in use, Hz */
int fmr_scan, fmr_scan_idx, fmr_scan_found = -1;  /* (tests) tone scan: on, the candidate, the last tone found (-1 none) */
uint32_t fmr_puts, fmr_recalls;             /* (tests) */
char fmr_name[17];                         /* (tests) the name of the next Store */
static char sent_dup[16], sent_rev[4], sent_sql[4], mem_stat[72] = "?";
static uint32_t t_stat, t_step, mem_gen = 0xFFFFFFFFu, recall_hz;
static int scan_rounds, scan_dcs, pend[3] = { -1, -1, -1 }, mem_sel, act_k = -1, act_n;   /* act: a Recall / Delete waiting for its row */
struct fmr_mem { uint32_t hz; int32_t ofs; uint16_t rt, ct, dcs; uint8_t st, mode, fil, dup, tm, pol; char name[17]; };   /* st 0 unknown, 1 asked, 2 empty, 3 used */
static struct fmr_mem mc[NCH];

static void put_kv(const char *kv) { char b[O705_SETTING_MAX]; memset(b, 0, sizeof b); snprintf_(b, (int)sizeof b, "%s", kv); app_cmd(O705_MSG_SETTINGS_PUT, b, sizeof b, 0); fmr_puts++; }
static void get_k(const char *k) { char b[O705_SETTING_MAX]; memset(b, 0, sizeof b); snprintf_(b, (int)sizeof b, "%s", k); app_cmd(O705_MSG_SETTINGS_GET, b, sizeof b, 0); }
static void store_int(const char *k, int v) { char kv[24]; snprintf_(kv, sizeof kv, "%s=%d", k, v); put_kv(kv); }
static int grp_of(uint32_t hz) { return hz < 30000000u ? 0 : hz < 100000000u ? 1 : hz < 300000000u ? 2 : 3; }
static int num_of(const char *v, int lo, int hi, int *x)
{
    int n = 0, c = 0;
    for (; *v >= '0' && *v <= '9' && c < 9; v++, c++) n = n * 10 + (*v - '0');
    if (*v || !c || n < lo || n > hi) return 0;
    *x = n; return 1;
}

/* ---------------------------------------------------------------- the RT-core's keys */
void fmr_send(void)                         /* duplex / duprev / fmsql to the RT-core, each when it changed */
{
    char kv[24], v[16];
    if (fmr_dup && fmr_cur_hz > 0 && !pmr_on) snprintf_(v, sizeof v, "%c%d", fmr_dup == 1 ? '-' : '+', (int)fmr_cur_hz); else snprintf_(v, sizeof v, "0");   /* (the PMR screen: always simplex) */
    if (!streq(v, sent_dup)) { snprintf_(kv, sizeof kv, "duplex=%s", v); put_kv(kv); snprintf_(sent_dup, sizeof sent_dup, "%s", v); }
    snprintf_(v, sizeof v, "%d", fmr_rev && !pmr_on);
    if (!streq(v, sent_rev)) { snprintf_(kv, sizeof kv, "duprev=%s", v); put_kv(kv); snprintf_(sent_rev, sizeof sent_rev, "%s", v); }
    snprintf_(v, sizeof v, "%d", fmr_sqltype != 0);
    if (!streq(v, sent_sql)) { snprintf_(kv, sizeof kv, "fmsql=%s", v); put_kv(kv); snprintf_(sent_sql, sizeof sent_sql, "%s", v); }
}
static void grp_now(void) { if (fmr_grp < 0) { fmr_grp = grp_of(rad_hz); fmr_cur_hz = fmr_ofs_khz[fmr_grp] * 1000; } }   /* (before the first poll) */
static void set_dup(int d)
{
    grp_now();
    fmr_dup = d < 0 ? 0 : d > 2 ? 2 : d;
    if (fmr_dup && rad_split) rad_split_set(0);                     /* (stock: duplex and split exclude each other) */
    store_int("dupdir", fmr_dup); fmr_send(); rad_ui_mark();
}
static void set_cur_khz(int k)              /* "Offset now": in use and stored as the band group's */
{
    grp_now();
    fmr_cur_hz = (int32_t)k * 1000;
    if (fmr_grp >= 0) { fmr_ofs_khz[fmr_grp] = k; store_int(k_ofs[fmr_grp], k); }
    fmr_send(); rad_ui_mark();
}
void fmr_request(void)                      /* menu.c set_request_all: the stored keys */
{
    static const char *const k[6] = { "dupdir", "dupofshf", "dupofs50", "dupofs144", "dupofs430", "fmsqltype" };
    for (int i = 0; i < 6; i++) get_k(k[i]);
}

/* ---------------------------------------------------------------- the memory rows */
static const uint8_t api_of[MIF_NMODES] = { O705_MODE_LSB, O705_MODE_USB, O705_MODE_CW, O705_MODE_CWR, O705_MODE_RTTY, O705_MODE_RTTYR, O705_MODE_AM, O705_MODE_FM, O705_MODE_WFM, O705_MODE_DV, O705_MODE_USBD };
static int mif_of(int api)
{
    static const int8_t t[14] = { MIF_LSB, MIF_USB, MIF_AM, MIF_CW, MIF_RTTY, MIF_FM, MIF_WFM, MIF_CWR, MIF_RTTYR, MIF_DV, MIF_LSB, MIF_USBD, MIF_AM, MIF_FM };
    return api >= 0 && api < 14 ? t[api] : MIF_FM;
}
static int parse_rec(const char *v, struct fmr_mem *m)      /* rtcore/memch.c's record text -> m (st 2 empty / 3 used); 0 ok */
{
    uint32_t f[8]; int k;
    memset(m, 0, sizeof *m);
    if (!*v) { m->st = 2; return 0; }
    for (k = 0; k < 8; k++) {
        uint32_t x = 0; int n = 0;
        for (; *v >= '0' && *v <= '9' && n < 10; v++, n++) x = x * 10u + (uint32_t)(*v - '0');
        if (!n || *v++ != ',') return -1;
        f[k] = x;
    }
    if (v[0] < '0' || v[0] > '7' || v[1] < '0' || v[1] > '7' || v[2] < '0' || v[2] > '7' || v[3] != ',' || (v[4] != 'n' && v[4] != 'i') || v[5] != ',') return -1;
    m->dcs = (uint16_t)((v[0] - '0') << 6 | (v[1] - '0') << 3 | (v[2] - '0')); m->pol = v[4] == 'i';
    snprintf_(m->name, sizeof m->name, "%s", v + 6);
    m->hz = f[0]; m->mode = (uint8_t)f[1]; m->fil = (uint8_t)f[2]; m->dup = (uint8_t)f[3]; m->ofs = (int32_t)f[4]; m->tm = (uint8_t)f[5]; m->rt = (uint16_t)f[6]; m->ct = (uint16_t)f[7];
    m->st = 3;
    return 0;
}
static void row_ask(int n) { char k[8]; if (n < 0 || n >= NCH || mc[n].st) return; snprintf_(k, sizeof k, "mem%02d", n); get_k(k); mc[n].st = 1; }
static void mem_text(int n, char *o, int cap)               /* "07 GB3WR 145.7250 FM -600k T 88.5" */
{
    const struct fmr_mem *m = &mc[n];
    char t[16], d[16];
    row_ask(n);
    if (m->st < 2) { snprintf_(o, cap, "%02d ...", n); return; }
    if (m->st == 2) { snprintf_(o, cap, "%02d (empty)", n); return; }
    if (m->tm == 3) snprintf_(t, sizeof t, " D%u%u%u%c", (m->dcs >> 6) & 7, (m->dcs >> 3) & 7, m->dcs & 7, m->pol ? 'I' : 'N');
    else if (m->tm) snprintf_(t, sizeof t, " %s%u.%u", m->tm == 1 ? "T" : "TSQL ", (m->tm == 2 ? m->ct : m->rt) / 10u, (m->tm == 2 ? m->ct : m->rt) % 10u);
    else t[0] = 0;
    if (m->dup) snprintf_(d, sizeof d, " %c%d.%03d", m->dup == 1 ? '-' : '+', (int)(m->ofs / 1000000), (int)(m->ofs / 1000 % 1000)); else d[0] = 0;
    snprintf_(o, cap, "%02d %s%s%u.%04u %s%s%s", n, m->name, m->name[0] ? " " : "", m->hz / 1000000u, m->hz % 1000000u / 100u, rad_mname[mif_of(m->mode)], d, t);
}
static void recall(const struct fmr_mem *m, int n)
{
    int ct = rad_fmt_ct_of(m->tm == 2 ? m->ct : m->rt), dc = rad_fmt_dcs_of(m->dcs);
    if (rad_tx_st == 2) { rad_say("not while transmitting"); return; }
    if (m->mode == O705_MODE_DV) { rad_say("MEM %02d: DV is not an open705 mode", n); return; }
    rad_mode_fil(mif_of(m->mode), m->fil >= 1 && m->fil <= 3 ? m->fil : 1);
    if (rad_set_freq(m->hz)) return;
    recall_hz = m->hz; fmr_grp = grp_of(m->hz);
    fmr_dup = m->dup; fmr_cur_hz = m->dup ? m->ofs : fmr_ofs_khz[fmr_grp] * 1000; fmr_rev = 0;
    if (fmr_dup && rad_split) rad_split_set(0);
    store_int("dupdir", fmr_dup);
    rad_fmt_mode = m->tm & 3; if (ct >= 0) rad_fmt_ct = ct; if (dc >= 0) rad_fmt_dcs = dc; rad_fmt_inv = m->pol;
    rad_fmt_apply(); set_put_key("fmtmode"); set_put_key("fmtone"); set_put_key("fmdcs"); set_put_key("fmdcsp");
    fmr_send();
    { char kv[16]; snprintf_(kv, sizeof kv, "memsel=%02d", n); put_kv(kv); }
    mem_sel = n; fmr_recalls++;
    rad_say("MEM %02d %s", n, m->name);
    rad_ui_mark();
}
static void store(int n)
{
    char kv[O705_SETTING_MAX]; int api = rad_mode >= 0 && rad_mode < MIF_NMODES ? api_of[rad_mode] : O705_MODE_FM;
    const char *nm = fmr_name[0] ? fmr_name : mc[n].st == 3 ? mc[n].name : "";
    int c = rad_fmt_dcs_code(rad_fmt_dcs), t = rad_fmt_ct_dhz(rad_fmt_ct);
    if (api == O705_MODE_DV) { rad_say("DV is not stored"); return; }
    snprintf_(kv, (int)sizeof kv, "mem%02d=%u,%d,%d,%d,%d,%d,%d,%d,%d%d%d,%c,%s", n, rad_hz, api, rad_fil >= 1 && rad_fil <= 3 ? rad_fil : 1, fmr_dup, fmr_dup ? (int)fmr_cur_hz : 0,
              rad_fmt_mode & 3, t, t, (c >> 6) & 7, (c >> 3) & 7, c & 7, rad_fmt_inv ? 'i' : 'n', nm);
    put_kv(kv);
    mc[n].st = 0; mem_sel = n;
    rad_say("stored in MEM %02d%s%s", n, nm[0] ? " " : "", nm);
}
static void del(int n) { char kv[12]; snprintf_(kv, sizeof kv, "mem%02d=", n); put_kv(kv); mc[n].st = 0; rad_say("MEM %02d deleted", n); }

/* ---------------------------------------------------------------- the tone scan */
static void scan_probe(void)
{
    char t[8];
    if (scan_dcs) { int c = rad_fmt_dcs_code(fmr_scan_idx); snprintf_(t, sizeof t, "d%d%d%dn", (c >> 6) & 7, (c >> 3) & 7, c & 7); }
    else snprintf_(t, sizeof t, "c%d", rad_fmt_ct_dhz(fmr_scan_idx));
    rad_fmt_rx_probe(t); t_step = ms_now();
}
static void scan_stop(const char *why)
{
    fmr_scan = 0; rad_fmt_resend();
    if (why) rad_say("%s", why);
    rad_ui_mark();
}
static void tone_scan_key(void)
{
    if (fmr_scan) { scan_stop("Tone scan stopped"); return; }
    if (!rad_on || rad_mode != MIF_FM) { rad_say("Tone scan: FM only, receiver on"); return; }
    if (rad_tx_st == 2) return;
    scan_dcs = rad_fmt_mode == 3; fmr_scan = 1; fmr_scan_idx = 0; scan_rounds = 0; fmr_scan_found = -1;
    scan_probe();
    rad_say("Tone scan (%s): waiting for a signal", scan_dcs ? "DTCS" : "CTCSS");
    rad_ui_mark();
}
static void scan_poll(uint32_t t)
{
    if (!fmr_scan) return;
    if (rad_tx_st == 2 || rad_mode != MIF_FM || !rad_on || pmr_on) { scan_stop("Tone scan stopped"); return; }
    if (t - t_step < 600u) return;
    if (rad_tone_ok) {                                              /* (the tone squelch opened on this candidate) */
        fmr_scan_found = fmr_scan_idx; fmr_scan = 0;
        if (scan_dcs) { rad_fmt_dcs = fmr_scan_idx; set_put_key("fmdcs"); } else { rad_fmt_ct = fmr_scan_idx; set_put_key("fmtone"); }
        rad_fmt_resend();
        if (scan_dcs) { int c = rad_fmt_dcs_code(fmr_scan_idx); rad_say("Tone scan: DTCS %d%d%d found", (c >> 6) & 7, (c >> 3) & 7, c & 7); }
        else rad_say("Tone scan: %d.%d Hz found", rad_fmt_ct_dhz(fmr_scan_idx) / 10, rad_fmt_ct_dhz(fmr_scan_idx) % 10);
        rad_ui_mark();
        return;
    }
    if (!rad_sq_open) { t_step = t; return; }                       /* (no signal: this candidate waits) */
    if (++fmr_scan_idx >= (scan_dcs ? 104 : 50)) { fmr_scan_idx = 0; if (++scan_rounds >= 3) { scan_stop("Tone scan: no tone found"); return; } }
    scan_probe();
    rad_ui_mark();
}

/* ---------------------------------------------------------------- polls (home.c, menu.c set_poll) */
void fmr_poll(uint32_t t)
{
    static uint32_t t0; static uint8_t st;
    int g;
    if (st < 2) {                                                   /* (start: the keys asked 1.5 s after the start burst of menu.c set_request_all - the command
                                                                     * queue is full of it - and nothing sent before they are back: the RT-core starts simplex anyway) */
        if (!st) { t0 = t; st = 1; }
        if (st == 1 && t - t0 >= 1500u) { fmr_request(); st = 2; t0 = t; }
        return;
    }
    if (t - t0 < 500u) return;
    g = grp_of(rad_hz);
    if (recall_hz && rad_hz != recall_hz) recall_hz = 0;           /* (tuned away from a recalled channel: the band's offset again at the next band change) */
    if (g != fmr_grp) { fmr_grp = g; if (!recall_hz) fmr_cur_hz = fmr_ofs_khz[g] * 1000; fmr_send(); rad_ui_mark(); }
    scan_poll(t);
}
void fmr_menu_poll(uint32_t t, int shown)   /* MENU > Receiver > FM / repeater / memories shown (or one of its lists): memstat every second */
{
    if (!shown) return;
    if (t_stat && t - t_stat < 1000u) return;
    t_stat = ms_stamp_of(t);
    get_k("memstat");
}
int fmr_load_key(const char *k, const char *v)              /* EV_SETTING (before the "empty = not stored" check of menu.c): 1 = taken */
{
    int x;
    if (k[0] == 'm' && k[1] == 'e' && k[2] == 'm' && k[3] >= '0' && k[3] <= '9' && k[4] >= '0' && k[4] <= '9' && !k[5]) {
        int n = (k[3] - '0') * 10 + (k[4] - '0');
        if (parse_rec(v, &mc[n])) mc[n].st = 2;
        if (act_k >= 0 && act_n == n) { int k_ = act_k; act_k = -1; fmr_m_ok(k_, n); }   /* (OK came before the row) */
        rad_ui_mark(); return 1;
    }
    if (streq(k, "memgo")) {                                       /* CI-V 08 / 0A: "<NN>,<record>" */
        struct fmr_mem m;
        if (v[0] >= '0' && v[0] <= '9' && v[1] >= '0' && v[1] <= '9' && v[2] == ',' && !parse_rec(v + 3, &m) && m.st == 3) recall(&m, (v[0] - '0') * 10 + (v[1] - '0'));
        return 1;
    }
    if (streq(k, "memstat")) {                                     /* "<used>,<changes>,<text>" */
        uint32_t gen = 0; const char *p = v;
        while (*p && *p != ',') p++;
        if (*p) for (p++; *p >= '0' && *p <= '9'; p++) gen = gen * 10u + (uint32_t)(*p - '0');
        if (*p == ',') p++;
        if (gen != mem_gen) { mem_gen = gen; for (int i = 0; i < NCH; i++) mc[i].st = 0; }   /* (changed: the rows read again when shown) */
        { int u = 0; for (const char *q = v; *q >= '0' && *q <= '9'; q++) u = u * 10 + (*q - '0'); snprintf_(mem_stat, sizeof mem_stat, "%d used - %s", u, p); }
        rad_ui_mark(); return 1;
    }
    if (!*v) return 0;
    if (streq(k, "dupdir")) { if (num_of(v, 0, 2, &x)) { fmr_dup = x; fmr_send(); } return 1; }
    if (streq(k, "fmsqltype")) { if (num_of(v, 0, 1, &x)) { fmr_sqltype = x; fmr_send(); } return 1; }
    for (int i = 0; i < 4; i++) if (streq(k, k_ofs[i])) {
        if (num_of(v, 0, 99999, &x)) { fmr_ofs_khz[i] = x; if (fmr_grp == i && !recall_hz) { fmr_cur_hz = x * 1000; fmr_send(); } }
        return 1;
    }
    return 0;
}
int fmr_civ_key(const char *k, int put, int *v)            /* CI-V (menu.c app_civ_key): dupdir 0..2, dupofs = the offset now in kHz; -1 = not ours / refused */
{
    if (streq(k, "dupdir")) { if (!put) { *v = fmr_dup; return 0; } if (*v < 0 || *v > 2) return -1; set_dup(*v); return 0; }
    if (streq(k, "dupofs")) { if (!put) { *v = (int)(fmr_cur_hz / 1000); return 0; } if (*v < 0 || *v > 99999) return -1; set_cur_khz(*v); return 0; }
    return -2;
}

/* ---------------------------------------------------------------- MENU (menu.c: ids I_FM0 + k) */
int fmr_m_n(void) { return M_N; }
const char *fmr_m_name(int k) { return k >= 0 && k < M_N ? m_name[k] : "?"; }
int fmr_m_kind(int k) { return k >= 0 && k < M_N ? m_kind[k] : 4; }
int fmr_m_enum_n(int k) { return k == M_DUP ? 3 : k == M_SQL ? 2 : k >= M_RECALL && k <= M_DEL ? NCH : 2; }
void fmr_m_range(int k, int *lo, int *hi) { (void)k; *lo = 0; *hi = 99999; }
int fmr_m_get(int k)
{
    switch (k) {
    case M_DUP: return fmr_dup; case M_OFS: return (int)(fmr_cur_hz / 1000); case M_REV: return fmr_rev; case M_SQL: return fmr_sqltype;
    case M_OHF: case M_O50: case M_O144: case M_O430: return fmr_ofs_khz[k - M_OHF];
    case M_RECALL: case M_STORE: case M_DEL: return pend[k - M_RECALL] >= 0 ? pend[k - M_RECALL] : mem_sel;
    default: return 0;
    }
}
void fmr_m_put(int k, int v)
{
    switch (k) {
    case M_DUP: set_dup(v); break;
    case M_OFS: set_cur_khz(v); break;
    case M_REV: fmr_rev = v != 0; fmr_send(); break;
    case M_SQL: fmr_sqltype = v != 0; store_int("fmsqltype", fmr_sqltype); fmr_send(); break;
    case M_OHF: case M_O50: case M_O144: case M_O430:
        fmr_ofs_khz[k - M_OHF] = v; store_int(k_ofs[k - M_OHF], v);
        if (fmr_grp == k - M_OHF && !recall_hz) { fmr_cur_hz = v * 1000; fmr_send(); }
        break;
    case M_RECALL: case M_STORE: case M_DEL: if (v >= 0 && v < NCH) pend[k - M_RECALL] = v; break;   /* (a row picked: done at OK, fmr_m_ok) */
    default: break;
    }
    rad_ui_mark();
}
int fmr_m_ok(int k, int v)                  /* OK on a list: 1 = done here (a row not read yet: done when it comes, fmr_load_key) */
{
    if (k < M_RECALL || k > M_DEL) return 0;
    pend[k - M_RECALL] = -1;
    if (v < 0 || v >= NCH) return 1;
    if (k != M_STORE && mc[v].st < 2) { act_k = k; act_n = v; row_ask(v); return 1; }
    if (k == M_STORE) store(v);
    else if (mc[v].st != 3) rad_say("MEM %02d is empty", v);
    else if (k == M_RECALL) recall(&mc[v], v);
    else del(v);
    return 1;
}
void fmr_m_label(int k, int v, char *o, int cap)
{
    static const char *const d[3] = { "Simplex", "DUP- (TX below)", "DUP+ (TX above)" };
    switch (k) {
    case M_DUP: snprintf_(o, cap, "%s", d[(v < 0 ? 0 : v) % 3]); return;
    case M_OFS: case M_OHF: case M_O50: case M_O144: case M_O430: snprintf_(o, cap, "%d.%03d MHz", v / 1000, v % 1000); return;
    case M_SQL: snprintf_(o, cap, "%s", v ? "noise (FM detector)" : "S-meter (all modes)"); return;
    case M_RECALL: case M_STORE: case M_DEL: if (v >= 0 && v < NCH) mem_text(v, o, cap); else o[0] = 0; return;
    default: snprintf_(o, cap, "%s", v ? "ON" : "off"); return;
    }
}
void fmr_m_ro(int k, char *o, int cap)
{
    if (k == M_STAT) { snprintf_(o, cap, "%s", mem_stat); return; }
    if (rad_split) { snprintf_(o, cap, "split: the other VFO"); return; }
    if (!fmr_dup || fmr_cur_hz <= 0) { snprintf_(o, cap, "simplex (the dial)"); return; }
    if (rad_mode != MIF_FM) { snprintf_(o, cap, "the dial (duplex: FM only)"); return; }
    {
        uint32_t tx = fmr_rev ? rad_hz : fmr_dup == 1 ? rad_hz - (uint32_t)fmr_cur_hz : rad_hz + (uint32_t)fmr_cur_hz;
        snprintf_(o, cap, "%u.%04u MHz%s", tx / 1000000u, tx % 1000000u / 100u, fmr_rev ? " (reverse)" : "");
    }
}
void fmr_m_act(int k)
{
    switch (k) {
    case M_TSCAN: tone_scan_key(); return;
    case M_LOAD: put_kv("memio=load"); for (int i = 0; i < NCH; i++) mc[i].st = 0; t_stat = 0; rad_say("reading \\OPEN705\\MEMORY.CSV ..."); return;
    case M_SAVE: put_kv("memio=save"); t_stat = 0; rad_say("writing \\OPEN705\\MEMORY.CSV ..."); return;
    default: return;
    }
}
static const char cs_name[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-/._+()#";
void fmr_m_str_info(int k, int *max, const char **cs) { (void)k; *max = 16; *cs = cs_name; }
void fmr_m_str_get(int k, char *o, int cap, int shown) { (void)k; if (shown && !fmr_name[0]) snprintf_(o, cap, "(the channel's own)"); else snprintf_(o, cap, "%s", fmr_name); }
int fmr_m_str_set(int k, const char *v) { (void)k; snprintf_(fmr_name, sizeof fmr_name, "%s", v); return 0; }
int fmr_m_act_text(int k, char *o, int cap)  /* the value of an action row (menu.c rad_menu_val); 0 = the default */
{
    if (k == M_TSCAN) { snprintf_(o, cap, "%s", fmr_scan ? "scanning - tap: stop" : "tap: start (FM, a signal)"); return 1; }
    return 0;
}
