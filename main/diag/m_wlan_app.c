/* open705 - WLAN module, part 2: profile file on the SD card, HTTP GET to a file, TCP console service.
 * Sits on the driver in m_wlan.c. Emulation-level evidence only; never run on a radio. */
#include "diag.h"
#include "m_wlan.h"
#include "m_wlan_app.h"
#include "fatfs/ff.h"
#include "fsg.h"

/* ---- profile file \OPEN705\WLAN.TXT: key=value lines, # comments; read at run time, never stored ---- */
static int ieq(const char *a, const char *b)
{
    while (*a && *b && to_upper(*a) == to_upper(*b)) { a++; b++; }
    return !*a && !*b;
}
static int set_str(char *d, int cap, const char *v)    /* 1 = the value did not fit (nothing is cut silently) */
{
    int n = (int)strlen(v), over = n > cap - 1;
    if (over) n = 0;
    memcpy(d, v, (size_t)n); d[n] = 0;
    return over;
}
/* 0 ok, 1 no card, 2 file not found, 3 read error / rails on, 4 file too large or a value too long */
int wlan_profile_load(struct wl_profile *p)
{
    static FIL f;
    static char buf[1024];
    UINT br = 0;
    char *s, *e;
    int r, over = 0;
    memset(p, 0, sizeof *p);
    p->sec = -1;
    if (pwrs_refs || wdt_guard_on()) return 3;          /* no SD traffic while the switched rails are on (watchdog guard) */
    r = sd_use();
    if (r == 1) return 1;
    if (r || !sd_mounted) return 3;
    if (f_open(&f, WLAN_PROFILE_PATH, FA_READ) != FR_OK) return 2;
    r = f_read(&f, buf, sizeof buf - 1, &br) == FR_OK ? 0 : 3;
    if (!r && br >= sizeof buf - 1) r = 4;              /* larger than the buffer: lines would be lost */
    f_close(&f);
    buf[br] = 0;
    for (s = buf; !r && *s; s = e) {
        char *k = s, *v, *t;
        for (e = s; *e && *e != '\n'; e++) { }
        if (*e) *e++ = 0;
        while (*k == ' ' || *k == '\t') k++;
        if (*k == '#' || !(v = strchr(k, '='))) continue;
        for (t = v; t > k && (t[-1] == ' ' || t[-1] == '\t'); ) t--;
        *t = 0; v++;
        while (*v == ' ' || *v == '\t') v++;
        for (t = v + strlen(v); t > v && (t[-1] == ' ' || t[-1] == '\t' || t[-1] == '\r'); ) *--t = 0;
        if (ieq(k, "ssid")) over |= set_str(p->ssid, sizeof p->ssid, v);
        else if (ieq(k, "pass") || ieq(k, "passphrase") || ieq(k, "psk")) over |= set_str(p->pass, sizeof p->pass, v);
        else if (ieq(k, "security")) p->sec = ieq(v, "open") ? WL_SEC_OPEN : ieq(v, "wep") ? WL_SEC_WEP : WL_SEC_WPA2;
        else if (ieq(k, "ap_ssid")) over |= set_str(p->ap_ssid, sizeof p->ap_ssid, v);
        else if (ieq(k, "ap_pass")) over |= set_str(p->ap_pass, sizeof p->ap_pass, v);
        else if (ieq(k, "ap_channel")) { int c = 0; while (*v >= '0' && *v <= '9' && c < 100) c = c * 10 + (*v++ - '0'); p->ap_channel = c; }
        else if (ieq(k, "console_key")) over |= set_str(p->console_key, sizeof p->console_key, v);
        else if (ieq(k, "url")) over |= set_str(p->url, sizeof p->url, v);
        else if (ieq(k, "mode")) p->mode = ieq(v, "ap") ? 2 : ieq(v, "sta") ? 1 : 0;
        else if (ieq(k, "ap_max_sta")) p->ap_max_sta = (*v >= '1' && *v <= '4' && !v[1]) ? *v - '0' : 0;
    }
    memset(buf, 0, sizeof buf);
    if (!r && over) r = 4;
    if (r) { memset(p, 0, sizeof *p); return r; }
    if (p->sec < 0) p->sec = p->pass[0] ? WL_SEC_WPA2 : WL_SEC_OPEN;
    return r;
}

/* ---- single settings of the same file: read one value, rewrite one line (everything else is kept as it is).
 * Used for mode= / ap_max_sta= (this module) and time_mode= / ntp_server= (time module, M_NTP.md).
 * get: 0 ok, 1 no card, 2 file not found, 3 read error / rails on, 4 too large, 5 no such key
 * put: 0 ok, 1 no card, 3 cannot write now / write error, 4 the file would exceed 1023 bytes ---- */
static char pf_in[1024], pf_out[1024];
static int pf_read(void)
{
    static FIL f;
    UINT br = 0;
    int r;
    pf_in[0] = 0;
    if (pwrs_refs || wdt_guard_on()) return 3;
    r = sd_use();
    if (r == 1) return 1;
    if (r || !sd_mounted) return 3;
    if (f_open(&f, WLAN_PROFILE_PATH, FA_READ) != FR_OK) return 2;
    r = f_read(&f, pf_in, sizeof pf_in - 1, &br) == FR_OK ? 0 : 3;
    if (!r && br >= sizeof pf_in - 1) r = 4;
    f_close(&f);
    pf_in[r ? 0 : br] = 0;
    return r;
}
/* is this line `key = ...`? -> pointer to the value (not trimmed), 0 = another line */
static const char *pf_line_value(const char *l, const char *e, const char *key)
{
    int kl = (int)strlen(key), i;
    while (l < e && (*l == ' ' || *l == '\t')) l++;
    for (i = 0; i < kl && l + i < e && to_upper(l[i]) == to_upper(key[i]); i++) { }
    if (i < kl) return 0;
    l += kl;
    while (l < e && (*l == ' ' || *l == '\t')) l++;
    return l < e && *l == '=' ? l + 1 : 0;
}
int wlan_profile_get(const char *key, char *val, int cap)
{
    int r = pf_read(), found = 5;
    const char *s, *e;
    val[0] = 0;
    for (s = pf_in; !r && *s; s = *e ? e + 1 : e) {
        const char *v;
        for (e = s; *e && *e != '\n'; e++) { }
        if ((v = pf_line_value(s, e, key)) != 0) {
            const char *t = e;
            while (v < t && (*v == ' ' || *v == '\t')) v++;
            while (t > v && (t[-1] == ' ' || t[-1] == '\t' || t[-1] == '\r')) t--;
            if (t - v > cap - 1) found = 4;
            else { memcpy(val, v, (size_t)(t - v)); val[t - v] = 0; found = 0; }
        }
    }
    memset(pf_in, 0, sizeof pf_in);
    return r ? r : found;
}
int wlan_profile_put(const char *key, const char *val)
{
    static FIL f;
    static const char tmp[] = "/OPEN705/WLAN.NEW";
    int r = pf_read(), n = 0, add;
    const char *s, *e;
    UINT bw = 0;
    if (r == 2) r = 0;                                  /* no file yet: it is created */
    for (s = pf_in; !r && *s; s = *e ? e + 1 : e) {
        int l;
        for (e = s; *e && *e != '\n'; e++) { }
        if (pf_line_value(s, e, key)) continue;         /* the old line of this key goes */
        l = (int)(e - s) + (*e ? 1 : 0);
        memcpy(pf_out + n, s, (size_t)l); n += l;
        if (!*e && l && n < (int)sizeof pf_out - 2) { pf_out[n++] = '\r'; pf_out[n++] = '\n'; }     /* last line had no line end */
    }
    add = (int)strlen(key) + 1 + (int)strlen(val) + 2;
    if (!r && n + add > (int)sizeof pf_out - 1) r = 4;
    if (!r) {
        n += snprintf_(pf_out + n, (int)sizeof pf_out - n, "%s=%s\r\n", key, val);
        f_mkdir("/OPEN705");
        if (f_open(&f, tmp, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) r = 3;
        else {
            if (f_write(&f, pf_out, (UINT)n, &bw) != FR_OK || bw != (UINT)n) r = 3;
            if (f_close(&f) != FR_OK) r = 3;
            if (!r) { f_unlink(WLAN_PROFILE_PATH); if (f_rename(tmp, WLAN_PROFILE_PATH) != FR_OK) r = 3; }
            else f_unlink(tmp);
        }
    }
    memset(pf_in, 0, sizeof pf_in); memset(pf_out, 0, sizeof pf_out);      /* the file holds passphrases */
    return r;
}

/* ---- HTTP GET to a file ---- */
static int find_hdr_end(const char *h, int n)
{
    for (int i = 0; i + 3 < n; i++) if (h[i] == '\r' && h[i + 1] == '\n' && h[i + 2] == '\r' && h[i + 3] == '\n') return i + 4;
    return -1;
}
static const char *hdr_value(const char *h, int n, const char *name)      /* value of a header line, case-insensitive */
{
    int l = (int)strlen(name);
    for (int i = 0; i + l + 1 < n; i++) {
        if (i && h[i - 1] != '\n') continue;
        int j = 0;
        while (j < l && to_upper(h[i + j]) == to_upper(name[j])) j++;
        if (j == l && h[i + l] == ':') { const char *v = h + i + l + 1; while (*v == ' ') v++; return v; }
    }
    return 0;
}
int wlan_http_get(const char *url, const char *path, struct wl_http *res)
{
    static FIL f;
    static uint8_t buf[1536];
    static char hdr[1536];
    char host[96], req[320], part[140];             /* the body goes to <file>.PART, renamed when complete */
    const char *p, *v;
    uint32_t ip = 0, port = 80;
    int sd = -1, r, hn = 0, he = -1, hl, opened = 0, known = 0;
    UINT bw;
    sha256_t sha;
    memset(res, 0, sizeof *res);
#define HFAIL(code, ...) do { snprintf_(res->err, sizeof res->err, __VA_ARGS__); r = (code); goto out; } while (0)
    if (strncmp(url, "http://", 7)) HFAIL(WL_E_PARAM, "only http:// URLs (no TLS in this driver)");
    p = url + 7;
    for (hl = 0; *p && *p != '/' && *p != ':' && hl < (int)sizeof host - 1; p++) host[hl++] = *p;
    host[hl] = 0;
    if (!hl || (*p && *p != '/' && *p != ':')) HFAIL(WL_E_PARAM, "bad host name in the URL");
    if (*p == ':') {
        port = 0;
        for (p++; *p >= '0' && *p <= '9'; p++) port = port * 10 + (uint32_t)(*p - '0');
        if (!port || port > 65535 || (*p && *p != '/')) HFAIL(WL_E_PARAM, "bad port in the URL");
    }
    if (!*p) p = "/";
    if (!wl.up || !wl.ip_ok) HFAIL(WL_E_STATE, "no address (wlan connect first)");
    if (pwrs_refs || wdt_guard_on()) HFAIL(WL_E_STATE, "switched rails are on: no SD write now");
    if ((r = wlan_dns(host, &ip, 10000)) < 0) HFAIL(r, "name lookup of %s", host);
    res->ip = ip; res->port = (uint16_t)port;
    if ((sd = wsock_open(WL_TCP)) < 0) HFAIL(sd, "socket");
    if ((r = wsock_connect(sd, ip, (uint16_t)port, 10000)) < 0) HFAIL(r, "connect to %s:%u", host, port);
    r = snprintf_(req, sizeof req, "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: open705\r\nConnection: close\r\n\r\n", p, host);
    if (r >= (int)sizeof req) HFAIL(WL_E_PARAM, "URL too long");
    if ((r = wsock_send(sd, req, r)) < 0) HFAIL(r, "send request");
    while (he < 0) {                                    /* status line + headers */
        if (hn >= (int)sizeof hdr - 1) HFAIL(WL_E_PARAM, "response header larger than %u bytes", (uint32_t)sizeof hdr);
        r = wsock_recv(sd, hdr + hn, (int)sizeof hdr - 1 - hn, 15000);
        if (r == 0) HFAIL(WL_E_CLOSED, "connection closed inside the response header");
        if (r < 0) HFAIL(r, "receive header");
        hn += r; hdr[hn] = 0;
        he = find_hdr_end(hdr, hn);
    }
    if (strncmp(hdr, "HTTP/1.", 7) || hn < 12) HFAIL(WL_E_PARAM, "not an HTTP response");
    res->status = (hdr[9] - '0') * 100 + (hdr[10] - '0') * 10 + (hdr[11] - '0');
    if (res->status != 200) HFAIL(WL_E_PARAM, "HTTP status %d", res->status);
    if ((v = hdr_value(hdr, he, "Transfer-Encoding")) && to_upper(v[0]) == 'C' && to_upper(v[1]) == 'H') HFAIL(WL_E_PARAM, "chunked transfer encoding not supported");
    if ((v = hdr_value(hdr, he, "Content-Length"))) {
        int dg = 0;
        known = 1;
        for (; *v >= '0' && *v <= '9'; v++) { res->length = res->length * 10 + (uint32_t)(*v - '0'); if (++dg > 9) HFAIL(WL_E_PARAM, "Content-Length too large"); }
    }
    res->known = (uint8_t)known;
    if (sd_use() != 0 || !sd_mounted) HFAIL(WL_E_STATE, "no usable SD card");
    for (int i = 1; path[i] && i < (int)sizeof req - 1; i++)          /* directories of the path that do not exist yet */
        if (path[i] == '/') { memcpy(req, path, (size_t)i); req[i] = 0; f_mkdir(req); }
    if (snprintf_(part, sizeof part, "%s.PART", path) >= (int)sizeof part) HFAIL(WL_E_PARAM, "file name too long");
    if (f_open(&f, part, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) HFAIL(WL_E_PARAM, "cannot create %s", part);
    opened = 1;
    sha256_init(&sha);
    r = hn - he;                                        /* body bytes that came with the header */
    memcpy(buf, hdr + he, (size_t)r);
    for (;;) {
        if (known && res->got + (uint32_t)r > res->length) r = (int)(res->length - res->got);
        if (r > 0) {
            if (f_write(&f, buf, (UINT)r, &bw) != FR_OK || bw != (UINT)r) HFAIL(WL_E_PARAM, "write to %s failed after %u bytes (card full?)", path, res->got);
            sha256_update(&sha, buf, (uint32_t)r);
            res->got += (uint32_t)r;
        }
        if (known && res->got >= res->length) break;
        r = wsock_recv(sd, buf, sizeof buf, 15000);
        if (r == 0) break;                              /* closed by the server: the end when no length was given */
        if (r < 0) HFAIL(r, "receive after %u bytes", res->got);
    }
    if (known && res->got != res->length) HFAIL(WL_E_CLOSED, "connection closed after %u of %u bytes", res->got, res->length);
    if (f_close(&f) != FR_OK) { opened = 2; HFAIL(WL_E_PARAM, "closing %s failed", part); }
    opened = 2;
    f_unlink(path);                                     /* an older file of that name goes only now */
    if (f_rename(part, path) != FR_OK) HFAIL(WL_E_PARAM, "renaming %s to %s failed", part, path);
    opened = 0;
    sha256_final(&sha, res->sha);
    r = 0;
out:
    if (opened) { if (opened == 1) f_close(&f); f_unlink(part); }      /* no partial file stays; an earlier good file does */
    if (sd >= 0) wsock_close(sd);
    return r;
#undef HFAIL
}

/* ---- TCP console service: the firmware console (same command set, minus a refusal list) on one TCP client.
 * Output: everything that goes to the console queue is copied into a ring and sent from the background service.
 * Input: bytes are collected into a line (telnet option bytes dropped) and handed to the console input as a whole
 * line, so the refusal list sees complete commands. ---- */
#define TEE 0x8000u
static char tee[TEE];
static uint32_t tee_w, tee_r;
static uint8_t inj[256], inj_w, inj_r;        /* indexed by the uint8_t counters */
static struct {
    uint8_t on, authed, need_key, iac, last_cr, pending;
    int lsd, csd, llen;
    uint16_t port;
    uint32_t cip, dropped, since, lock_t, pend_t;
    uint8_t locked;
    char key[65], line[128];
} cs = { .lsd = -1, .csd = -1 };

int wlan_console_state(uint16_t *port, uint32_t *client) { *port = cs.port; *client = cs.csd >= 0 ? cs.cip : 0; return cs.on ? (cs.csd >= 0 ? 2 : 1) : 0; }
void wlan_con_reset(void) { cs.on = 0; cs.lsd = cs.csd = -1; cs.authed = cs.pending = cs.locked = 0; tee_r = tee_w; inj_r = inj_w; memset(cs.key, 0, sizeof cs.key); }
void wlan_con_tee(const char *s, uint32_t n)
{
    if (n >= 5 && !memcmp(s, "=DONE", 5)) cs.pending = 0;      /* the command line handed over last has been executed */
    if (!cs.on || cs.csd < 0 || !cs.authed || n > TEE) return;
    if (tee_w - tee_r + n > TEE) { cs.dropped++; return; }      /* client too slow: the newest text is not sent */
    while (n--) tee[tee_w++ % TEE] = *s++;
}
int wlan_con_merge(uint8_t *c, int n, int cap)
{
    if (n < 0) n = 0;
    while (n < cap && inj_r != inj_w) c[n++] = inj[inj_r++];
    return n;
}
static void cs_text(const char *s) { if (cs.csd >= 0) wsock_send(cs.csd, s, (int)strlen(s)); }
static void cs_drop(void) { if (cs.csd >= 0) wsock_close(cs.csd); cs.csd = -1; cs.authed = 0; cs.llen = 0; tee_r = tee_w; memset(cs.line, 0, sizeof cs.line); }
int wlan_console_stop(void)
{
    if (!cs.on) return 0;
    cs_drop();
    if (cs.lsd >= 0) wsock_close(cs.lsd);
    wlan_con_reset();
    return 0;
}
int wlan_console_start(uint16_t port, const char *key)
{
    int r, sd;
    if (cs.on) wlan_console_stop();
    if (!wl.up || !wl.ip_ok) return WL_E_STATE;
    if ((sd = wsock_open(WL_TCP)) < 0) return sd;
    if ((r = wsock_bind(sd, port)) < 0 || (r = wsock_listen(sd, 1)) < 0) { wsock_close(sd); return r; }
    wlan_con_reset();
    cs.lsd = sd; cs.port = port; cs.on = 1;
    cs.need_key = key && key[0];
    if (cs.need_key && set_str(cs.key, sizeof cs.key, key)) { wlan_console_stop(); return WL_E_PARAM; }
    return 0;
}
/* What a network client may run - an allow-list, so a command added later is refused until it is put here:
 * help ? list report log ver page, `wlan status`, `wlan ip`, and `run <test or group>` except the transmit
 * tests (tx...), the WLAN tests (wl..., wlan, m_wlan, radio) that would cut or reconfigure the link the session
 * runs on, and subdiag (sub-CPU EEPROM counter). Never: tx-arm, subflash, reboot, watch, logv, other wlan commands. */
static int allowed(const char *l)
{
    static const char *const plain[] = { "help", "?", "list", "report", "log", "ver", "page" };
    static const char *const norun[] = { "tx", "wl", "m_wlan", "radio", "subdiag", "sdee" };
    char w[12]; int n = 0;
    const char *a;
    while (*l == ' ') l++;
    while (l[n] && l[n] != ' ' && n < (int)sizeof w - 1) { w[n] = l[n]; n++; }
    w[n] = 0;
    if (l[n] && l[n] != ' ') return 0;
    for (a = l + n; *a == ' '; a++) { }
    if (!w[0]) return 1;                                /* empty line: just a new prompt */
    for (unsigned i = 0; i < sizeof plain / sizeof plain[0]; i++) if (streq(w, plain[i])) return 1;
    if (streq(w, "wlan")) return streq(a, "status") || streq(a, "ip");
    if (streq(w, "run")) {
        if (!*a) return 0;
        for (unsigned i = 0; i < sizeof norun / sizeof norun[0]; i++) if (!strncmp(a, norun[i], strlen(norun[i]))) return 0;
        return 1;
    }
    return 0;
}
static int key_ok(const char *x)                        /* compares all 64 bytes whatever the input */
{
    uint8_t d = 0;
    char pad[65];
    memset(pad, 0, sizeof pad);
    { int n = (int)strlen(x); if (n > 64) n = 64; memcpy(pad, x, (size_t)n); d = (uint8_t)(strlen(x) > 64); }
    for (int i = 0; i < 64; i++) d |= (uint8_t)(pad[i] ^ cs.key[i]);
    memset(pad, 0, sizeof pad);
    return d == 0;
}
static void cs_line(void)
{
    cs.line[cs.llen] = 0;
    if (!cs.authed) {
        if (key_ok(cs.line)) { cs.authed = 1; cs.since = ms_now(); cs_text("\r\ndiag> "); }
        else {
            cs_text("denied\r\n");
            log_printf("wlan: console client %u.%u.%u.%u: wrong key", cs.cip >> 24, (cs.cip >> 16) & 255, (cs.cip >> 8) & 255, cs.cip & 255);
            cs_drop();
            cs.locked = 1; cs.lock_t = ms_now();        /* nobody is accepted for 3 s after a wrong key */
        }
    } else if (!allowed(cs.line)) {
        cs_text("refused: this command is not available on the network console\r\ndiag> ");
    } else if (cs.pending || inj_r != inj_w) {          /* one line at a time: the next one waits for =DONE of the last */
        cs_text("busy: the previous command has not finished\r\n");
    } else {
        for (int i = 0; i < cs.llen; i++) inj[inj_w++] = (uint8_t)cs.line[i];
        inj[inj_w++] = '\r';
        cs.pending = 1; cs.pend_t = ms_now();
    }
    memset(cs.line, 0, sizeof cs.line);
    cs.llen = 0;
}
static void cs_byte(uint8_t b)
{
    switch (cs.iac) {                                   /* telnet: IAC cmd [option], IAC SB ... IAC SE are dropped */
    case 1: cs.iac = b >= 0xFB && b <= 0xFE ? 2 : b == 0xFA ? 3 : 0; return;
    case 2: cs.iac = 0; return;
    case 3: if (b == 0xFF) cs.iac = 4; return;
    case 4: cs.iac = b == 0xF0 ? 0 : 3; return;
    }
    if (b == 0xFF) { cs.iac = 1; return; }
    if (b == '\n' && cs.last_cr) { cs.last_cr = 0; return; }
    cs.last_cr = b == '\r';
    if (b == '\r' || b == '\n') cs_line();
    else if (b == 0x03 && cs.authed) { if ((uint8_t)(inj_w - inj_r) < 8) inj[inj_w++] = 0x03; }    /* Ctrl-C: ends a running test */
    else if (b == 8 || b == 127) { if (cs.llen) cs.llen--; }
    else if (b >= 0x20 && b < 0x7F && cs.llen < (int)sizeof cs.line - 1) cs.line[cs.llen++] = (char)b;
}
void wlan_con_step(void)
{
    uint8_t b[64];
    int r;
    if (!cs.on) return;
    if (cs.csd < 0) {
        uint32_t ip = 0; uint16_t port = 0;
        if (cs.locked) { if (ms_now() - cs.lock_t < 3000u) return; cs.locked = 0; }
        r = wsock_accept(cs.lsd, &ip, &port, 0);
        if (r >= 0) {
            cs.csd = r; cs.cip = ip; cs.llen = 0; cs.iac = cs.last_cr = 0; cs.authed = !cs.need_key; tee_r = tee_w; cs.since = ms_now(); cs.pending = 0;
            log_printf("wlan: console client %u.%u.%u.%u:%u", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255, port);
            cs_text("\r\nopen705 diagnostics " DIAG_VERSION " - network console\r\n");
            cs_text(cs.need_key ? "key: " : "diag> ");
        } else if (r != WL_E_AGAIN) {
            log_printf("wlan: console service stopped: accept error %d", r);
            wlan_console_stop();
        }
        return;
    }
    if (!cs.authed && ms_now() - cs.since > 10000u) { cs_text("\r\ntimeout\r\n"); cs_drop(); return; }     /* 10 s for the key */
    if (cs.pending && ms_now() - cs.pend_t > 600000u) cs.pending = 0;                                       /* never stuck for good */
    r = wsock_recv(cs.csd, b, sizeof b, 0);
    if (r > 0) { for (int i = 0; i < r && cs.csd >= 0; i++) cs_byte(b[i]); }
    else if (r != WL_E_AGAIN) { log_printf("wlan: console client gone (%d)", r); cs_drop(); return; }
    if (cs.csd >= 0 && tee_r != tee_w) {
        static char out[512];
        uint32_t n = tee_w - tee_r;
        if (n > sizeof out) n = sizeof out;
        for (uint32_t i = 0; i < n; i++) out[i] = tee[(tee_r + i) % TEE];
        r = wsock_send(cs.csd, out, (int)n);
        if (r >= 0) tee_r += n;
        else if (r != WL_E_TXPOOL) cs_drop();
    }
}
