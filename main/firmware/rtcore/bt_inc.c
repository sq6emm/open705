/* open705 product firmware - the HRM1016 Bluetooth driver (M4, docs/M4_PLAN.md WP-C "BT stretch"): main/diag/m_bt.c compiled into
 * this image by inclusion (not copied, not changed; as wlan_inc.c does with main/diag/m_wlan.c), plus the non-blocking layer the main
 * loop needs (bt.h bti_*). diag's driver waits for its replies (bt_up ~0.5 s, bt_req 500 ms, pairing 45 s, all through bg_poll()
 * loops); here the same static parts of the driver are used one step at a time:
 *   - power-up: BTRST low, BTPWS high, 4 ms, SCIF4 (pins function 4), CPU_DEMP high, BTRST high, then the ready frame 15 and the
 *     settings request 18 arrive as events a later pass looks at (diag bt_up / stock states 0..12, its waits are states here);
 *   - the receiver is diag's event parser (on_event) behind our own frame splitter: FE F1 cmd .. FD = a module event, FE FE .. FD
 *     = a frame of the data device (SPP: the stock module carries CI-V this way) -> the session's receive ring, never the log;
 *   - one module request at a time (bti_req), its reply awaited by a later pass; the data channel's bytes go to the SCIF FIFO only
 *     as far as it has room (no wait), a frame only starts while BT_DEMP is high, a module request never splits a data frame.
 * diag's console-over-Bluetooth (bt console) is not part of the product: data frames are never commands here.
 * No rt.h here (the drivers' diag.h comes from rtcore/drvenv, whose include guard DIAG_H keeps main/diag/diag.h out).
 * Emulator-verified only (emu/diag/models/m_bt_model.py = the QEMU model bt_hrm1016.c with its peers); never run on a radio. */
#include "drvenv/diag.h"
#define abort_clear() ((void)0)             /* (diag's console abort: m_bt_cmd only, not used by the product) */
#include "../../diag/m_bt.c"
#include "bt.h"

static void wipe(void *p, int n) { volatile uint8_t *v = p; while (n-- > 0) *v++ = 0; }

/* ---- the data channel rings (bytes as FE FE .. FD frames, both ways) */
#define DRXQ 1024u
#define DTXQ 1024u
static uint8_t drx[DRXQ], dtx[DTXQ];
static uint32_t drx_r, drx_w, dtx_r, dtx_w;
static uint8_t tx_mid;                      /* 1 = a data frame is partly in the FIFO (no module request now) */
static uint32_t n_rx_data, n_tx_data, n_rx_drop;

/* ---- 20261216v07: the module's bytes through a ring filled by the 1 kHz interrupt (tick.c irq_c -> bti_irq). SCIF4 is polled and its
 * receive FIFO holds 16 bytes = 2.1 ms at the module's rate; the module has no flow control, and a main-loop pass is often longer: on
 * the radio (20261216v06) the paired-list record of the Shokz headset lost 11 / 12 of its 37 bytes ("y Sho" / " Sho" for "OpenComm2 by
 * Sho": an overrun, not a parse error - the parser takes the whole frame right). The interrupt empties the FIFO every millisecond; the
 * main loop (bti_pump) empties it too (interrupts off for the read) and takes the bytes from the ring. */
uint32_t irq_save(void);
void irq_restore(uint32_t c);
#define BRXQ 1024u
static volatile uint8_t brx[BRXQ];
static volatile uint32_t brx_r, brx_w, brx_drop, brx_orer;
static void brx_drain(void)                 /* interrupts off (the interrupt itself, or the caller) */
{
    uint32_t n, k;
    if (!bt.up || (REG8(STBCR4) & 0x08u)) return;          /* (SCIF4 clock off: nothing there) */
    n = k = REG16(SC(0x1C)) & 0x1Fu;
    while (k--) {
        uint8_t c = REG8(SC(0x14));
        if (brx_w - brx_r < BRXQ) brx[brx_w++ % BRXQ] = c; else brx_drop++;
    }
    if (n) REG16(SC(0x10)) = (uint16_t)~0x0003u;
    if (REG16(SC(0x24)) & 1u) { REG16(SC(0x24)) = 0; brx_orer++; }      /* ORER: a byte met a full FIFO */
}
void bti_irq(void) { brx_drain(); }
uint32_t bti_rx_overruns(void) { return brx_orer + brx_drop; }

/* ---- receiver state (our splitter; diag's rx_byte would log data frames and feed its console) */
static uint8_t frx[0x94];
static int frx_n = -1;
static uint8_t frx_fe;                      /* FE bytes that opened the frame: 1 module event, 2 data frame */
static uint8_t restarted, lost, req_reply = 0xFF, req_got, pair_res_new;
static int pair_res;
static uint8_t rep[0x94]; static int rep_n;
static void hs_frame(uint8_t cmd, const uint8_t *p, int n);   /* 20261216v05 (below) */

/* ---- power-up in steps */
enum { PW_OFF, PW_RESET, PW_READY, PW_SETTINGS, PW_UP };
static uint8_t pw_st;
static uint32_t pw_t;

static void pins_off(void)
{
    if (bt.up) { bt.up = 0; uart_close(); }
    pin_port(7, 0x0006);
    pin_out(4, 10, 0); pin_out(4, 11, 0);
    pin_in(4, 11); pin_in(4, 10);
    pins_release();
}
void bti_data_reset(void) { drx_r = drx_w; dtx_r = dtx_w; tx_mid = 0; }
static void session_clear(void)
{
    links_clear(); frx_n = -1;
    bti_data_reset();
    req_reply = 0xFF; req_got = 0;
}
int bti_power_step(void)
{
    switch (pw_st) {
    case PW_OFF:
        memset(&bt, 0, sizeof bt);
        session_clear();
        want_a = want_b = 0xFF; got_flag = 0;
        restarted = lost = 0; pair_res_new = 0;
        pin_in(5, 8); pin_in(5, 6);
        pin_out(4, 11, 0); pin_out(4, 10, 1);                       /* reset low, supply on */
        pw_st = PW_RESET; pw_t = ms_now();
        return 0;
    case PW_RESET:
        if (ms_now() - pw_t < 4u) return 0;
        brx_r = brx_w;                                              /* (20261216v07: the ring empty) */
        pin_fn(7, 0x0006, 4);
        uart_open();
        pin_out(5, 7, 1);                                           /* CPU_DEMP high = ready for data [stock] */
        bt.up = 1;
        bt_expect(0x15, 0xFF);
        pin_out(4, 11, 1);                                          /* out of reset: the module boots */
        pw_st = PW_READY; pw_t = ms_now();
        return 0;
    case PW_READY:
        if (!bt.up) { pw_st = PW_OFF; pins_off(); return -1; }
        if (!got_flag) {
            if (ms_now() - pw_t < 1000u) return 0;
            log_printf("bt: no start-up frame FE F1 15 within 1 s (BT_DEMP %d): module silent, powered down", pin_get(5, 8));
            want_a = want_b = 0xFF;
            pins_off(); pw_st = PW_OFF;
            return -1;
        }
        want_a = want_b = 0xFF; got_flag = 0;
        pw_st = PW_SETTINGS; pw_t = ms_now();
        return 0;
    case PW_SETTINGS:
        if (!bt.up) { pw_st = PW_OFF; pins_off(); return -1; }
        if (!bt.asked_settings && ms_now() - pw_t < 300u) return 0;
        if (bt.asked_settings) hs_send();                           /* [stock] answered with the three headset settings */
        pw_st = PW_UP;
        return 1;
    }
    return bt.up ? 1 : -1;
}
void bti_power_off(void)
{
    if (pw_st == PW_OFF && !bt.up) return;
    pins_off();
    bt.radio = 0; session_clear();
    want_a = want_b = 0xFF;
    pw_st = PW_OFF;
}
int bti_up(void) { return pw_st == PW_UP && bt.up; }
int bti_lost(void) { return lost; }
int bti_restarted(void) { int r = restarted; restarted = 0; return r; }

/* ---- receive */
static void on_frame(void)
{
    int n = frx_n;
    frx_n = -1;
    if (frx_fe >= 2) {                                              /* FE FE payload FD: the data device */
        if (n < 1) return;
        if (!bt.datalink || DRXQ - (drx_w - drx_r) < (uint32_t)n + 3u) { n_rx_drop++; return; }
        drx[drx_w++ % DRXQ] = 0xFE; drx[drx_w++ % DRXQ] = 0xFE;
        for (int i = 0; i < n; i++) drx[drx_w++ % DRXQ] = frx[i];
        drx[drx_w++ % DRXQ] = 0xFD;
        n_rx_data++; bt.rx_data++;
        return;
    }
    if (n >= 2 && frx[0] == 0xF1) {
        uint8_t cmd = frx[1];
        int unasked15 = cmd == 0x15 && want_a != 0x15 && want_b != 0x15;
        bt.rx_frames++;
        on_event(cmd, frx + 2, n - 2);                              /* diag's parser: state, pairing, links, list */
        hs_frame(cmd, frx + 2, n - 2);                              /* 20261216v05: the headset's answers */
        if (unasked15) restarted = 1;
        if (cmd == 0x05 && n >= 3) { pair_res = frx[2]; pair_res_new = 1; }
        if (cmd == req_reply && !req_got && (cmd != 0x0C || bt.list_done)) {
            rep_n = n - 2 < (int)sizeof rep ? n - 2 : (int)sizeof rep;
            memcpy(rep, frx + 2, (size_t)rep_n);
            req_got = 1;
        }
    }
}
static void rx_b(uint8_t b)
{
    if (b == 0xFE) {
        if (frx_n == 0 && frx_fe == 1) frx_fe = 2;                  /* the second FE: a data frame */
        else { frx_n = 0; frx_fe = 1; }
        return;
    }
    if (frx_n < 0) return;                                          /* outside a frame: dropped */
    if (b == 0xFD) { on_frame(); return; }
    if (frx_n < (int)sizeof frx - 2) frx[frx_n++] = b; else frx_n = -1;
}
static void tx_pump(void)
{
    while (dtx_r != dtx_w) {
        uint8_t c;
        if (((REG16(SC(0x1C)) >> 8) & 0x1F) >= 16u) return;        /* SCFDR T: the transmit FIFO is full */
        c = dtx[dtx_r % DTXQ];
        if (!tx_mid && !pin_get(5, 8)) return;                      /* [stock] a data frame starts only while BT_DEMP is high */
        REG8(SC(0x0C)) = c;
        dtx_r++;
        tx_mid = c != 0xFD;
    }
}
void bti_pump(void)
{
    uint8_t b[16]; int k;
    if (!bt.up) return;
    if (!pin_drives_high(4, 10) || !pin_drives_high(4, 11) || (REG8(STBCR4) & 0x08u)) {
        bt.up = 0; bt.radio = 0; session_clear();
        pins_release();
        lost = 1; pw_st = PW_OFF;
        log_printf("bt: module supply taken away by another function (rails / fault path): driver off");
        return;
    }
    { uint32_t c = irq_save(); brx_drain(); irq_restore(c); }        /* (20261216v07: the ring; the 1 kHz interrupt fills it too) */
    for (k = 0; k < (int)BRXQ && brx_r != brx_w; k++) rx_b(brx[brx_r++ % BRXQ]);
    (void)b;
    if (bt.up && bt.datalink) tx_pump();
    else if (!bt.datalink) { dtx_r = dtx_w; tx_mid = 0; }
}

/* ---- module requests, one at a time */
int bti_req(uint8_t cmd, const uint8_t *p, int n, uint8_t reply)
{
    int r;
    if (!bt.up) return -2;
    if (tx_mid || dtx_r != dtx_w) return -1;                        /* a data frame is on its way: next pass */
    if (cmd == 0x0C) { bt.list_done = 0; bt.list_n = 0; memset(bt.list, 0, sizeof bt.list); }
    req_reply = reply; req_got = 0; rep_n = 0;
    r = bt_tx(cmd, p, n);                                           /* (FIFO empty here: a few byte times at most) */
    if (r) { req_reply = 0xFF; return -2; }
    return 0;
}
int bti_req_done(void) { if (req_got) { req_reply = 0xFF; return 1; } return 0; }
const uint8_t *bti_reply(int *n) { *n = rep_n; return rep; }
int bti_radio(void) { return bt.up && bt.radio; }
void bti_radio_set(int on) { bt.radio = (uint8_t)(on != 0); if (!on) bt.discoverable = 0; }
int bti_discoverable(void) { return bt.up && bt.discoverable; }
int bti_datalink(void) { return bt.up && bt.datalink; }
int bti_auth(uint8_t *type) { if (bt.up && bt.auth_pending) { *type = bt.auth_type; return 1; } return 0; }
int bti_auth_answer(int accept, const char *pin)
{
    uint8_t p[20]; int n = 1, r;
    if (!bt.auth_pending) return -2;
    p[0] = accept ? 0 : 1;
    if (accept && pin) { int l = (int)strlen(pin); if (l > 16) l = 16; memcpy(p + 1, pin, (size_t)l); n += l; }
    else if (!accept && bt.auth_type == 0) p[n++] = '0';            /* [stock] a PIN refusal carries "0" */
    r = bti_req(0x06, p, n, 0xFF);                                  /* [stock FUN_20016c04] 06 answer [pin, raw]; result 05 later */
    wipe(p, sizeof p);
    if (!r) bt.auth_pending = 0;
    return r;
}
int bti_pair_result(void) { if (!pair_res_new) return -1; pair_res_new = 0; return pair_res; }
const char *bti_info(void) { return bt.info; }
const char *bti_name(void) { return bt.name; }
const char *bti_addr(void) { return bds(bt.bd); }
const char *bti_peer(void) { return bt.data_conn ? bds(bt.data_bd) : "none"; }
int bti_paired(void) { return bt.list_n; }
uint32_t bti_counts(uint32_t *rx_frames, uint32_t *rx_data, uint32_t *tx_data, uint32_t *rx_drop)
{
    *rx_frames = bt.rx_frames; *rx_data = n_rx_data; *tx_data = n_tx_data; *rx_drop = n_rx_drop;
    return bt.tx_frames;
}

/* ---- the data channel: the session's byte pipe */
int bti_read(void *buf, int max)
{
    uint8_t *o = buf; int n = 0;
    while (n < max && drx_r != drx_w) o[n++] = drx[drx_r++ % DRXQ];
    return n;
}
int bti_space(void) { return bt.up && bt.datalink ? (int)(DTXQ - (dtx_w - dtx_r)) : 0; }
int bti_write(const void *buf, int n)
{
    const uint8_t *b = buf; int k = 0, room = bti_space();
    while (k < n && k < room) dtx[dtx_w++ % DTXQ] = b[k++];
    n_tx_data += (uint32_t)k;
    return k;
}

/* ---- 20261216v05: the headset (docs/BT_HEADSET_PLAN.md 6 / 8). Requests as stock / diag build them (M_BT.md 3): 02 00 search,
 * 04 stop, 05 bd cod pair, 07 prof bd tail connect, 08 00 00 bd disconnect, 1A bd / 1B bd audio link, 0E 00 last headset. */
static int8_t conn_res = -1, audio_res = -1; static uint8_t audio_on_res;
static int hs_drop = -1;
static uint8_t hs_hfp;                      /* 20261216v07: 21 / 22 (VGS / VGM) came from the connected headset: they exist only in HFP */
static void hs_frame(uint8_t cmd, const uint8_t *p, int n)            /* (on_frame, after diag's parser) */
{
    uint8_t bd[6]; int k;
    if (cmd == 0x15) hs_hfp = 0;                                      /* (20261216v07: the module (re)started: the profile not known yet; a 16 may come AFTER 21 / 22) */
    if (cmd == 0x07 && n >= 1) conn_res = (int8_t)(p[0] & 0x7F);
    else if ((cmd == 0x1A || cmd == 0x1B) && n >= 1) { audio_res = (int8_t)(p[0] & 0x7F); audio_on_res = cmd == 0x1A; }
    else if (cmd == 0x17 && (k = unesc(bd, p, n, 6)) >= 0 && !memcmp(bd, bt.hs_bd, 6)) { hs_drop = n > k + 1 ? p[k + 1] : 0; hs_hfp = 0; }
    else if ((cmd == 0x21 || cmd == 0x22) && bt.hs_conn) hs_hfp = 1;
}
int bti_hs_search(void)
{
    static const uint8_t z = 0;
    int r;
    if (!bt.up) return -2;
    bt.found_n = 0; memset(bt.found, 0, sizeof bt.found);
    r = bti_req(0x02, &z, 1, 0xFF);
    if (!r) bt.searching = 1;
    return r;
}
int bti_hs_search_stop(void) { int r = bti_req(0x04, 0, 0, 0xFF); if (!r) bt.searching = 0; return r; }
int bti_searching(void) { return bt.up && bt.searching; }
int bti_found_n(void) { return bt.found_n; }
int bti_found(int i, char *name, int cap, uint8_t bd[6], uint8_t cod[3])
{
    if (i < 0 || i >= bt.found_n || !bt.found[i].used) return 0;
    if (name) snprintf_(name, cap, "%s", bt.found[i].name);
    if (bd) memcpy(bd, bt.found[i].bd, 6);
    if (cod) memcpy(cod, bt.found[i].cod, 3);
    return 1;
}
int bti_hs_pair(const uint8_t bd[6], const uint8_t cod[3])
{
    uint8_t p[18]; int n = 0;
    n += esc_put(p + n, bd, 6); n += esc_put(p + n, cod, 3);
    return bti_req(0x05, p, n, 0xFF);
}
int bti_auth_bd(uint8_t bd[6]) { if (!bt.up || !bt.auth_pending) return 0; memcpy(bd, bt.auth_bd, 6); return 1; }
int bti_hs_connect(int prof, const uint8_t bd[6], uint8_t tail)
{
    uint8_t p[16]; int n = 0, r;
    p[n++] = (uint8_t)prof; n += esc_put(p + n, bd, 6); p[n++] = tail;
    conn_res = -1;
    r = bti_req(0x07, p, n, 0xFF);
    return r;
}
int bti_conn_result(void) { int r = conn_res; conn_res = -1; return r; }
int bti_hs_disconnect(const uint8_t bd[6])
{
    uint8_t p[16]; int n = 0;
    p[n++] = 0; p[n++] = 0; n += esc_put(p + n, bd, 6);
    return bti_req(0x08, p, n, 0xFF);
}
int bti_hs_audio(int on, const uint8_t bd[6])
{
    uint8_t p[14]; int n = esc_put(p, bd, 6);
    audio_res = -1;
    return bti_req(on ? 0x1A : 0x1B, p, n, 0xFF);
}
int bti_audio_result(int *on) { int r = audio_res; audio_res = -1; if (on) *on = audio_on_res; return r; }
int bti_hs_last(void) { static const uint8_t z = 0; return bti_req(0x0E, &z, 1, 0x0E); }
int bti_hs_hfp(void) { return bt.up && bt.hs_conn && hs_hfp; }
int bti_hs_conn(uint8_t bd[6]) { if (!bt.up || !bt.hs_conn) return 0; if (bd) memcpy(bd, bt.hs_bd, 6); return 1; }
int bti_hs_drop_reason(void) { int r = hs_drop; hs_drop = -1; return r; }
int bti_paired_rec(int i, char *name, int cap, uint8_t bd[6], int *type)   /* 20261216v07: record i of the module's list (0C), any kind */
{
    if (i < 0 || i >= MAXDEV || i >= bt.list_n || !bt.list[i].used) return 0;
    if (name) snprintf_(name, cap, "%s", bt.list[i].name);
    if (bd) memcpy(bd, bt.list[i].bd, 6);
    if (type) *type = bt.list[i].type;
    return 1;
}
int bti_paired_hs(int i, char *name, int cap, uint8_t bd[6])
{
    for (int k = 0, n = 0; k < MAXDEV && k < bt.list_n; k++) {
        const struct dev *d = &bt.list[k];
        if (!d->used || d->type != 0) continue;                     /* (type 0 = a headset record) */
        if (n++ != i) continue;
        if (name) snprintf_(name, cap, "%s", d->name);
        if (bd) memcpy(bd, d->bd, 6);
        return 1;
    }
    return 0;
}
int bti_reply_bd(int off, uint8_t bd[6]) { return off < rep_n && unesc(bd, rep + off, rep_n - off, 6) > 0; }
