/* open705 product firmware - the RT-core's side of the API (docs/API.md; PRODUCT_FW_PLAN 2.3 / 2.4): the command rings are
 * emptied here, every command is checked (length, ranges, version) and answered with exactly one ACK on the ring pair it
 * came from; events go to the application's event ring. rtcore_poll() runs in the main loop in M1 (api_cmd() -> ring ->
 * here, same loop: no timing change); from the OSTM tick on, the TX interlocks move into the IRQ without an API change.
 *
 * Rules held here and nowhere negotiable (docs/API.md 3): no message changes the TX ban, the band edges or a protection
 * threshold; TX_ARM / PTT are refused with EDENIED + O705_TXR_BAN while the ban stands (always, in M1); TX_ABORT is never
 * refused; there is no EEPROM, QSPI or charger write message - settings reach the EEPROM only through the store's
 * SETTINGS_PUT path (eepcfg.c). A malformed or unknown message gets its ACK (EINVAL / EUNKNOWN) and nothing else. */
#include "rt.h"
#include "api.h"
#include "lcd.h"
#include "subcpu.h"
#include "tx.h"
#include "ext.h"                            /* M4 */
#include "wlan.h"                           /* M4 WP-C */
#include "bt.h"                             /* M4 BT */
#include "timesrc.h"                        /* 20261218: GPS / NTP / the selector */
#include "spot.h"                           /* 20261218: the spot reporter (PSKReporter / WSPRnet) */
#include "rbn.h"                            /* 20261219: the CW skimmer telnet spot server (rbn.c) */
#include "ota.h"                            /* 20261224: the online update from GitHub Releases (ota.c, docs/OTA.md) */

/* ---- state the tests read */
uint32_t rt_cmds, rt_bad, rt_acks, rt_ev_drops, rt_ring_resets, rt_freq_coalesced;
int rt_peer_major[3] = { O705API_VERSION_MAJOR, O705API_VERSION_MAJOR, O705API_VERSION_MAJOR };     /* major of each port's last HELLO
                                                                                * (M4: [2] = the external session being served, extport.c sets it) */
uint16_t rt_last_ack_status, rt_last_ack_detail;                                /* M4: the last ACK put (extport.c / civ.c) */

static int port_no(const struct api_port *p) { return p == &api_aux ? 1 : p == &api_app ? 0 : 2; }

static int put(struct api_port *p, uint16_t type, const void *payload, uint16_t n)
{
    uint8_t m[O705_MSG_MAX];
    struct o705_hdr *h = (struct o705_hdr *)(void *)m;
    const uint8_t *s = payload;
    h->len = (uint16_t)(sizeof *h + n); h->type = type; h->seq = ++p->seq;
    for (uint16_t i = 0; i < n; i++) m[sizeof *h + i] = s[i];
    if (o705_ring_put(p->ev, m, h->len) != O705_RING_OK) { rt_ev_drops++; return 0; }
    return 1;
}
int rt_event(uint16_t type, const void *payload, uint16_t n) { ext_event(type, payload, n); return put(&api_app, type, payload, n); }   /* M4: + external API sessions */
int rt_app_event(uint16_t type, const void *payload, uint16_t n) { return put(&api_app, type, payload, n); }   /* 20261219v15: the application only (txmicslot) */
static void ack(struct api_port *p, uint32_t seq, int status, int detail)
{
    struct o705_ack a;
    a.seq = seq; a.status = (uint16_t)status; a.detail = (uint16_t)detail;
    put(p, O705_MSG_ACK, &a, sizeof a);
    rt_acks++;
    rt_last_ack_status = (uint16_t)status; rt_last_ack_detail = (uint16_t)detail;  /* M4 */
}

/* ---- start-up facts (EV_BOOT: at start and once more when confirm() has returned) */
extern int sd_cfg_present;
static void boot_info(struct o705_boot *b)
{
    b->confirm_result = (int16_t)bl_confirm_result;
    b->settings_src = (uint8_t)eepcfg_source();
    b->sd = (uint8_t)(sd_mounted ? (sd_cfg_present ? 2 : 1) : 0);      /* 0 no card / not mounted, 1 mounted, 2 mounted + RADIO.CFG */
    b->bl_version = bl_version;
    b->start_ms = ms_now();
    for (int i = 0; i < 32; i++) b->bl_text[i] = bl_text[i];
}
int rtcore_boot_event(void) { struct o705_boot b; boot_info(&b); return rt_event(O705_EV_BOOT, &b, sizeof b); }

/* last start's fault record (no-init area): taken once at start, cleared, sent as EV_FAULT */
static struct o705_fault last_fault;
static int have_fault;
void rt_fault_take(void)
{
    volatile struct fw_crumb *c = FW_CRUMB;
    if (c->magic == FW_CRUMB_MAGIC) {
        have_fault = 1; last_fault.code = (uint16_t)c->kind; last_fault.pc = c->pc; last_fault.addr = c->addr;
        log_printf("boot: the previous start ended in a fault: %s pc=%08x addr=%08x", exc_name((int)c->kind), c->pc, c->addr);
        if (c->kind == EXC_LATE) {            /* (v21) tick.c late_tick */
            volatile uint32_t *h = FW_HANG_PCS;
            log_printf("boot: no watchdog feed for %u ms before the reset, section %u; PCs the tick interrupted: %08x %08x %08x %08x %08x %08x %08x %08x",
                       c->lr, c->step, h[0], h[1], h[2], h[3], h[4], h[5], h[6], h[7]);
        }
        if (c->kind == EXC_STARVE) {          /* (v20) plat.c wdt_feed */
            volatile uint32_t *h = FW_HANG_PCS;
            log_printf("boot: watchdog fed while the 1 kHz interrupt stood still: from %08x, CPSR %08x, GICC RPR %02x HPPIR %03x, section %u; return addresses on the stack: %08x %08x %08x %08x %08x %08x %08x %08x",
                       c->pc, c->lr, c->addr >> 16, c->addr & 0x3FFu, c->step, h[0], h[1], h[2], h[3], h[4], h[5], h[6], h[7]);
        }
        if (c->kind == EXC_IRQSTOP) {         /* (v19) tick.c irq_watch */
            volatile uint32_t *h = FW_HANG_PCS;
            log_printf("boot: the 1 kHz interrupt had stopped (tick_ms %u, last interrupted pc %08x, section %u): CPSR %08x GICC PMR %02x RPR %02x HPPIR %03x, GICD CTLR %x, OSTM0 word enable %08x pending %08x active %08x, OSTM0 TE %x",
                       c->lr, c->pc, c->step, h[0], h[1], h[2], h[3], c->addr, h[4], h[5], h[6], h[7]);
        }
        if (c->kind == EXC_HANG) {           /* 20261218: the hang detector's samples (build/fw/fw.sym: the function) */
            volatile uint32_t *h = FW_HANG_PCS;
            log_printf("boot: main loop hung for %u s in profile section %u; PCs the tick interrupted: %08x %08x %08x %08x %08x %08x %08x %08x",
                       HANG_MS / 1000u, c->step, h[0], h[1], h[2], h[3], h[4], h[5], h[6], h[7]);
        }
    }
    c->magic = 0;
}

const char *rt_version(void) { return "fw " FW_VERSION " " FW_BUILD_ID; }


/* ---- commands */
struct cmd { const uint8_t *p; uint16_t n; uint32_t seq; struct api_port *port; int detail; };
typedef int (*handler)(struct cmd *c);

static int h_hello(struct cmd *c)
{
    const struct o705_hello *h = (const void *)c->p;
    struct o705_hello me = { O705API_VERSION, 1, { 0 } };
    const char *v = rt_version();
    for (int i = 0; i < 31 && v[i]; i++) me.build[i] = v[i];
    rt_peer_major[port_no(c->port)] = h->api_version >> 8;
    put(c->port, O705_EV_HELLO, &me, sizeof me);
    return (h->api_version >> 8) == O705API_VERSION_MAJOR ? O705_OK : O705_EVERSION;
}
static int h_caps(struct cmd *c)
{
    struct o705_caps k;
    k.rx_lo_hz = RX_HZ_MIN; k.rx_hi_hz = RX_HZ_MAX;
    k.flags = O705_CAP_RX | (eepcfg_active() ? O705_CAP_EEPCFG : 0u) | O705_CAP_SCOPE | O705_CAP_PANEL | O705_CAP_CW | (TX_BUILD ? O705_CAP_TX : 0u)
            | (rx_caps_bits() >= 0 && (rx_caps_bits() & 0x80) ? O705_CAP_STONE : 0u)    /* (STONE: known once RX runs: ask CAPS again) */
            | iq_cap_flags();                                                       /* M3: O705_CAP_IQ (rtcore/iq.c) */
    k.api_version = O705API_VERSION; k.n_streams = 1; k.rsv = 0;
    put(c->port, O705_EV_CAPS, &k, sizeof k);
    return O705_OK;
}
static int h_ping(struct cmd *c) { (void)c; return O705_OK; }
static int h_lcd_flip(struct cmd *c)
{
    const struct o705_lcd_flip *f = (const void *)c->p;
    const uint32_t *src; uint32_t *dst;
    if (!f->w || !f->h || f->x >= O705_LCD_W || f->y >= O705_LCD_H || f->w > O705_LCD_W - f->x || f->h > O705_LCD_H - f->y) return O705_EINVAL;
    if (!hmi_lcd_ok) return O705_EIO;
    for (unsigned y = f->y; y < (unsigned)f->y + f->h; y++) {
        unsigned x0 = f->x & ~1u, x1 = ((unsigned)f->x + f->w + 1u) & ~1u;             /* whole 32-bit words: 2 pixels */
        if (x1 > O705_LCD_W) x1 = O705_LCD_W;
        src = (const uint32_t *)(O705_LCD_BACK + (y * O705_LCD_W + x0) * 2u);
        dst = (uint32_t *)(LCD_FB_ADDR + (y * O705_LCD_W + x0) * 2u);
        for (unsigned i = 0; i < (x1 - x0) / 2u; i++) dst[i] = src[i];
    }
    if (((f->y + f->h) & 15u) == 0) wdt_feed();
    return O705_OK;
}
static int h_backlight(struct cmd *c)
{
    const struct o705_set_u8 *v = (const void *)c->p;
    if (v->v > 100) return O705_EINVAL;
    if (!hmi_sub_ok) return O705_EIO;
    tx_bl_level = v->v ? v->v : 1;
    return sub_backlight(v->v ? v->v : 1) == SUB_OK ? O705_OK : O705_EIO;          /* (0 would be dark: the lowest level is 1) */
}
static int h_led(struct cmd *c)
{
    const struct o705_led *l = (const void *)c->p;
    if (l->on > 1) return O705_EINVAL;
    if (l->id != 0) return O705_ERANGE;                                             /* only the green power LED in M1 */
    led_set(l->on);
    return O705_OK;
}
static int h_reboot_bl(struct cmd *c)
{
    ack(c->port, c->seq, O705_OK, 0);
    state_flush();                                  /* 20261221v85: the operating state + every pending setting written first (power.c) */
    log_printf("REBOOT_BL: watchdog reset into the bootloader (POWER held 2 s: restart)");
    safe_state();
    plat_reset();
    return -1;                                                                      /* (not reached) */
}
static int h_tx(struct cmd *c)                                                    /* M2: rtcore/tx.c (TX_BUILD=0: the M1 refusals, BAN) */
{
    const struct o705_hdr *h = (const void *)(c->p - sizeof(struct o705_hdr));
    int r = ext_tx_gate(c->port, h->type, c->p, &c->detail);                     /* M4: TX ownership (every port, the app's too) */
    if (r >= 0) return r;
    r = tx_command(h->type, c->p, c->n, &c->detail);
    ext_tx_note(c->port, h->type, c->p, r);
    return r;
}
static int h_stream_open(struct cmd *c)
{
    const struct o705_stream_open *s = (const void *)c->p;
    if (s->kind < O705_STREAM_SCOPE || s->kind > O705_STREAM_TX_AUDIO) return O705_EINVAL;
    if (s->kind == O705_STREAM_SCOPE) { int r = tx_rx_busy() ? O705_ESTATE : rx_scope_open(s); tx_rx_note(O705_MSG_STREAM_OPEN, c->p, r); return r; }                     /* M1.5 */
    if (s->kind == O705_STREAM_IQ) return tx_rx_busy() ? O705_ESTATE : iq_open(s);                   /* M3: rtcore/iq.c */
    if (s->kind == O705_STREAM_TX_AUDIO) { int txa_open(const struct o705_stream_open *o); return txa_open(s); }   /* 20261218 (API 0.9 addition): rtcore/txa.c */
    return rx_running() ? O705_ENOTIMPL : O705_ESTATE;
}
int rt_setting_get(struct o705_setting *sp)            /* 20261223v04: SETTINGS_GET without the port (CI-V 1A 05 reads too): sp->kv "key" -> "key=value" */
{
    struct o705_setting s;
    struct o705_setting *q = sp;
    int r;
    for (int i = 0; i < O705_SETTING_MAX; i++) s.kv[i] = q->kv[i];
    if (s.kv[O705_SETTING_MAX - 1]) return O705_EINVAL;                             /* not NUL terminated */
    if (tx_setting(s.kv, 0, s.kv, O705_SETTING_MAX) > 0) { *sp = s; return O705_OK; }
    if (rx_setting(s.kv, 0, s.kv, O705_SETTING_MAX) > 0) { *sp = s; return O705_OK; }   /* v21: rxeq */
    if (vfo_setting(s.kv, 0, s.kv, O705_SETTING_MAX) > 0) { *sp = s; return O705_OK; }  /* 0.9: "vfo" (read only) */
    if (memch_setting(s.kv, 0, s.kv, O705_SETTING_MAX) > 0) { *sp = s; return O705_OK; }   /* 20261225: mem<NN> / memsel / memstat (memch.c) */
    if (civ_cfg_get(s.kv, O705_SETTING_MAX)) { *sp = s; return O705_OK; }        /* 20261223v04: civaddr / civtrv / civecho / btecho / civxvrf (civ.c, the live values) */
    if (wlancfg_get(s.kv, O705_SETTING_MAX) || btcfg_get(s.kv, O705_SETTING_MAX) || utc_cfg_get(s.kv, O705_SETTING_MAX) || spot_cfg_get(s.kv, O705_SETTING_MAX) || ota_get(s.kv, O705_SETTING_MAX) || rec_get(s.kv, O705_SETTING_MAX)) {   /* (20261224: otalist, otarel<n>, otastat .. live) */     /* (20261218: timestat .., spotstat) M4: wlanpass / btpin masked "***", wlanstat / btstat live */
        s.kv[O705_SETTING_MAX - 1] = 0; *sp = s; return O705_OK;
    }
    r = eepcfg_get(&s);
    if (r == O705_OK) *sp = s;
    return r;
}
static int h_settings_get(struct cmd *c)
{
    struct o705_setting s; int r;
    memcpy(&s, c->p, sizeof s);
    r = rt_setting_get(&s);
    if (r == O705_OK) put(c->port, O705_EV_SETTING, &s, sizeof s);
    return r;
}
int rt_setting_put(const char *kv, int *detail)        /* 20261223v04: SETTINGS_PUT without the port (CI-V 1A 05 writes too); kv = O705_SETTING_MAX bytes */
{
    const struct o705_setting *q = (const void *)kv;
    int cv = q->kv[O705_SETTING_MAX - 1] ? 0 : civ_cfg_check(q->kv);               /* 20261223v04: the CI-V keys (stored, civ.c) */
    if (cv < 0) return -cv;
    if (cv) { int r0 = eepcfg_put(q->kv, detail); civ_cfg_load(); return r0; }
    char tb[8]; int t = q->kv[O705_SETTING_MAX - 1] ? 0 : tx_setting(q->kv, 1, tb, sizeof tb);      /* M2: txenable / txtimeout (RT-core, RAM only) */
    if (t) return t > 0 ? O705_OK : -t;
    t = q->kv[O705_SETTING_MAX - 1] ? 0 : rx_setting(q->kv, 1, tb, sizeof tb);       /* v21: rxeq (RT-core, RAM only; the application stores eqrx*) */
    if (t) return t > 0 ? O705_OK : -t;
    t = q->kv[O705_SETTING_MAX - 1] ? 0 : vfo_setting(q->kv, 1, tb, sizeof tb);      /* 0.9: "vfo" is read only (EDENIED) */
    if (t) return t > 0 ? O705_OK : -t;
    t = q->kv[O705_SETTING_MAX - 1] ? 0 : memch_setting(q->kv, 1, tb, sizeof tb);    /* 20261225: the memory channels (RAM + MEMORY.CSV, never the store) */
    if (t) return t > 0 ? O705_OK : -t;
    t = q->kv[O705_SETTING_MAX - 1] ? 0 : ota_put(q->kv);                           /* 20261224: otacheck / otapick / otavar / otaget (actions, RAM; nothing stored) */
    if (t) return t > 0 ? O705_OK : -t;
    t = q->kv[O705_SETTING_MAX - 1] ? 0 : rec_put(q->kv);                           /* 20261225 (issue 7): rec / play / reclist actions; recsplit / rectx stored */
    if (t == 2) { int r0 = eepcfg_put(q->kv, detail); rec_cfg_load(); return r0; }
    if (t) return t > 0 ? O705_OK : -t;
    int sd = q->kv[O705_SETTING_MAX - 1] ? 0 : tx_send_check(q->kv);               /* 20261218v29: sendout / sendin / txdelayhf .. txdelay430 (stored) */
    if (sd < 0) return -sd;
    if (sd) { int r0 = eepcfg_put(q->kv, detail); tx_send_load(); return r0; }
    int mg = q->kv[O705_SETTING_MAX - 1] ? 0 : tx_mic_check(q->kv);                /* 20261219v15: micssb .. micbtfm, the MIC gain slots (stored) */
    if (mg < 0) return -mg;
    if (mg) { int r0 = eepcfg_put(q->kv, detail); tx_mic_load(); return r0; }
    int net = wlancfg_check(q->kv), bt = net ? 0 : btcfg_check(q->kv);             /* M4: MENU > WLAN / Bluetooth keys (checked first) */
    if (net < 0) return -net;
    if (net == 2) return wlansvc_scan_start();          /* 20261216v04: wlanscan=1 - an action, not stored */
    if (bt < 0) return -bt;
    if (bt == 2) return btsvc_hs_action(q->kv);         /* 20261216v05: bthsscan / bthspick / bthsconn / bthsdisc - actions, not stored */
    int tm = net || bt || q->kv[O705_SETTING_MAX - 1] ? 0 : utc_cfg_check(q->kv);  /* 20261218: timesrc / ntpsrv / gpson (stored), ntpsync=1 (action) */
    if (tm < 0) return -tm;
    if (tm == 2) return utc_cfg_action(q->kv);
    int sp = net || bt || tm || q->kv[O705_SETTING_MAX - 1] ? 0 : spot_cfg_check(q->kv);     /* 20261218: mycall / mygrid / pskrep / wsprnet (stored) */
    if (sp < 0) return -sp;
    int rb = net || bt || tm || sp || q->kv[O705_SETTING_MAX - 1] ? 0 : rbn_cfg_check(q->kv);     /* 20261219: rbnfeed / rbnport (stored) */
    if (rb < 0) return -rb;
    char nk[O705_SETTING_MAX];
    if (sp) { memcpy(nk, q->kv, sizeof nk); spot_cfg_norm(nk); }  /* (stored as used: the call in capitals, the locator AA00aa) */
    int r = eepcfg_put(sp ? nk : q->kv, detail);
    if (tm) utc_cfg_load();
    if (sp) spot_cfg_load();
    if (rb) rbn_cfg_load();
    if (net) { wlancfg_load(); wlansvc_apply(); }       /* (whatever the commit did - EBUSY / EIO keep it in RAM - what the store holds now is used) */
    if (bt) { btcfg_load(); btsvc_apply(); }
    if (r == O705_OK && q->kv[0] == 'w' && q->kv[1] == 'i' && q->kv[2] == 'd' && q->kv[3] == 'e' && q->kv[4] == 's' && q->kv[5] == 'p' && q->kv[6] == 'a' && q->kv[7] == 'n' && q->kv[8] == '=') { extern int rx_wide_ok; rx_wide_ok = q->kv[9] == '1'; }   /* v08 */
    if (r == O705_OK && q->kv[0] == 'd' && q->kv[1] == 'i' && q->kv[2] == 'a' && q->kv[3] == 'l' && q->kv[4] == 'd' && q->kv[5] == 'i' && q->kv[6] == 'v' && q->kv[7] == '=') input_dialdiv_set(q->kv[8] - '0');   /* the RT-core's key: the main dial */
    if (r == O705_OK && q->kv[0] == 'm' && q->kv[1] == 'i' && q->kv[2] == 'c' && q->kv[3] == 'u' && q->kv[4] == 'd' && q->kv[5] == '=') { extern void mickey_cfg(const char *v); mickey_cfg(q->kv + 6); }   /* 20261225: HM-243 UP/DN speed */
    return r;
}
static int h_settings_put(struct cmd *c) { return rt_setting_put((const char *)c->p, &c->detail); }
static int h_notimpl(struct cmd *c) { (void)c; return O705_ENOTIMPL; }
static int h_power_off(struct cmd *c)
{
    ack(c->port, c->seq, O705_OK, 0);
    power_off(c->port == &api_aux ? "POWER_OFF (aux client)" : "POWER_OFF (application: POWER held 2 s)");
    return -1;                                                                      /* (not reached) */
}
static int h_stream_close(struct cmd *c)
{
    const struct o705_set_u8 *v = (const void *)c->p;
    if (v->v == O705_RING_IQ) return iq_close();                                                     /* M3 */
    if (v->v == O705_RING_TXA) { int txa_close(void); return txa_close(); }                           /* 20261218 (API 0.9 addition) */
    if (v->v != O705_RING_SCOPE) return O705_EINVAL;
    tx_rx_note(O705_MSG_STREAM_CLOSE, c->p, O705_OK);
    return tx_rx_busy() ? O705_OK : rx_scope_close();
}
static int h_scope_cfg(struct cmd *c) { return rx_scope_cfg((const void *)c->p); }
static int h_time_set(struct cmd *c) { return utc_set((const void *)c->p); }                        /* M3 */
static int h_time_offer(struct cmd *c) { return utc_offer_msg((const void *)c->p); }                 /* 0.9: DCF77 / e-CzasPL from the application */
static int h_img_save(struct cmd *c) { return imgsave_cmd((const void *)c->p); }                     /* 20261218: rtcore/imgsave.c */
static int h_set_cw(struct cmd *c) { return cw_set((const void *)c->p); }
/* 20261220: the accelerometer (rtcore/accel.c) and the GPS screen's hold (rtcore/gps_inc.c): the answer goes to the port that asked */
int accel_command(int who, uint8_t op); void api_accel_get(struct o705_accel *a);
int gnss_command(int who, uint8_t op); void api_gnss_get(struct o705_gnss *g);
static int h_accel(struct cmd *c)
{
    struct o705_accel a;
    int r = accel_command(c->port == &api_app ? 0 : 2, c->p[0]);
    if (r == O705_EINVAL) return r;
    api_accel_get(&a); put(c->port, O705_EV_ACCEL, &a, sizeof a);
    return r;
}
static int h_gnss(struct cmd *c)
{
    struct o705_gnss g;
    int r = gnss_command(c->port == &api_app ? 0 : 1, c->p[0]);
    if (r == O705_EINVAL) return r;
    api_gnss_get(&g); put(c->port, O705_EV_GNSS, &g, sizeof g);
    return r;
}

/* receiver commands: rx.c */
static int h_rx(struct cmd *c);
static int h_vfo(struct cmd *c);

static const struct { uint16_t type, len; handler fn; } table[] = {
    { O705_MSG_HELLO, sizeof(struct o705_hello), h_hello },
    { O705_MSG_CAPS_GET, 0, h_caps },
    { O705_MSG_LEASE, sizeof(struct o705_lease), h_notimpl },                       /* M4 (in-chip: the permanent local lease) */
    { O705_MSG_PING, 0, h_ping },
    { O705_MSG_SET_FREQ, sizeof(struct o705_set_freq), h_rx },
    { O705_MSG_SET_MODE, sizeof(struct o705_set_mode), h_rx },
    { O705_MSG_SET_PBT, sizeof(struct o705_set_pbt), h_rx },
    { O705_MSG_SET_AGC, 4, h_rx }, { O705_MSG_SET_NB, 4, h_rx }, { O705_MSG_SET_NR, 4, h_rx }, { O705_MSG_SET_ATT, 4, h_rx },
    { O705_MSG_SET_PREAMP, 4, h_rx }, { O705_MSG_SET_SQL, 4, h_rx }, { O705_MSG_SET_AF, 4, h_rx }, { O705_MSG_SET_RF, 4, h_rx },
    { O705_MSG_SET_MUTE, 4, h_rx },
    { O705_MSG_RX_START, 0, h_rx }, { O705_MSG_RX_STOP, 0, h_rx },
    { O705_MSG_STREAM_OPEN, sizeof(struct o705_stream_open), h_stream_open },
    { O705_MSG_STREAM_CLOSE, 4, h_stream_close },
    { O705_MSG_SCOPE_CFG, sizeof(struct o705_scope_cfg), h_scope_cfg },
    { O705_MSG_SET_CW, sizeof(struct o705_cw), h_set_cw },
    { O705_MSG_VFO_OP, sizeof(struct o705_vfo_op), h_vfo },                        /* 0.9 */
    { O705_MSG_TX_ARM, sizeof(struct o705_tx_arm), h_tx },
    { O705_MSG_PTT, sizeof(struct o705_ptt), h_tx },
    { O705_MSG_TX_HEARTBEAT, 0, h_tx },
    { O705_MSG_TX_ABORT, 0, h_tx },
    { O705_MSG_LCD_FLIP, sizeof(struct o705_lcd_flip), h_lcd_flip },
    { O705_MSG_BACKLIGHT, 4, h_backlight },
    { O705_MSG_LED, sizeof(struct o705_led), h_led },
    { O705_MSG_BEEP, sizeof(struct o705_beep), h_notimpl },
    { O705_MSG_ACCEL, sizeof(struct o705_set_u8), h_accel },                       /* 20261220: rtcore/accel.c */
    { O705_MSG_GNSS, sizeof(struct o705_set_u8), h_gnss },                         /* 20261220: rtcore/gps_inc.c */
    { O705_MSG_POWER_OFF, 0, h_power_off },                                         /* v08: deep standby (no charger manager yet) */
    { O705_MSG_REBOOT_BL, 0, h_reboot_bl },
    { O705_MSG_TIME_SET, sizeof(struct o705_time), h_time_set },                                    /* M3: rtcore/utc.c */
    { O705_MSG_TIME_OFFER, sizeof(struct o705_time_offer), h_time_offer },                          /* 0.9: rtcore/utc.c */
    { O705_MSG_IMG_SAVE, sizeof(struct o705_img_save), h_img_save },                                /* 20261218: rtcore/imgsave.c */
    { O705_MSG_SETTINGS_GET, sizeof(struct o705_setting), h_settings_get },
    { O705_MSG_SETTINGS_PUT, sizeof(struct o705_setting), h_settings_put },
    { O705_MSG_SETTINGS_EXPORT, sizeof(struct o705_path), h_notimpl },
    { O705_MSG_SETTINGS_IMPORT, sizeof(struct o705_path), h_notimpl },
    { O705_MSG_SUB_UPDATE, sizeof(struct o705_sub_update), h_notimpl },
};
#define NCMD (sizeof table / sizeof table[0])

static int h_rx(struct cmd *c)
{
    const struct o705_hdr *h = (const void *)(c->p - sizeof(struct o705_hdr));
    int r;
    if (tx_rx_busy()) {                                                             /* M2: the transmitter holds the IF-DSP / RF path */
        if (h->type != O705_MSG_RX_STOP) { c->detail = O705_TXR_STATE; return O705_ESTATE; }
        { int d = 0; tx_command(O705_MSG_TX_ABORT, 0, 0, &d); }       /* RX_STOP: the transmitter gives everything back first */
    }
    if (h->type == O705_MSG_RX_START || h->type == O705_MSG_RX_STOP) vfo_xfc_drop();   /* 0.9: a held XFC never outlives the receiver */
    if (vfo_owns(h->type, c->p)) return vfo_command(h->type, c->p, c->n, &c->detail);   /* 0.9: the unselected VFO (rtcore/vfo.c) */
    r = rx_command(h->type, c->p, c->n, &c->detail);
    tx_rx_note(h->type, c->p, r);
    return r;
}
static int h_vfo(struct cmd *c)                                                   /* 0.9: VFO_OP (rtcore/vfo.c) */
{
    const struct o705_vfo_op *o = (const void *)c->p;
    if (tx_rx_busy() && o->op != O705_VOP_XFC) { c->detail = O705_TXR_STATE; return O705_ESTATE; }   /* (no TX frequency change while keyed; XFC: after the un-key) */
    return vfo_command(O705_MSG_VFO_OP, c->p, c->n, &c->detail);
}

static void one(struct api_port *p, const uint8_t *m, int n)
{
    const struct o705_hdr *h = (const void *)m;
    struct cmd c;
    unsigned i;
    int st;
    rt_cmds++;
    if (n == O705_RING_BADLEN) { rt_bad++; ack(p, h->seq, O705_EINVAL, 0); return; }
    for (i = 0; i < NCMD && table[i].type != h->type; i++) { }
    if (i == NCMD) { rt_bad++; ack(p, h->seq, O705_EUNKNOWN, 0); return; }
    if (h->len != sizeof *h + table[i].len) { rt_bad++; ack(p, h->seq, O705_EINVAL, 0); return; }
    if (rt_peer_major[port_no(p)] != O705API_VERSION_MAJOR && h->type != O705_MSG_HELLO && h->type != O705_MSG_CAPS_GET) {
        ack(p, h->seq, O705_EVERSION, 0); return;
    }
    c.p = m + sizeof *h; c.n = table[i].len; c.seq = h->seq; c.port = p; c.detail = 0;
    st = table[i].fn(&c);
    if (st >= 0) ack(p, h->seq, st, c.detail);
}
void rt_dispatch(struct api_port *p, const uint8_t *m, int n) { one(p, m, n); }  /* M4: extport.c (an external session's message) */

/* one port: at most `max` commands per pass (a full ring is emptied over a few passes, the main loop keeps running) */
static void port_poll(struct api_port *p, int max)
{
    uint8_t m[O705_MSG_MAX];
    int n, tuned = 0;
    if (!o705_ring_ok(p->cmd) || !o705_ring_ok(p->ev)) {           /* a damaged ring header (never by our own code): set up again */
        rt_ring_resets++;
        log_printf("api: %s ring header damaged: set up again (commands in it are lost)", p == &api_aux ? "aux" : "app");
        o705_ring_init(p->cmd, O705_CMD_SLOTS, O705_MSG_MAX); o705_ring_init(p->ev, O705_EV_SLOTS, O705_MSG_MAX);
        return;
    }
    while (max-- > 0 && O705_EV_SLOTS - o705_ring_used(p->ev) >= 2) {   /* room for an ACK + an answer */
        if (tuned) { const struct o705_hdr *nx = o705_ring_peek(p->cmd); if (nx && nx->type == O705_MSG_SET_FREQ) break; }   /* (one retune a pass: the next one next pass) */
        if ((n = o705_ring_get(p->cmd, m, sizeof m)) == 0 || n == O705_RING_BAD) break;
        {   /* 20261219: tune requests coalesced - a SET_FREQ (VFO A, a receivable frequency) followed by another one is answered OK and
             * not applied: only the newest is tuned (a fast dial never queues retunes behind one another) */
            const struct o705_hdr *h = (const void *)m, *nx;
            const struct o705_set_freq *f = (const void *)(m + sizeof *h);
            if (n == (int)(sizeof *h + sizeof *f) && h->type == O705_MSG_SET_FREQ && f->vfo == 0 && o705_rx_ok(f->hz) && rt_peer_major[port_no(p)] == O705API_VERSION_MAJOR
                && (nx = o705_ring_peek(p->cmd)) != 0 && nx->type == O705_MSG_SET_FREQ && nx->len == h->len && ((const uint8_t *)(nx + 1))[0] == 0) {
                rt_cmds++; rt_freq_coalesced++; ack(p, h->seq, O705_OK, 0); continue;
            }
        }
        one(p, m, n);
        wdt_feed();
        if (n >= (int)sizeof(struct o705_hdr) && ((const struct o705_hdr *)m)->type == O705_MSG_SET_FREQ) tuned = 1;   /* 20261219 (v48): one retune a pass. v56: the
                * commands after it that are not retunes (the MODE of a SET_FREQ + SET_MODE pair: time lf, DIGI, memories) still go in this pass -
                * else the pass's EV_STATE showed the new frequency with the OLD mode and the app took the old mode back (fw-time lf_session) */
    }
}

static int boot_sent_after_confirm;
void rtcore_init(void)
{
    api_rings_init();
    api_clock_ms = ms_now();
    input_init();
    iq_init(); iqw_init(); utc_init();                                                 /* M3 */
    ext_init(); usbcon_ext_init();                                         /* M4: external sessions (USB function 1, console fallback) */
    if (have_fault) rt_event(O705_EV_FAULT, &last_fault, sizeof last_fault);
}

/* ---- 20261216v01: the main-loop profile (tx.h) */
volatile uint8_t rt_prof_cur;
uint32_t rt_prof_ms[RT_P_N], rt_prof_ka_late[RT_P_N], rt_prof_cw_late[RT_P_N];
uint32_t rt_prof_begin(int p) { rt_prof_cur = (uint8_t)p; return tick_ms; }   /* (tick_ms, not the cycle counter: cheap everywhere, the emulator times every ccnt read) */
void rt_prof_end(int p, uint32_t c0)
{
    uint32_t ms = tick_ms - c0;
    if (tx_rx_busy() && ms > rt_prof_ms[p]) rt_prof_ms[p] = ms;
    rt_prof_cur = RT_P_LOOP;
}
int rt_prof_describe(char *o, int cap)
{
    static const char *const nm[RT_P_N] = { "loop", "input", "ports", "console", "wlan", "bt", "ext", "rx", "tx", "cw", "power", "iq", "utc", "app", "dg", "confirm", "tx-refresh", "tx-monitor", "tx-scope", "keep-alive" };
    int n = snprintf_(o, cap, "prof (longest call ms keyed / ka-late ticks / cw-late ticks):");
    for (int i = 0; i < RT_P_N && n < cap; i++)
        if (rt_prof_ms[i] || rt_prof_ka_late[i] || rt_prof_cw_late[i]) n += snprintf_(o + n, cap - n, " %s %u/%u/%u", nm[i], rt_prof_ms[i], rt_prof_ka_late[i], rt_prof_cw_late[i]);
    return n;
}
#define PROF(p, call) do { uint32_t c0_ = rt_prof_begin(p); call; rt_prof_end(p, c0_); } while (0)

void rtcore_poll(void)
{
    rt_passes++;                            /* 20261218: the hang detector (tick.c) */
    irq_watch();                            /* (v19) the 1 kHz interrupt still running? (tick.c) */
    wdt_feed();
    api_clock_ms = ms_now();
    PROF(RT_P_INPUT, input_poll(); cw_sample(); tx_cw_pump());             /* v12: CW key words of a keyed CW transmission */
    PROF(RT_P_PORTS, port_poll(&api_app, 8); port_poll(&api_aux, 8));
    { extern void sd_poll(void); sd_poll(); }                              /* v91: SD card pulled / pushed in while running (rtcore/sd.c) */
    PROF(RT_P_CONSOLE, console_poll());
    { static uint8_t cal_pre; if (!cal_pre && boot_confirmed()) { extern const uint8_t *cal_get(void); cal_pre = 1; (void)cal_get(); } }   /* 20261219: ICOM's calibration block read ONCE right after confirm(), on its own pass - never inside the first settings commit's step (its ~20 ms I2C read made eepcfg_poll take 27 ms when a commit came before the receiver had read it: fw-settings) */
    eepcfg_poll();                                                          /* 20261216v03: settings commit deferred while keyed */
    PROF(RT_P_WLAN, wlansvc_poll());                                       /* M4 WP-C: WLAN station + TCP port (its session is polled by ext_poll) */
    PROF(RT_P_BT, btsvc_poll());                                           /* M4 BT: Bluetooth SPP data link = a CI-V session (polled by ext_poll) */
    PROF(RT_P_EXT, ext_poll());                                            /* M4: external API / CI-V sessions */
    tx_ka_hook();                                                          /* 20261216v01: the FD 31 keep-alive if due (keyed only) between the M4 services and the rest */
    if (!boot_sent_after_confirm && boot_confirmed()) { if (rtcore_boot_event()) boot_sent_after_confirm = 1; }      /* (ring full: again next pass) */
    if (!tx_rx_busy()) PROF(RT_P_RX, rx_poll());                           /* M2: the transmitter has the IF-DSP while it holds it */
    vfo_poll();                                                            /* 0.9: RIT / XFC retune (not while keyed), EV_VFO */
    PROF(RT_P_TX, tx_poll());
    PROF(RT_P_CW, cw_poll());
    { extern void mickey_poll(void); mickey_poll(); }                    /* 20261225: the HM-243 keys A / B / UP / DN (AN6 ladder) */
    PROF(RT_P_POWER, power_poll());
    dvdsp_poll();                                                          /* 20261219v02: a BUSY reply of the DV-DSP, its reset by a receiver restart */
    PROF(RT_P_IQ, { iq_poll(); iqw_poll(); datv_poll(); vplay_poll(); apath_poll(); }); PROF(RT_P_UTC, { utc_poll(); gps_poll(); gps_ev_poll(); ntp_poll(); spot_poll(); ota_poll(); imgsave_poll(); memch_poll(); rec_poll(); }); { extern void accel_poll(void); accel_poll(); }   /* (20261220: the accelerometer, rtcore/accel.c) */   /* M3: IQ DMA sets -> ring; UTC 1 Hz (20261218: + the GPS receiver, the NTP client, the spot reporter) */
    api_clock_ms = ms_now();
}
