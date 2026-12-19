/* open705 product firmware - the DATV screen (20261219, docs/DATV_VIDEO.md): DVB-S reduced-bandwidth TV received on the dial and its
 * H.264 picture on the LCD. Layout ui/DATV.LAY; the work is in the RT-core (rtcore/datv.c the receiver, rtcore/vplay.c the TS
 * demultiplexer and the decoder coroutine): this file only starts / stops it (api_datv_start / api_datv_stop), shows its state
 * (api_datv_get) and draws the picture (api_datv_draw: the module converts and scales it straight into the back buffer).
 *
 * Entering DATV starts the receiver at the chosen symbol rate and code rate (default 125 kS/s, searched); leaving to a home screen,
 * SCOPE or DIGI stops it (MENU and the frequency entry keep it running). SR / FEC restart the receiver (the player and its decoder
 * stay). INFO shows the transport stream and decoder details over the picture. Not stored: the choice starts at 125 kS/s, auto. */
#include "app.h"
#include "ui.h"

static const uint32_t sr_tab[4] = { 33000u, 66000u, 125000u, 250000u };
static const char *const fec_name[6] = { "1/2", "2/3", "3/4", "5/6", "7/8", "AUTO" };
static int sr_i = 2, fec_i = 5, info_on;
int datv_running;                           /* (tests) */
uint32_t datv_pic_drawn, datv_start_status; /* (tests) */
static struct o705_datv D;
extern int dgv_running;                     /* dgview.c */
static uint32_t d_ms;

static uint32_t h32(uint32_t h, uint32_t v) { return (h ^ v) * 16777619u; }
static const struct o705_datv *st(void)     /* the state, read at most every 100 ms */
{
    uint32_t now = api_time_ms();
    if (now - d_ms >= 100u || !d_ms) { api_datv_get(&D); d_ms = now ? now : 1u; }
    return &D;
}
static void start(void)
{
    datv_start_status = (uint32_t)api_datv_start(sr_tab[sr_i], (unsigned)fec_i);
    datv_running = datv_start_status == O705_OK;
    if (datv_running) dgv_running = 0;         /* (the RT-core stopped the digital-mode decoders: the player has their arena) */
    if (!datv_running) rad_say("DATV: not started (status %u: the receiver must run)", datv_start_status);
    d_ms = 0;
}
static void stop(void) { if (datv_running) api_datv_stop(); datv_running = 0; d_ms = 0; }
static void restart_rx(void)                /* a new symbol rate / code rate: the receiver again, the player kept */
{
    if (!datv_running) { rad_ui_mark(); return; }
    api_datv_stop(); start();
    rad_say("DATV: %u kS/s, FEC %s", sr_tab[sr_i] / 1000u, fec_name[fec_i]);
    rad_ui_mark();
}
void datv_screen(int from, int to)
{
    if (to == SC_DATV && !datv_running) start();
    else if (from == SC_DATV || datv_running) {
        if (datv_running && (to == SC_MAIN || to == SC_ANALOG || to == SC_DUAL || to == SC_SCOPE || to == SC_DIGI || to == SC_DGIMG)) stop();
    }
}
int datv_action(int a, int arg)
{
    switch (a) {
    case A_DATV_SR: sr_i = (sr_i + (arg < 0 ? 3 : 1)) % 4; restart_rx(); return 1;
    case A_DATV_FEC: fec_i = (fec_i + (arg < 0 ? 5 : 1)) % 6; restart_rx(); return 1;
    case A_DATV_INFO: info_on = !info_on; rad_ui_mark(); return 1;
    }
    return 0;
}
static int f10(char *o, int cap, int v) { return snprintf_(o, cap, "%s%d.%d", v < 0 ? "-" : "", (v < 0 ? -v : v) / 10, (v < 0 ? -v : v) % 10); }
int datv_bind(int b, int arg, char *o, int cap)
{
    const struct o705_datv *d = st();
    (void)arg;
    switch (b) {
    case B_DATV_FREQ: { char f[24]; rad_freq_text64(rad_disp_hz(), f, sizeof f); snprintf_(o, cap, "%s", f); return 0; }
    case B_DATV_SVC:
        if (d->service[0]) snprintf_(o, cap, "%s%s%s%s", d->service, d->provider[0] ? " (" : "", d->provider, d->provider[0] ? ")" : "");
        else snprintf_(o, cap, "%s", !datv_running ? "stopped" : d->vpid != 0x1FFFu ? "no service name" : "no programme yet");
        return 0;
    case B_DATV_LOCK:
        snprintf_(o, cap, "%s", !d->rx_on ? "OFF" : (d->lock & 8u) ? "LOCK" : (d->lock & 4u) ? "SYNC" : (d->lock & 2u) ? "CARRIER" : (d->lock & 1u) ? "TIMING" : "NO SIGNAL");
        return (d->lock & 8u) != 0;
    case B_DATV_SR: snprintf_(o, cap, "SR %u", sr_tab[sr_i] / 1000u); return 0;
    case B_DATV_FEC: snprintf_(o, cap, "%s", fec_i == 5 && d->rx_on && (d->lock & 4u) && d->rate < 5 ? fec_name[d->rate] : fec_name[fec_i]); return 0;
    case B_DATV_INFO: snprintf_(o, cap, "%s", info_on ? "INFO*" : "INFO"); return info_on;
    case B_DATV_STAT: {
        int n = snprintf_(o, cap, "%u kS/s %s  MER ", d->symrate / 1000u, fec_name[d->rate < 6 ? d->rate : 5]);
        if (d->mer_db10 >= 0) n += f10(o + n, cap - n, d->mer_db10); else n += snprintf_(o + n, cap - n, "-");
        n += snprintf_(o + n, cap - n, " dB  BER %u.%02u%%  ", d->ber_ppm / 10000u, d->ber_ppm / 100u % 100u);
        if (d->w) {
            n += snprintf_(o + n, cap - n, "%s %ux%u %s  ", d->vtype == 0x1B ? "H.264" : "?", d->w, d->h, d->profile == 66 ? "Base" : d->profile == 77 ? "Main" : d->profile == 100 ? "High" : "");
            n += f10(o + n, cap - n, d->fps10); n += snprintf_(o + n, cap - n, " fps  CPU %u%%", d->cpu_pct);
        } else n += snprintf_(o + n, cap - n, "packets %u", d->packets);
        return 0; }
    }
    return 0;
}
/* the picture: redrawn when a new one is decoded; the reason when there is none; INFO: the details over it */
static void text(struct uiw *w, int y, const char *s) { uf_text(F_SMALL, w->x + 6, w->y + y, ui_pal[K_DIM], UF_BLEND, s); }
void datv_widget(struct uiw *w, int full)
{
    const struct o705_datv *d = st();
    uint32_t h = h32(h32(h32(h32(2166136261u, d->pic_seq), (uint32_t)info_on), (uint32_t)rad_theme), (uint32_t)d->vstate);
    char b[96];
    if (info_on) h = h32(h32(h, d->packets / 50u), d->fps10);
    if (!full && h == w->sig) return;
    w->sig = h;
    if (!rad_view_can) return;
    if (!api_datv_draw(gfx_fb, LCD_W, w->x, w->y, w->w, w->h)) {
        gfx_rect(w->x, w->y, w->w, w->h, ui_pal[K_BG]);
        uf_clip(w->x, w->y, w->x + w->w, w->y + w->h);
        text(w, 20, !datv_running ? "DATV stopped" : d->vstate == O705_DATV_V_LOADING ? "loading the video decoder ..." :
                    d->why[0] ? d->why : !(d->lock & 8u) ? "waiting for a DVB-S signal" : "waiting for H.264 video");
        if (datv_running && !(d->lock & 8u)) { snprintf_(b, sizeof b, "receiver: %u kS/s, FEC %s, on the dial", d->symrate / 1000u, fec_name[fec_i]); text(w, 40, b); }
        uf_clip(0, 0, LCD_W, LCD_H);
    } else datv_pic_drawn++;
    if (info_on) {
        uf_clip(w->x, w->y, w->x + w->w, w->y + w->h);
        snprintf_(b, sizeof b, "video PID %u %s, audio PID %u %s (not played)", d->vpid, d->vtype == 0x1B ? "H.264" : d->vtype == 0x24 ? "H.265" : d->vtype == 0x02 ? "MPEG-2" : "-",
                  d->apid, d->atype == 0x03 || d->atype == 0x04 ? "MP2" : d->atype == 0x0F ? "AAC" : "-");
        text(w, 14, b);
        snprintf_(b, sizeof b, "packets %u, uncorrectable %u, continuity %u, relocks %u", d->packets, d->uncorrectable, d->cc_errors, d->relocks); text(w, 30, b);
        snprintf_(b, sizeof b, "pictures %u, profile %u level %u %s, skip %u, backlog %u%%, dropped %u", d->pics, d->profile, d->level, d->cabac ? "CABAC" : "CAVLC", d->skip_level, d->backlog_pct, d->dropped); text(w, 46, b);
        snprintf_(b, sizeof b, "decoder heap %u of %u kB", d->heap_peak / 1024u, d->heap_total / 1024u); text(w, 62, b);
        uf_clip(0, 0, LCD_W, LCD_H);
    }
}
