/* open705 product firmware - the in-chip rings (api.h). They sit in their own area 0x20500000.. (main/firmware/link.ld section .rings,
 * PRODUCT_FW_PLAN 1.5; uncached once the MMU is on), outside .bss: api_rings_init() sets them up before the main loop. */
#include "api.h"

#define RING_SEC __attribute__((section(".rings"), aligned(32)))
struct cmd_ring { struct o705_ring r; uint8_t s[O705_CMD_SLOTS][O705_MSG_MAX]; };
struct ev_ring  { struct o705_ring r; uint8_t s[O705_EV_SLOTS][O705_MSG_MAX]; };
struct sc_ring  { struct o705_ring r; uint8_t s[O705_SCOPE_SLOTS][O705_MSG_MAX]; };
struct cmd_ring api_app_cmd RING_SEC, api_aux_cmd RING_SEC;
struct ev_ring  api_app_ev RING_SEC, api_aux_ev RING_SEC;
struct sc_ring  api_scope RING_SEC;
struct o705_ring *const api_scope_ring = &api_scope.r;

struct api_port api_app = { &api_app_cmd.r, &api_app_ev.r, 0 };
struct api_port api_aux = { &api_aux_cmd.r, &api_aux_ev.r, 0 };
volatile uint32_t api_clock_ms;
void (*api_sample_hook)(void);
int (*api_file_hook)(const char *path, uint32_t off, void *buf, uint32_t n, uint32_t *size);
int api_file_read(const char *path, uint32_t off, void *buf, uint32_t n) { return api_file_hook ? api_file_hook(path, off, buf, n, 0) : -1; }
int api_file_size(const char *path) { uint32_t s = 0; int r = api_file_hook ? api_file_hook(path, 0, 0, 0, &s) : -1; return r < 0 ? r : (int)s; }

void api_rings_init(void)
{
    o705_ring_init(&api_app_cmd.r, O705_CMD_SLOTS, O705_MSG_MAX);
    o705_ring_init(&api_app_ev.r, O705_EV_SLOTS, O705_MSG_MAX);
    o705_ring_init(&api_aux_cmd.r, O705_CMD_SLOTS, O705_MSG_MAX);
    o705_ring_init(&api_aux_ev.r, O705_EV_SLOTS, O705_MSG_MAX);
    o705_ring_init(&api_scope.r, O705_SCOPE_SLOTS, O705_MSG_MAX);
}

uint32_t api_cmd(uint16_t type, const void *payload, uint16_t n)
{
    uint8_t m[O705_MSG_MAX];
    struct o705_hdr *h = (struct o705_hdr *)(void *)m;
    const uint8_t *p = payload;
    if (n > O705_PAYLOAD_MAX) return 0;
    if (o705_ring_used(api_app.cmd) >= O705_CMD_SLOTS) return 0;    /* full: nothing taken, no seq used */
    h->len = (uint16_t)(sizeof *h + n); h->type = type;
    h->seq = ++api_app.seq ? api_app.seq : ++api_app.seq;          /* (seq 0 means "not sent") */
    for (uint16_t i = 0; i < n; i++) m[sizeof *h + i] = p[i];
    return o705_ring_put(api_app.cmd, m, h->len) == O705_RING_OK ? h->seq : 0u;
}

int api_event(void *buf, int cap)
{
    int n;
    if (cap < (int)O705_MSG_MAX) return 0;
    n = o705_ring_get(api_app.ev, buf, (uint32_t)cap);
    return n > 0 ? n : 0;                                            /* (the RT-core only ever puts whole messages here) */
}

int api_stream_get(int ring_id, void *buf, int cap)
{
    int n;
    if (ring_id != (int)O705_RING_SCOPE || cap < (int)O705_MSG_MAX) return 0;
    n = o705_ring_get(&api_scope.r, buf, (uint32_t)cap);
    return n > 0 ? n : 0;
}
uint32_t api_time_ms(void) { return api_clock_ms; }
void api_sample(void) { if (api_sample_hook) api_sample_hook(); }
uint16_t *api_lcd_back(void) { return (uint16_t *)O705_LCD_BACK; }

/* M3 (WP0): IQ ring and UTC */
struct o705_iqring *api_iq_ring(void) { return (struct o705_iqring *)O705_IQ_AREA; }
uint32_t rt_us_now(void);
uint32_t api_time_us(void) { return rt_us_now(); }
volatile struct api_utc_base api_utc_base;
int api_utc_get(struct o705_utc *u)
{
    uint32_t s, ms, src, q, at;
    do {                                                        /* (written only from the main loop: a re-read guards a torn copy) */
        s = api_utc_base.unix_s; ms = api_utc_base.ms; src = api_utc_base.source; q = api_utc_base.quality; at = api_utc_base.at_ms;
    } while (s != api_utc_base.unix_s || at != api_utc_base.at_ms);
    if (src == O705_UTC_NONE) { u->unix_s = 0; u->ms = 0; u->source = 0; u->quality = 0; return 0; }
    ms += api_clock_ms - at;
    u->unix_s = s + ms / 1000u; u->ms = (uint16_t)(ms % 1000u); u->source = (uint8_t)src; u->quality = (uint8_t)q;
    return 1;
}
