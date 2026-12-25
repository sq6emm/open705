/* open705 product firmware - the online update from GitHub Releases (20261224, docs/OTA.md; owner 2026-12-17 + 2026-12-24: in the radio,
 * over the WLAN station, the release picked from a list, the package without the bootloader by default, no GitHub token, the region's
 * packages only).
 *
 * What it does, in the main loop and never waiting for the network or the card (model: spot.c's WSPRnet client):
 *   1. otacheck=1 / `ota check`: HTTPS GET https://api.github.com/repos/sq6emm/open705/releases?per_page=10 (unauthenticated: 60 requests
 *      an hour per address). The JSON (~27 kB a release) is parsed as it arrives (a byte-wise tokenizer, bounded buffers): per release the
 *      tag, the name's firmware version, the date, prerelease / draft, and of the assets only the ones of THIS radio's family (rtcore/boot.c
 *      bl_family, docs/REGIONS.md): E = OPEN705_<fw>_UPD.dat / _UPD_WITH_BL<xy>.dat / OPEN705_BOOTLOADER_<x.y>_<id>.bin, J = the _JA_ names.
 *      The other family's files are never offered (an unknown family: nothing is offered at all). The checksum file *.sha256 too.
 *   2. otapick=<n> + otavar=upd|bl + otaget=1 / `ota get <tag> [bl]`: preconditions (below), then the release's .sha256 file and the
 *      package: GET https://github.com/sq6emm/open705/releases/download/<tag>/<asset> -> 302 -> the signed URL on
 *      release-assets.githubusercontent.com (redirects only to GitHub's hosts, at most 4), the body streamed into \OPEN705\OTA.PRT with
 *      its SHA-256 computed on the way. A lost connection is resumed with "Range: bytes=<got>-" (206; a 200 instead = from byte 0 again),
 *      5 attempts. Then size (the API's) and SHA-256 (the .sha256 file's line for that name; the API's "digest" must agree with it)
 *      are compared: a mismatch deletes the file, nothing is installed.
 *   3. Staging (the bootloader's own recovery path, docs/BOOTLOADER.md "\recovery.dat" + "CMD.TXT"; no code runs from the card): an
 *      existing \recovery.dat is kept as \recovery.sav (both there = refused), OTA.PRT renamed to \recovery.dat, for the bootloader variant
 *      \OPEN705\ALLOW_BL.TXT = the package's bootloader build id (the installer's token, docs/RELEASE_PACKAGES.md step 2), then
 *      \OPEN705\CMD.TXT = "nonce <id>" + "recovery" + "boot" (run once by the bootloader), 3 s, the reset (as the console's `bootmenu`).
 *      The bootloader installs the package (= POWER held 10 s at power-on), starts it; the installer does the rest and restarts.
 * TLS: done by the CC3120 (wlan_inc.c wli_tls_open): TLS 1.2, RSA suites, the server certificate verified against ONE pinned root on the
 * module's serial flash (USERTrust RSA for github.com / api.github.com, ISRG Root X1 for *.githubusercontent.com, ota_ca.inc; the other
 * pinned root is tried once on a certificate error), the host name checked, the module's date set from our UTC first. There is no
 * "accept any certificate" mode: any status of sl_Connect but 0 (including -453 "connected without verification") closes the socket.
 * Preconditions of a download and again of the staging: this radio's family known, a release with the region's package, the WLAN
 * station up, the UTC known (certificate dates), the card mounted with room, no \OPEN705\CMD.TXT waiting, the transmitter idle (and
 * refused while the job runs: ota_busy, tx.c), a supply or the pack at >= 50 % (power.c power_ota_ok). Nothing here is stored in the
 * settings store: otavar is back to "upd" at every start and after every pick. */
#include "rt.h"
#include "mstamp.h"                     /* 20261225: ms_stamp_of (no timestamp in the future) */
#include "api.h"
#include "wlan.h"
#include "tx.h"
#include "ota.h"
#include "fatfs/ff.h"
#include "ota_ca.inc"

#define GH_API      "api.github.com"
#define GH_WEB      "github.com"
#define GH_REPO     "sq6emm/open705"
#define OTA_NREL    10
#define OTA_SUITES  ((1u << 16) | (1u << 17) | (1u << 8) | (1u << 12) | (1u << 13))   /* ECDHE-RSA-AES128/256-GCM, ECDHE-RSA-AES128-SHA256,
                                                                                         * RSA-AES128/256-GCM: what all three hosts accept
                                                                                         * (openssl, 2026-12-24); no SHA-1 CBC (refused) */
#define CA_GH       "/cert/open705/usertrust_rsa.der"
#define CA_LE       "/cert/open705/isrg_root_x1.der"
#define F_PART      "/OPEN705/OTA.PRT"
#define F_REC       "/recovery.dat"
#define F_SAV       "/recovery.sav"
#define F_CMD       "/OPEN705/CMD.TXT"
#define F_ALLOW     "/OPEN705/ALLOW_BL.TXT"
#define DNS_MS      6000u
#define CONN_MS     25000u                  /* TCP + the TLS handshake (RSA 4096 roots: the module needs seconds) */
#define IDLE_MS     20000u                  /* no byte for this long = the connection is lost */
#define MAX_REDIR   4
#define MAX_RESUME  5
#define REBOOT_MS   3000u

int  sd_free_kb(uint32_t *kb);              /* rtcore/sd.c */
void sd_file_close(void);
void sd_file_changed(void);
extern int sd_mounted;
uint32_t ota_poll_us_max, ota_us_st[8], ota_us_hst[8], ota_us_cs[4];   /* (tests: the longest ota_poll() pass, per job state / per HTTP state) */

static int up(char c) { return c >= 'A' && c <= 'Z'; }
static int lo(char c) { return c >= 'a' && c <= 'z'; }
static int dig(char c) { return c >= '0' && c <= '9'; }
static int hexd(char c) { return dig(c) || (c >= 'a' && c <= 'f'); }
static char lc(char c) { return up(c) ? (char)(c + 32) : c; }
static int starts(const char *s, const char *p) { while (*p) if (*s++ != *p++) return 0; return 1; }
static int ends(const char *s, const char *e) { int a = (int)strlen(s), b = (int)strlen(e); return a >= b && streq(s + a - b, e); }
static void cpy(char *d, int cap, const char *s) { int i = 0; for (; s[i] && i < cap - 1; i++) d[i] = s[i]; d[i] = 0; }
static int fw_ok(const char *s)              /* YYYYMMDDvNN */
{
    for (int i = 0; i < 11; i++) if (i == 8 ? s[i] != 'v' : !dig(s[i])) return 0;
    return 1;
}
static int tag_ok(const char *t)             /* a tag used in a URL path: [A-Za-z0-9._-], 1..23 */
{
    int n = 0;
    for (; *t; t++, n++) if (!(up(*t) || lo(*t) || dig(*t) || *t == '.' || *t == '_' || *t == '-')) return 0;
    return n >= 1 && n <= 23;
}

/* ================================================================ the release table */
struct rel {
    char tag[24], fw[12], date[11];
    uint8_t pre, draft, upd, bl;            /* upd / bl: this family's package is there */
    char blver[6], blid[13];                /* the bootloader of the _WITH_BL package: "0.7", "cacc77cd0dfa" (from OPEN705_BOOTLOADER_*.bin) */
    uint8_t blx[2];                         /* the digits of _WITH_BL<xy> */
    uint32_t upd_size, bl_size;
    char upd_dig[65], bl_dig[65];           /* the API's "digest" (hex), "" = none given */
    char sha[64];                           /* the release's checksum file */
};
/* 20261224: the job's state (~31 kB) lives in .rings (link.ld 0x205, strongly ordered, room to spare), not in .bss: .bss is cached and
 * every byte added there moves the UI's buffers after it (the emulator's pass rate on the METER screen fell 6 % with it in .bss). Not
 * zeroed by the start code: ota_init() clears it before the first use, ota_busy() is 0 until then. */
#define OTA_RAM __attribute__((section(".rings"), aligned(8)))
static struct rel R[OTA_NREL] OTA_RAM;
static int n_rel;
static struct rel cr OTA_RAM;               /* the release being parsed */
static struct { char name[96]; uint32_t size; char dig[72]; uint8_t trunc; } ca_ OTA_RAM;   /* the asset being parsed */

static void asset_done(void)
{
    const char *n = ca_.name, *x;
    char fam = bl_family;
    char fw[12];
    if (ca_.trunc || !starts(n, "OPEN705_")) { if (!ca_.trunc && ends(n, ".sha256") && strlen(n) < sizeof cr.sha) cpy(cr.sha, sizeof cr.sha, n); return; }
    x = n + 8;
    if (starts(x, "BOOTLOADER_")) {         /* OPEN705_BOOTLOADER_<d.d>_<12 hex>.bin | _JA.bin */
        const char *v = x + 11;
        if (!(dig(v[0]) && v[1] == '.' && dig(v[2]) && v[3] == '_')) return;
        for (int i = 0; i < 12; i++) if (!hexd(v[4 + i])) return;
        if (!streq(v + 16, fam == 'J' ? "_JA.bin" : ".bin")) return;
        memcpy(cr.blver, v, 3); cr.blver[3] = 0; memcpy(cr.blid, v + 4, 12); cr.blid[12] = 0;
        return;
    }
    if (!fw_ok(x)) return;
    memcpy(fw, x, 11); fw[11] = 0; x += 11;
    if (fam == 'J') { if (!starts(x, "_JA_UPD")) return; x += 7; }
    else { if (!starts(x, "_UPD")) return; x += 4; }
    if (cr.fw[0] && !streq(cr.fw, fw)) return;                  /* (two firmware versions in one release: the first one counts) */
    if (streq(x, ".dat")) {
        cpy(cr.fw, sizeof cr.fw, fw); cr.upd = 1; cr.upd_size = ca_.size;
        cpy(cr.upd_dig, sizeof cr.upd_dig, starts(ca_.dig, "sha256:") ? ca_.dig + 7 : "");
    } else if (starts(x, "_WITH_BL") && dig(x[8]) && dig(x[9]) && streq(x + 10, ".dat")) {
        cpy(cr.fw, sizeof cr.fw, fw); cr.bl = 1; cr.bl_size = ca_.size; cr.blx[0] = (uint8_t)x[8]; cr.blx[1] = (uint8_t)x[9];
        cpy(cr.bl_dig, sizeof cr.bl_dig, starts(ca_.dig, "sha256:") ? ca_.dig + 7 : "");
    }
}
static void release_done(void)
{
    if (!cr.tag[0] || cr.draft || !tag_ok(cr.tag)) { memset(&cr, 0, sizeof cr); return; }
    if (cr.bl && !(cr.blid[0] && cr.blver[0] == (char)cr.blx[0] && cr.blver[2] == (char)cr.blx[1])) cr.bl = 0;   /* (no bootloader file of this
                                                             * family, or another version: its build id - the installer's token - unknown) */
    if (n_rel < OTA_NREL) R[n_rel++] = cr;
    memset(&cr, 0, sizeof cr);
}

/* ---------------------------------------------------------------- the streaming JSON tokenizer (GitHub's release list) */
#define JD 12
static struct {
    uint8_t depth, kind[JD], assets[JD];    /* kind 'o' / 'a'; assets[d] = the container at depth d is the value of "assets" */
    uint8_t want_key;                       /* in an object: the next string is a key */
    uint8_t s, esc, uni, isk, prim;         /* in a string; after '\'; \uXXXX digits left; that string is a key; in a number / literal */
    char key[24]; uint8_t klen;
    char val[96]; uint8_t vlen, vtrunc;
    int bad;                                /* not the expected shape */
    uint32_t bytes;
} J OTA_RAM;
static void j_reset(void) { memset(&J, 0, sizeof J); memset(&cr, 0, sizeof cr); n_rel = 0; }
static void j_value(int is_str)
{
    int d = J.depth;
    J.val[J.vlen] = 0;
    if (d == 2) {                           /* a member of a release object */
        if (streq(J.key, "tag_name")) { if (J.vtrunc || J.vlen >= sizeof cr.tag) cr.tag[0] = 0; else cpy(cr.tag, sizeof cr.tag, J.val); }
        else if (streq(J.key, "published_at") && is_str) { memcpy(cr.date, J.val, 10); cr.date[10] = 0; }
        else if (streq(J.key, "prerelease")) cr.pre = streq(J.val, "true");
        else if (streq(J.key, "draft")) cr.draft = streq(J.val, "true");
    } else if (d == 4 && J.assets[2]) {     /* a member of an asset object */
        if (streq(J.key, "name")) { cpy(ca_.name, sizeof ca_.name, J.val); ca_.trunc = J.vtrunc || J.vlen >= sizeof ca_.name; }
        else if (streq(J.key, "size") && !is_str) { uint32_t v = 0; for (const char *q = J.val; dig(*q); q++) v = v * 10u + (uint32_t)(*q - '0'); ca_.size = v; }
        else if (streq(J.key, "digest")) cpy(ca_.dig, sizeof ca_.dig, is_str && !J.vtrunc ? J.val : "");
    }
}
static void j_open(char k)
{
    int assets = J.depth >= 1 && J.kind[J.depth - 1] == 'o' && streq(J.key, "assets") && k == 'a';
    if (J.depth == 0 && k != 'a') J.bad = 1;                    /* (an error object instead of the list) */
    if (J.depth >= JD) { J.bad = 1; return; }
    J.kind[J.depth] = (uint8_t)k; J.assets[J.depth] = (uint8_t)assets; J.depth++;
    if (J.depth == 4 && J.assets[2]) memset(&ca_, 0, sizeof ca_);
    J.want_key = k == 'o';
    J.key[0] = 0;
}
static void j_close(void)
{
    if (!J.depth) { J.bad = 1; return; }
    if (J.depth == 4 && J.assets[2] && J.kind[3] == 'o') asset_done();
    if (J.depth == 2 && J.kind[1] == 'o') release_done();
    J.depth--;
    J.want_key = 0;
}
/* the depth numbers above: 1 = the top array, 2 = a release, 3 = its assets array (J.assets[2] since index = depth - 1), 4 = an asset */
static void j_prim_end(void) { J.prim = 0; j_value(0); }
static void j_feed(const uint8_t *p, int n)
{
    for (int i = 0; i < n && !J.bad; i++) {
        char c = (char)p[i];
        J.bytes++;
        if (J.s) {
            if (J.uni) { if (--J.uni == 0) c = '?'; else continue; }
            else if (J.esc) { J.esc = 0; if (c == 'u') { J.uni = 4; continue; } c = c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c == 'b' || c == 'f' ? ' ' : c; }
            else if (c == '\\') { J.esc = 1; continue; }
            else if (c == '"') {
                J.s = 0;
                if (J.isk) { J.key[J.klen] = 0; J.want_key = 0; }
                else j_value(1);
                continue;
            }
            if ((uint8_t)c >= 0x80) c = '?';
            if (J.isk) { if (J.klen < sizeof J.key - 1) J.key[J.klen++] = c; }
            else if (J.vlen < sizeof J.val - 1) J.val[J.vlen++] = c; else J.vtrunc = 1;
            continue;
        }
        if (J.prim) {
            if (c == ',' || c == '}' || c == ']' || c == ' ' || c == '\n' || c == '\r' || c == '\t') j_prim_end();
            else { if (J.vlen < sizeof J.val - 1) J.val[J.vlen++] = c; continue; }
        }
        switch (c) {
        case ' ': case '\n': case '\r': case '\t': case ':': break;
        case '{': j_open('o'); break;
        case '[': j_open('a'); break;
        case '}': case ']': j_close(); break;
        case ',': J.want_key = J.depth && J.kind[J.depth - 1] == 'o'; break;
        case '"': J.s = 1; J.esc = J.uni = 0; J.isk = J.want_key; J.klen = 0; J.vlen = 0; J.vtrunc = 0; if (J.isk) J.key[0] = 0; break;
        default: J.prim = 1; J.vlen = 0; J.vtrunc = 0; J.val[J.vlen++] = c; break;
        }
    }
}

/* ================================================================ one HTTPS GET in steps */
enum { H_IDLE, H_DNS, H_CONN, H_SEND, H_HEAD, H_BODY, H_DONE, H_FAIL };
enum { CH_SIZE, CH_EXT, CH_DATA, CH_CR, CH_TRAIL, CH_END };
typedef int (*sink_fn)(const uint8_t *p, int n);           /* the body's bytes: < 0 = stop (the reason in H.why) */
static struct {
    uint8_t st, redirs, chunked, ch, ca_alt, api, net_err;
    int sd;
    char host[48], path[1536];
    uint32_t ip, t, t_act, range;
    char req[1800]; int rlen, rpos;
    char line[1600]; int ll; uint8_t ltrunc, gotstat;
    int status; int64_t clen; uint32_t got, chunk_left, cr_start, cr_total; uint8_t has_cr;
    char loc[1600]; uint8_t has_loc;
    int rl_remaining; uint32_t rl_reset;
    int tls;                                /* sl_Connect's status of the last connection */
    uint8_t dns_try; uint32_t t_retry;      /* 20261225: the DNS lookup tried again (a failed one, twice, 2 s apart) */
    uint8_t cs;                             /* H_CONN's step: 0 the date, 1 the CA files, 2 the TLS socket, 3 sl_Connect awaited */
    struct wli_tls ts;
    const char *why;
    sink_fn sink;
} H OTA_RAM;                                /* (ota_init: zeroed, sd = -1) */
#define RX_ASK 512                          /* bytes asked of the module a receive (one short SPI message, ~6 ms on RSPI1) */
#define FB_FLUSH 8192                       /* the card gets 8 kB writes, each in a main-loop pass of its own */
static uint8_t rb[RX_ASK] OTA_RAM;
static uint8_t fbuf[FB_FLUSH + 1024] OTA_RAM;
static int fbn;
static uint8_t date_set; static uint32_t date_t;   /* 20261225: the module's date set since its power-up, when (again after 6 h) */
static uint8_t ca_written;                  /* both CA files on the module since it was powered up (wlansvc_sta_up dropped = again) */

static int host_ok(const char *h)           /* where a request / a redirect may go: GitHub's own hosts only */
{
    if (streq(h, GH_API) || streq(h, GH_WEB)) return 1;
    if (ends(h, ".githubusercontent.com")) {
        int n = (int)strlen(h) - 22;
        if (n < 1) return 0;
        for (int i = 0; i < n; i++) if (!(lo(h[i]) || dig(h[i]) || h[i] == '-')) return 0;
        return 1;
    }
    return 0;
}
static const char *ca_for(const char *h, int alt)
{
    int le = ends(h, ".githubusercontent.com");
    return (le ^ alt) ? CA_LE : CA_GH;
}
static void h_close(void) { if (H.sd >= 0) { if (wli_up()) wli_close(H.sd); H.sd = -1; } }
static void h_fail(const char *why, int net) { h_close(); H.why = why; H.net_err = (uint8_t)net; H.st = H_FAIL; log_printf("ota: %s: %s", H.host, why); }
static int h_start(const char *host, const char *path, uint32_t range, sink_fn sink)
{
    if (!host_ok(host) || strlen(host) >= sizeof H.host || strlen(path) >= sizeof H.path) return -1;
    h_close();
    cpy(H.host, sizeof H.host, host); cpy(H.path, sizeof H.path, path);
    H.range = range; H.sink = sink; H.redirs = 0; H.ca_alt = 0; H.why = 0; H.net_err = 0; H.api = streq(host, GH_API);
    H.st = H_DNS; H.t = 0; H.ip = 0; H.cs = 0; H.dns_try = 0; H.t_retry = 0;
    return 0;
}
static struct wli_fsw caw;                  /* the CA file being written, one module command a pass */
static uint8_t ca_i;
static int ca_step(void)                    /* WLI_AGAIN = more, 0 = both files on the module, < 0 = failed */
{
    int r;
    if (ca_written) return 0;
    if (!caw.name) { memset(&caw, 0, sizeof caw); caw.name = ca_i ? CA_LE : CA_GH; caw.data = ca_i ? ca_isrg_x1 : ca_usertrust_rsa;
                     caw.len = ca_i ? (int)sizeof ca_isrg_x1 : (int)sizeof ca_usertrust_rsa; }
    r = wli_fs_step(&caw);
    if (r == WLI_AGAIN) return r;
    if (r < 0) { log_printf("ota: CA file %s not written: %s (%d)", caw.name, wli_errstr(r), r); caw.name = 0; ca_i = 0; return r; }
    caw.name = 0;
    if (++ca_i < 2) return WLI_AGAIN;
    ca_i = 0; ca_written = 1;
    log_printf("ota: the pinned roots written to the module (%s %u bytes, %s %u bytes)", CA_GH, (unsigned)sizeof ca_usertrust_rsa, CA_LE, (unsigned)sizeof ca_isrg_x1);
    return 0;
}
static void civil(uint32_t unix_s, uint32_t v[6])           /* year, month, day, hour, min, sec (H. Hinnant's civil_from_days, as utc.c) */
{
    int32_t z = (int32_t)(unix_s / 86400u) + 719468, era = z / 146097, doe = z - era * 146097, yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    uint32_t r = unix_s % 86400u, mo = (uint32_t)(mp < 10 ? mp + 3 : mp - 9);
    v[0] = (uint32_t)(yoe + era * 400 + (mo <= 2)); v[1] = mo; v[2] = (uint32_t)(doy - (153 * mp + 2) / 5 + 1);
    v[3] = r / 3600u; v[4] = r / 60u % 60u; v[5] = r % 60u;
}
static int build_req(void)
{
    char rg[40];
    rg[0] = 0;
    if (H.range) snprintf_(rg, sizeof rg, "Range: bytes=%u-\r\n", H.range);
    for (const char *q = H.path; *q; q++) if ((uint8_t)*q <= ' ' || (uint8_t)*q >= 0x7F) return -1;     /* (no header injection) */
    H.rlen = snprintf_(H.req, sizeof H.req, "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: open705/%s\r\nAccept: %s\r\n%sAccept-Encoding: identity\r\n%sConnection: close\r\n\r\n",
                       H.path, H.host, FW_VERSION, H.api ? "application/vnd.github+json" : "*/*", H.api ? "X-GitHub-Api-Version: 2022-11-28\r\n" : "", rg);
    H.rpos = 0;
    return H.rlen < (int)sizeof H.req - 1 ? 0 : -1;
}
static int ieq_pfx(const char *l, const char *k)             /* l starts with k (lower case), case-insensitive */
{
    while (*k) if (lc(*l++) != *k++) return 0;
    return 1;
}
static const char *hv(const char *l, const char *k)          /* "Key: value" -> value */
{
    if (!ieq_pfx(l, k)) return 0;
    l += strlen(k);
    while (*l == ' ' || *l == '\t') l++;
    return l;
}
static uint32_t u32_of(const char *s) { uint32_t v = 0; while (dig(*s)) v = v * 10u + (uint32_t)(*s++ - '0'); return v; }
static void head_line(void)
{
    const char *v;
    H.line[H.ll] = 0;
    if (!H.gotstat) {
        H.gotstat = 1;
        if (starts(H.line, "HTTP/1.") && H.line[8] == ' ' && dig(H.line[9]) && dig(H.line[10]) && dig(H.line[11])) H.status = (int)u32_of(H.line + 9);
        else H.status = -1;
        return;
    }
    if ((v = hv(H.line, "content-length:"))) H.clen = dig(*v) ? (int64_t)u32_of(v) : -1;
    else if ((v = hv(H.line, "transfer-encoding:"))) { for (const char *q = v; *q; q++) if (ieq_pfx(q, "chunked")) H.chunked = 1; }
    else if ((v = hv(H.line, "location:"))) { if (H.ltrunc) H.has_loc = 2; else { cpy(H.loc, sizeof H.loc, v); H.has_loc = 1; } }
    else if ((v = hv(H.line, "content-range:"))) {                 /* bytes a-b/total */
        if (ieq_pfx(v, "bytes ")) { const char *q = v + 6; H.cr_start = u32_of(q); while (dig(*q)) q++; if (*q == '-') { q++; while (dig(*q)) q++; }
                                    if (*q == '/') { H.cr_total = u32_of(q + 1); H.has_cr = 1; } }
    }
    else if ((v = hv(H.line, "x-ratelimit-remaining:"))) H.rl_remaining = (int)u32_of(v);
    else if ((v = hv(H.line, "x-ratelimit-reset:"))) H.rl_reset = u32_of(v);
}
static int body(const uint8_t *p, int n)                    /* the de-chunked body to the sink: 1 = the body ended, 0 = more, < 0 = stop */
{
    int i = 0;
    if (!H.chunked) {
        if (H.clen >= 0 && (int64_t)H.got + n > H.clen) n = (int)(H.clen - (int64_t)H.got);
        if (n > 0) { if (H.sink(p, n) < 0) return -1; H.got += (uint32_t)n; }
        return H.clen >= 0 && (int64_t)H.got >= H.clen;
    }
    while (i < n) {
        char c = (char)p[i];
        switch (H.ch) {
        case CH_SIZE:
            if (hexd(lc(c))) { if (H.chunk_left > 0x0FFFFFFFu) { H.why = "chunked encoding: chunk too long"; return -1; }
                               H.chunk_left = H.chunk_left * 16u + (uint32_t)(dig(c) ? c - '0' : lc(c) - 'a' + 10); i++; break; }
            if (c == ';' || c == ' ') { H.ch = CH_EXT; i++; break; }
            if (c == '\r') { i++; break; }
            if (c == '\n') { i++; H.ch = H.chunk_left ? CH_DATA : CH_TRAIL; H.ll = 0; break; }
            H.why = "chunked encoding: bad chunk size"; return -1;
        case CH_EXT: if (c == '\n') { H.ch = H.chunk_left ? CH_DATA : CH_TRAIL; H.ll = 0; } i++; break;
        case CH_DATA: {
            int k = n - i;
            if ((uint32_t)k > H.chunk_left) k = (int)H.chunk_left;
            if (H.sink(p + i, k) < 0) return -1;
            H.got += (uint32_t)k; H.chunk_left -= (uint32_t)k; i += k;
            if (!H.chunk_left) H.ch = CH_CR;
            break; }
        case CH_CR: if (c == '\n') H.ch = CH_SIZE; i++; break;
        case CH_TRAIL:                       /* trailer lines until an empty one */
            if (c == '\n') { if (H.ll == 0) { H.ch = CH_END; return 1; } H.ll = 0; }
            else if (c != '\r') H.ll++;
            i++; break;
        default: return 1;
        }
    }
    return 0;
}
static void redirect(void)
{
    char *u = H.loc, *s;
    int hl;
    h_close();
    if (H.has_loc != 1) { h_fail(H.has_loc ? "redirect: the address is too long" : "redirect without an address", 0); return; }
    if (++H.redirs > MAX_REDIR) { h_fail("too many redirects", 0); return; }
    if (!starts(u, "https://")) { h_fail("redirect to an address that is not https", 0); return; }
    u += 8;
    for (s = u; *s && *s != '/'; s++) { }
    hl = (int)(s - u);
    if (hl < 1 || hl >= (int)sizeof H.host || *s != '/') { h_fail("redirect: no host", 0); return; }
    memcpy(H.host, u, (size_t)hl); H.host[hl] = 0;
    for (int i = 0; i < hl; i++) H.host[i] = lc(H.host[i]);
    if (!host_ok(H.host)) { log_printf("ota: redirect to %s refused", H.host); h_fail("redirect to a host that is not GitHub's", 0); return; }
    if (strlen(s) >= sizeof H.path) { h_fail("redirect: the address is too long", 0); return; }
    cpy(H.path, sizeof H.path, s);
    H.api = 0; H.ca_alt = 0; H.cs = 0;
    H.st = H_DNS; H.t = 0; H.dns_try = 0; H.t_retry = 0;
}
static int cert_err(int st) { return st == -688 || st == -342 || st == -343 || st == -346 || st == -468 || st == -454 || st == -456; }
static const char *tls_text(int st)
{
    switch (st) {
    case -453: return "TLS: the server was NOT verified - refused";
    case -461: return "TLS: certificate date check failed (the time?)";
    case -688: case -342: case -346: case -468: return "TLS: the server certificate is not signed by a pinned root";
    case -722: return "TLS: the certificate is not for this host";
    case -340: case -370: return "TLS: handshake failed (no common protocol / cipher)";
    case -467: return "TLS: a certificate of the chain is revoked";
    case -454: case -456: return "TLS: the root certificate file on the module is missing / bad";
    case -462: return "TLS: handshake timed out";
    case -111: return "connection refused";
    default: return "TLS: connect failed";
    }
}
static void h_step(void)
{
    uint32_t now = ms_now();
    int r;
    switch (H.st) {
    case H_DNS:
        if (!H.t) {
            if (H.t_retry && now - H.t_retry < 2000u) return;     /* (a failed lookup: the next try 2 s later) */
            H.t_retry = 0;
            r = wli_dns_start(H.host, &H.ip);
            if (r == WLI_E_BUSY) return;
            if (r < 0) { log_printf("ota: DNS lookup: %s (%d)", wli_errstr(r), r); h_fail("DNS lookup not sent", 1); return; }
            H.t = ms_stamp_of(now);
            if (r == 1) { H.st = H_CONN; H.t = 0; }
            return;
        }
        r = wli_dns_poll(&H.ip);
        if (r == WLI_AGAIN) { if (now - H.t > DNS_MS) h_fail("DNS: no answer", 1); return; }
        if (r < 0) {
            if (H.dns_try < 2) {            /* 20261225 (the radio): a lookup fails now and then and the next one answers */
                H.dns_try++; H.t = 0; H.t_retry = ms_stamp_of(now);
                log_printf("ota: DNS lookup of %s: %s (%d), again in 2 s", H.host, wli_errstr(r), r);
                return;
            }
            log_printf("ota: DNS lookup of %s: %s (%d)", H.host, wli_errstr(r), r);
            h_fail("DNS: name not found", 1); return;
        }
        H.st = H_CONN; H.t = 0;
        return;
    case H_CONN:
        if (H.cs == 0) {                    /* the module's date (certificate validity), one command */
            struct o705_utc u; uint32_t v[6];
            if (!api_utc_get(&u)) { h_fail("the time is not known (GPS / NTP): certificates cannot be checked", 0); return; }
            if (date_set && now - date_t < 6u * 3600u * 1000u) { H.cs = 1; return; }   /* 20261225: the module keeps its date while powered:
                                                             * set once per power-up (and every 6 h), not before every connection (~86 ms a time) */
            civil(u.unix_s, v);
            if ((r = wli_date_set(v)) < 0) { log_printf("ota: module date not set: %s (%d)", wli_errstr(r), r); h_fail("the module's date could not be set", 1); return; }
            date_set = 1; date_t = now;
            H.cs = 1;
            return;
        }
        if (H.cs == 1) {                    /* the pinned roots on the module (once per power-up of it), one file command a pass */
            r = ca_step();
            if (r == WLI_AGAIN) return;
            if (r < 0) { h_fail("the root certificates could not be written to the module", 1); return; }
            memset(&H.ts, 0, sizeof H.ts);
            H.ts.ca = ca_for(H.host, H.ca_alt); H.ts.host = H.host; H.ts.suites = OTA_SUITES;
            H.cs = 2;
            return;
        }
        if (H.cs == 2) {                    /* the TLS socket and its options, one command a pass */
            r = wli_tls_step(&H.ts);
            if (r == WLI_AGAIN) return;
            if (r < 0) { log_printf("ota: TLS socket: %s (%d, option %u)", wli_errstr(r), r, H.ts.opt); h_fail("no TLS socket", 1); return; }
            H.sd = H.ts.sd;
            if (H.ts.no_store) log_printf("ota: the module refused SL_SO_SECURE_DISABLE_CERTIFICATE_STORE (older service pack): its catalog is checked too");
            if ((r = wli_connect_start(H.sd, H.ip, 443)) < 0) { h_fail("connect not sent", 1); return; }
            H.t = ms_stamp_of(now); H.cs = 3;
            return;
        }
        r = wli_connect_poll(H.sd);
        if (r == WLI_AGAIN) { if (now - H.t > CONN_MS) h_fail("connect / TLS handshake: no answer in 25 s", 1); return; }
        H.tls = r;
        if (r != 0) {
            log_printf("ota: %s:443 with %s: sl_Connect %d", H.host, ca_for(H.host, H.ca_alt), r);
            if (cert_err(r) && !H.ca_alt) {                         /* (the other pinned root, once) */
                h_close(); H.ca_alt = 1; H.cs = 2; memset(&H.ts, 0, sizeof H.ts);
                H.ts.ca = ca_for(H.host, 1); H.ts.host = H.host; H.ts.suites = OTA_SUITES;
                log_printf("ota: trying the other pinned root");
                return;
            }
            h_fail(tls_text(r), r == -111 || r == -462);
            return;
        }
        log_printf("ota: TLS 1.2 to %s verified (%s)", H.host, ca_for(H.host, H.ca_alt));
        if (build_req() < 0) { h_fail("request too long", 0); return; }
        H.st = H_SEND; H.t_act = now;
        return;
    case H_SEND:
        if (!wli_send_room()) { if (now - H.t_act > IDLE_MS) h_fail("send: no module buffer", 1); return; }
        r = wli_send(H.sd, H.req + H.rpos, H.rlen - H.rpos > 512 ? 512 : H.rlen - H.rpos);   /* (512 a pass: a short SPI message) */
        if (r < 0) { h_fail("send failed", 1); return; }
        H.rpos += r; H.t_act = now;
        if (H.rpos >= H.rlen) {
            H.st = H_HEAD; H.ll = 0; H.ltrunc = 0; H.gotstat = 0; H.status = 0; H.clen = -1; H.chunked = 0; H.ch = CH_SIZE; H.chunk_left = 0;
            H.got = 0; H.has_loc = 0; H.has_cr = 0; H.cr_start = H.cr_total = 0; H.rl_remaining = -1; H.rl_reset = 0;
        }
        return;
    case H_HEAD: case H_BODY: {
        uint32_t c0 = ccnt_read();
        for (int k = 0; k < 4 && H.st != H_FAIL && H.st != H_DONE; k++) {          /* up to 4 receives of 512 bytes a pass while under ~6 ms */
            if (k && (ccnt_read() - c0) / (CPU_HZ / 1000u) >= 6u) return;
            if (fbn >= FB_FLUSH) return;    /* (the card write first: ota_poll does it in a pass of its own) */
            int i = 0;
            r = wli_recv_n(H.sd, rb, RX_ASK);
            if (r == WLI_E_AGAIN) { if (now - H.t_act > IDLE_MS) h_fail("no data for 20 s (connection lost)", 1); return; }
            if (r < 0) { h_fail("receive failed (connection lost)", 1); return; }
            H.t_act = now;
            if (r == 0) {                   /* the server closed */
                if (H.st == H_BODY && !H.chunked && H.clen < 0) { H.st = H_DONE; h_close(); return; }
                log_printf("ota: closed by the server after %u body bytes (status %d, length %d, chunked %u, chunk state %u, %u left)", H.got, H.status, (int)H.clen, H.chunked, H.ch, H.chunk_left);
                h_fail(H.st == H_HEAD ? "the server closed before the answer" : "the connection ended before the end of the file", 1);
                return;
            }
            if (H.st == H_HEAD) {
                for (; i < r; i++) {
                    char c = (char)rb[i];
                    if (c == '\n') {
                        if (H.ll == 0 || (H.ll == 1 && H.line[0] == '\r')) { i++; H.st = H_BODY; break; }
                        if (H.line[H.ll - 1] == '\r') H.ll--;
                        head_line(); H.ll = 0; H.ltrunc = 0;
                    } else if (H.ll < (int)sizeof H.line - 1) H.line[H.ll++] = c; else H.ltrunc = 1;
                }
                if (H.st != H_BODY) continue;
                /* the head is complete */
                if (H.status == 301 || H.status == 302 || H.status == 303 || H.status == 307 || H.status == 308) { redirect(); return; }
                if ((H.status == 403 || H.status == 429) && H.rl_remaining == 0) {
                    static char w[72]; uint32_t v[6];
                    civil(H.rl_reset, v);
                    snprintf_(w, sizeof w, "GitHub rate limit (60 an hour): try again after %02u:%02u UTC", v[3], v[4]);
                    h_fail(w, 0); return;
                }
                if (H.status != 200 && H.status != 206) { static char w[40]; snprintf_(w, sizeof w, "HTTP status %d", H.status); h_fail(w, H.status >= 500); return; }
                if (H.status == 206 && (!H.has_cr || H.cr_start != H.range)) { h_fail("206 for another range", 1); return; }
                if (H.status == 200 && H.range) { log_printf("ota: the server ignored the range: from byte 0 again"); H.range = 0; if (H.sink(0, -1) < 0) { h_fail(H.why ? H.why : "restart refused", 0); return; } }
            }
            if (i < r) {
                int e = body(rb + i, r - i);
                if (e < 0) { h_fail(H.why ? H.why : "stopped", 0); return; }
                if (e > 0) { H.st = H_DONE; h_close(); return; }
            } else if (H.st == H_BODY && !H.chunked && H.clen == 0) { H.st = H_DONE; h_close(); return; }

        }
        return; }
    default: return;
    }
}

/* ================================================================ the job: the list, the download, the staging */
enum { O_IDLE, O_LIST, O_SHA, O_FILE, O_STAGE, O_REBOOT, O_DONE, O_FAIL };

static struct {
    uint8_t st, list_st;                    /* list_st: 0 never, 1 busy, 2 ok, 3 failed */
    int pick;                               /* the release picked, -1 none */
    uint8_t var;                            /* 0 = the update package (default), 1 = with the bootloader */
    char list_why[80], why[96];
    /* the download */
    int rel; uint8_t v;                     /* what is being installed */
    char asset[64];
    uint32_t size, got_file, t0, t_reboot;
    uint8_t want[32], resumes, file_open;
    char want_hex[65];
    sha256_t sha;
    char shab[8192]; int shan;
    uint32_t t_list;
} O OTA_RAM;                                /* (ota_init: zeroed, pick = -1) */
static FIL of;

static uint8_t inited, ota_active;        /* ota_active: a job runs (ota_poll has work; set where O.st leaves idle) */
static void ota_init(void)
{
    if (inited) return;
    memset(R, 0, sizeof R); memset(&cr, 0, sizeof cr); memset(&ca_, 0, sizeof ca_); memset(&J, 0, sizeof J); memset(&H, 0, sizeof H);
    memset(rb, 0, sizeof rb); memset(fbuf, 0, sizeof fbuf); memset(&O, 0, sizeof O);
    H.sd = -1; H.rl_remaining = -1; O.pick = -1;
    inited = 1;
}
int ota_busy(void) { return inited && O.st >= O_SHA && O.st <= O_REBOOT; }

static int sink_json(const uint8_t *p, int n) { if (n < 0) { j_reset(); return 0; } j_feed(p, n); if (J.bad) { H.why = "the release list is not in the expected form"; return -1; } return 0; }
static int sink_sha(const uint8_t *p, int n)
{
    if (n < 0) { O.shan = 0; return 0; }
    if (O.shan + n > (int)sizeof O.shab - 1) { H.why = "the checksum file is too long"; return -1; }
    memcpy(O.shab + O.shan, p, (size_t)n); O.shan += n;
    return 0;
}
static int fflush_(void)
{
    UINT bw = 0;
    if (!fbn) return 0;
    if (f_write(&of, fbuf, (UINT)fbn, &bw) != FR_OK || bw != (UINT)fbn) { H.why = "SD card write failed (card full?)"; return -1; }
    fbn = 0;
    return 0;
}
static int fflush_part(void)                 /* 8 kB to the card (a pass of its own), the rest moved down */
{
    UINT bw = 0;
    if (f_write(&of, fbuf, FB_FLUSH, &bw) != FR_OK || bw != FB_FLUSH) { H.why = "SD card write failed (card full?)"; return -1; }
    fbn -= FB_FLUSH; memmove(fbuf, fbuf + FB_FLUSH, (size_t)fbn);
    return 0;
}
static int sink_file(const uint8_t *p, int n)
{
    if (n < 0) {                            /* the server ignored the range: from byte 0 again */
        fbn = 0; O.got_file = 0; sha256_init(&O.sha);
        if (f_lseek(&of, 0) != FR_OK || f_truncate(&of) != FR_OK) { H.why = "SD card: could not start the file again"; return -1; }
        return 0;
    }
    if (O.got_file + (uint32_t)n > O.size) { H.why = "the server sent more than the size of the file"; return -1; }
    sha256_update(&O.sha, p, (uint32_t)n);
    O.got_file += (uint32_t)n;
    while (n > 0) {
        int k = (int)sizeof fbuf - fbn;
        if (k > n) k = n;
        memcpy(fbuf + fbn, p, (size_t)k); fbn += k; p += k; n -= k;
        if (fbn == (int)sizeof fbuf && fflush_() < 0) return -1;
    }
    return 0;
}
static void o_fail(const char *why)
{
    h_close(); H.st = H_IDLE;
    if (O.file_open) { f_close(&of); O.file_open = 0; }
    if (O.st == O_FILE || O.st == O_SHA || O.st == O_STAGE) f_unlink(F_PART);
    cpy(O.why, sizeof O.why, why);
    log_printf("ota: FAILED: %s - nothing installed", why);
    O.st = O_FAIL;
}
static const char *pre_check(int staging)   /* the preconditions of a download (and again of the staging) */
{
    static char w[96];
    struct o705_utc u;
    if (bl_family != 'E' && bl_family != 'J') return "the radio's family (EU / JA) is not known: no package can be chosen";
    if (tx_rx_busy()) return "transmitting: not now";
    if (!power_ota_ok(w, sizeof w)) return w;
    if (!sd_mounted) return "no SD card";
    if (!staging) {
        uint32_t kb;
        if (!wlansvc_sta_up()) return "no WLAN station link (MENU > WLAN)";
        if (!api_utc_get(&u)) return "the time is not known (GPS / NTP): certificates cannot be checked";
        if (sd_free_kb(&kb) == 1 && kb < O.size / 1024u + 256u) return "not enough room on the SD card";
    }
    { FILINFO fi; if (f_stat(F_CMD, &fi) == FR_OK) return "\\OPEN705\\CMD.TXT is waiting on the card: remove it first"; }
    return 0;
}
static int ota_start(int idx, int var)
{
    const struct rel *r;
    const char *w;
    if (ota_busy() || O.st == O_LIST) return O705_ESTATE;
    if (idx < 0 || idx >= n_rel) return O705_ERANGE;
    r = &R[idx];
    if (!r->upd || (var && !r->bl)) { snprintf_(O.why, sizeof O.why, "%s has no %s package for this radio", r->tag, var ? "bootloader" : "update"); O.st = O_FAIL; return O705_EDENIED; }
    if (!r->sha[0]) { snprintf_(O.why, sizeof O.why, "%s has no checksum file: refused", r->tag); O.st = O_FAIL; return O705_EDENIED; }
    O.rel = idx; O.v = (uint8_t)var; O.size = var ? r->bl_size : r->upd_size;
    if (var) snprintf_(O.asset, sizeof O.asset, "OPEN705_%s%s_UPD_WITH_BL%c%c.dat", r->fw, bl_family == 'J' ? "_JA" : "", r->blx[0], r->blx[1]);
    else snprintf_(O.asset, sizeof O.asset, "OPEN705_%s%s_UPD.dat", r->fw, bl_family == 'J' ? "_JA" : "");
    if ((w = pre_check(0))) { cpy(O.why, sizeof O.why, w); O.st = O_FAIL; log_printf("ota: %s %s refused: %s", r->tag, O.asset, w); return O705_EDENIED; }
    if (!O.size || O.size > 0x800000u) { cpy(O.why, sizeof O.why, "the package size is not plausible"); O.st = O_FAIL; return O705_EDENIED; }
    {
        char p[160];
        snprintf_(p, sizeof p, "/" GH_REPO "/releases/download/%s/%s", r->tag, r->sha);
        if (h_start(GH_WEB, p, 0, sink_sha) < 0) { cpy(O.why, sizeof O.why, "bad address"); O.st = O_FAIL; return O705_EINVAL; }
    }
    O.shan = 0; O.resumes = 0; O.why[0] = 0; O.got_file = 0; O.t0 = ms_now();
    O.st = O_SHA; ota_active = 1;
    log_printf("ota: install %s (%s, %u bytes, %s) requested", r->tag, O.asset, O.size, r->pre ? "pre-release" : "release");
    return O705_OK;
}
static int list_start(void)
{
    if (ota_busy()) return O705_ESTATE;
    if (O.st == O_LIST) return O705_OK;
    if (bl_family != 'E' && bl_family != 'J') { O.list_st = 3; cpy(O.list_why, sizeof O.list_why, "the radio's family (EU / JA) is not known"); return O705_EDENIED; }
    if (!wlansvc_sta_up()) { O.list_st = 3; cpy(O.list_why, sizeof O.list_why, "no WLAN station link (MENU > WLAN)"); return O705_ESTATE; }
    j_reset();
    if (h_start(GH_API, "/repos/" GH_REPO "/releases?per_page=10", 0, sink_json) < 0) return O705_EINVAL;
    O.list_st = 1; O.list_why[0] = 0; O.pick = -1; O.var = 0; O.st = O_LIST; O.t_list = ms_now(); ota_active = 1;
    log_printf("ota: reading the release list from " GH_API);
    return O705_OK;
}
/* the .sha256 file: "<64 hex>  <path>/<name>" lines; the one whose last path part is the asset */
static int sha_find(void)
{
    char *p = O.shab, *e;
    O.shab[O.shan] = 0;
    for (; *p; p = e) {
        char *nl = p, *nm;
        while (*nl && *nl != '\n') nl++;
        e = *nl ? nl + 1 : nl;
        *nl = 0;
        if (nl > p && nl[-1] == '\r') nl[-1] = 0;
        if (strlen(p) < 66) continue;
        for (int i = 0; i < 64; i++) if (!hexd(lc(p[i]))) goto next;
        if (p[64] != ' ') continue;
        nm = p + 64; while (*nm == ' ' || *nm == '*') nm++;
        { char *b = nm; for (char *q = nm; *q; q++) if (*q == '/') b = q + 1; nm = b; }
        if (streq(nm, O.asset)) {
            for (int i = 0; i < 64; i++) O.want_hex[i] = lc(p[i]);
            O.want_hex[64] = 0;
            return hex2bin(O.want_hex, O.want, 32) == 0;
        }
next:   ;
    }
    return 0;
}
static int write_small(const char *path, const char *text)
{
    UINT bw = 0; int fr, n = (int)strlen(text);
    fr = f_open(&of, path, FA_WRITE | FA_CREATE_ALWAYS);
    if (fr == FR_OK) { fr = f_write(&of, text, (UINT)n, &bw); if (f_close(&of) != FR_OK && fr == FR_OK) fr = FR_DISK_ERR; }
    return fr == FR_OK && bw == (UINT)n ? 0 : -1;
}
static void stage(void)
{
    const struct rel *r = &R[O.rel];
    const char *w = pre_check(1);
    FILINFO fi;
    char t[200], nonce[40];
    struct o705_utc u;
    if (w) { o_fail(w); return; }
    sd_file_close(); sd_file_changed();
    f_mkdir("/OPEN705");
    if (f_stat(F_REC, &fi) == FR_OK) {      /* a \recovery.dat that is not ours (an ICOM file?) is kept */
        if (f_stat(F_SAV, &fi) == FR_OK) { o_fail("\\recovery.dat and \\recovery.sav are both on the card: remove one"); return; }
        if (f_rename(F_REC, F_SAV) != FR_OK) { o_fail("\\recovery.dat could not be renamed to \\recovery.sav"); return; }
        log_printf("ota: the old \\recovery.dat kept as \\recovery.sav");
    }
    if (f_rename(F_PART, F_REC) != FR_OK) { o_fail("the package could not be renamed to \\recovery.dat"); return; }
    if (O.v) {
        snprintf_(t, sizeof t, "%s\r\n", r->blid);
        if (write_small(F_ALLOW, t) < 0) { f_unlink(F_REC); o_fail("\\OPEN705\\ALLOW_BL.TXT could not be written"); return; }
    } else f_unlink(F_ALLOW);               /* (a token left over from an earlier bootloader update: never used by this package) */
    api_utc_get(&u);
    { char h16[17]; memcpy(h16, O.want_hex, 16); h16[16] = 0; snprintf_(nonce, sizeof nonce, "ota-%s-%u", h16, u.unix_s); }   /* (snprintf_ has no precision) */
    snprintf_(t, sizeof t, "# open705 online update: %s %s, written by fw %s\r\nnonce %s\r\nrecovery\r\nboot\r\n", r->tag, O.asset, FW_VERSION, nonce);
    if (write_small(F_CMD, t) < 0) { f_unlink(F_CMD); f_unlink(F_REC); if (O.v) f_unlink(F_ALLOW); o_fail("\\OPEN705\\CMD.TXT could not be written"); return; }
    log_printf("ota: staged %s as \\recovery.dat (%u bytes, sha256 %s), \\OPEN705\\CMD.TXT nonce %s%s: restarting into the bootloader in %u s",
               O.asset, O.size, O.want_hex, nonce, O.v ? ", \\OPEN705\\ALLOW_BL.TXT" : "", REBOOT_MS / 1000u);
    O.st = O_REBOOT; O.t_reboot = ms_now();
}
static void reboot_now(void)
{
    int d = 0;
    state_flush();                          /* (the operating state + every pending setting first, as the console's bootmenu) */
    if (rx_running()) rx_command(O705_MSG_RX_STOP, 0, 0, &d);
    log_printf("ota: receiver off, watchdog reset - the bootloader installs \\recovery.dat");
    safe_state();
    plat_reset();
}
static void job(void)
{
    uint32_t now = ms_now();
    switch (O.st) {
    case O_LIST:
        h_step();
        if (H.st == H_FAIL) { O.list_st = 3; cpy(O.list_why, sizeof O.list_why, H.why ? H.why : "failed"); O.st = O_IDLE; H.st = H_IDLE; return; }
        if (H.st == H_DONE) {
            H.st = H_IDLE; O.st = O_IDLE;
            if (J.depth || !J.bytes) { O.list_st = 3; cpy(O.list_why, sizeof O.list_why, "the release list ended early"); n_rel = 0; return; }
            O.list_st = 2;
            log_printf("ota: %d releases (%u bytes of JSON) for this radio's family %c", n_rel, J.bytes, bl_family);
        }
        return;
    case O_SHA:
        h_step();
        if (H.st == H_FAIL) { o_fail(H.why ? H.why : "checksum file: failed"); return; }
        if (H.st != H_DONE) return;
        H.st = H_IDLE;
        if (!sha_find()) { o_fail("the checksum file has no line for this package"); return; }
        {
            const char *api = O.v ? R[O.rel].bl_dig : R[O.rel].upd_dig;
            if (api[0] && !streq(api, O.want_hex)) { o_fail("the checksum file and the API disagree: refused"); return; }
        }
        {
            char p[160];
            if (f_open(&of, F_PART, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) { o_fail("SD card: \\OPEN705\\OTA.PRT could not be created"); return; }
            O.file_open = 1; fbn = 0; O.got_file = 0; sha256_init(&O.sha);
            snprintf_(p, sizeof p, "/" GH_REPO "/releases/download/%s/%s", R[O.rel].tag, O.asset);
            h_start(GH_WEB, p, 0, sink_file);
            O.st = O_FILE;
        }
        return;
    case O_FILE:
        if (!power_ota_ok(O.why, sizeof O.why)) { o_fail(O.why); return; }
        if (fbn >= FB_FLUSH) { if (fflush_part() < 0) o_fail(H.why); return; }
        h_step();
        if (H.st == H_FAIL) {
            if (H.net_err && O.resumes < MAX_RESUME && wlansvc_sta_up()) {    /* resumed where it stopped */
                char p[160];
                O.resumes++;
                if (fflush_() < 0) { o_fail(H.why); return; }
                log_printf("ota: %s at %u of %u bytes - resuming (%u of %u)", H.why, O.got_file, O.size, O.resumes, MAX_RESUME);
                snprintf_(p, sizeof p, "/" GH_REPO "/releases/download/%s/%s", R[O.rel].tag, O.asset);
                h_start(GH_WEB, p, O.got_file, sink_file);
                return;
            }
            o_fail(H.why ? H.why : "download failed");
            return;
        }
        if (H.st != H_DONE) return;
        H.st = H_IDLE;
        {
            uint8_t dg[32];
            int fc;
            if (fflush_() < 0) { o_fail(H.why); return; }
            fc = f_close(&of); O.file_open = 0;
            sha256_final(&O.sha, dg);
            if (fc != FR_OK) { o_fail("SD card: closing the file failed"); return; }
            if (O.got_file != O.size) { static char w[80]; snprintf_(w, sizeof w, "size %u, the release says %u: refused, file deleted", O.got_file, O.size); O.st = O_FILE; o_fail(w); return; }
            if (memcmp(dg, O.want, 32)) { O.st = O_FILE; o_fail("SHA-256 mismatch: refused, file deleted"); return; }
            log_printf("ota: %s: %u bytes in %u ms, SHA-256 verified", O.asset, O.got_file, ms_now() - O.t0);
            O.st = O_STAGE;
        }
        return;
    case O_STAGE: stage(); return;
    case O_REBOOT: if (now - O.t_reboot >= REBOOT_MS) reboot_now(); return;
    default: return;
    }
}
void ota_poll(void)
{
    static uint8_t link;
    uint32_t c0, us;
    uint8_t st0, h0, cs0;
    int up_ = wlansvc_sta_up();
    if (link && !up_) { ca_written = 0; date_set = 0; caw.name = 0; ca_i = 0; if (inited && H.sd >= 0) H.sd = -1; }   /* (the module went down: it forgot the sockets;
                                                             * the CA files stay on its flash - written again anyway) */
    link = (uint8_t)up_;
    if (!ota_active) return;                /* (idle: nothing else - this runs every main-loop pass) */
    c0 = ccnt_read();
    st0 = O.st; h0 = H.st; cs0 = H.cs;
    job();
    if (O.st == O_IDLE || O.st == O_DONE || O.st == O_FAIL) ota_active = 0;
    us = (ccnt_read() - c0) / (CPU_HZ / 1000000u);
    if (us > ota_poll_us_max) ota_poll_us_max = us;
    if (st0 < 8 && us > ota_us_st[st0]) ota_us_st[st0] = us;      /* (tests: the longest pass per job state / HTTP state before it) */
    if (h0 < 8 && us > ota_us_hst[h0]) ota_us_hst[h0] = us;
    if (h0 == H_CONN && cs0 < 4 && us > ota_us_cs[cs0]) ota_us_cs[cs0] = us;   /* (20261225: the connect steps: date, roots, socket, handshake) */
}

/* ================================================================ settings keys (none stored) and the console */
static int keyis(const char *kv, const char *k, const char **v)
{
    int i = 0;
    while (k[i] && kv[i] == k[i]) i++;
    if (k[i] || kv[i] != '=') return 0;
    *v = kv + i + 1;
    return 1;
}
static int cmp_fw(const char *fw) { int c = strcmp(fw, FW_VERSION); return c < 0 ? -1 : c > 0; }
static int rel_text(int i, char *o, int cap)                /* otarel<n>: "<tag>,<fw>,<date>,<flags>,<update bytes>,<bootloader bytes>,<bl x.y>" */
{
    const struct rel *r = &R[i];
    char f[8]; int k = 0, c = r->fw[0] ? cmp_fw(r->fw) : 0;
    if (r->fw[0]) f[k++] = c == 0 ? 'I' : c > 0 ? 'N' : 'O';
    if (r->pre) f[k++] = 'P';
    if (!r->upd) f[k++] = 'X';
    if (r->bl) f[k++] = 'B';
    f[k] = 0;
    return snprintf_(o, cap, "%s,%s,%s,%s,%u,%u,%s", r->tag, r->fw[0] ? r->fw : "-", r->date[0] ? r->date : "-", f, r->upd ? r->upd_size : 0u,
                     r->bl ? r->bl_size : 0u, r->bl ? r->blver : "-");
}
static int stat_text(char *o, int cap)
{
    switch (O.st) {
    case O_LIST: return snprintf_(o, cap, "reading the release list ...");
    case O_SHA: return snprintf_(o, cap, "%s: reading the checksums ...", R[O.rel].tag);
    case O_FILE: return snprintf_(o, cap, "%s: downloading %u %% (%u of %u kB)%s", R[O.rel].tag, O.size ? (uint32_t)((uint64_t)O.got_file * 100u / O.size) : 0u,
                                  O.got_file / 1024u, O.size / 1024u, O.resumes ? ", resumed" : "");
    case O_STAGE: return snprintf_(o, cap, "%s: verified, preparing the install ...", R[O.rel].tag);
    case O_REBOOT: return snprintf_(o, cap, "%s verified: restarting into the bootloader ...", R[O.rel].tag);
    case O_FAIL: return snprintf_(o, cap, "failed: %s", O.why);
    default: break;
    }
    if (O.list_st == 1) return snprintf_(o, cap, "reading the release list ...");
    if (O.list_st == 3) return snprintf_(o, cap, "release list: %s", O.list_why);
    if (O.list_st == 2) return snprintf_(o, cap, "%d releases, installed %s%s%s", n_rel, FW_VERSION, O.pick >= 0 ? ", picked " : "", O.pick >= 0 ? R[O.pick].tag : "");
    return snprintf_(o, cap, "installed %s - not checked yet", FW_VERSION);
}
int ota_get(char *kv, int cap)
{
    ota_init();
    int n;
    if (kv[0] != 'o' || kv[1] != 't' || kv[2] != 'a') return 0;
    if (streq(kv, "otastat")) { n = snprintf_(kv, cap, "otastat="); stat_text(kv + n, cap - n); return 1; }
    if (streq(kv, "otalist")) {
        const char *v = O.list_st == 1 ? "busy" : O.list_st == 3 ? O.list_why : "";
        if (O.list_st == 2) snprintf_(kv, cap, "otalist=%d", n_rel); else snprintf_(kv, cap, "otalist=%s", v);
        return 1;
    }
    if (streq(kv, "otapick")) { snprintf_(kv, cap, "otapick=%d", O.pick); return 1; }
    if (streq(kv, "otavar")) { snprintf_(kv, cap, "otavar=%s", O.var ? "bl" : "upd"); return 1; }
    if (streq(kv, "otafam")) { snprintf_(kv, cap, "otafam=%s", bl_family == 'J' ? "JA" : bl_family == 'E' ? "EU" : "unknown"); return 1; }
    if (starts(kv, "otarel") && dig(kv[6])) {
        int i = 0;
        for (const char *q = kv + 6; *q; q++) { if (!dig(*q)) return 0; i = i * 10 + (*q - '0'); }
        n = snprintf_(kv, cap, "otarel%d=", i);
        if (O.list_st == 2 && i < n_rel) rel_text(i, kv + n, cap - n);
        return 1;
    }
    return 0;
}
int ota_put(const char *kv)
{
    ota_init();
    const char *v;
    if (kv[0] != 'o' || kv[1] != 't' || kv[2] != 'a') return 0;
    if (keyis(kv, "otacheck", &v)) { int r; if (!streq(v, "1")) return -O705_ERANGE; r = list_start(); return r == O705_OK ? 1 : -r; }
    if (keyis(kv, "otapick", &v)) {
        int i = 0;
        if (!dig(*v)) return -O705_ERANGE;
        for (; *v; v++) { if (!dig(*v) || i > 99) return -O705_ERANGE; i = i * 10 + (*v - '0'); }
        if (O.list_st != 2 || i >= n_rel) return -O705_ERANGE;
        if (ota_busy()) return -O705_ESTATE;
        O.pick = i; O.var = 0;                              /* (another release: the default package again) */
        return 1;
    }
    if (keyis(kv, "otavar", &v)) {
        if (streq(v, "upd")) { O.var = 0; return 1; }
        if (!streq(v, "bl")) return -O705_ERANGE;
        if (O.pick < 0 || !R[O.pick].bl) return -O705_EDENIED;   /* (no bootloader package in the release picked) */
        if (ota_busy()) return -O705_ESTATE;
        O.var = 1; return 1;
    }
    if (keyis(kv, "otaget", &v)) {
        int r;
        if (streq(v, "0")) { if (ota_busy() && O.st != O_REBOOT && O.st != O_STAGE) { o_fail("cancelled"); } return 1; }
        if (!streq(v, "1")) return -O705_ERANGE;
        if (O.pick < 0) return -O705_ESTATE;
        r = ota_start(O.pick, O.var);
        return r == O705_OK ? 1 : -r;
    }
    if (starts(kv, "otalist=") || starts(kv, "otastat=") || starts(kv, "otarel") || starts(kv, "otafam=")) return -O705_EDENIED;   /* (read only) */
    return 0;
}
int ota_console(const char *a, char *o, int cap)
{
    ota_init();
    char w[24], b[160];
    int n = 0, i = 0;
    while (*a == ' ') a++;
    for (; a[i] && a[i] != ' ' && i < (int)sizeof w - 1; i++) w[i] = a[i];
    w[i] = 0; a += i; while (*a == ' ') a++;
    if (!w[0] || streq(w, "stat") || streq(w, "status")) {
        stat_text(b, sizeof b);
        return snprintf_(o, cap, "ota: %s\nota: family %s, installed %s, TLS roots on the module: %s, poll max %u us"
                         "\nota: longest pass (us): DNS %u, module date %u, roots to the module %u, TLS socket %u, handshake %u, request %u, header %u, body %u", b,
                         bl_family == 'J' ? "JA" : bl_family == 'E' ? "EU" : "unknown", FW_VERSION, ca_written ? "written" : "not yet", ota_poll_us_max,
                         ota_us_hst[H_DNS], ota_us_cs[0], ota_us_cs[1], ota_us_cs[2], ota_us_cs[3], ota_us_hst[H_SEND], ota_us_hst[H_HEAD], ota_us_hst[H_BODY]);   /* (20261225: where the longest main-loop pass goes) */
    }
    if (streq(w, "check")) { int r = list_start(); return snprintf_(o, cap, r == O705_OK ? "ota: reading the release list - `ota list` in a few seconds" : "ota: refused (%d): %s", r, O.list_why); }
    if (streq(w, "list")) {
        if (O.list_st != 2) {
            if (O.list_st != 1 && O.st != O_LIST) { int r = list_start(); if (r != O705_OK) return snprintf_(o, cap, "ota: refused (%d): %s", r, O.list_why); }
            return snprintf_(o, cap, "ota: reading the release list - `ota list` again in a few seconds");
        }
        n = snprintf_(o, cap, "ota: %d releases for family %s (installed %s):", n_rel, bl_family == 'J' ? "JA" : "EU", FW_VERSION);
        for (int k = 0; k < n_rel && n < cap - 120; k++) {
            const struct rel *r = &R[k]; int c = r->fw[0] ? cmp_fw(r->fw) : 0;
            n += snprintf_(o + n, cap - n, "\n %d %-12s %s %s %s%s%s%s", k, r->tag, r->fw[0] ? r->fw : "-----------", r->date[0] ? r->date : "-",
                           !r->upd ? "no package for this radio" : c == 0 ? "installed" : c > 0 ? "newer" : "older", r->pre ? ", pre-release" : "",
                           r->bl ? ", bootloader " : "", r->bl ? r->blver : "");
        }
        return n;
    }
    if (streq(w, "get")) {
        char tag[24]; int k, bl = 0, r;
        for (i = 0; a[i] && a[i] != ' ' && i < (int)sizeof tag - 1; i++) tag[i] = a[i];
        tag[i] = 0; a += i; while (*a == ' ') a++;
        if (streq(a, "bl")) bl = 1; else if (*a) return snprintf_(o, cap, "usage: ota get <tag> [bl]");
        if (O.list_st != 2) return snprintf_(o, cap, "ota: no release list yet - `ota check` first");
        for (k = 0; k < n_rel && !streq(R[k].tag, tag); k++) { }
        if (k == n_rel) return snprintf_(o, cap, "ota: no release %s in the list", tag);
        O.pick = k; O.var = (uint8_t)bl;
        r = ota_start(k, bl);
        if (r != O705_OK) return snprintf_(o, cap, "ota: refused: %s", O.why);
        return snprintf_(o, cap, "ota: %s %s (%u bytes): downloading - `ota stat` for the progress; the radio restarts into the bootloader when verified", tag, O.asset, O.size);
    }
    if (streq(w, "cancel")) { if (ota_busy() && O.st != O_REBOOT && O.st != O_STAGE) { o_fail("cancelled"); return snprintf_(o, cap, "ota: cancelled"); } return snprintf_(o, cap, "ota: nothing to cancel"); }
    if (streq(w, "ca")) {
        if (!wlansvc_sta_up()) return snprintf_(o, cap, "ota: the WLAN station is not up");
        if (streq(a, "del")) { int r1 = wli_fs_del(CA_GH), r2 = wli_fs_del(CA_LE); ca_written = 0; return snprintf_(o, cap, "ota: deleted from the module: %s %d, %s %d", CA_GH, r1, CA_LE, r2); }
        return snprintf_(o, cap, "ota: on the module: %s %d bytes (want %u), %s %d bytes (want %u)", CA_GH, wli_fs_size(CA_GH), (unsigned)sizeof ca_usertrust_rsa,
                         CA_LE, wli_fs_size(CA_LE), (unsigned)sizeof ca_isrg_x1);
    }
    return snprintf_(o, cap, "usage: ota [stat] | check | list | get <tag> [bl] | cancel | ca [del]");
}
