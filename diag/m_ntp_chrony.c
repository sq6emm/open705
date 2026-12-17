/* open705 - time module, part 3: chrony-style client and the `time ...` console.
 * Own code written from the published behaviour of such clients (several sources, sample filter, selection by
 * interval intersection, frequency discipline, slew / step, drift file, RTC from the disciplined clock); nothing
 * is copied from chrony. A client only: nothing listens, nothing is served. Differences from chrony: M_NTP.md.
 *
 * Sources: the servers of ntp_srv[] (up to 4) and the GPS receiver (when its time passes the GPS module's rule).
 * Every sample is stored as "source time - raw clock" (raw = RTC at start + millisecond tick), so samples stay
 * comparable across steps and slews. Per source: the last 8 samples; frequency = slope of a straight line through
 * them; offset = the sample with the lowest delay, moved to "now" with that slope.
 * Selection: every usable source gives an interval offset +/- root distance; the point covered by most intervals
 * wins if more than half of the sources cover it; the others are falsetickers. Among the agreeing ones: GPS if
 * preferred and valid, else the smallest root distance.
 * Discipline: correction(t) follows the selected source: frequency from its slope, the remaining offset slewed at
 * 83333 ppm, or stepped when it is at least the makestep threshold and the update count is within the limit.
 * Emulation-level evidence only; never run on a radio. */
#include "diag.h"
#include "fatfs/ff.h"
#include "fsg.h"
#include "m_ntp.h"
#include "m_gps.h"
#include "m_wlan.h"

#define NS        (NTP_MAX_SERVERS + 1)
#define GPSI      NTP_MAX_SERVERS       /* index of the GPS reference */
#define NSAMP     8
#define SLEW_PPB  83333000              /* 1/12 s per second */
#define BURST     4                     /* requests 2 s apart at start */
#define GPS_POLL  4                     /* GPS is read every 16 s */
#define GPS_DISP_US 200000u             /* what an NMEA sentence time is taken to be worth */
#define CH_TIMEOUT_MS 1000u
#define FREQ_MIN_SPAN_MS 60000        /* frequency of a source is used from this span of its samples ... */
#define FREQ_MAX_SKEW_PPB 10000u      /* ... and this residual / span (10 ppm) */
#define DRIFT_PATH "/OPEN705/DRIFT.TXT"
#define Y2024 1704067200ll
#define Y2100 4102444800ll

struct csample { int64_t t_ms, raw_off_us; uint32_t delay_us, rdist_us; };
struct csrc {
    uint8_t used, reach, n, head, best, stratum, poll, burst, good, mark, have_ip, freq_ok, denied, jump, n_jumps;
    uint32_t ip, n_tx, n_rx, skew_ppb, sd_us, root_delay_us, root_disp_us;
    int32_t freq_ppb;
    int last_err;
    int64_t next_ms, last_rx_ms, span_ms;
    struct csample s[NSAMP];
};
static struct csrc src[NS];
static struct {
    uint8_t run, minpoll, maxpoll, prefer_gps, synced, holdover, freq_valid, drift_loaded, drift_tried, nomajority;
    int8_t sel;
    int32_t makestep_ms, makestep_limit, gps_off_ms, drift_file_ppb;
    uint32_t updates, steps, rtcsync_s, rms_us, skew_ppb, rtc_writes, gps_seq, drift_saves;
    int64_t last_upd_ms, prev_upd_ms, last_rtc_ms, last_drift_ms, hold_since_ms, last_theta_us;
} ch = { .minpoll = 6, .maxpoll = 10, .prefer_gps = 1, .makestep_ms = 1000, .makestep_limit = 3, .rtcsync_s = 660, .sel = -1 };

/* ---------------- per-source statistics ---------------- */
static void stats(struct csrc *c)
{
    int i, o = (c->head - c->n + NSAMP) % NSAMP, n = c->n;
    int64_t t0, y0, sx = 0, sy = 0, sxx = 0, sxy = 0, den, num, xm, ym, ss = 0, f;
    c->freq_ok = 0; c->sd_us = 0; c->skew_ppb = 0; c->span_ms = 0;
    if (!n) return;
    t0 = c->s[o].t_ms; y0 = c->s[o].raw_off_us;
    c->best = (uint8_t)o;
    for (i = 0; i < n; i++) {
        const struct csample *p = &c->s[(o + i) % NSAMP];
        int64_t x = (p->t_ms - t0) / 100, y = p->raw_off_us - y0;
        if (y > 1000000000ll || y < -1000000000ll) return;             /* the source or the clock jumped: no line through that */
        sx += x; sy += y; sxx += x * x; sxy += x * y;
        if (p->delay_us <= c->s[c->best].delay_us) c->best = (uint8_t)((o + i) % NSAMP);    /* lowest delay, the newer one on a tie */
        c->span_ms = p->t_ms - t0;
    }
    if (n < 3 || c->span_ms < 6000) return;
    den = n * sxx - sx * sx; num = n * sxy - sx * sy;
    if (den <= 0) return;
    f = num * 10000 / den;                                              /* us per 0.1 s -> ppb */
    if (f > 500000 || f < -500000) return;                             /* more than 500 ppm is not a tick error */
    xm = sx / n; ym = sy / n;
    for (i = 0; i < n; i++) {
        const struct csample *p = &c->s[(o + i) % NSAMP];
        int64_t r = (p->raw_off_us - y0) - (ym + f * ((p->t_ms - t0) / 100 - xm) / 10000);
        ss += r * r;
    }
    c->sd_us = ntp_isqrt((uint64_t)(ss / (n - 2)));
    c->skew_ppb = (uint32_t)((int64_t)c->sd_us * 1000000 / c->span_ms);
    c->freq_ppb = (int32_t)f;
    c->freq_ok = c->span_ms >= FREQ_MIN_SPAN_MS && c->skew_ppb <= FREQ_MAX_SKEW_PPB;    /* a line through too short or too noisy a span is not used */
}
static int64_t est_raw(const struct csrc *c, int64_t now)       /* source - raw clock, now */
{
    const struct csample *p = &c->s[c->best];
    return p->raw_off_us + (now - p->t_ms) * (c->freq_ok ? c->freq_ppb : tk_freq()) / 1000000;
}
static void add_sample(struct csrc *c, int64_t t_ms, int64_t raw_off, uint32_t delay, uint32_t rd)
{
    struct csample *p;
    c->last_rx_ms = t_ms; c->n_rx++;
    if (c->n >= 2) {                    /* a sample far from what the earlier ones predict: once = ignored, twice = the source (or the tick) jumped: start again */
        int64_t dev = raw_off - est_raw(c, t_ms), thr = 4 * (int64_t)rd;
        if (dev < 0) dev = -dev;
        if (thr < 10000) thr = 10000;
        if (dev > thr) { if (++c->jump < 2) return; c->n = 0; c->head = 0; c->n_jumps++; }
        c->jump = 0;
    }
    p = &c->s[c->head];
    p->t_ms = t_ms; p->raw_off_us = raw_off; p->delay_us = delay; p->rdist_us = rd;
    c->head = (uint8_t)((c->head + 1) % NSAMP);
    if (c->n < NSAMP) c->n++;
    stats(c);
}
static int64_t rdist(const struct csrc *c, int64_t now)         /* root distance now: grows 15 ppm with the sample's age */
{
    const struct csample *p = &c->s[c->best];
    return (int64_t)p->rdist_us + c->sd_us + (now - p->t_ms) * 15 / 1000;
}
static int usable(int i, int64_t now)
{
    const struct csrc *c = &src[i];
    if (!c->used || c->denied || !c->n || !c->reach) return 0;
    if (i == GPSI && !ntp_gps_valid()) return 0;
    return now - c->last_rx_ms < (8000ll << c->poll);
}

/* ---------------- selection ---------------- */
static void select_src(int64_t now)
{
    int64_t lo[NS], hi[NS], corr = tk_corr_us(now), bp = 0, bd = 0;
    int ok[NS], i, j, n = 0, bestc = 0, sel = -1;
    for (i = 0; i < NS; i++) {
        ok[i] = usable(i, now);
        lo[i] = hi[i] = 0;
        src[i].mark = src[i].used ? '?' : 0;
        if (ok[i]) { int64_t th = est_raw(&src[i], now) - corr, l = rdist(&src[i], now); lo[i] = th - l; hi[i] = th + l; n++; }
    }
    for (i = 0; i < NS; i++) if (ok[i]) {                       /* the best-covered point is always some lower end */
        int cnt = 0;
        for (j = 0; j < NS; j++) if (ok[j] && lo[j] <= lo[i] && lo[i] <= hi[j]) cnt++;
        if (cnt > bestc) { bestc = cnt; bp = lo[i]; }
    }
    ch.nomajority = n && bestc * 2 <= n;
    if (n && !ch.nomajority) {
        for (i = 0; i < NS; i++) if (ok[i]) {
            int in = lo[i] <= bp && bp <= hi[i];
            src[i].mark = in ? '+' : 'x';
            if (in && (sel < 0 || hi[i] - lo[i] < bd)) { sel = i; bd = hi[i] - lo[i]; }
        }
        if (ch.prefer_gps && src[GPSI].mark == '+') sel = GPSI;
        src[sel].mark = '*';
    }
    if (sel < 0 && ch.sel >= 0 && ch.synced) { ch.holdover = 1; ch.hold_since_ms = now; }
    if (sel >= 0) ch.holdover = 0;
    ch.sel = (int8_t)sel;
}

/* ---------------- drift file ---------------- */
static int card_ok(void)
{
    if (pwrs_refs || wdt_guard_on()) return 0;
    return sd_use() == 0 && sd_mounted;
}
static int fmt_ppm(char *b, int cap, int32_t ppb)
{
    uint32_t a = (uint32_t)(ppb < 0 ? -ppb : ppb);
    return snprintf_(b, cap, "%s%u.%03u", ppb < 0 ? "-" : "+", a / 1000u, a % 1000u);
}
static int drift_save(void)             /* 0 written, 1 card, 2 nothing measured */
{
    static FIL f;
    static const char tmp[] = "/OPEN705/DRIFT.NEW";
    char t[48];
    UINT bw = 0;
    int n, r = 0;
    if (!ch.freq_valid) return 2;
    if (!card_ok()) return 1;
    n = fmt_ppm(t, sizeof t, tk_freq());
    n += snprintf_(t + n, (int)sizeof t - n, " %u.%03u\r\n", ch.skew_ppb / 1000u, ch.skew_ppb % 1000u);
    f_mkdir("/OPEN705");
    if (f_open(&f, tmp, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return 1;
    if (f_write(&f, t, (UINT)n, &bw) != FR_OK || bw != (UINT)n) r = 1;
    if (f_close(&f) != FR_OK) r = 1;
    if (r) { f_unlink(tmp); return 1; }
    f_unlink(DRIFT_PATH);
    if (f_rename(tmp, DRIFT_PATH) != FR_OK) return 1;
    ch.last_drift_ms = tk_mono_ms(); ch.drift_saves++;
    return 0;
}
static void drift_load(void)            /* "<ppm> <skew ppm>", the layout of chrony's drift file */
{
    static FIL f;
    char t[48];
    UINT br = 0;
    const char *p = t;
    int neg = 0, digs = 0;
    int64_t v = 0, frac = 0, scale = 1;
    if (ch.drift_tried || !card_ok()) return;
    ch.drift_tried = 1;
    if (f_open(&f, DRIFT_PATH, FA_READ) != FR_OK) return;
    if (f_read(&f, t, sizeof t - 1, &br) != FR_OK) br = 0;
    f_close(&f);
    t[br] = 0;
    while (*p == ' ') p++;
    if (*p == '-') { neg = 1; p++; } else if (*p == '+') p++;
    for (; *p >= '0' && *p <= '9' && digs < 4; p++, digs++) v = v * 10 + (*p - '0');
    if (!digs || (*p >= '0' && *p <= '9')) return;
    if (*p == '.') for (p++; *p >= '0' && *p <= '9'; p++) if (scale < 1000) { frac = frac * 10 + (*p - '0'); scale *= 10; }
    v = v * 1000 + frac * (1000 / scale);
    if (v > 500000) return;                                     /* more than 500 ppm is not a drift value */
    ch.drift_file_ppb = (int32_t)(neg ? -v : v);
    ch.drift_loaded = 1;
    if (!ch.freq_valid) tk_set_freq(ch.drift_file_ppb);         /* until the sources give a frequency, and in hold-over */
    log_printf("time: frequency %s%d.%03d ppm from \\OPEN705\\DRIFT.TXT", neg ? "-" : "+", (int)(v / 1000), (int)(v % 1000));
}

/* ---------------- discipline ---------------- */
static const char *src_name(int i) { return i == GPSI ? "GPS" : ntp_srv[i].name; }
static void rtc_from_clock(const char *why)
{
    char rt[110], det[72];
    snprintf_(det, sizeof det, "%s, reference %s", why, ch.sel >= 0 ? src_name(ch.sel) : "none");
    if (!ntp_rtc_write(TSRC_CHRONY, det, rt, sizeof rt)) ch.rtc_writes++;
    ch.last_rtc_ms = tk_mono_ms();
    log_printf("time: %s (%s)", rt, why);
}
static void discipline(int64_t now)
{
    struct csrc *c = &src[ch.sel];
    int64_t theta, a, q;
    int stepped = 0, first = !ch.synced;
    if (c->freq_ok) { tk_set_freq(c->freq_ppb); ch.skew_ppb = c->skew_ppb; ch.freq_valid = 1; }
    theta = est_raw(c, now) - tk_corr_us(now);
    a = theta < 0 ? -theta : theta;
    if (ch.makestep_ms > 0 && a >= (int64_t)ch.makestep_ms * 1000 && (ch.makestep_limit < 0 || ch.updates < (uint32_t)ch.makestep_limit)) {
        tk_slew(0, 0); tk_step(theta); ch.steps++; stepped = 1;
        log_printf("time: clock stepped by %d ms (reference %s)", (int)(theta / 1000), src_name(ch.sel));
    } else tk_slew(theta, SLEW_PPB);
    ch.updates++; ch.synced = 1;
    ch.prev_upd_ms = ch.last_upd_ms; ch.last_upd_ms = now; ch.last_theta_us = theta;
    q = a > 4000000 ? 4000000 : a;
    if (!stepped) ch.rms_us = ntp_isqrt(((uint64_t)ch.rms_us * ch.rms_us * 7 + (uint64_t)(q * q)) / 8);
    if (stepped || first) rtc_from_clock(stepped ? "after a step" : "first synchronisation");
}
static void after_sample(int i, int64_t now)
{
    int was = ch.sel;
    select_src(now);
    if (ch.sel >= 0 && (ch.sel == i || ch.sel != was)) discipline(now);
}

/* ---------------- polling ---------------- */
static void poll_gps(int64_t now)
{
    struct csrc *c = &src[GPSI];
    c->next_ms = now + (c->burst ? 2000 : 1000ll << c->poll);
    if (c->burst) c->burst--;
    c->reach = (uint8_t)(c->reach << 1);
    if (ntp_gps_valid() && gps.rmc_seq != ch.gps_seq) {
        int64_t tm = now - (uint32_t)(ms_now() - gps.t_rmc_ms);         /* when that sentence arrived */
        ch.gps_seq = gps.rmc_seq;
        c->reach |= 1; c->stratum = 0; c->n_tx++;
        add_sample(c, tm, ((int64_t)gps.rmc_epoch + NTP_UNIX_2000) * 1000000 + (int64_t)ch.gps_off_ms * 1000 - tk_raw_us(tm), 0, GPS_DISP_US);
        after_sample(GPSI, now);
    } else select_src(now);
}
static void poll_server(int i, int64_t now)
{
    static struct ntp_sample sm;
    struct csrc *c = &src[i];
    int e = 0;
    wlan_toplevel();
    if (!c->have_ip) { e = ntp_resolve(&ntp_srv[i], &c->ip); if (!e) c->have_ip = 1; }
    if (!e) {
        c->n_tx++;
        e = ntp_exchange(c->ip, ntp_srv[i].port, CH_TIMEOUT_MS, &sm);
        if (!e && (sm.r.tx_us < Y2024 * 1000000 || sm.r.tx_us >= Y2100 * 1000000)) e = NTP_E_DATE;
    }
    now = tk_mono_ms();
    c->last_err = e;
    if (!e) {
        if (!c->reach && !c->burst && c->n) c->burst = BURST - 1;               /* back after an outage: a short burst again */
        c->reach = (uint8_t)(c->reach << 1 | 1);
        c->stratum = sm.r.stratum; c->root_delay_us = sm.r.root_delay_us; c->root_disp_us = sm.r.root_disp_us;
        add_sample(c, sm.t4_mono_ms, sm.raw_off_us, (uint32_t)sm.delay_us,
                   (uint32_t)(sm.delay_us / 2) + sm.r.root_delay_us / 2 + sm.r.root_disp_us + 1000u);
        if (!c->burst && ++c->good >= 4 && c->poll < ch.maxpoll) { c->poll++; c->good = 0; }    /* steady: ask less often */
    } else {
        c->reach = (uint8_t)(c->reach << 1);
        c->good = 0; c->burst = 0;
        if (e == NTP_E_KOD && !memcmp(sm.r.refid, "RATE", 4)) { if (c->poll < 10) c->poll++; }
        else if (e == NTP_E_KOD) c->denied = 1;                                 /* DENY / RSTR: not asked again */
        if (!c->reach) { c->have_ip = 0; if (c->poll < ch.maxpoll) c->poll++; } /* unreachable: back off, look the name up again */
    }
    c->next_ms = now + (c->burst ? 2000 : 1000ll << c->poll);
    if (c->burst) c->burst--;
    if (!e) after_sample(i, now); else select_src(now);
}

void chr_start(void)
{
    int64_t now = tk_mono_ms();
    memset(src, 0, sizeof src);
    for (int i = 0; i < ntp_n_srv && i < NTP_MAX_SERVERS; i++) {
        src[i].used = 1; src[i].poll = ch.minpoll; src[i].burst = BURST; src[i].next_ms = now + 2000 + i * 300;
    }
    src[GPSI].used = 1; src[GPSI].poll = GPS_POLL; src[GPSI].next_ms = now + 1000;
    ch.run = 1; ch.sel = -1; ch.synced = 0; ch.holdover = 0; ch.updates = 0; ch.steps = 0; ch.rms_us = 0; ch.nomajority = 0;
    ch.last_rtc_ms = now; ch.last_drift_ms = now; ch.gps_seq = gps.rmc_seq;
    ch.drift_tried = 0;
    drift_load();
}
void chr_stop(void)
{
    if (!ch.run) return;
    ch.run = 0; ch.sel = -1; ch.synced = 0; ch.holdover = 0;
    tk_slew(0, 0); tk_set_freq(0);                              /* the plain client works with steps only */
    ch.freq_valid = 0;
}
void chr_poll(void)
{
    int64_t now = tk_mono_ms();
    int i;
    if (!ch.run) chr_start();
    if (!ch.drift_tried) drift_load();
    if (now >= src[GPSI].next_ms) poll_gps(now);
    for (i = 0; i < NTP_MAX_SERVERS; i++)
        if (src[i].used && !src[i].denied && now >= src[i].next_ms) { poll_server(i, now); break; }     /* one request per pass of the main loop */
    now = tk_mono_ms();
    if (ch.sel >= 0 && !usable(ch.sel, now)) select_src(now);                   /* the reference went stale */
    if (ch.synced && !ch.holdover && now - ch.last_rtc_ms >= (int64_t)ch.rtcsync_s * 1000) rtc_from_clock("periodic");
    if (ch.freq_valid && !ch.holdover && now - ch.last_drift_ms >= 3600000) { if (drift_save()) ch.last_drift_ms = now - 3300000; }    /* failed: again in 5 min */
}
void m_time_shutdown(void)              /* power-off / reboot: the RTC and the drift file get the last word */
{
    if (!ch.run) return;
    if (ch.synced && !ch.holdover) rtc_from_clock("shutdown");
    drift_save();
}

/* ---------------- console ---------------- */
static char *tok(char **p)
{
    char *s = *p, *e;
    while (*s == ' ') s++;
    if (!*s) { *p = s; return 0; }
    for (e = s; *e && *e != ' '; e++) { }
    if (*e) *e++ = 0;
    *p = e;
    return s;
}
static int num(const char *s, uint32_t max, uint32_t *v)
{
    uint32_t x = 0;
    if (!s || !*s) return 0;
    for (; *s; s++) { if (*s < '0' || *s > '9') return 0; x = x * 10 + (uint32_t)(*s - '0'); if (x > max) return 0; }
    *v = x;
    return 1;
}
static void usage(void)
{
    dprintf("usage: time status | time source off|gps|ntp|chrony|auto [ntp|chrony]    who sets the RTC by itself (stored in \\OPEN705\\WLAN.TXT)");
    dprintf("         gps: the GPS module only   ntp: the NTP client only (ntp server, ntp auto on <min>)   chrony: the disciplined client below");
    dprintf("         auto: GPS while its time is valid, otherwise the network (NTP client, or chrony-style with `auto chrony`); one writer at a time");
    dprintf("       time source dcf77|eczas    only that long-wave time signal sets the RTC: a run of the receiver when selected, then every interval");
    dprintf("       time lf dcf77|eczas|off [<hours 1..168>] | time lf sync [dcf77|eczas] [force]    long-wave fallback in `auto`, interval, a run now (type time lf)");
    dprintf("       chrony-style client: time sources | time stats | time tracking");
    dprintf("         time server add <name|ip>[:port] | time server del <name|n> | time server list     up to %d servers", NTP_MAX_SERVERS);
    dprintf("         time poll <min> <max>      log2 seconds, 4..10 (now %u %u)      time prefer gps|ntp      time gpsoffset <ms>", ch.minpoll, ch.maxpoll);
    dprintf("         time makestep <ms> <limit> step instead of slew from <ms> in the first <limit> updates (-1 always, 0 never); time makestep = step now");
    dprintf("         time rtcsync <seconds>     RTC from the disciplined clock (now %u s; also at shutdown)      time save = RTC + drift file now", ch.rtcsync_s);
}
static int need_run(void)
{
    if (ch.run) return 1;
    dprintf("time: the chrony-style client is not running (time source chrony, or time source auto chrony)");
    return 0;
}
static void sources(void)
{
    char l[140], o[24], nm[72];
    int64_t now = tk_mono_ms(), corr = tk_corr_us(now);
    int i, n;
    if (!need_run()) return;
    dprintf("time: MS Name                             Stratum Poll Reach LastRx  Last sample");
    for (i = 0; i < NS; i++) {
        int k = i == 0 ? GPSI : i - 1;
        const struct csrc *c = &src[k];
        if (!c->used) continue;
        n = snprintf_(nm, sizeof nm, "%s", src_name(k));
        if (k != GPSI && ntp_srv[k].port != NTP_PORT) snprintf_(nm + n, (int)sizeof nm - n, ":%u", ntp_srv[k].port);
        n = snprintf_(l, sizeof l, "%c%c %-32s %7u %4u   %u%u%u ", k == GPSI ? '#' : '^', c->denied ? 'd' : c->mark ? c->mark : '?', nm, c->stratum, c->poll,
                      c->reach >> 6, (c->reach >> 3) & 7, c->reach & 7);
        if (!c->n) snprintf_(l + n, (int)sizeof l - n, "     -  %s", k == GPSI ? (ntp_gps_valid() ? "no sample yet" : "GPS time not valid") : c->last_err ? "no answer yet" : "not asked yet");
        else {
            ntp_fmt_s(o, sizeof o, est_raw(c, now) - corr);
            snprintf_(l + n, (int)sizeof l - n, "%4u s  %s +/- %u ms", (uint32_t)((now - c->last_rx_ms) / 1000), o, (uint32_t)(rdist(c, now) / 1000));
        }
        dprintf("time: %s", l);
    }
    dprintf("time: * reference  + agrees  x falseticker  ? not usable  d refused by the server%s", ch.nomajority ? "; no majority among the sources: no reference" : "");
}
static void sourcestats(void)
{
    char f[16], k2[16];
    int i;
    if (!need_run()) return;
    dprintf("time: Name                             NP  Span s  Frequency ppm  Skew ppm  Std dev ms  Sent  Answers");
    for (i = 0; i < NS; i++) {
        int k = i == 0 ? GPSI : i - 1;
        const struct csrc *c = &src[k];
        if (!c->used) continue;
        if (c->freq_ok) { fmt_ppm(f, sizeof f, c->freq_ppb); snprintf_(k2, sizeof k2, "%u.%03u", c->skew_ppb / 1000u, c->skew_ppb % 1000u); }
        else { snprintf_(f, sizeof f, "-"); snprintf_(k2, sizeof k2, "-"); }
        dprintf("time: %-32s %2u  %6u  %13s  %8s  %6u.%03u  %4u  %7u", src_name(k), c->n, (uint32_t)(c->span_ms / 1000), f, k2, c->sd_us / 1000u, c->sd_us % 1000u, c->n_tx, c->n_rx);
    }
}
static void tracking(void)
{
    char a[24], b[24], f[16], d[16];
    int64_t now = tk_mono_ms();
    if (!need_run()) return;
    if (ch.sel >= 0) dprintf("time: reference: %s (stratum %u), this clock stratum %u", src_name(ch.sel), src[ch.sel].stratum, src[ch.sel].stratum + 1);
    else dprintf("time: reference: none%s", ch.nomajority ? " (no majority among the sources)" : "");
    if (ch.holdover) dprintf("time: state: hold-over for %u s: no usable source, the clock runs on with the last frequency; the RTC is not written", (uint32_t)((now - ch.hold_since_ms) / 1000));
    else dprintf("time: state: %s", ch.synced ? "synchronised" : "not synchronised yet");
    ntp_fmt_s(a, sizeof a, tk_slew_left_us()); ntp_fmt_s(b, sizeof b, ch.last_theta_us);
    dprintf("time: system time: %s still to slew (at most 83333 ppm); last offset %s, rms offset %u.%03u ms", a, b, ch.rms_us / 1000u, ch.rms_us % 1000u);
    fmt_ppm(f, sizeof f, tk_freq());
    d[0] = 0;
    if (ch.drift_loaded) fmt_ppm(d, sizeof d, ch.drift_file_ppb);
    dprintf("time: frequency %s ppm (%s), skew %u.%03u ppm; drift file: %s%s", f, ch.freq_valid ? "measured; positive = the tick is slow" : ch.drift_loaded ? "from the drift file" : "not measured yet",
            ch.skew_ppb / 1000u, ch.skew_ppb % 1000u, ch.drift_loaded ? d : "none read", ch.drift_loaded ? " ppm read at start" : "");
    if (ch.sel >= 0) dprintf("time: root delay %u ms, root distance %u ms, update interval %u s", (src[ch.sel].root_delay_us + (ch.sel == GPSI ? 0 : src[ch.sel].s[src[ch.sel].best].delay_us)) / 1000u,
                             (uint32_t)(rdist(&src[ch.sel], now) / 1000), (uint32_t)((ch.last_upd_ms - ch.prev_upd_ms) / 1000));
    dprintf("time: clock updates %u, steps %u; makestep %d ms, limit %d (-1 always, 0 never); slew otherwise", ch.updates, ch.steps, ch.makestep_ms, ch.makestep_limit);
    dprintf("time: rtc written %u times from the disciplined clock, every %u s while synchronised and at shutdown; drift file written %u times", ch.rtc_writes, ch.rtcsync_s, ch.drift_saves);
}
static void server_cmd(char *arg)
{
    char *x = tok(&arg), *y = tok(&arg), l[80];
    struct ntp_server sv;
    uint32_t v;
    int i, n;
    if (x && streq(x, "list") && !y) {
        for (i = 0; i < ntp_n_srv; i++) {
            n = snprintf_(l, sizeof l, "%s", ntp_srv[i].name);
            if (ntp_srv[i].port != NTP_PORT) snprintf_(l + n, (int)sizeof l - n, ":%u", ntp_srv[i].port);
            dprintf("time: server %d: %s%s", i + 1, l, i ? "" : "   (also the server of the plain NTP client)");
        }
        return;
    }
    if (x && streq(x, "add") && y && !tok(&arg) && !ntp_server_parse(y, &sv)) {
        if (ntp_n_srv >= NTP_MAX_SERVERS) { dprintf("time: FAILED: %d servers already (time server del <n>)", NTP_MAX_SERVERS); return; }
        for (i = 0; i < ntp_n_srv; i++) if (streq(ntp_srv[i].name, sv.name) && ntp_srv[i].port == sv.port) { dprintf("time: FAILED: %s is server %d already", sv.name, i + 1); return; }
        ntp_srv[ntp_n_srv++] = sv;
    } else if (x && streq(x, "del") && y && !tok(&arg)) {
        if (num(y, NTP_MAX_SERVERS, &v) && v >= 1 && (int)v <= ntp_n_srv) i = (int)v - 1;
        else for (i = 0; i < ntp_n_srv && !streq(ntp_srv[i].name, y); i++) { }
        if (i >= ntp_n_srv) { dprintf("time: FAILED: no server '%s' (time server list)", y); return; }
        if (ntp_n_srv == 1) { dprintf("time: FAILED: the last server stays (ntp server <name> replaces it)"); return; }
        for (; i < ntp_n_srv - 1; i++) ntp_srv[i] = ntp_srv[i + 1];
        ntp_n_srv--;
    } else { dprintf("time: usage: time server add <name|ip>[:port] | time server del <name|n> | time server list"); return; }
    ntp_servers_store();
    if (ch.run) chr_start();
    dprintf("time: %d server%s%s", ntp_n_srv, ntp_n_srv == 1 ? "" : "s", ch.run ? "; sources restarted" : "");
}

const char *chr_state_text(void)
{
    return !ch.run ? "not running" : ch.holdover ? "running: hold-over" : ch.synced ? "running: synchronised" : "running: not synchronised yet";
}

void m_time_cmd(char *arg)
{
    char *sub = tok(&arg), *x, *y, t[150];
    uint32_t v, v2;
    abort_clear();
    m_ntp_settings();
    if (!sub) { usage(); return; }
    if (streq(sub, "status")) { m_time_status(); if (ch.run) dprintf("time: chrony-style client: %s (time tracking, time sources)", ch.holdover ? "hold-over" : ch.synced ? "synchronised" : "not synchronised yet"); }
    else if (streq(sub, "source")) {
        int sel, net = -1;
        x = tok(&arg); y = tok(&arg);
        sel = !x ? -1 : streq(x, "off") ? TSEL_OFF : streq(x, "gps") ? TSEL_GPS : streq(x, "ntp") ? TSEL_NTP : streq(x, "chrony") ? TSEL_CHRONY : streq(x, "auto") ? TSEL_AUTO :
              streq(x, "dcf77") ? TSEL_DCF77 : streq(x, "eczas") ? TSEL_ECZAS : -1;
        if (sel == TSEL_AUTO && y) net = streq(y, "chrony") ? 1 : streq(y, "ntp") ? 0 : -2;
        if (sel < 0 || net == -2 || (y && sel != TSEL_AUTO)) {
            if (x) dprintf("time: usage: time source off|gps|ntp|chrony|auto [ntp|chrony] | time source dcf77|eczas");
            dprintf("time: %s", m_time_sel_text(t, sizeof t));
            return;
        }
        m_time_select(sel, net);
        dprintf("time: %s; %s", m_time_sel_text(t, sizeof t), m_time_store());
    }
    else if (streq(sub, "lf")) m_time_lf_cmd(arg);
    else if (streq(sub, "sources")) sources();
    else if (streq(sub, "stats") || streq(sub, "sourcestats")) sourcestats();
    else if (streq(sub, "tracking")) tracking();
    else if (streq(sub, "server")) server_cmd(arg);
    else if (streq(sub, "poll")) {
        x = tok(&arg); y = tok(&arg);
        if (!num(x, 10, &v) || !num(y, 10, &v2) || v < 4 || v2 < v) { dprintf("time: usage: time poll <min> <max>   log2 seconds, 4..10, min <= max (now %u %u = %u s .. %u s)", ch.minpoll, ch.maxpoll, 1u << ch.minpoll, 1u << ch.maxpoll); return; }
        ch.minpoll = (uint8_t)v; ch.maxpoll = (uint8_t)v2;
        for (int i = 0; i < NTP_MAX_SERVERS; i++) { if (src[i].poll < v) src[i].poll = (uint8_t)v; if (src[i].poll > v2) src[i].poll = (uint8_t)v2; }
        dprintf("time: poll %u..%u (%u s .. %u s); a burst of %d requests 2 s apart at start", v, v2, 1u << v, 1u << v2, BURST);
    }
    else if (streq(sub, "prefer")) {
        x = tok(&arg);
        if (!x || !(streq(x, "gps") || streq(x, "ntp"))) { dprintf("time: usage: time prefer gps|ntp   (now %s)", ch.prefer_gps ? "gps" : "ntp"); return; }
        ch.prefer_gps = streq(x, "gps");
        dprintf("time: prefer %s", ch.prefer_gps ? "gps: GPS is the reference whenever its time is valid and agrees with the majority" : "ntp: the source with the smallest root distance is the reference");
    }
    else if (streq(sub, "gpsoffset")) {
        int neg;
        x = tok(&arg);
        neg = x && x[0] == '-';
        if (!x || !num(x + (neg || x[0] == '+'), 2000, &v)) { dprintf("time: usage: time gpsoffset <-2000..2000 ms added to the GPS sentence time>   (now %d ms)", ch.gps_off_ms); return; }
        ch.gps_off_ms = neg ? -(int32_t)v : (int32_t)v;
        dprintf("time: gpsoffset %d ms", ch.gps_off_ms);
    }
    else if (streq(sub, "makestep")) {
        int neg;
        x = tok(&arg); y = tok(&arg);
        if (!x) {
            int64_t now = tk_mono_ms(), theta;
            if (!need_run()) return;
            if (ch.sel < 0) { dprintf("time: FAILED: no reference to step to (time sources)"); return; }
            theta = est_raw(&src[ch.sel], now) - tk_corr_us(now);
            tk_slew(0, 0); tk_step(theta); ch.steps++;
            ntp_fmt_s(t, sizeof t, theta);
            dprintf("time: clock stepped by %s to %s", t, src_name(ch.sel));
            rtc_from_clock("after a step");
            return;
        }
        neg = y && y[0] == '-';
        if (!num(x, 3600000, &v) || !y || !num(y + neg, 1000000, &v2) || (neg && v2 != 1)) { dprintf("time: usage: time makestep <ms> <limit>   (now %d ms, limit %d; limit -1 always, 0 never) | time makestep = step now", ch.makestep_ms, ch.makestep_limit); return; }
        ch.makestep_ms = (int32_t)v; ch.makestep_limit = neg ? -1 : (int32_t)v2;
        dprintf("time: makestep %d ms, limit %d", ch.makestep_ms, ch.makestep_limit);
    }
    else if (streq(sub, "rtcsync")) {
        x = tok(&arg);
        if (!num(x, 86400, &v) || v < 10) { dprintf("time: usage: time rtcsync <10..86400 s>   (now %u s)", ch.rtcsync_s); return; }
        ch.rtcsync_s = v;
        dprintf("time: rtcsync every %u s while synchronised, and at shutdown", v);
    }
    else if (streq(sub, "save")) {
        int r;
        if (!need_run()) return;
        if (ch.synced && !ch.holdover) rtc_from_clock("time save"); else dprintf("time: RTC not written: %s", ch.holdover ? "hold-over" : "not synchronised");
        r = drift_save();
        fmt_ppm(t, sizeof t, tk_freq());
        dprintf("time: drift file: %s%s%s", r == 0 ? "written, " : r == 2 ? "not written: no measured frequency yet" : "not written: the card cannot be written now", r == 0 ? t : "", r == 0 ? " ppm" : "");
    }
    else usage();
    abort_clear();
}
