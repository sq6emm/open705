/* open705 product firmware - the long-wave time sync as an operator action (20261218, docs/API.md 19): MENU > Time > "DCF77: sync now" /
 * "e-CzasPL: sync now", console `time lf dcf77|eczas|stop`.
 *
 * Start: refused while transmitting, with the receiver off, or while the DIGI screen's decoder runs. The VFO's frequency and mode are
 * kept, the receiver tuned to the carrier - 100 Hz in USB (DCF77 77 400 Hz, e-CzasPL 224 900 Hz: the IQ centre = the dial, the
 * carrier 100 Hz above it, main/digi/INTEGRATION.md 5) and main/firmware/dg/dg_lf.c decodes the IQ stream. The order keeps the band
 * stacks clean: the frequency first (77.4 kHz is in no band), then the mode; back: the mode first, then the frequency.
 * End: the first confirmed fix (dg_lf.c sends TIME_OFFER; the RT-core's selector decides whether it becomes the time), the time-out
 * (DCF77 300 s: two consecutive minutes are needed; e-CzasPL 120 s: three agreeing 3-s frames), a tap on the row again (stop), or:
 *   - any transmit state (ARMED / ON) or a transmit request of the application (tx_start -> ts_tx_guard): stopped and the VFO given
 *     back BEFORE the transmitter is armed (the commands go in order) - the sync never runs while transmitting;
 *   - the operator tuned away (another frequency or mode): stopped, nothing given back (the operator's choice stands);
 *   - the DIGI screen started its decoder (dg_start stops the sync): given back unless the frequency was changed.
 * Not done: an automatic daily sync. */
#include "ui.h"
#include "dg.h"

#define CARRIER_DCF77 77500u
#define CARRIER_ECZAS 225000u
#define LF_OFFSET 100u

static struct {
    uint8_t kind, restore_pend;
    uint32_t t0, limit_ms, dial, saved_hz;
    int saved_mode;
    char fail[2][48];                               /* the last failure per kind ("" after a success) */
    uint32_t starts, done, fails;
} T;

int ts_active(void) { return T.kind; }
static const char *kname(int k) { return k == DG_LF_DCF77 ? "DCF77" : "e-CzasPL"; }
static void restore(void)
{
    if (rad_tx_st == 2) { T.restore_pend = 1; return; }    /* (rad_set_freq refuses while ON: again next pass) */
    T.restore_pend = 0;
    if (rad_mode != T.saved_mode) rad_mode_set(T.saved_mode);
    rad_set_freq(T.saved_hz);
}
static void end(const char *why, int give_back, int failed)
{
    int k = T.kind;
    if (!k) return;
    dg_lf_stop();
    T.kind = 0;
    if (failed) { T.fails++; snprintf_(T.fail[k - 1], sizeof T.fail[0], "%s", why); } else T.fail[k - 1][0] = 0;
    if (give_back) restore();
    rad_say("%s: %s", kname(k), why);
    log_printf("time: %s sync ended: %s%s", kname(k), why, give_back ? " (VFO given back)" : "");
}
int ts_start(int kind)
{
    struct dg_status ds;
    int r;
    if (kind != DG_LF_DCF77 && kind != DG_LF_ECZAS) return -1;
    if (T.kind) end("stopped", 1, 0);
    if (rad_tx_st) { rad_say("%s: not while transmitting", kname(kind)); return -1; }
    if (!rad_on) { rad_say("%s: the receiver is off", kname(kind)); return -1; }
    dg_status(&ds);
    if (ds.mode != DG_OFF) { rad_say("%s: the DIGI decoder runs (leave DIGI first)", kname(kind)); return -1; }
    T.saved_hz = rad_hz; T.saved_mode = rad_mode;
    T.dial = (kind == DG_LF_DCF77 ? CARRIER_DCF77 : CARRIER_ECZAS) - LF_OFFSET;
    if (rad_set_freq(T.dial)) { rad_say("%s: not tuned", kname(kind)); return -1; }
    rad_mode_set(MIF_USB);
    r = dg_lf_start(kind, (float)LF_OFFSET);
    if (r) { T.kind = (uint8_t)kind; end(r == -2 ? "the DIGI decoder runs" : "decoder not started", 1, 1); return -1; }
    T.kind = (uint8_t)kind; T.t0 = ms_now(); T.limit_ms = kind == DG_LF_DCF77 ? 300000u : 120000u; T.starts++;
    rad_say("%s: receiving on %u.%u kHz (up to %u min) ...", kname(kind), T.dial / 1000u, T.dial / 100u % 10u, T.limit_ms / 60000u);
    log_printf("time: %s sync started: %u Hz USB (VFO %u Hz mode %d kept)", kname(kind), T.dial, T.saved_hz, T.saved_mode);
    return 0;
}
void ts_stop(void) { if (T.kind) end("stopped", 1, 1); }
void ts_tx_guard(void) { if (T.kind) end("stopped: transmit", 1, 1); }
void ts_poll(uint32_t now)
{
    struct dg_lf_status s;
    if (T.restore_pend && !T.kind) restore();
    if (!T.kind) return;
    if (rad_tx_st) { end("stopped: transmit", 1, 1); return; }
    if (rad_hz != T.dial || rad_mode != MIF_USB) { end("stopped: tuned away", 0, 1); return; }
    if (!dg_lf_status(&s)) {
        if (s.offered) { char t[40]; snprintf_(t, sizeof t, "time received (%s%d ms)", s.last_err_ms < 0 ? "-" : "+", s.last_err_ms < 0 ? -s.last_err_ms : s.last_err_ms); T.done++; end(t, 1, 0); }
        else end(s.faulted ? "decoder fault" : "stopped (DIGI)", 1, 1);
        return;
    }
    if (s.offered) {
        char t[40];
        snprintf_(t, sizeof t, "time received (%s%d ms)", s.last_err_ms < 0 ? "-" : "+", s.last_err_ms < 0 ? -s.last_err_ms : s.last_err_ms);
        T.done++; end(t, 1, 0);
        return;
    }
    if (now - T.t0 > T.limit_ms) {
        static const char *const st[5] = { "no carrier", "carrier but no second marks", "no frame decoded", "time not confirmed", "?" };
        char t[48];
        snprintf_(t, sizeof t, "no time in %u s (%s)", T.limit_ms / 1000u, st[s.state < 4 ? s.state : 4]);
        end(t, 1, 1);
    }
}
/* the MENU row of a long-wave source: the running sync, else the last failure, else "" (the RT-core's line then) */
int ts_text(int kind, char *o, int cap)
{
    struct dg_lf_status s;
    static const char *const st[5] = { "searching the carrier", "carrier found", "second marks", "time decoded", "confirmed" };
    o[0] = 0;
    if (T.kind == kind && dg_lf_status(&s))
        return snprintf_(o, cap, "receiving %u s: %s, C/N0 %d dB", s.secs, st[s.state < 5 ? s.state : 0], s.cn0_db);
    if ((kind == DG_LF_DCF77 || kind == DG_LF_ECZAS) && T.fail[kind - 1][0]) return snprintf_(o, cap, "%s", T.fail[kind - 1]);
    return 0;
}
int ts_console(const char *a, char *o, int cap)
{
    struct dg_lf_status s;
    int n;
    while (*a == ' ') a++;
    if (streq(a, "dcf77") || streq(a, "eczas")) ts_start(streq(a, "dcf77") ? DG_LF_DCF77 : DG_LF_ECZAS);
    else if (streq(a, "stop")) ts_stop();
    else if (*a && !streq(a, "status")) return snprintf_(o, cap, "time: usage: time lf dcf77|eczas|stop|status");
    dg_lf_status(&s);
    n = snprintf_(o, cap, "time lf: %s, %u starts, %u times received, %u failed", T.kind ? kname(T.kind) : "idle", T.starts, T.done, T.fails);
    if (T.kind) n += snprintf_(o + n, cap - n, "; dial %u Hz, %u s of %u, decoder state %u, C/N0 %d dB-Hz, carrier %s%d.%u Hz, %u sets %u pairs lost, %u restarts, pass %u us max",
                               T.dial, s.secs, T.limit_ms / 1000u, s.state, s.cn0_db, s.freq_err_hz10 < 0 ? "-" : "+",
                               (s.freq_err_hz10 < 0 ? -s.freq_err_hz10 : s.freq_err_hz10) / 10, (s.freq_err_hz10 < 0 ? -s.freq_err_hz10 : s.freq_err_hz10) % 10,
                               s.sets, s.lost, s.restarts, s.step_us_max);
    for (int k = 0; k < 2; k++) if (T.fail[k][0]) n += snprintf_(o + n, cap - n, "; last %s: %s", kname(k + 1), T.fail[k]);
    return n;
}
