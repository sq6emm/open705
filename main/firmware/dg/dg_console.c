/* open705 product firmware - `digi ...` service console (docs/M3_PLAN.md WP3, owner: agent M3-C; main/digi/INTEGRATION.md 7).
 * Called by rtcore/console.c with the arguments after `digi`; returns lines separated by '\n' (each printed as one line).
 *   digi [stat]                 state, mode, UTC source, stream, decoder statistics, CPU
 *   digi <mode> [sub]           ft8 [profile 0..3] | ft4 | wspr | jt4 [A..G] | pi4 | q65 [15|30|60][A..E] | cw [neural|classic]
 *                               | rtty [0..3 +8] | navtex [0|1] | acars | psk31 [0..2] | sstv [16 = LSB] | wefax [0|1 = IOC 288] (20261218, dgx.h)
 *                               | js8 [0..3] | jtty | selcal | ale (20261219: group 3; JS8 / JTTY cores are modules)
 *   digi off                    decoder off, IQ stream closed
 *   digi lines [n]              the newest n (default 10) decoded lines
 *   digi msgs                   (20261218) the NAVTEX message list (id, subject, characters, errors, times seen, age)
 *   digi dial <hz>              the dial the RF frequencies of the lines refer to
 *   digi budget <us>            step budget per pass (>= 1000; adaptive x2 / x4 late in a period)
 *   digi servo on|off           the decode-dt time servo
 *   digi wf on|off              the waterfall
 *   digi inject fault|guard     test hooks: dg_fault() from the main loop / damage the decoder's arena guard */
#include <stdarg.h>
#include <stdint.h>
#include "dg_priv.h"
#include "api.h"

int vsnprintf_(char *b, int cap, const char *fmt, va_list ap);     /* main/bootloader/core/util.c */
int dg_fmt(char *o, int cap, const char *fmt, ...)
{
    va_list ap; int n;
    if (cap <= 0) return 0;
    va_start(ap, fmt); n = vsnprintf_(o, cap, fmt, ap); va_end(ap);
    return n < 0 ? 0 : n >= cap ? cap - 1 : n;
}
const char *dg_u64(uint64_t v, char b[24])                       /* 20261218v30: the dial / rf_hz of a transverter band (above 4.29 GHz) */
{
    char t[24]; int n = 0, k = 0;
    do { t[n++] = (char)('0' + (int)(v % 10u)); v /= 10u; } while (v && n < 23);
    while (n) b[k++] = t[--n];
    b[k] = 0;
    return b;
}
int dgx_fmt(char *o, int cap, const char *fmt, ...)            /* (dgx.h: the own decoders' snprintf) */
{
    va_list ap; int n;
    if (cap <= 0) return 0;
    va_start(ap, fmt); n = vsnprintf_(o, cap, fmt, ap); va_end(ap);
    return n < 0 ? 0 : n >= cap ? cap - 1 : n;
}
static int eq(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }
static const char *word(const char *s, char *w, int cap)        /* next blank-separated word of s into w; returns the rest */
{
    int n = 0;
    while (*s == ' ') s++;
    while (*s && *s != ' ') { if (n < cap - 1) w[n++] = *s; s++; }
    w[n] = 0;
    while (*s == ' ') s++;
    return s;
}
static uint32_t num(const char *s, int *ok)
{
    uint32_t v = 0; *ok = *s != 0;
    for (; *s; s++) { if (*s < '0' || *s > '9') { *ok = 0; return 0; } v = v * 10u + (uint32_t)(*s - '0'); }
    return v;
}
static const char *const st_names[] = { "off", "wait-iq", "wait-time", "run", "fault" };

static int stat(char *o, int cap)
{
    struct dg_status st;
    const digi_pstats_t *ps = dg_g.inited && dg_g.pd ? digi_pdec_stats(dg_g.pd) : 0;
    const struct o705_iqring *r = api_iq_ring();
    int n; char db[24];
    dg_status(&st);
    n = dg_fmt(o, cap, "digi: mode %s sub %u state %s utc source %u lines %u periods %u skipped %u aborted %u damaged %u faults %u\n",
               dg_mode_name(st.mode), st.sub, st.state < 5 ? st_names[st.state] : "?", st.utc_source, st.lines, st.periods, st.skipped,
               st.aborted, st.damaged, st.faults);
    n += dg_fmt(o + n, cap - n, "digi: iq sets %u lost %u epoch %u ring head %u tail %u lost %u; level %d.%u dBFS; dial %s; arena %u K\n",
                st.iq_sets, st.iq_lost, st.iq_epoch, r->head_set, r->tail_set, r->lost_sets, st.level_db10 / 10,
                (unsigned)(st.level_db10 < 0 ? -st.level_db10 : st.level_db10) % 10u, dg_u64(st.dial_hz, db), st.arena_bytes / 1024u);
    if (dg_dec_is(st.mode))                     /* (20261218: dg_dec.c) */
        n += dg_fmt(o + n, cap - n, "digi: decoder cpu %u.%u %% (%u us over %u samples), %u lines\n", dg_dec_cpu_permille() / 10u,
                    dg_dec_cpu_permille() % 10u, dg_dec_us, dg_dec_samples, dg_dec_lines);
    n += dg_fmt(o + n, cap - n, "digi: pass max %u us (all %u), budget %u us, servo %s: %u corrections, last %s%d ms, reinits %u",
                st.step_us_max, dg_g.step_us_max_all, dg_g.budget_us, dg_g.servo_on ? "on" : "off", dg_g.sv_sets, DG_SG(st.time_off_ms), dg_g.reinits);
    if (ps)
        n += dg_fmt(o + n, cap - n, "\ndigi: decoder decoded %u last_us %u max_slice_us %u stack_peak %u time_jumps %u dropped %u last_rc %d queue_dropped %u",
                    ps->decoded, ps->last_us, ps->max_slice_us, ps->stack_peak, ps->time_jumps, ps->dropped_samples, ps->last_rc, dg_g.q->dropped);
    if (dg_g.inited && dg_g.nn) {                    /* (tools/cwnn) the neural CW reader */
        struct cwnn_stat s;
        uint32_t ms = api_time_ms() - dg_nn_ms0;
        dg_nnx->stats(dg_g.nn, &s);
        n += dg_fmt(o + n, cap - n, "\ndigi: cw neural frames %u net %u stations %u (now %u) results %u held %u dropped %u; cpu %u us in %u ms = %u.%u %%",
                    s.frames, s.net_frames, s.stations, s.nst, s.results, s.held_words, s.dropped, dg_nn_us, ms,
                    ms ? (uint32_t)((uint64_t)dg_nn_us / 10u / ms) : 0u, ms ? (uint32_t)((uint64_t)dg_nn_us / ms % 10u) : 0u);
        { uint32_t so, sop, scl; int sm = dg_skim_info(&so, &sop, &scl); n += dg_fmt(o + n, cap - n, "\ndigi: cw skim channels %u of %d (opened %u closed %u)", so, sm, sop, scl); }
    } else if (dg_g.inited && dg_g.cw) n += dg_fmt(o + n, cap - n, "\ndigi: cw classic");
    return n;
}

int dg_console(const char *args, char *o, int cap)
{
    char w[16], w2[16];
    const char *rest = word(args, w, sizeof w);
    int ok, n = 0;
    uint32_t v;
    if (eq(w, "") || eq(w, "stat") || eq(w, "status") || eq(w, "stats")) return stat(o, cap);
    if (eq(w, "off") || eq(w, "stop")) { dg_stop(); return dg_fmt(o, cap, "digi: off"); }
    for (int m = 1; m < DG_NMODES; m++) {
        if (!eq(w, dg_mode_name(m))) continue;
        int sub = 0;
        word(rest, w2, sizeof w2);
        if (m == DG_JT4 && w2[0]) sub = (w2[0] | 0x20) - 'a';
        else if (m == DG_Q65 && w2[0]) {            /* 15a / 30 / 60e ... */
            v = (uint32_t)((w2[0] - '0') * 10 + (w2[1] - '0'));
            sub = v == 15 ? 0x10 : v == 30 ? 0x20 : 0;
            if (w2[2]) sub |= (w2[2] | 0x20) - 'a';
        } else if (m == DG_CW && (eq(w2, "classic") || eq(w2, "neural"))) sub = eq(w2, "classic") ? DG_CW_CLASSIC : DG_CW_NEURAL;
        else if (w2[0]) { v = num(w2, &ok); if (!ok) return dg_fmt(o, cap, "refused: sub '%s'", w2); sub = (int)v; }
        int rc = dg_start(m, sub);
        return dg_fmt(o, cap, rc ? "refused: digi %s sub %d: %d" : "digi: start %s sub %d: %d", dg_mode_name(m), sub, rc);
    }
    if (eq(w, "rows")) {                            /* (20261219) the CW rows, one per signal: digi rows [chars shown, default 60] */
        const struct dg_cwrow *r[DG_CWROWS];
        uint32_t now = api_time_ms();
        int k = dg_cw_rows(r, DG_CWROWS), sh;
        word(rest, w2, sizeof w2);
        v = w2[0] ? num(w2, &ok) : 60u;
        if (!k) return dg_fmt(o, cap, "digi: no cw rows");
        for (int i = 0; i < k; i++) {
            sh = r[i]->len > v ? (int)(r[i]->len - v) : 0;
            n += dg_fmt(o + n, cap - n, "%sdigi: cw row %u %u Hz rf %u %u wpm %s%d dB age %u ms chars %u: %s", i ? "\n" : "", r[i]->id, r[i]->hz,
                        r[i]->rf_hz, r[i]->wpm, DG_SG(r[i]->snr), now - r[i]->last_ms, r[i]->chars, r[i]->text + sh);
        }
        return n;
    }
    if (eq(w, "cwskim")) {                          /* (20261219) the skimmer's cheap channels 0..16 (at the next start) */
        word(rest, w2, sizeof w2); v = num(w2, &ok);
        if (!ok || v > 16u) return dg_fmt(o, cap, "usage: digi cwskim <0..16> (now %u)", dg_cw_skim);
        dg_cw_skim = (uint8_t)v; if (dg_g.mode == DG_CW && dg_g.nn) dg_start(DG_CW, dg_g.sub); return dg_fmt(o, cap, "digi: cw skim channels %u", v);
    }
    if (eq(w, "cwst")) {                            /* (20261219) the neural reader's stations 1..4 */
        word(rest, w2, sizeof w2); v = num(w2, &ok);
        if (!ok || v < 1u || v > CWNN_MAXST) return dg_fmt(o, cap, "usage: digi cwst <1..%u> (now %d)", CWNN_MAXST, dg_cw_stations_max());
        dg_cw_stations((int)v); return dg_fmt(o, cap, "digi: cw stations %u", v);
    }
    if (eq(w, "lines")) {
        struct dg_line l[16];
        word(rest, w2, sizeof w2);
        v = w2[0] ? num(w2, &ok) : 10u;
        if (v > 16u) v = 16u;
        int k = dg_lines(l, (int)v, dg_g.seq > v ? dg_g.seq - v : 0u);
        if (!k) return dg_fmt(o, cap, "digi: no lines");
        for (int i = 0; i < k; i++) {
            int c = l[i].dt_cs < 0 ? -l[i].dt_cs : l[i].dt_cs;
            uint32_t t = l[i].utc_s % 86400u; char rb[24];
            n += dg_fmt(o + n, cap - n, "%sdigi: %u %02u%02u%02u %s %s%d %c%d.%02d %u %s %s", i ? "\n" : "", l[i].seq, t / 3600u, t / 60u % 60u, t % 60u,
                        dg_mode_name(l[i].mode), DG_SG(l[i].snr), l[i].dt_cs < 0 ? '-' : '+', c / 100, c % 100, l[i].audio_hz, dg_u64(l[i].rf_hz, rb), l[i].text);
        }
        return n;
    }
    if (eq(w, "msgs")) return dg_x_msgs(o, cap);                 /* (20261218) the NAVTEX message list */
    if (eq(w, "dial")) { word(rest, w2, sizeof w2); v = num(w2, &ok); if (!ok) return dg_fmt(o, cap, "usage: digi dial <hz>"); dg_set_dial(v); return dg_fmt(o, cap, "digi: dial %u", v); }
    if (eq(w, "budget")) {
        word(rest, w2, sizeof w2); v = num(w2, &ok);
        if (!ok || v < 1000u || v > 100000u) return dg_fmt(o, cap, "usage: digi budget <1000..100000 us> (now %u)", dg_g.budget_us);
        dg_g.budget_us = v; return dg_fmt(o, cap, "digi: budget %u us", v);
    }
    if (eq(w, "servo") || eq(w, "wf")) {
        word(rest, w2, sizeof w2);
        if (!eq(w2, "on") && !eq(w2, "off")) return dg_fmt(o, cap, "usage: digi %s on|off", w);
        if (eq(w, "servo")) dg_servo(eq(w2, "on")); else dg_g.wf_on = eq(w2, "on");
        return dg_fmt(o, cap, "digi: %s %s", w, w2);
    }
    if (eq(w, "inject")) {
        word(rest, w2, sizeof w2);
        if (!dg_g.mode) return dg_fmt(o, cap, "refused: digi is off");
        dg_g.inject = eq(w2, "guard") ? 2u : 1u;
        return dg_fmt(o, cap, "digi: inject %s at the next pass", dg_g.inject == 2u ? "guard" : "fault");
    }
    return dg_fmt(o, cap, "usage: digi [stat] | ft8 [0..3] | ft4 | wspr | jt4 [a..g] | pi4 | q65 [15|30|60][a..e] | cw | rtty [0..3 +8] | navtex [0|1] | acars | psk31 [0..2] | sstv [16] | wefax [0|1] | js8 [0..3] | jtty | selcal | ale | off | lines [n] | msgs |\n"
                          "usage: digi dial <hz> | budget <us> | servo on|off | wf on|off | inject fault|guard");
}
