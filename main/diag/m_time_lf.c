/* open705 - time module: the long-wave time signals DCF77 / e-CzasPL (module m_lftime) as sources of the one
 * time-source selector (m_ntp.c). Documentation: M_NTP.md "Long-wave sources".
 *
 * They are ON-DEMAND sources: nothing is received all the time. A run borrows the receiver (tuned to the time signal,
 * its audio decoded), sets the RTC and gives the receiver back as it was. Rules:
 *   time source dcf77|eczas   that source alone sets the RTC by itself (GPS writer off, no SNTP queries, chrony-style
 *                             client stopped): one run a few seconds after it is selected, then one every interval.
 *   time source auto          (SNTP network part) GPS while its time is valid, otherwise the SNTP client; long-wave is NOT
 *                             used unless `time lf dcf77|eczas [hours]` enabled it: then a run every interval, and only
 *                             at a moment when neither GPS nor the network can set the RTC. Not with `auto chrony`
 *                             (the chrony-style client is the only writer there).
 *   The operator comes first: a run by itself starts only while the receiver is idle - receiver off, no audio session,
 *   no band path up, no transmission, no `lftime` decoding - and is DEFERRED otherwise (looked at again every minute).
 *   Any console line other than `time ...` / `lftime ...` ends a run in progress (receiver given back, run deferred).
 *   When the time is confirmed the source writes only if it is still the one that may (the selection did not change,
 *   in `auto` still no GPS time and no network): one writer at any moment. Otherwise "RTC left to GPS / NTP".
 *   Typed: `time lf sync [dcf77|eczas] [force]` runs now and always writes; without `force` it is refused while the
 *   receiver is in use, with `force` the receiver is borrowed and given back (never while transmitting).
 *   `lftime sync ...` (m_lftime.c) is the blocking typed form and always borrows.
 * Every RTC write of these sources goes through m_lftime's rtc_set(): tag AA, m_time_source_note(TSRC_DCF77 / TSRC_ECZAS). */
#include "diag.h"
#include "m_audio.h"
#include "m_ifdsp.h"
#include "m_tx.h"
#include "m_gps.h"
#include "m_wlan.h"
#include "m_wlan_app.h"
#include "m_lftime.h"
#include "m_ntp.h"
#include "m_boot.h"                     /* mb_dsp_kept(): no background receiver over a kept IF-DSP program */

#define LF_FIRST_MS     5000            /* selected / enabled -> first run */
#define LF_DEFER_MS     60000           /* receiver in use / not needed now: looked at again */
#define LF_RETRY_MS     900000          /* after a failed run (no signal): 15 min */
#define LF_TMO_DCF_S    300u
#define LF_TMO_ECZ_S    120u

#define lf time_lf_st                   /* (not static: the emulation tests move due_ms, offset 8) */
struct {
    uint8_t  fb_src;                    /* `time lf`: LFT_* used in `auto`, 0 = off */
    uint16_t every_h;
    int64_t  due_ms;
    uint8_t  typed;                     /* the run in progress was typed (`time lf sync`): it always writes */
    uint8_t  waiting;                   /* 1 deferred (receiver in use), 2 not needed (another source is active) */
    uint32_t runs, deferred;
    char     wait_why[56];
    struct { uint8_t have, res; int64_t when_ms; char text[112]; } last[3];
} lf = { .every_h = 24 };

static const char *const NM[3] = { "-", "dcf77", "eczas" };

int m_time_lf_src(void)
{
    if (time_sel == TSEL_DCF77) return LFT_DCF77;
    if (time_sel == TSEL_ECZAS) return LFT_ECZAS;
    if (time_sel == TSEL_AUTO && !time_net_chrony) return lf.fb_src;
    return 0;
}

/* the receiver is in use by the operator: why (0 = idle) */
static const char *busy(void)
{
    uint8_t tmp[RFP_SAVE];
    if (m_tx_active()) return "the transmit module is on";
    if (mb_dsp_kept()) return "an own IF-DSP program is kept for analysis (dsp release)";
    if (lftime_running()) return "lftime is decoding";
    if (mif_is_on()) return "the receiver is on";
    if (audio_is_open()) return "an audio session is open";
    if (rfp_save(tmp) || rfp_active()) return "a band path is up";
    return 0;
}

/* in `auto` the long-wave source is the last in the row: somebody better can set the RTC now -> who */
static const char *better(void)
{
    int w;
    if (time_sel != TSEL_AUTO) return 0;
    w = m_time_writer_now();                    /* the selector's own rule (GPS valid; WLAN link up and the SNTP queries not stopped) */
    return w == TSRC_GPS ? "GPS" : w == TSRC_NTP ? "NTP" : 0;
}

static void result(int src, int res, const char *text)
{
    lf.last[src].have = 1; lf.last[src].res = (uint8_t)res; lf.last[src].when_ms = tk_mono_ms();
    snprintf_(lf.last[src].text, sizeof lf.last[src].text, "%s", text);
}

static int start(int src, int typed, char *why, int cap)
{
    if (lftime_sync_bg(src, src == LFT_DCF77 ? LF_TMO_DCF_S : LF_TMO_ECZ_S, why, cap)) return -1;
    lf.typed = (uint8_t)typed; lf.runs++; lf.waiting = 0;
    return 0;
}

void m_time_lf_selected(void)
{
    if (lftime_sel_run()) { lftime_stop(); log_printf("time: long-wave run ended: the time source was changed"); }
    lf.waiting = 0;
    lf.due_ms = tk_mono_ms() + LF_FIRST_MS;
}

void m_time_lf_poll(void)
{
    int src = m_time_lf_src();
    int64_t now;
    const char *w;
    char why[100];
    if (!src || lftime_sel_run()) return;
    now = tk_mono_ms();
    if (now < lf.due_ms) return;
    if ((w = better()) != 0) {                                  /* auto: not needed at this moment */
        lf.waiting = 2; snprintf_(lf.wait_why, sizeof lf.wait_why, "%s can set the RTC", w);
        lf.due_ms = now + LF_DEFER_MS;
        return;
    }
    if ((w = busy()) != 0) {                                    /* the operator comes first */
        if (lf.waiting != 1) log_printf("time: long-wave run of %s deferred: %s", NM[src], w);
        lf.waiting = 1; lf.deferred++; snprintf_(lf.wait_why, sizeof lf.wait_why, "%s", w);
        lf.due_ms = now + LF_DEFER_MS;
        return;
    }
    if (start(src, 0, why, sizeof why)) {
        result(src, LFT_R_FAILED, why);
        log_printf("time: long-wave run of %s not started: %s", NM[src], why);
        lf.waiting = 0; lf.due_ms = now + LF_RETRY_MS;
    }
}

int m_time_lf_may_write(int src, char *why, int cap)
{
    const char *w;
    if (lf.typed) return 1;                                     /* typed commands always write */
    if (m_time_lf_src() != src) { snprintf_(why, cap, "time confirmed, RTC left alone: the time source was changed"); return 0; }
    if ((w = better()) != 0) { snprintf_(why, cap, "time confirmed, RTC left to %s (time source auto: it can set the RTC now)", w); return 0; }
    return 1;
}

void m_time_lf_done(int src, int res, const char *text)
{
    int64_t now = tk_mono_ms();
    if (src < LFT_DCF77 || src > LFT_ECZAS) return;
    result(src, res, text);
    if (res == LFT_R_OPERATOR) { lf.waiting = 1; lf.deferred++; snprintf_(lf.wait_why, sizeof lf.wait_why, "the console was used"); lf.due_ms = now + LF_DEFER_MS; }
    else if (res == LFT_R_SET || res == LFT_R_LEFT) lf.due_ms = now + (int64_t)lf.every_h * 3600000;
    else lf.due_ms = now + LF_RETRY_MS;
    if (lf.typed) { lf.typed = 0; if (res == LFT_R_OPERATOR) { lf.waiting = 0; lf.due_ms = now + (int64_t)lf.every_h * 3600000; } }
}

int m_time_lf_sel_text(char *b, int cap)
{
    b[0] = 0;
    if (time_sel == TSEL_AUTO && !time_net_chrony && lf.fb_src)
        return snprintf_(b, cap, "; long-wave %s every %u h while neither can and the receiver is idle", NM[lf.fb_src], lf.every_h);
    if (time_sel == TSEL_DCF77 || time_sel == TSEL_ECZAS) return snprintf_(b, cap, ", every %u h", lf.every_h);
    return 0;
}

void m_time_lf_status(int src, char *b, int cap)
{
    static const char *const RES[] = { "RTC set", "ok, RTC left alone", "FAILED (time-out)", "FAILED", "ended by the operator" };
    int n, mine = m_time_lf_src() == src;
    int64_t now = tk_mono_ms();
    if (lftime_sel_run() && lftime_running() == src) n = snprintf_(b, cap, "on demand; a run is in progress (receiver borrowed)");
    else if (!mine) n = snprintf_(b, cap, "on demand; not used by itself (time source %s | time lf %s | time lf sync %s)", NM[src], NM[src], NM[src]);
    else if (lf.waiting == 1) n = snprintf_(b, cap, "on demand; run DEFERRED: %s (looked at again in %u s)", lf.wait_why, lf.due_ms > now ? (uint32_t)((lf.due_ms - now) / 1000) : 0);
    else if (lf.waiting == 2) n = snprintf_(b, cap, "on demand; fallback not needed now: %s", lf.wait_why);
    else n = snprintf_(b, cap, "on demand; next run in %u s", lf.due_ms > now ? (uint32_t)((lf.due_ms - now) / 1000) : 0);
    if (n >= cap) return;
    if (lf.last[src].have) n += snprintf_(b + n, cap - n, "; last run: %s %u s ago: %s", RES[lf.last[src].res], (uint32_t)((now - lf.last[src].when_ms) / 1000), lf.last[src].text);
    else n += snprintf_(b + n, cap - n, "; last run: none");
    /* (an RTC write that was not the last run - a typed `lftime sync`, or a run before a failed one - is in "RTC last set by" / the counts) */

}

static const char *store(void)
{
    char v[24];
    int r;
    if (lf.fb_src) snprintf_(v, sizeof v, "%s,%u", NM[lf.fb_src], lf.every_h); else snprintf_(v, sizeof v, "off,%u", lf.every_h);
    r = wlan_profile_put("time_lf", v);
    return r == 0 ? "stored in \\OPEN705\\WLAN.TXT" : r == 1 ? "not stored: no card" : r == 4 ? "not stored: \\OPEN705\\WLAN.TXT would exceed 1023 bytes" : "not stored: the card cannot be written now";
}

void m_time_lf_cfg(const char *v)               /* time_lf=dcf77,24 | eczas,6 | off,24 */
{
    uint32_t h = 0;
    const char *c = v;
    int src;
    while (*c && *c != ',') c++;
    src = !memcmp(v, "dcf77", 5) && c - v == 5 ? LFT_DCF77 : !memcmp(v, "eczas", 5) && c - v == 5 ? LFT_ECZAS : !memcmp(v, "off", 3) && c - v == 3 ? 0 : -1;
    if (src < 0) return;
    lf.fb_src = (uint8_t)src;
    if (*c == ',') { for (c++; *c >= '0' && *c <= '9' && h < 1000u; c++) h = h * 10u + (uint32_t)(*c - '0'); if (h >= 1u && h <= 168u) lf.every_h = (uint16_t)h; }
    lf.due_ms = tk_mono_ms() + LF_FIRST_MS;
}

static char *word(char **p)
{
    char *s = *p, *e;
    while (*s == ' ') s++;
    if (!*s) { *p = s; return 0; }
    for (e = s; *e && *e != ' '; e++) { }
    if (*e) *e++ = 0;
    *p = e;
    return s;
}
static int lfsrc(const char *s) { return !s ? 0 : streq(s, "dcf77") ? LFT_DCF77 : streq(s, "eczas") ? LFT_ECZAS : 0; }

void m_time_lf_cmd(char *arg)
{
    char *x = word(&arg), *y = word(&arg), *z = word(&arg), t[200];
    uint32_t h = 0;
    int src;
    if (x && streq(x, "sync")) {
        const char *w;
        char why[100];
        int force = (y && streq(y, "force")) || (z && streq(z, "force"));
        src = lfsrc(y);
        if (!src) src = m_time_lf_src() ? m_time_lf_src() : lf.fb_src;
        if (!src || (y && !lfsrc(y) && !streq(y, "force")) || (z && !streq(z, "force"))) { dprintf("time: usage: time lf sync [dcf77|eczas] [force]   (no source selected: name one)"); return; }
        if (lftime_sel_run()) { dprintf("time: a long-wave run is in progress already (time status)"); return; }
        if (m_tx_active()) { dprintf("time: long-wave run REFUSED: the transmit module is on (never while transmitting)"); return; }
        if ((w = busy()) != 0 && !force) {
            dprintf("time: long-wave run REFUSED: %s - the operator comes first (time lf sync %s force borrows the receiver and gives it back)", w, NM[src]);
            return;
        }
        if (lftime_running()) lftime_stop();                    /* (force: a typed `lftime ... start` ends) */
        if (start(src, 1, why, sizeof why)) { result(src, LFT_R_FAILED, why); dprintf("time: long-wave run of %s not started: %s", NM[src], why); return; }
        dprintf("time: long-wave run of %s started%s: the receiver is borrowed, at most %u s; the RTC is set when the time is confirmed (typed: always writes)",
                NM[src], w ? " (forced)" : "", src == LFT_DCF77 ? LF_TMO_DCF_S : LF_TMO_ECZ_S);
        dprintf("time: watch with `time status`; any other command line ends the run");
        return;
    }
    if (x) {
        src = lfsrc(x);
        if ((!src && !streq(x, "off")) || (y && (parse_u32(y, &h) || h < 1u || h > 168u)) || z) {
            dprintf("time: usage: time lf dcf77|eczas|off [<hours 1..168>] | time lf sync [dcf77|eczas] [force]");
            return;
        }
        if (lftime_sel_run() && !lf.typed && time_sel == TSEL_AUTO && src != lf.fb_src) {       /* the fallback's run in progress ends with its source */
            lftime_stop(); log_printf("time: long-wave run ended: the fallback source was changed");
        }
        lf.fb_src = (uint8_t)src;
        if (y) lf.every_h = (uint16_t)h;
        lf.waiting = 0; lf.due_ms = tk_mono_ms() + LF_FIRST_MS;
        dprintf("time: long-wave fallback %s, interval %u h; %s", src ? NM[src] : "off", lf.every_h, store());
    }
    if (lf.fb_src) dprintf("time: lf: in `time source auto` %s sets the RTC every %u h - only while neither GPS nor the network can, and only when the receiver is idle", NM[lf.fb_src], lf.every_h);
    else dprintf("time: lf: off - `time source auto` never uses the long-wave signals (time lf dcf77|eczas [hours] enables one)");
    if (time_sel == TSEL_AUTO && time_net_chrony && lf.fb_src) dprintf("time: lf: NOT used now: `auto chrony` has one writer, the chrony-style client");
    dprintf("time: lf: interval %u h (also for `time source dcf77|eczas`); %u runs, %u times deferred; %s", lf.every_h, lf.runs, lf.deferred, m_time_sel_text(t, sizeof t));
}
