/* open705 product firmware - external API ports (milestone M4 WP-B, docs/M4_PLAN.md, docs/API.md 14; interface rtcore/ext.h).
 *
 * Sessions: a transport (USB CDC function 1, the console fallback `civ on`, WLAN TCP, BT) asks for a slot once (ext_open); every
 * main-loop pass ext_poll() looks at each link: up -> a session begins (the first byte picks CI-V 0xFE or the framed API 0x7E),
 * down -> it ends (lease gone; TX_ABORT when this session keyed or armed the transmitter). Each slot has its own event ring
 * (section .rings, 32 slots of 256 bytes): the RT-core's dispatcher puts the ACKs there exactly as for the in-chip pairs, and
 * ext_event() puts a copy of every application event there once the peer said HELLO with our major.
 *
 * Framing (API sessions, both directions): 7E | o705_hdr + payload | CRC-16/CCITT-FALSE (poly 1021, init FFFF, no reflection,
 * no xor-out) over header + payload, little-endian | 7E; inside, 7E and 7D go as 7D, byte ^ 0x20. A frame with a bad CRC or a
 * length outside 10..266 is dropped (counted, no ACK: its seq cannot be trusted); a good frame whose hdr.len differs from its
 * size gets ACK(EINVAL).
 *
 * Rules (ext.h): ENOLEASE without the lease (except HELLO, CAPS_GET, PING, SETTINGS_GET, LEASE, PTT off, TX_ABORT), EDENIED for
 * the application's own messages (no EEPROM / SD / QSPI / charger path from outside), one lease holder, TX ownership for every
 * port (ext_tx_gate / ext_tx_note from rtcore.c h_tx): this closes the hole of main/firmware/app/radio.c:442, where the application sends
 * TX_HEARTBEAT whenever the transmitter is ON and the application did not key it - a transmission keyed from outside would be
 * kept alive by the application's heartbeat after the external client died. Now that heartbeat gets ESTATE. */
#include "rt.h"
#include "api.h"
#include "ext.h"
#include "tx.h"

#define RING_SEC __attribute__((section(".rings"), aligned(32)))
struct ext_ring { struct o705_ring r; uint8_t s[O705_EV_SLOTS][O705_MSG_MAX]; };
static struct ext_ring ext_ev[EXT_NSESS] RING_SEC;
static struct api_port ext_port[EXT_NSESS];
static struct ext_sess S[EXT_NSESS];
struct ext_sess *const ext_sess_tab = S;                /* (tests) */

extern uint8_t tx_dbg_state;                             /* tx.c: 0 off, 1 armed, 2 on */
extern int rt_peer_major[3];                             /* rtcore.c: [2] = the external port being served */
extern uint16_t rt_last_ack_status, rt_last_ack_detail;  /* rtcore.c: the last ACK put */
void rt_dispatch(struct api_port *p, const uint8_t *m, int n);   /* rtcore.c: checks + handler + exactly one ACK on p */

static const struct api_port *tx_owner;                  /* the port whose PTT(on) keyed the transmission (ON only) */
static uint8_t ext_any_hello;                           /* some session has said HELLO (ext_event has work) */
static struct o705_state last_st; static int have_st;
static struct o705_meter last_mt; static int have_mt;
uint32_t ext_owner_refusals;                             /* ESTATE answers of the ownership rule (tests) */

/* ---- CRC-16/CCITT-FALSE */
static uint16_t crc16(uint16_t c, const uint8_t *p, int n)
{
    while (n-- > 0) { c ^= (uint16_t)(*p++ << 8); for (int i = 0; i < 8; i++) c = (uint16_t)(c & 0x8000u ? ((unsigned)c << 1) ^ 0x1021u : (unsigned)c << 1); }
    return c;
}

/* ---- ACK / message straight into a session's ring (decisions taken here, before the dispatcher) */
static void put(struct ext_sess *s, uint16_t type, const void *pl, uint16_t n)
{
    uint8_t m[O705_MSG_MAX];
    struct o705_hdr *h = (struct o705_hdr *)(void *)m;
    h->len = (uint16_t)(sizeof *h + n); h->type = type; h->seq = ++s->port->seq;
    memcpy(m + sizeof *h, pl, n);
    if (o705_ring_put(s->port->ev, m, h->len) != O705_RING_OK) s->ev_drops++;
}
static int ack(struct ext_sess *s, uint32_t seq, int status, int detail)
{
    struct o705_ack a = { seq, (uint16_t)status, (uint16_t)detail };
    put(s, O705_MSG_ACK, &a, sizeof a);
    return status;
}
static void flush_ring(struct ext_sess *s) { uint8_t m[O705_MSG_MAX]; while (o705_ring_get(s->port->ev, m, sizeof m) != 0) { } }

/* ---- transmitter ownership (every port) */
static void owner_check(void) { if (tx_dbg_state != 2) tx_owner = 0; }
/* the in-chip ports (the application and the aux pair of the local test client) are ONE local owner: the application keeps a
 * transmission of the aux client alive as it always did; every external session is an owner of its own */
static const struct api_port *owner_of(const struct api_port *p) { return p == &api_aux ? &api_app : p; }
int ext_tx_gate(const struct api_port *p, uint16_t type, const uint8_t *pl, int *detail)
{
    owner_check();
    if (!tx_owner || tx_owner == owner_of(p)) return -1;
    if (type == O705_MSG_TX_HEARTBEAT || type == O705_MSG_TX_ARM || (type == O705_MSG_PTT && pl && pl[0])) {
        *detail = O705_TXR_STATE; ext_owner_refusals++;
        return O705_ESTATE;
    }
    return -1;                                           /* PTT off, TX_ABORT: never refused */
}
void ext_tx_note(const struct api_port *p, uint16_t type, const uint8_t *pl, int status)
{
    if (type == O705_MSG_PTT && pl && pl[0] && status == O705_OK && tx_dbg_state == 2) tx_owner = owner_of(p);
    owner_check();
}
const struct api_port *ext_tx_owner(void) { owner_check(); return tx_owner; }

/* ---- the cache the CI-V engine answers from */
const struct o705_state *ext_last_state(void) { return have_st ? &last_st : 0; }
void ext_note_mode(uint8_t mode, uint8_t filter) { if (have_st) { last_st.mode = mode; last_st.filter = filter; } }
const struct o705_meter *ext_last_meter(void) { return have_mt ? &last_mt : 0; }

void ext_event(uint16_t type, const void *pl, uint16_t n)
{
    if (type == O705_EV_STATE && n >= sizeof last_st) { memcpy(&last_st, pl, sizeof last_st); have_st = 1; }   /* (v70: 16 bytes, the levels after it) */
    if (type == O705_EV_METER && n == sizeof last_mt) { memcpy(&last_mt, pl, n); have_mt = 1; }
    if (!ext_any_hello) return;                          /* (idle: no API session listening) */
    for (int i = 0; i < EXT_NSESS; i++) {
        struct ext_sess *s = &S[i];
        if (s->link && s->was_up && s->proto == EXT_P_API && s->hello) put(s, type, pl, n);
    }
}

/* ---- session end: lease off, the transmitter given back when this session had it */
static void tx_giveback(struct ext_sess *s, const char *why)
{
    owner_check();
    if ((tx_owner && tx_owner == s->port) || (s->keyed && tx_dbg_state) || (s->civ.ptt_want && tx_dbg_state)) {
        uint8_t m[8]; struct o705_hdr *h = (struct o705_hdr *)(void *)m;
        h->len = 8; h->type = O705_MSG_TX_ABORT; h->seq = 0;
        rt_dispatch(s->port, m, 8);
        log_printf("ext: %s: %s - TX_ABORT (the session had the transmitter)", s->link->name, why);
    }
    s->keyed = 0; s->civ.ptt_want = 0;
    owner_check();
}
static void lease_drop(struct ext_sess *s, const char *why)
{
    if (!s->lease) return;
    s->lease = 0;
    log_printf("ext: %s: lease gone (%s)", s->link->name, why);
    tx_giveback(s, why);
}
static void sess_end(struct ext_sess *s, const char *why)
{
    if (s->proto == EXT_P_CIV) civ_end(s);
    lease_drop(s, why);
    tx_giveback(s, why);
    if (s->proto != EXT_P_NONE || s->was_up) log_printf("ext: %s: session ended (%s)", s->link->name, why);
    s->end_why = why;
    s->proto = EXT_P_NONE; s->hello = 0; s->peer_major = O705API_VERSION_MAJOR;
    s->rn = 0; s->esc = 0; s->in_frame = 0; s->tn = s->tpos = 0;
    flush_ring(s);
}

void ext_init(void)
{
    for (int i = 0; i < EXT_NSESS; i++) {
        o705_ring_init(&ext_ev[i].r, O705_EV_SLOTS, O705_MSG_MAX);
        ext_port[i].cmd = 0; ext_port[i].ev = &ext_ev[i].r; ext_port[i].seq = 0;
        memset(&S[i], 0, sizeof S[i]);
        S[i].idx = (uint8_t)i; S[i].port = &ext_port[i]; S[i].peer_major = O705API_VERSION_MAJOR;
    }
    tx_owner = 0;
}
struct ext_sess *ext_open(const struct ext_link *l, unsigned policy)
{
    if (!l) return 0;
    for (int i = 0; i < EXT_NSESS; i++)
        if (!S[i].link) { S[i].link = l; S[i].policy = (uint8_t)policy; log_printf("ext: port %s open (policy %x)", l->name, policy); return &S[i]; }
    log_printf("ext: no free session slot for %s", l->name);
    return 0;
}
void ext_policy(struct ext_sess *s, unsigned policy)
{
    if (!s) return;
    s->policy = (uint8_t)policy;
    if (!(policy & EXT_POL_CTRL)) lease_drop(s, "policy: read only");
}
void ext_close(struct ext_sess *s, const char *why)
{
    if (!s || !s->link) return;
    if (s->was_up) sess_end(s, why ? why : "closed");
    s->was_up = 0;
}

/* ---- the lease */
static struct ext_sess *holder(void)
{
    for (int i = 0; i < EXT_NSESS; i++) if (S[i].link && S[i].lease) return &S[i];
    return 0;
}
int ext_lease(struct ext_sess *s, int ctrl, uint32_t ttl)
{
    struct ext_sess *h;
    if (!ctrl) { lease_drop(s, "LEASE ctrl 0"); return O705_OK; }
    if (!(s->policy & EXT_POL_CTRL)) return O705_EDENIED;
    h = holder();
    if (h && h != s) return O705_EBUSY;
    if (!s->lease) log_printf("ext: %s: lease taken (ttl %u ms)", s->link->name, ttl);
    s->lease = 1; s->lease_ttl = ttl; s->lease_until = ms_now() + ttl;
    return O705_OK;
}

/* ---- one API message of a session */
static int denied(uint16_t t)
{
    switch (t) {
    case O705_MSG_SETTINGS_PUT: case O705_MSG_SETTINGS_EXPORT: case O705_MSG_SETTINGS_IMPORT: case O705_MSG_POWER_OFF:
    case O705_MSG_REBOOT_BL: case O705_MSG_SUB_UPDATE: case O705_MSG_LCD_FLIP: case O705_MSG_BACKLIGHT: case O705_MSG_LED:
    case O705_MSG_BEEP: case O705_MSG_STREAM_OPEN: case O705_MSG_STREAM_CLOSE: case O705_MSG_SCOPE_CFG: case O705_MSG_SET_CW:
    case O705_MSG_IMG_SAVE:                         /* (20261218: an address in the application's memory) */
        return 1;
    }
    return 0;
}
static int free_msg(uint16_t t, const uint8_t *pl, int pn)
{
    switch (t) {
    case O705_MSG_HELLO: case O705_MSG_CAPS_GET: case O705_MSG_PING: case O705_MSG_SETTINGS_GET: case O705_MSG_LEASE: case O705_MSG_TX_ABORT:
        return 1;
    case O705_MSG_PTT: return pn >= 1 && pl[0] == 0;
    }
    return 0;
}
int ext_cmd(struct ext_sess *s, const uint8_t *msg, int n)
{
    const struct o705_hdr *h = (const void *)msg;
    const uint8_t *pl = msg + sizeof *h;
    int pn = n - (int)sizeof *h, st;
    uint32_t now = ms_now();
    s->cmds++;
    if (n < (int)sizeof *h) return -1;
    if (h->len != n || n > (int)O705_MSG_MAX) return ack(s, h->seq, O705_EINVAL, 0);
    if (s->lease) s->lease_until = now + s->lease_ttl;              /* every command of the holder renews it */
    if (h->type == O705_MSG_LEASE) {
        const struct o705_lease *l = (const void *)pl;
        if (pn != (int)sizeof *l || l->ctrl > 1 || (l->ctrl && (l->ttl_ms < 500u || l->ttl_ms > 10000u))) return ack(s, h->seq, O705_EINVAL, 0);
        if (s->peer_major != O705API_VERSION_MAJOR) return ack(s, h->seq, O705_EVERSION, 0);
        return ack(s, h->seq, ext_lease(s, l->ctrl, l->ttl_ms), 0);
    }
    if (denied(h->type)) { s->denied++; return ack(s, h->seq, O705_EDENIED, 0); }
    if (!s->lease && !free_msg(h->type, pl, pn)) { s->nolease++; return ack(s, h->seq, O705_ENOLEASE, 0); }
    if (h->type == O705_MSG_PTT && pn == (int)sizeof(struct o705_ptt) && (msg[sizeof *h + 1] <= O705_PTT_SRC_MIC || msg[sizeof *h + 1] == O705_PTT_SRC_BT || msg[sizeof *h + 1] == O705_PTT_SRC_SEND))   /* (20261218v29: nor the SEND jack's) */
        ((uint8_t *)(uintptr_t)msg)[sizeof *h + 1] = O705_PTT_SRC_EXT;      /* the source is the session, whatever it claims (a valid; 20261216v05: never the headset's BT source either
                                                                                 * rsv only: > MIC stays, the RT-core answers EINVAL) */
    rt_peer_major[2] = s->peer_major;
    rt_last_ack_status = 0xFFFFu;
    rt_dispatch(s->port, msg, n);
    if (h->type == O705_MSG_HELLO && pn == (int)sizeof(struct o705_hello)) {
        s->peer_major = (uint8_t)rt_peer_major[2];
        s->hello = s->peer_major == O705API_VERSION_MAJOR;
        if (s->hello) ext_any_hello = 1;
    }
    st = rt_last_ack_status == 0xFFFFu ? -1 : rt_last_ack_status;
    if (h->type == O705_MSG_PTT && st == O705_OK) s->keyed = (uint8_t)((s->keyed & ~1u) | (pl[0] && ext_tx_owner() == s->port ? 1u : 0u));
    if (h->type == O705_MSG_TX_ARM && st == O705_OK) s->keyed |= 2u;            /* armed by this session (bit 1) */
    if (h->type == O705_MSG_TX_ABORT && st == O705_OK) s->keyed = 0;
    return st;
}
int ext_ack_take(struct ext_sess *s, uint32_t seq, uint16_t *detail)
{
    uint8_t m[O705_MSG_MAX]; int n, st = -1;
    while ((n = o705_ring_get(s->port->ev, m, sizeof m)) > 0) {
        const struct o705_hdr *h = (const void *)m;
        if (h->type == O705_MSG_ACK && n >= (int)(sizeof *h + sizeof(struct o705_ack))) {
            const struct o705_ack *a = (const void *)(m + sizeof *h);
            if (a->seq == seq) { st = a->status; if (detail) *detail = a->detail; }
        }
    }
    return st;
}
uint16_t ext_last_detail(void) { return rt_last_ack_detail; }

/* ---- framed API: receive */
static void api_rx(struct ext_sess *s, const uint8_t *b, int n)
{
    for (int i = 0; i < n; i++) {
        uint8_t c = b[i];
        if (c == 0x7E) {
            if (s->in_frame && s->rn) {
                if (s->rn < 10 || s->rn > (int)O705_MSG_MAX + 2) s->frames_bad++;
                else {
                    uint16_t want = (uint16_t)(s->rx[s->rn - 2] | s->rx[s->rn - 1] << 8);
                    if (crc16(0xFFFFu, s->rx, s->rn - 2) != want) s->frames_bad++;
                    else ext_cmd(s, s->rx, s->rn - 2);
                }
            }
            s->in_frame = 1; s->rn = 0; s->esc = 0;
            continue;
        }
        if (!s->in_frame) continue;
        if (c == 0x7D) { s->esc = 1; continue; }
        if (s->esc) { c ^= 0x20; s->esc = 0; }
        if (s->rn < sizeof s->rx) s->rx[s->rn++] = c;
        else { s->frames_bad++; s->in_frame = 0; s->rn = 0; }     /* too long: dropped up to the next 7E */
    }
}
/* ---- framed API: transmit (one message at a time, partial writes kept) */
static void api_tx(struct ext_sess *s)
{
    for (int guard = 0; guard < 8; guard++) {
        if (s->tpos < s->tn) {
            int sp = s->link->space(), k = s->tn - s->tpos;
            if (sp <= 0) return;
            if (k > sp) k = sp;
            k = s->link->write(s->tx + s->tpos, k);
            if (k <= 0) return;
            s->tpos = (uint16_t)(s->tpos + k); s->tx_bytes += (uint32_t)k;
            if (s->tpos < s->tn) return;
        }
        {
            uint8_t m[O705_MSG_MAX + 2]; int n; uint16_t c; int k = 0;
            n = o705_ring_get(s->port->ev, m, O705_MSG_MAX);
            if (n <= 0) { s->tn = s->tpos = 0; return; }
            c = crc16(0xFFFFu, m, n); m[n] = (uint8_t)c; m[n + 1] = (uint8_t)(c >> 8); n += 2;
            s->tx[k++] = 0x7E;
            for (int i = 0; i < n; i++) {
                if (m[i] == 0x7E || m[i] == 0x7D) { s->tx[k++] = 0x7D; s->tx[k++] = (uint8_t)(m[i] ^ 0x20); }
                else s->tx[k++] = m[i];
            }
            s->tx[k++] = 0x7E;
            s->tn = (uint16_t)k; s->tpos = 0;
        }
    }
}

/* ---- every pass */
static void sess_poll(struct ext_sess *s)
{
    uint8_t b[256]; int n, up = s->link->up() ? 1 : 0;
    uint32_t now = ms_now();
    if (up && !s->was_up) {
        s->was_up = 1; s->proto = EXT_P_NONE; s->rn = 0; s->esc = 0; s->in_frame = 0; s->tn = s->tpos = 0; s->hello = 0;
        s->peer_major = O705API_VERSION_MAJOR; s->t_open = now; s->last_rx = now; s->keyed = 0;
        flush_ring(s);
    } else if (!up && s->was_up) {
        s->was_up = 0; sess_end(s, "link down");
        return;
    }
    if (!up) return;
    if (s->lease && (int32_t)(now - s->lease_until) > 0) lease_drop(s, "ttl expired");
    if (s->keyed) {                                     /* bit 0: owns the ON transmission, bit 1: armed it */
        owner_check();
        if (tx_owner != s->port) s->keyed &= 2u;
        if (!tx_dbg_state || (tx_owner && tx_owner != s->port)) s->keyed &= 1u;
    }
    n = s->link->read(b, sizeof b);
    if (n > 0) {
        int i = 0;
        s->rx_bytes += (uint32_t)n; s->last_rx = now;
        if (s->proto == EXT_P_NONE) {
            s->proto = b[0] == 0xFE ? EXT_P_CIV : b[0] == 0x7E ? EXT_P_API : EXT_P_REFUSED;
            s->sessions++;
            log_printf("ext: %s: session %u: %s (first byte %02x)", s->link->name, s->sessions, s->proto == EXT_P_CIV ? "CI-V" : s->proto == EXT_P_API ? "framed API" : "refused", b[0]);
            if (s->proto == EXT_P_CIV) civ_start(s);
        }
        if (s->proto == EXT_P_CIV) civ_rx(s, b + i, n - i);
        else if (s->proto == EXT_P_API) api_rx(s, b + i, n - i);
    }
    if (s->proto == EXT_P_CIV) { civ_poll(s); flush_ring(s); }
    else if (s->proto == EXT_P_API) api_tx(s);
}
void ext_poll(void)
{
    owner_check();
    for (int i = 0; i < EXT_NSESS; i++) if (S[i].link) sess_poll(&S[i]);
}

/* ---- console `ext status` */
int ext_describe(char *o, int cap)
{
    int k = 0;
    const struct api_port *ow = ext_tx_owner();
    k += snprintf_(o + k, cap - k, "ext: TX owner %s, owner refusals %u, state %s",
                   !ow ? "none" : ow == &api_app ? "local (application / aux)" : "external", ext_owner_refusals,
                   tx_dbg_state == 2 ? "ON" : tx_dbg_state == 1 ? "ARMED" : "off");
    for (int i = 0; i < EXT_NSESS && k < cap - 8; i++) {
        struct ext_sess *s = &S[i];
        if (!s->link) continue;
        k += snprintf_(o + k, cap - k, "\n%s: %s %s, policy %x, lease %s, keyed %u, sessions %u, rx %u tx %u bytes, cmds %u, bad frames %u, denied %u, nolease %u, ev drops %u%s%s",
                       s->link->name, s->was_up ? "UP" : "down", s->proto == EXT_P_CIV ? "CI-V" : s->proto == EXT_P_API ? "API" : s->proto == EXT_P_REFUSED ? "refused" : "-",
                       s->policy, s->lease ? "HELD" : "no", s->keyed, s->sessions, s->rx_bytes, s->tx_bytes, s->cmds, s->frames_bad, s->denied, s->nolease, s->ev_drops,
                       s->end_why ? ", last end: " : "", s->end_why ? s->end_why : "");
        if (s->proto == EXT_P_CIV && k < cap - 8)
            k += snprintf_(o + k, cap - k, "\n  civ: frames %u, FA %u, bad %u, ptt %u, rf power %u", s->civ.frames, s->civ.fa, s->civ.bad, s->civ.ptt_want, s->civ.rfpwr);
    }
    return k;
}
int ext_console(const char *arg, char *o, int cap)
{
    if (!arg[0] || streq(arg, "status")) return ext_describe(o, cap);
    return snprintf_(o, cap, "usage: ext [status]");
}
