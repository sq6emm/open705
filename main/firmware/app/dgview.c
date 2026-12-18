/* open705 product firmware - the DIGI screen (docs/M3_PLAN.md WP1 UI): the decoders of main/firmware/dg (dg.h) on the operator UI.
 *
 * Layout ui/DIGI.LAY: a header (mode, dial, decoder state, UTC + its source), the decode list (W_DECO, newest at the bottom, the
 * WSJT-X columns UTC / dB / DT / Hz / message), a waterfall strip (W_WFALL, 0..4 kHz of the audio pass band, rows from
 * dg_wf_take) and the keys BACK MODE BAND CLR TIME MENU. Entry: M.SCOPE held (input.c) or `tap=screen:DIGI` in any layout.
 * Entering starts the decoder (FT8 by default, the last mode otherwise) with USB and the mode's standard dial on the band shown;
 * MODE = the next mode (FT8 FT4 WSPR JT4 PI4 Q65 CW; CW in CW mode, owner 2026-12-16), BAND = the next band that has a dial for the mode (held: the previous one),
 * CLR = the list emptied, TIME = the time and its source on the message line. Leaving to a home screen or SCOPE stops the decoder;
 * the overlays (MENU, BAND, ...) keep it running. Nothing here touches the RT-core except through radio.c / the API. */
#include "app.h"
#include "ui.h"
#include "dg.h"

#define NL 24                               /* lines kept (the list shows the newest rows= of them) */
#define WFH 64                              /* waterfall rows kept (the strip's height at most) */
static struct dg_line lines[NL];
static int nl;                              /* lines held (oldest first) */
static uint32_t last_seq, clears;
static uint8_t wf[WFH][256];
static int wf_head, wf_n;
static uint32_t wf_rows;
static int dg_mode_cur = DG_FT8;            /* FT8 = the default profile (owner 2026-12-08) */
int dgv_running;                            /* (tests) */
uint32_t dgv_lines_taken, dgv_wf_taken;     /* (tests) */

static const char *const mname[DG_NMODES] = { "OFF", "FT8", "FT4", "WSPR", "JT4", "PI4", "Q65", "CW" };
static uint32_t h32(uint32_t h, uint32_t v) { return (h ^ v) * 16777619u; }

static uint32_t dial_sent;
static void take(void)
{
    struct dg_line b[8]; int n;
    if (dgv_running && rad_hz != dial_sent) { dial_sent = rad_hz; dg_set_dial(rad_hz); }    /* (rf_hz = dial + audio: every tune) */
    while ((n = dg_lines(b, 8, last_seq)) > 0) {
        for (int i = 0; i < n; i++) {
            if (nl == NL) { for (int k = 1; k < NL; k++) lines[k - 1] = lines[k]; nl--; }
            lines[nl++] = b[i]; last_seq = b[i].seq; dgv_lines_taken++;
        }
    }
    while (dg_wf_take(wf[(wf_head + 1) % WFH])) { wf_head = (wf_head + 1) % WFH; if (wf_n < WFH) wf_n++; wf_rows++; dgv_wf_taken++; }
}

static int band_row(void) { return rad_band_of(rad_hz); }
static void tune_dial(int mode, int row)
{
    uint32_t d = row >= 0 ? dg_band_dial(mode, row) : 0;
    if (d) rad_set_freq(d);
}
static void start(void)
{
    rad_mode_set(dg_mode_cur == DG_CW ? MIF_CW : MIF_USB);       /* (owner 2026-12-16: CW in the MODE cycle; CW keeps the dial) */
    tune_dial(dg_mode_cur, band_row() >= 0 ? band_row() : 4);       /* (off band: 40 m) */
    dgv_running = dg_start(dg_mode_cur, dg_mode_cur == DG_Q65 ? 0x10 : 0) == 0;     /* (Q65: 15 s period, submode A) */
    if (dgv_running) { dial_sent = rad_hz; dg_set_dial(rad_hz); }
    if (!dgv_running) rad_say("%s decoder: not started", mname[dg_mode_cur]);
}
void dgv_screen(int from, int to)
{
    if (to == SC_DIGI && !dgv_running) start();
    else if (from == SC_DIGI || dgv_running) {
        if (dgv_running && (to == SC_MAIN || to == SC_ANALOG || to == SC_DUAL || to == SC_SCOPE)) { dg_stop(); dgv_running = 0; }
    }
}

int dgv_action(int a, int arg)
{
    switch (a) {
    case A_DG_MODE:
        dg_mode_cur = dg_mode_cur >= DG_CW ? DG_FT8 : dg_mode_cur + 1;   /* FT8 FT4 WSPR JT4 PI4 Q65 CW */
        if (dgv_running) dg_stop();
        dgv_running = 0; start(); rad_ui_mark();
        return 1;
    case A_DG_BAND: {
        int r = band_row(), dir = arg < 0 ? -1 : 1;
        for (int k = 0; k < RAD_NBAND; k++) {
            r = r < 0 ? (dir > 0 ? 0 : RAD_NBAND - 1) : (r + dir + RAD_NBAND) % RAD_NBAND;
            if (dg_band_dial(dg_mode_cur, r)) { tune_dial(dg_mode_cur, r); break; }
        }
        rad_ui_mark();
        return 1; }
    case A_DG_CLR: nl = 0; clears++; rad_ui_mark(); return 1;
    case A_DG_TIME: {
        struct o705_utc u; static const char *const src[8] = { "none", "RTC", "manual", "decodes", "GPS", "NTP", "DCF77", "e-CzasPL" };   /* (20261218: + NTP, DCF77, e-CzasPL) */
        struct dg_status st;
        dg_status(&st);
        if (api_utc_get(&u)) rad_say("UTC %02u:%02u:%02u.%u, source %s, quality %u, decode offset %d ms", u.unix_s / 3600u % 24u, u.unix_s / 60u % 60u, u.unix_s % 60u,
                                     u.ms / 100u, src[u.source < 8 ? u.source : 0], u.quality, st.time_off_ms);
        else rad_say("UTC unknown: MENU > Time (GPS, NTP, DCF77, e-CzasPL) or the decode servo");
        return 1; }
    default: return 0;
    }
}

int dgv_bind(int b, int arg, char *o, int cap)
{
    struct dg_status st; struct o705_utc u;
    (void)arg;
    take();
    switch (b) {
    case B_DG_MODE: snprintf_(o, cap, "%s", mname[dg_mode_cur]); return dgv_running;
    case B_DG_FREQ: { char f[24]; rad_freq_text(rad_hz, f, sizeof f); snprintf_(o, cap, "%s %s", f, rad_mode == MIF_USB ? "USB" : "(not USB)"); return 0; }
    case B_DG_INFO: {
        static const char *const sn[5] = { "off", "wait IQ", "wait time", "decoding", "FAULT" };
        dg_status(&st);
        if (!dgv_running) snprintf_(o, cap, "stopped");
        else snprintf_(o, cap, "%s  %u lines  skip %u", sn[st.state < 5 ? st.state : 0], st.lines, st.skipped);
        return st.state == DG_ST_FAULT; }
    case B_DG_UTC: {
        static const char *const sc[5] = { "--", "RTC", "MAN", "DEC", "GPS" };
        if (!api_utc_get(&u)) { snprintf_(o, cap, "--:--:-- no time"); return 0; }
        snprintf_(o, cap, "%02u:%02u:%02u %s", u.unix_s / 3600u % 24u, u.unix_s / 60u % 60u, u.unix_s % 60u, sc[u.source < 5 ? u.source : 0]);
        return 0; }
    default: o[0] = 0; return 0;
    }
}

static void row_text(const struct dg_line *l, char *o, int cap)
{
    snprintf_(o, cap, "%02u%02u%02u %3d %c%d.%d %4u  %s", l->utc_s / 3600u % 24u, l->utc_s / 60u % 60u, l->utc_s % 60u, l->snr,
              l->dt_cs < 0 ? '-' : '+', (l->dt_cs < 0 ? -l->dt_cs : l->dt_cs) / 100, (l->dt_cs < 0 ? -l->dt_cs : l->dt_cs) / 10 % 10, l->audio_hz, l->text);
}
static void deco(struct uiw *w, int full)
{
    int rows = w->rows > 0 ? w->rows : 1, rh = w->h / rows, first = nl > rows ? nl - rows : 0;
    uint32_t h = h32(h32(h32(2166136261u, last_seq), clears), (uint32_t)rad_theme);
    char t[80];
    if (!full && h == w->sig) return;
    w->sig = h;
    if (!rad_view_can) return;
    gfx_rect(w->x, w->y, w->w, w->h, ui_pal[K_BG]);
    uf_clip(w->x, w->y, w->x + w->w, w->y + w->h);
    if (!nl) uf_text(F_SMALL, w->x + 6, w->y + rh / 2 + uf_cap(F_SMALL) / 2, ui_pal[K_DIM], UF_BLEND,
                     dgv_running ? "no decodes yet (UTC dB DT Hz message)" : "decoder stopped");
    for (int k = 0; first + k < nl && k < rows; k++) {
        const struct dg_line *l = &lines[first + k];
        int y = w->y + k * rh, cq = l->text[0] == 'C' && l->text[1] == 'Q' && l->text[2] == ' ';
        row_text(l, t, sizeof t);
        if (cq) gfx_rect(w->x, y, w->w, rh - 1, ui_pal[K_SHADE]);
        uf_text(F_SMALL, w->x + 4, y + (rh - uf_cap(F_SMALL)) / 2 + uf_cap(F_SMALL), cq ? ui_pal[K_ACCENT] : ui_pal[K_TEXT], UF_BLEND, t);
        m_radio_sample();
    }
    uf_clip(0, 0, LCD_W, LCD_H);
}
static void wfall(struct uiw *w, int full)
{
    uint32_t h = h32(h32(2166136261u, wf_rows), (uint32_t)rad_theme);
    int n = w->h < WFH ? w->h : WFH;
    if (!full && h == w->sig) return;
    w->sig = h;
    if (!rad_view_can) return;
    for (int r = 0; r < n; r++) {                                   /* newest row on top */
        uint16_t *p = gfx_fb + (w->y + r) * LCD_W + w->x;
        if (r >= wf_n) { for (int x = 0; x < w->w; x++) p[x] = ui_pal[K_WF]; continue; }
        {
            const uint8_t *b = wf[(wf_head - r + WFH) % WFH];
            uint32_t sum = 0; int mean;
            for (int i = 0; i < 256; i++) sum += b[i];
            mean = (int)(sum / 256u);
            for (int x = 0; x < w->w; x++) {
                int v = b[x * 256 / w->w] - mean, a = v <= 0 ? 0 : v * 16 / 50;        /* 25 dB above the row's mean = full */
                p[x] = aa_mix(ui_pal[K_WFHI], ui_pal[K_WF], a > 16 ? 16 : a);
            }
        }
        if (!(r & 7)) m_radio_sample();
    }
    for (int k = 1; k < 8; k++) gfx_rect(w->x + w->w * k / 8, w->y, 1, 3, ui_pal[K_LINE]);   /* 500 Hz ticks */
}
void dgv_widget(struct uiw *w, int full)
{
    take();
    if (w->type == W_DECO) deco(w, full); else wfall(w, full);
}
