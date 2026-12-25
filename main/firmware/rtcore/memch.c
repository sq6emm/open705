/* open705 product firmware - the memory channels (20261225, GitHub issue #8; docs/FM_REPEATERS.md). GPL-3.
 *
 * 100 channels 00..99 (the stock IC-705 numbers of memory group 00), each: frequency, mode + filter, duplex (simplex / DUP- / DUP+) and
 * its offset, the tone mode (OFF / TONE / TSQL / DTCS), the repeater tone and the TSQL tone (CTCSS, Hz x 10), the DTCS code and its
 * polarity, a name of up to 16 characters.
 *
 * WHERE THEY LIVE: on the SD card, \OPEN705\MEMORY.CSV, in CHIRP's generic CSV columns (the file IS the store: what CHIRP, a spread
 * sheet or a RepeaterBook export writes can be copied onto the card as it is). Not the EEPROM settings block: block S is 2 KiB for ALL
 * the settings (docs/EEPROM_PRODUCT_SETTINGS.md) and 100 channels need about 4 KiB even packed. The table is in RAM; it is read from
 * the card at start (as soon as a card is mounted) and on MENU > ... > Load from SD; every change (MENU store / delete, CI-V 09 / 0B /
 * 1A 00) is written back 2 s after the last one (the whole file, a few KiB). Without a card the channels work for this power-on only
 * (memstat says so).
 *
 * Keys (SETTINGS_GET / PUT; nothing of this in the settings store):
 *   mem<NN>            "<hz>,<mode>,<fil>,<dup>,<ofs>,<tmode>,<rtone>,<ctone>,<dcs>,<pol>,<name>" (API mode number, filter 1..3, dup 0 / 1 = -
 *                      / 2 = +, ofs Hz, tmode 0..3, tones Hz x 10, DTCS 3 octal digits, pol n / i); "" = empty. PUT "mem<NN>=" clears it.
 *   memsel             the selected channel (CI-V 08 / 09 / 0A / 0B; the application sets it at a recall)
 *   memio              PUT load | save: the card now
 *   memstat            "<used>,<changes>,<text>" (read only)
 * The application gets EV_SETTING "memgo=<NN>,<record>" when CI-V recalls a channel (08 0000..0099 on a used one, 0A): it tunes, sets
 * the duplex and the tones as a recall from MENU does. */
#include "rt.h"
#include "fatfs/ff.h"

#define MEM_N 100
#define MEM_PATH "/OPEN705/MEMORY.CSV"
#define SAVE_MS 2000u

/* struct memch: rt.h */
static struct memch M[MEM_N];
static struct { uint8_t loaded, dirty, sel; uint32_t t_dirty, gen, loads, saves, fails; char stat[64]; } C = { .stat = "not read yet" };
extern int sd_mounted;

/* ---------------------------------------------------------------- the record text */
static int put_rec(const struct memch *m, char *o, int cap)
{
    if (!m->used) { if (cap) o[0] = 0; return 0; }
    return snprintf_(o, cap, "%u,%u,%u,%u,%d,%u,%u,%u,%u%u%u,%c,%s", m->hz, m->mode, m->fil, m->dup, (int)m->ofs, m->tmode, m->rtone, m->ctone,
                     (m->dcs >> 6) & 7, (m->dcs >> 3) & 7, m->dcs & 7, m->pol ? 'i' : 'n', m->name);
}
static const char *num_(const char *p, uint32_t *v, int max_digits)      /* digits -> v; NULL = none / too many */
{
    uint32_t x = 0; int n = 0;
    for (; *p >= '0' && *p <= '9'; p++) { if (++n > max_digits) return 0; x = x * 10u + (uint32_t)(*p - '0'); }
    if (!n) return 0;
    *v = x; return p;
}
static int ctcss_ok(uint32_t dhz) { for (int i = 0; i < TONE_NCTCSS; i++) if ((uint32_t)tone_ctcss_dhz(i) == dhz) return dhz != 1500u; return 0; }   /* (ICOM's 50 tones: the IF-DSP's 51 without 150.0 Hz) */
static int get_rec(const char *p, struct memch *m)       /* 0 ok */
{
    uint32_t f[8]; const char *q = p; int k;
    memset(m, 0, sizeof *m);
    if (!*p) return 0;                                    /* (empty) */
    for (k = 0; k < 8; k++) {
        if (!(q = num_(q, &f[k], 10)) || *q++ != ',') return -1;
    }
    if (q[0] < '0' || q[0] > '7' || q[1] < '0' || q[1] > '7' || q[2] < '0' || q[2] > '7' || q[3] != ',') return -1;
    m->dcs = (uint16_t)((q[0] - '0') << 6 | (q[1] - '0') << 3 | (q[2] - '0')); q += 4;
    if ((q[0] != 'n' && q[0] != 'i') || q[1] != ',') return -1;
    m->pol = q[0] == 'i'; q += 2;
    for (k = 0; q[k] && k < 16; k++) { if (q[k] < 0x20 || q[k] > 0x7E || q[k] == ',' || q[k] == '"') return -1; m->name[k] = q[k]; }
    if (q[k]) return -1;
    if (!o705_rx_ok(f[0]) || f[1] > O705_MODE_FMD || f[1] == O705_MODE_DV || f[2] < 1 || f[2] > 3 || f[3] > 2 || (int32_t)f[4] < 0 || (int32_t)f[4] > 99999999
        || f[5] > 3 || (f[6] && !ctcss_ok(f[6])) || (f[7] && !ctcss_ok(f[7]))) return -1;
    m->hz = f[0]; m->mode = (uint8_t)f[1]; m->fil = (uint8_t)f[2]; m->dup = (uint8_t)f[3]; m->ofs = (int32_t)f[4]; m->tmode = (uint8_t)f[5];
    m->rtone = (uint16_t)(f[6] ? f[6] : 885u); m->ctone = (uint16_t)(f[7] ? f[7] : 885u);
    m->used = 1;
    return 0;
}

/* ---------------------------------------------------------------- the table (civ.c and the keys) */
static void changed(void) { C.dirty = 1; C.t_dirty = ms_now(); C.gen++; }
int memch_n(void) { return MEM_N; }
int memch_used(void) { int n = 0; for (int i = 0; i < MEM_N; i++) n += M[i].used; return n; }
int memch_sel(void) { return C.sel; }
void memch_select(int n) { if (n >= 0 && n < MEM_N) C.sel = (uint8_t)n; }
const struct memch *memch_get(int n) { return n >= 0 && n < MEM_N ? &M[n] : 0; }
int memch_set(int n, const struct memch *m)              /* 0 ok (m NULL or not used = clear) */
{
    if (n < 0 || n >= MEM_N) return -1;
    if (m && m->used) { M[n] = *m; M[n].used = 1; M[n].name[16] = 0; } else memset(&M[n], 0, sizeof M[n]);
    changed();
    return 0;
}
int memch_recall(int n)                                   /* to the application (EV_SETTING memgo): 0 sent */
{
    struct o705_setting s; int k;
    if (n < 0 || n >= MEM_N || !M[n].used) return -1;
    memset(&s, 0, sizeof s);
    k = snprintf_(s.kv, (int)sizeof s.kv, "memgo=%02d,", n);
    put_rec(&M[n], s.kv + k, (int)sizeof s.kv - k);
    C.sel = (uint8_t)n;
    return rt_app_event(O705_EV_SETTING, &s, sizeof s) ? 0 : -1;
}

/* ---------------------------------------------------------------- CHIRP CSV (generic): Location,Name,Frequency,Duplex,Offset,Tone,
 * rToneFreq,cToneFreq,DtcsCode,DtcsPolarity,RxDtcsCode,CrossMode,Mode,TStep,Skip,Power,Comment,URCALL,RPT1CALL,RPT2CALL,DVCODE */
static const char HDR[] = "Location,Name,Frequency,Duplex,Offset,Tone,rToneFreq,cToneFreq,DtcsCode,DtcsPolarity,RxDtcsCode,CrossMode,Mode,TStep,Skip,Power,Comment,URCALL,RPT1CALL,RPT2CALL,DVCODE\r\n";
enum { F_LOC, F_NAME, F_FREQ, F_DUP, F_OFS, F_TONE, F_RT, F_CT, F_DCS, F_POL, F_MODE, F_N };
static const char *const fname[F_N] = { "Location", "Name", "Frequency", "Duplex", "Offset", "Tone", "rToneFreq", "cToneFreq", "DtcsCode", "DtcsPolarity", "Mode" };
static int ieq(const char *a, const char *b) { for (; *a && *b; a++, b++) { char x = *a, y = *b; if (x >= 'A' && x <= 'Z') x = (char)(x + 32); if (y >= 'A' && y <= 'Z') y = (char)(y + 32); if (x != y) return 0; } return !*a && !*b; }
static int split_csv(char *l, char **f, int nmax)        /* in place; "quoted, with ""doubled"" quotes"; -> the field count */
{
    int n = 0;
    while (n < nmax) {
        char *d = l, *s = l;
        f[n++] = l;
        if (*s == '"') {
            s++;
            for (;;) { if (!*s) break; if (*s == '"') { if (s[1] == '"') { *d++ = '"'; s += 2; continue; } s++; break; } *d++ = *s++; }
            while (*s && *s != ',') s++;
        } else while (*s && *s != ',') *d++ = *s++;
        if (!*s) { *d = 0; break; }
        *d = 0; l = s + 1;
    }
    return n;
}
static int mhz(const char *s, uint32_t *hz)               /* "145.775000" / "145.775" / "0.6" -> Hz */
{
    uint32_t i = 0, f = 0; int nd = 0, ni = 0;
    while (*s == ' ') s++;
    for (; *s >= '0' && *s <= '9'; s++) { if (++ni > 4) return -1; i = i * 10u + (uint32_t)(*s - '0'); }
    if (*s == '.') for (s++; *s >= '0' && *s <= '9'; s++) if (nd < 6) { f = f * 10u + (uint32_t)(*s - '0'); nd++; }
    while (*s == ' ') s++;
    if (*s || !ni) return -1;
    while (nd < 6) { f *= 10u; nd++; }
    *hz = i * 1000000u + f;
    return 0;
}
static int dhz(const char *s, uint16_t *v)                /* "88.5" -> 885; "" -> unchanged */
{
    uint32_t i = 0, d = 0; int n = 0;
    if (!*s) return 0;
    for (; *s >= '0' && *s <= '9'; s++) { if (++n > 3) return -1; i = i * 10u + (uint32_t)(*s - '0'); }
    if (*s == '.') { s++; if (*s >= '0' && *s <= '9') d = (uint32_t)(*s++ - '0'); while (*s >= '0' && *s <= '9') s++; }
    if (*s || !n || !ctcss_ok(i * 10u + d)) return -1;
    *v = (uint16_t)(i * 10u + d);
    return 0;
}
static int csv_mode(const char *s, uint8_t *mo, uint8_t *fi)
{
    static const char *const nm[] = { "FM", "NFM", "WFM", "AM", "NAM", "USB", "LSB", "CW", "CWR", "RTTY", "RTTYR", "DIG" };
    static const uint8_t md[] = { O705_MODE_FM, O705_MODE_FM, O705_MODE_WFM, O705_MODE_AM, O705_MODE_AM, O705_MODE_USB, O705_MODE_LSB, O705_MODE_CW,
                                  O705_MODE_CWR, O705_MODE_RTTY, O705_MODE_RTTYR, O705_MODE_USBD };
    static const uint8_t fl[] = { 1, 2, 1, 1, 2, 2, 2, 2, 2, 2, 2, 1 };
    if (!*s) { *mo = O705_MODE_FM; *fi = 1; return 0; }  /* (CHIRP's default) */
    for (unsigned i = 0; i < sizeof md; i++) if (ieq(s, nm[i])) { *mo = md[i]; *fi = fl[i]; return 0; }
    return -1;                                            /* (DV, DMR, P25 ...: not open705 modes) */
}
static const char *mode_csv(const struct memch *m)
{
    switch (m->mode) {
    case O705_MODE_FM: case O705_MODE_FMD: return m->fil == 1 ? "FM" : "NFM";
    case O705_MODE_AM: case O705_MODE_AMD: return m->fil == 1 ? "AM" : "NAM";
    case O705_MODE_WFM: return "WFM"; case O705_MODE_LSB: case O705_MODE_LSBD: return "LSB"; case O705_MODE_USB: return "USB";
    case O705_MODE_USBD: return "DIG"; case O705_MODE_CW: return "CW"; case O705_MODE_CWR: return "CWR"; case O705_MODE_RTTY: return "RTTY";
    default: return "RTTYR";
    }
}
static int dcs_parse(const char *s, uint16_t *v)
{
    int x = 0, n = 0;
    if (!*s) return 0;
    for (; *s; s++) { if (*s < '0' || *s > '7' || ++n > 3) return -1; x = x * 8 + (*s - '0'); }
    *v = (uint16_t)x;
    return 0;
}
/* one data line -> m (0 ok, 1 skipped: not an open705 channel, -1 bad) */
static int csv_line(char **f, int nf, const int8_t *col, struct memch *m, int *loc)
{
    const char *v[F_N]; uint32_t o = 0;
    for (int i = 0; i < F_N; i++) v[i] = col[i] >= 0 && col[i] < nf ? f[col[i]] : "";
    memset(m, 0, sizeof *m);
    *loc = -1;
    if (*v[F_LOC]) { uint32_t x; const char *e = num_(v[F_LOC], &x, 5); if (e && !*e) *loc = (int)x; }
    if (mhz(v[F_FREQ], &m->hz) || !o705_rx_ok(m->hz)) return -1;
    if (csv_mode(v[F_MODE], &m->mode, &m->fil)) return 1;
    if (*v[F_OFS] && mhz(v[F_OFS], &o)) return -1;
    if (ieq(v[F_DUP], "+")) m->dup = 2; else if (ieq(v[F_DUP], "-")) m->dup = 1;
    else if (ieq(v[F_DUP], "split")) {                    /* (Offset = the transmit frequency) */
        if (!o) return -1;
        m->dup = o > m->hz ? 2 : 1; o = o > m->hz ? o - m->hz : m->hz - o;
    } else o = 0;                                         /* ("", "off": simplex - "off" is CHIRP's TX inhibit, open705 has none per channel) */
    if (o > 99999999u) return -1;
    m->ofs = (int32_t)o;
    m->rtone = m->ctone = 885;
    if (dhz(v[F_RT], &m->rtone) || dhz(v[F_CT], &m->ctone) || dcs_parse(v[F_DCS], &m->dcs)) return -1;
    if (ieq(v[F_TONE], "Tone") || ieq(v[F_TONE], "Cross")) m->tmode = 1;   /* (Cross: the encoder only) */
    else if (ieq(v[F_TONE], "TSQL") || ieq(v[F_TONE], "TSQL-R")) m->tmode = 2;
    else if (ieq(v[F_TONE], "DTCS") || ieq(v[F_TONE], "DTCS-R")) m->tmode = 3;
    m->pol = v[F_POL][0] == 'R' || v[F_POL][0] == 'r';   /* (one polarity in open705: the TX one) */
    for (int k = 0, j = 0; v[F_NAME][k] && j < 16; k++) { char c = v[F_NAME][k]; if (c >= 0x20 && c <= 0x7E && c != ',' && c != '"') m->name[j++] = c; }
    m->used = 1;
    return 0;
}
static char lb[300];
static struct { int ln, got, skip, bad, hdr; int8_t col[F_N]; } L;
static void csv_take(void)                                /* one line of MEMORY.CSV (lb) */
{
    char *fl[24]; int nf;
    L.ln++;
    if (!lb[0]) return;
    nf = split_csv(lb, fl, 24);
    if (!L.hdr) {                                         /* the header: the columns by name (any order, extra columns ignored) */
        for (int k = 0; k < nf; k++) for (int j = 0; j < F_N; j++) if (ieq(fl[k], fname[j])) L.col[j] = (int8_t)k;
        L.hdr = L.col[F_FREQ] >= 0;
        return;
    }
    {
        struct memch m; int loc, r = csv_line(fl, nf, L.col, &m, &loc);
        if (r > 0) { L.skip++; return; }
        if (r < 0) { L.bad++; return; }
        if (loc < 0 || loc >= MEM_N || M[loc].used) { loc = -1; for (int j = 0; j < MEM_N; j++) if (!M[j].used) { loc = j; break; } }   /* (no / a taken Location: the first free one) */
        if (loc < 0) L.skip++; else { M[loc] = m; L.got++; }
    }
}
static int csv_load(void)
{
    FIL f; UINT br = 0; char buf[256]; unsigned n = 0;
    int fr = f_open(&f, MEM_PATH, FA_READ);
    if (fr == FR_NO_FILE || fr == FR_NO_PATH) { snprintf_(C.stat, sizeof C.stat, "no \\OPEN705\\MEMORY.CSV on the card"); return 0; }
    if (fr != FR_OK) { snprintf_(C.stat, sizeof C.stat, "MEMORY.CSV not read (FatFs %d)", fr); C.fails++; return -1; }
    memset(M, 0, sizeof M); memset(&L, 0, sizeof L);
    for (int i = 0; i < F_N; i++) L.col[i] = -1;
    do {
        if (f_read(&f, buf, sizeof buf, &br) != FR_OK) { L.bad++; break; }
        for (UINT i = 0; i < br; i++) {
            char c = buf[i];
            if (c == '\r') continue;
            if (c != '\n') { if (n < sizeof lb - 1) lb[n++] = c; continue; }
            lb[n] = 0; n = 0; csv_take();
        }
    } while (br == sizeof buf);
    if (n) { lb[n] = 0; csv_take(); }                     /* (the last line without a line end) */
    f_close(&f);
    C.loads++; C.gen++;
    if (!L.hdr) { snprintf_(C.stat, sizeof C.stat, "MEMORY.CSV: no CHIRP header (no Frequency column)"); return -1; }
    snprintf_(C.stat, sizeof C.stat, "%d channels from MEMORY.CSV", L.got);
    if (L.skip || L.bad) { int k = (int)strlen(C.stat); snprintf_(C.stat + k, (int)sizeof C.stat - k, ", %d skipped, %d bad", L.skip, L.bad); }
    log_printf("mem: %s (%d lines)", C.stat, L.ln);
    return L.got;
}
static int csv_save(void)
{
    FIL f; UINT bw; int fr, n = 0;
    f_mkdir("/OPEN705");
    fr = f_open(&f, MEM_PATH, FA_WRITE | FA_CREATE_ALWAYS);
    if (fr == FR_OK) fr = f_write(&f, HDR, sizeof HDR - 1, &bw);
    for (int i = 0; i < MEM_N && fr == FR_OK; i++) {
        const struct memch *m = &M[i]; int k; uint32_t t;
        if (!m->used) continue;
        t = m->hz;
        k = snprintf_(lb, (int)sizeof lb, "%d,%s,%u.%06u,%s,%u.%06u,%s,%u.%u,%u.%u,%u%u%u,%s,%u%u%u,Tone->Tone,%s,5.00,,,,,,,\r\n", i, m->name, t / 1000000u, t % 1000000u,
                      m->dup == 1 ? "-" : m->dup == 2 ? "+" : "", (uint32_t)m->ofs / 1000000u, (uint32_t)m->ofs % 1000000u,
                      m->tmode == 1 ? "Tone" : m->tmode == 2 ? "TSQL" : m->tmode == 3 ? "DTCS" : "", m->rtone / 10u, m->rtone % 10u, m->ctone / 10u, m->ctone % 10u,
                      (m->dcs >> 6) & 7, (m->dcs >> 3) & 7, m->dcs & 7, m->pol ? "RR" : "NN", (m->dcs >> 6) & 7, (m->dcs >> 3) & 7, m->dcs & 7, mode_csv(m));
        fr = f_write(&f, lb, (UINT)k, &bw);
        n++;
    }
    if (fr == FR_OK) fr = f_close(&f); else f_close(&f);
    if (fr != FR_OK) { snprintf_(C.stat, sizeof C.stat, "MEMORY.CSV not written (FatFs %d)", fr); C.fails++; log_printf("mem: %s", C.stat); return -1; }
    C.saves++;
    snprintf_(C.stat, sizeof C.stat, "%d channels saved to MEMORY.CSV", n);
    return n;
}

/* ---------------------------------------------------------------- main loop: the card at start, the save after a change */
void memch_poll(void)
{
    if (!C.loaded && sd_mounted) { C.loaded = 1; if (!C.dirty) csv_load(); }   /* (a channel stored before the card came: the card's file is not read over it) */
    if (C.dirty && ms_now() - C.t_dirty >= SAVE_MS) {
        C.dirty = 0;
        if (sd_mounted) csv_save(); else snprintf_(C.stat, sizeof C.stat, "no SD card: the channels last until power-off");
    }
}

/* ---------------------------------------------------------------- the keys */
static int is_key(const char *kv, const char *k, const char **v) { int n = 0; while (k[n] && kv[n] == k[n]) n++; if (k[n] || (kv[n] && kv[n] != '=')) return 0; *v = kv[n] ? kv + n + 1 : 0; return 1; }
int memch_setting(const char *kv, int put, char *out, int cap)  /* 1 handled, 0 not ours, < 0 -error */
{
    const char *v;
    if (kv[0] == 'm' && kv[1] == 'e' && kv[2] == 'm' && kv[3] >= '0' && kv[3] <= '9' && kv[4] >= '0' && kv[4] <= '9' && (kv[5] == '=' || !kv[5])) {
        int n = (kv[3] - '0') * 10 + (kv[4] - '0'), k;
        if (!put) { k = snprintf_(out, cap, "mem%02d=", n); put_rec(&M[n], out + k, cap - k); return 1; }
        {
            struct memch m;
            if (kv[5] != '=' || get_rec(kv + 6, &m)) return -O705_ERANGE;
            if (M[n].used || m.used) memch_set(n, &m);
        }
        return 1;
    }
    if (is_key(kv, "memsel", &v)) {
        uint32_t x; const char *e;
        if (!put) { snprintf_(out, cap, "memsel=%02u", C.sel); return 1; }
        if (!v || !(e = num_(v, &x, 2)) || *e || x >= MEM_N) return -O705_ERANGE;
        C.sel = (uint8_t)x; return 1;
    }
    if (is_key(kv, "memstat", &v)) {
        if (put) return -O705_EDENIED;
        snprintf_(out, cap, "memstat=%d,%u,%s%s", memch_used(), C.gen, C.stat, C.dirty ? " (saving)" : ""); return 1;
    }
    if (is_key(kv, "memio", &v)) {
        if (!put) { snprintf_(out, cap, "memio="); return 1; }
        if (!v || (!streq(v, "load") && !streq(v, "save"))) return -O705_ERANGE;
        if (!sd_mounted) { snprintf_(C.stat, sizeof C.stat, "no SD card"); return -O705_ESTATE; }
        C.loaded = 1;
        if (v[0] == 'l') { C.dirty = 0; return csv_load() < 0 ? -O705_EIO : 1; }
        C.dirty = 0;
        return csv_save() < 0 ? -O705_EIO : 1;
    }
    return 0;
}
int memch_console(const char *a, char *o, int cap)      /* console `mem` [load | save | <NN>] */
{
    int n = 0;
    while (*a == ' ') a++;
    if (streq(a, "load") || streq(a, "save")) { char kv[16]; snprintf_(kv, sizeof kv, "memio=%s", a); n = memch_setting(kv, 1, o, cap); return snprintf_(o, cap, "mem: %s%s", n < 0 ? "refused: " : "", C.stat); }
    n = snprintf_(o, cap, "mem: %d of %d used, selected %02u, changes %u, loads %u, saves %u, failures %u: %s%s", memch_used(), MEM_N, C.sel, C.gen, C.loads, C.saves, C.fails, C.stat, C.dirty ? " (saving)" : "");
    for (int i = 0; i < MEM_N && n < cap - 90; i++) {
        if (!M[i].used) continue;
        n += snprintf_(o + n, cap - n, "\n mem%02d=", i);
        n += put_rec(&M[i], o + n, cap - n);
    }
    return n;
}
