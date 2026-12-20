/* ts.c - see ts.h.  Copyright (C) 2026 SQ6EMM and the open705 contributors.  GPL-3.0-or-later.  Own code, written from
 * ISO/IEC 13818-1 (packets, PSI, PES) and ETSI EN 300 468 (SDT, service descriptor). */
#include "ts.h"

#define PID_NONE 0x1FFFu

uint32_t ts_crc32(const uint8_t *p, size_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    while (n--) {
        c ^= (uint32_t)*p++ << 24;
        for (int k = 0; k < 8; k++) c = c & 0x80000000u ? c << 1 ^ 0x04C11DB7u : c << 1;
    }
    return c;
}
const char *ts_stream_name(uint8_t t)
{
    switch (t) {
    case 0x01: return "MPEG-1";
    case 0x02: return "MPEG-2";
    case 0x1B: return "H.264";
    case 0x24: return "H.265";
    case 0x03: case 0x04: return "MP2";
    case 0x0F: return "AAC";
    case 0x11: return "AAC-LATM";
    case 0x81: return "AC-3";
    default: return "?";
    }
}
static int is_video(uint8_t t) { return t == 0x1B || t == 0x24 || t == 0x01 || t == 0x02; }
static int is_audio(uint8_t t) { return t == 0x03 || t == 0x04 || t == 0x0F || t == 0x11 || t == 0x81; }

static void reset_video(ts_demux_t *d) { d->vcc_ok = 0; d->vdisc = 0; d->vstarted = 0; d->pes_need = 0; d->pes_hlen = 0; }
void ts_init(ts_demux_t *d, ts_es_cb cb, void *user)
{
    uint8_t *b = (uint8_t *)d;
    for (size_t i = 0; i < sizeof *d; i++) b[i] = 0;
    d->cb = cb; d->user = user;
    d->in.pmt_pid = d->in.video_pid = d->in.audio_pid = d->in.pcr_pid = PID_NONE;
}
const ts_info_t *ts_info(const ts_demux_t *d) { return &d->in; }

static void copy_name(char *dst, const uint8_t *s, int n)
{
    int k = 0;
    if (n > 0 && s[0] < 0x20) { s++; n--; }                               /* character table selector (EN 300 468 annex A) */
    for (int i = 0; i < n && k < TS_NAME - 1; i++) if (s[i] >= 0x20 && s[i] < 0x7F) dst[k++] = (char)s[i];
    dst[k] = 0;
}
/* ---- complete PSI sections */
static void got_pat(ts_demux_t *d, const uint8_t *s, int len)
{
    for (int i = 8; i + 4 <= len - 4; i += 4) {
        uint16_t prog = (uint16_t)(s[i] << 8 | s[i + 1]), pid = (uint16_t)((s[i + 2] & 0x1F) << 8 | s[i + 3]);
        if (!prog) continue;                                              /* network PID */
        if (pid != d->in.pmt_pid) {
            d->in.pmt_pid = pid; d->in.have_pmt = 0; d->pmt.on = 0; d->pmt_have_version = 0;
            d->in.video_pid = d->in.audio_pid = d->in.pcr_pid = PID_NONE; d->in.video_type = d->in.audio_type = 0;
            reset_video(d);
        }
        d->in.program = prog;
        break;
    }
    d->in.have_pat = 1;
}
static void got_pmt(ts_demux_t *d, const uint8_t *s, int len)
{
    int pil = (s[10] & 0x0F) << 8 | s[11], i = 12 + pil;
    uint16_t vpid = PID_NONE, apid = PID_NONE; uint8_t vt = 0, at = 0;
    if ((uint16_t)(s[3] << 8 | s[4]) != d->in.program && d->in.program) return;
    d->in.pcr_pid = (uint16_t)((s[8] & 0x1F) << 8 | s[9]);
    while (i + 5 <= len - 4) {
        uint8_t t = s[i]; uint16_t pid = (uint16_t)((s[i + 1] & 0x1F) << 8 | s[i + 2]); int el = (s[i + 3] & 0x0F) << 8 | s[i + 4];
        if (is_video(t) && vpid == PID_NONE) { vpid = pid; vt = t; }
        if (is_audio(t) && apid == PID_NONE) { apid = pid; at = t; }
        i += 5 + el;
    }
    if (vpid != d->in.video_pid) reset_video(d);
    d->in.video_pid = vpid; d->in.video_type = vt; d->in.audio_pid = apid; d->in.audio_type = at;
    d->in.have_pmt = 1;
}
static void got_sdt(ts_demux_t *d, const uint8_t *s, int len)
{
    int i = 11, found = 0;
    while (i + 5 <= len - 4 && !found) {
        uint16_t sid = (uint16_t)(s[i] << 8 | s[i + 1]); int dl = (s[i + 3] & 0x0F) << 8 | s[i + 4], j = i + 5, end = j + dl;
        if (end > len - 4) break;
        if (!d->in.program || sid == d->in.program) {
            while (j + 2 <= end) {
                int tag = s[j], l = s[j + 1];
                if (j + 2 + l > end) break;
                if (tag == 0x48 && l >= 3) {
                    int pl = s[j + 3], nl = 4 + pl < 2 + l ? s[j + 4 + pl] : 0;
                    if (4 + pl + nl <= 2 + l + 1) {
                        d->in.service_type = s[j + 2];
                        copy_name(d->in.provider, s + j + 4, pl);
                        copy_name(d->in.service, s + j + 5 + pl, nl);
                        found = 1;
                    }
                }
                j += 2 + l;
            }
        }
        i = end;
    }
    if (found) d->in.have_sdt = 1;
}
static void section_done(ts_demux_t *d, struct ts_sec *x, uint16_t pid)
{
    const uint8_t *s = x->buf; int len = x->len;
    x->on = 0;
    if (len < 12 || !(s[1] & 0x80)) return;                               /* (section_syntax_indicator: every table used here has it) */
    if (ts_crc32(s, (size_t)len) != 0) { d->in.crc_errors++; return; }
    if (!(s[5] & 1)) return;                                              /* current_next_indicator = 0: not yet valid */
    if (pid == 0 && s[0] == 0x00) got_pat(d, s, len);
    else if (pid == d->in.pmt_pid && s[0] == 0x02) got_pmt(d, s, len);
    else if (pid == 0x11 && s[0] == 0x42) got_sdt(d, s, len);
}
static void sec_bytes(ts_demux_t *d, struct ts_sec *x, uint16_t pid, const uint8_t *p, int n)
{
    while (n > 0 && x->on) {
        int k;
        if (x->len < 3) { x->buf[x->len++] = *p++; n--; if (x->len == 3) { x->need = (uint16_t)(3 + ((x->buf[1] & 0x0F) << 8 | x->buf[2])); if (x->need > sizeof x->buf || x->buf[0] == 0xFF) { x->on = 0; return; } } continue; }
        k = x->need - x->len; if (k > n) k = n;
        for (int i = 0; i < k; i++) x->buf[x->len + i] = p[i];
        x->len = (uint16_t)(x->len + k); p += k; n -= k;
        if (x->len == x->need) {
            section_done(d, x, pid);
            if (n > 0 && *p != 0xFF) { x->on = 1; x->len = 0; x->need = 0; }   /* another section follows in this packet */
        }
    }
}
static void psi_packet(ts_demux_t *d, struct ts_sec *x, uint16_t pid, const uint8_t *p, int n, int pusi)
{
    if (pusi) {
        int ptr = p[0];
        if (1 + ptr > n) { x->on = 0; return; }
        if (x->on) sec_bytes(d, x, pid, p + 1, ptr);                     /* the end of the section in progress */
        x->on = 1; x->len = 0; x->need = 0;
        sec_bytes(d, x, pid, p + 1 + ptr, n - 1 - ptr);
    } else if (x->on) sec_bytes(d, x, pid, p, n);
}
/* ---- video PES */
static void deliver(ts_demux_t *d, const uint8_t *p, int n, int start, int have_pts, uint64_t pts)
{
    if (!d->cb || (n <= 0 && !start)) return;
    d->cb(d->user, p, (size_t)(n > 0 ? n : 0), start, have_pts, pts, d->vdisc);
    d->vdisc = 0;
    if (n > 0) d->in.video_bytes += (uint32_t)n;
}
static void pes_header_done(ts_demux_t *d, const uint8_t *rest, int n)
{
    const uint8_t *h = d->pes_hdr; int have_pts = 0; uint64_t pts = 0;
    if (h[0] || h[1] || h[2] != 1) { d->vstarted = 0; return; }           /* not a PES start: wait for the next one */
    if ((h[7] & 0x80) && d->pes_hlen >= 14)
        { pts = (uint64_t)(h[9] & 0x0E) << 29 | (uint64_t)h[10] << 22 | (uint64_t)(h[11] & 0xFE) << 14 | (uint64_t)h[12] << 7 | h[13] >> 1; have_pts = 1; }
    d->vstarted = 1; d->in.pes++;
    deliver(d, rest, n, 1, have_pts, pts);
}
static void video_packet(ts_demux_t *d, const uint8_t *p, int n, int pusi)
{
    if (pusi) { d->pes_hlen = 0; d->pes_need = 9; }
    if (d->pes_need) {                                                    /* collecting the PES header (it may span packets) */
        while (n > 0 && d->pes_hlen < d->pes_need) {
            d->pes_hdr[d->pes_hlen++] = *p++; n--;
            if (d->pes_hlen == 9) { int need = 9 + d->pes_hdr[8]; d->pes_need = (uint8_t)(need > (int)sizeof d->pes_hdr ? (int)sizeof d->pes_hdr : need); }
        }
        if (d->pes_hlen < d->pes_need) return;
        d->pes_need = 0;
        pes_header_done(d, p, n);
        return;
    }
    if (d->vstarted) deliver(d, p, n, 0, 0, 0);
}

void ts_push(ts_demux_t *d, const uint8_t pkt[TS_PKT])
{
    uint16_t pid; int afc, cc, pusi, off = 4;
    d->in.packets++;
    if (pkt[0] != 0x47) { d->in.bad++; return; }
    pid = (uint16_t)((pkt[1] & 0x1F) << 8 | pkt[2]);
    if (pkt[1] & 0x80) { d->in.bad++; if (pid == d->in.video_pid) d->vdisc = 1; return; }   /* transport_error_indicator */
    if (pid == PID_NONE) { d->in.nulls++; return; }
    afc = pkt[3] >> 4 & 3; cc = pkt[3] & 15; pusi = (pkt[1] & 0x40) != 0;
    if (afc & 2) {
        int al = pkt[4];
        if (al > 183) return;
        if (al >= 7 && (pkt[5] & 0x10) && pid == d->in.pcr_pid) {
            uint64_t base = (uint64_t)pkt[6] << 25 | (uint64_t)pkt[7] << 17 | (uint64_t)pkt[8] << 9 | (uint64_t)pkt[9] << 1 | pkt[10] >> 7;
            d->in.pcr27m = base * 300u + ((pkt[10] & 1u) << 8 | pkt[11]); d->in.have_pcr = 1; d->in.pcr_count++;
        }
        if (al && (pkt[5] & 0x80)) {                                      /* discontinuity_indicator: the counter may jump */
            if (pid == d->in.video_pid) d->vcc_ok = 0;
            for (int k = 0; k < 3; k++) d->cc[k][1] = 0;
        }
        off = 5 + al;
    }
    if (!(afc & 1) || off >= TS_PKT) return;                              /* no payload */
    /* continuity: the PSI PIDs and the video PID; a repeated packet (same counter) is dropped */
    {
        uint8_t *c = 0, *ok = 0;
        int k = pid == 0 ? 0 : pid == d->in.pmt_pid ? 1 : pid == 0x11 ? 2 : -1;
        if (k >= 0) { c = &d->cc[k][0]; ok = &d->cc[k][1]; }
        else if (pid == d->in.video_pid) { c = &d->vcc; ok = &d->vcc_ok; }
        if (c) {
            if (*ok && cc == *c) return;
            if (*ok && cc != ((*c + 1) & 15)) {
                d->in.cc_errors++;
                if (k >= 0) { struct ts_sec *x = k == 0 ? &d->pat : k == 1 ? &d->pmt : &d->sdt; x->on = 0; }
                else d->vdisc = 1;
            }
            *c = (uint8_t)cc; *ok = 1;
        }
    }
    if (pid == 0) psi_packet(d, &d->pat, pid, pkt + off, TS_PKT - off, pusi);
    else if (pid == d->in.pmt_pid) psi_packet(d, &d->pmt, pid, pkt + off, TS_PKT - off, pusi);
    else if (pid == 0x11) psi_packet(d, &d->sdt, pid, pkt + off, TS_PKT - off, pusi);
    else if (pid == d->in.video_pid) video_packet(d, pkt + off, TS_PKT - off, pusi);
}
