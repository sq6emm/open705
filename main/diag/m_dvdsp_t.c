/* open705 module DV-DSP - tests (group m_dvdsp) and the console command `dv ...` on top of main/diag/m_dvdsp.c.
 * Every test brings the DSP up by itself (FPGA, boot select 3, reset release) and leaves it in reset.
 * `dv <sub>` runs the same test through the runner (rails, time limit, fault path) with every frame printed.
 * What each sequence replicates from stock and what is this module's own: main/diag/M_DVDSP.md. */
#include "diag.h"
#include "m_dvdsp.h"

void bg_poll(void);
static int p_n;                         /* console parameter: records / seconds (0 = default) */
static uint8_t p_raw[48]; static int p_rawn = -1;

static const uint8_t ambe_silence[9] = { 0x9E, 0x8D, 0x32, 0x88, 0x26, 0x1A, 0x3F, 0x61, 0xE8 };   /* JARL STD 6.0a 6.6 */
static const char loop_msg[21] = "OPEN705 DV LOOP TEST";

#define OPEN() do { const char *why_; if (dv_open(&why_)) return t_fail(c, "DV-DSP: %s", why_); } while (0)

/* one 70 record: [ctr][seq][AMBE 9][slow data 3]; i = frame number, last = end flag */
static void net_record(uint8_t *r, int i, int last, const uint8_t *ambe)
{
    static const uint8_t sync[3] = { 0x55, 0x2D, 0x16 }, endp[3] = { 0x55, 0x55, 0x55 };
    uint8_t blk[6]; int sf = i % 21, b = (i - i / 21 - 1) / 2;         /* b = slow-data block number of this frame pair */
    r[0] = (uint8_t)i; r[1] = (uint8_t)(sf | (last ? 0x40 : 0));
    memcpy(r + 2, ambe, 9);
    if (last) { memcpy(r + 11, endp, 3); return; }
    if (!sf) { memcpy(r + 11, sync, 3); return; }
    if (b < 4) { blk[0] = (uint8_t)(0x40 | b); memcpy(blk + 1, loop_msg + 5 * b, 5); } else memset(blk, 0x66, 6);
    dv_scramble3(r + 11, (sf & 1) ? blk : blk + 3);
}
/* send n records at the 20 ms frame rate, one outstanding (stock waits for 71 before the next); returns records acknowledged */
static int net_stream(int n, const uint8_t (*recs)[14])
{
    uint8_t r[14]; uint16_t a0 = dv.n_ack71; int i;
    for (i = 0; i < n && !test_expired(); i++) {
        uint32_t t0 = ms_now();
        if (recs) memcpy(r, recs[i], 14); else net_record(r, i, i == n - 1, ambe_silence);
        if (dv_send(DVQ_NETVOICE, r, 14) != 1) break;
        if (!dv_wait(&dv.n_ack71, (uint16_t)(a0 + i + 1), 300)) break;
        while (ms_now() - t0 < 20u) { dv_poll(); bg_poll(); }
    }
    return dv.n_ack71 - a0;
}
static int terminal(void) { return dv_ctl(DVC0_DV, 0, 0, DVC3_STOCK_TERM, 0, 0) == 1; }

/* ---- 1. link: version frame after boot, identify request, status frame, idle line ---- */
int t_dvver(struct tctx *c)
{
    int ok, st0, bad;
    OPEN();
    ok = dv_ident();
    dv_idle(20);
    st0 = dv.n_status; bad = dv.n_bad + dv.n_badlen + dv.n_unknown;
    dv_close();
    if (!ok) return t_fail(c, "version after boot (%s) but no answer to the identify request 00", dv.ver_shown);
    if (bad) return t_fail(c, "framing: %u bad bytes, %u bad lengths, %u unknown frames (last %02x)", dv.n_bad, dv.n_badlen, dv.n_unknown, dv.last_unknown);
    if (strncmp(dv.ver_tag, "1.41", 4)) return t_warn(c, "DV DSP %s, tag %s is not the 1.41 stock 1.40 expects; %u status frames", dv.ver_shown, dv.ver_tag, st0);
    dv.ver_shown[4] = dv.ver_tag[4] = 0;
    return t_pass(c, "DV DSP %s (tag %s, flags %02x%02x%02x%02x), identify answered, status %02x %02x, %u frames, %u stray byte(s) at boot (last %02x)",
                  dv.ver_shown, dv.ver_tag, dv.ver_flags[0], dv.ver_flags[1], dv.ver_flags[2], dv.ver_flags[3], dv.status[0], dv.status[1], dv.n_frames, dv.n_boot, dv.boot_byte);
}

/* ---- 2. modes: the control block for DV receive, squelch open, terminal, access point, off; the stock
 * configuration requests 30 / 31; request 72 after each as the read-back the DSP offers ---- */
int t_dvmode(struct tctx *c)
{
    static const struct { const char *name; uint8_t p[6]; } m[5] = {
        { "dv",   { DVC0_DV, 0, 0, 0, 0, 0 } },
        { "busy", { DVC0_DV | DVC0_RXBUSY, 0, 0, 0, 0, 0 } },
        { "term", { DVC0_DV, 0, 0, DVC3_STOCK_TERM, 0, 0 } },
        { "ap",   { DVC0_DV, DVC1_AP, 0, 0, 0, 0 } },
        { "off",  { 0, 0, 0, 0, 0, 0 } },
    };
    uint8_t r[5]; int i, ok = 1, alive, bad;
    OPEN();
    for (i = 0; i < 5 && ok; i++) {
        uint16_t n = dv.n_r73;
        ok = dv_send(DVQ_CTL, m[i].p, 6) == 1;
        if (ok && i == 0) ok = dv_cfg_stock();
        dv_idle(20);
        if (ok) ok = dv_send(DVQ_QUERY, 0, 0) == 1 && dv_wait(&dv.n_r73, (uint16_t)(n + 1), 500);
        r[i] = dv.r73;
    }
    alive = ok && dv_ident();
    bad = dv.n_bad + dv.n_badlen + dv.n_unknown;
    dv_close();
    if (!ok) return t_fail(c, "mode %s: request not sent or no answer 73 to the query 72 (%u sent, %u frames)", m[i - 1].name, dv.n_sent, dv.n_frames);
    if (!alive) return t_fail(c, "all modes set, but the identify request afterwards got no answer");
    if (bad) return t_fail(c, "framing: %u bad bytes, %u bad lengths, %u unknown frames (last %02x)", dv.n_bad, dv.n_badlen, dv.n_unknown, dv.last_unknown);
    return t_pass(c, "73: dv %02x busy %02x terminal %02x ap %02x off %02x; 30/31 sent; %u requests, link alive after",
                  r[0], r[1], r[2], r[3], r[4], dv.n_sent);
}

/* what a looped stream has to bring back; 0 = good, else text in why */
static int loop_check(char *why, int cap, const uint8_t *h39, int n, int acked, int msg_wanted)
{
    char m[21]; int got = dv_message(m);
    if (acked != n) return snprintf_(why, cap, "%d of %d records acknowledged (71), last ctr %02x, status %02x %02x", acked, n, dv.ack71, dv.status[0], dv.status[1]);
    if (dv.ack_miss) return snprintf_(why, cap, "%u acknowledge counters out of order", dv.ack_miss);
    if (!dv.n_sync) return snprintf_(why, cap, "no status frame with the sync bit (status %02x %02x, %u frames)", dv.status[0], dv.status[1], dv.n_status);
    if (!dv.n_rxhdr) return snprintf_(why, cap, "records acknowledged but no header frame 04 came back");
    if (memcmp(dv.rxhdr, h39, DV_HDR)) return snprintf_(why, cap, "header frame 04 differs from the header sent");
    if (!dv_header_ok(dv.rxhdr)) return snprintf_(why, cap, "header frame 04: CRC %02x%02x is not the P_FCS of its 39 bytes", dv.rxhdr[40], dv.rxhdr[39]);
    if (msg_wanted && (got != 0x0F || memcmp(m, loop_msg, 20))) return snprintf_(why, cap, "slow data: message \"%s\" (blocks %x of f), %u blocks", m, got, dv.n_slow);
    if (!dv.n_eot) return snprintf_(why, cap, "no end frame 0c after the last record (status %02x %02x)", dv.status[0], dv.status[1]);
    if (dv.status[0] & DVS_SYNC) return snprintf_(why, cap, "end frame came, but the status keeps the sync bit (%02x)", dv.status[0]);
    return 0;
}

/* ---- 3. test pattern through the DSP: terminal mode, a network header (74) and records (70) carrying
 * a known header + 20-character message; the DSP reports it like a received call: status sync, header 04
 * with its CRC, slow-data blocks 08 (descrambled), end 0c. The decode side of the CPU (header fields, CRC,
 * message assembly) is checked on what comes back. ---- */
int t_dvloop(struct tctx *c)
{
    uint8_t h[DV_HDR]; char why[96], my[9]; int n = p_n ? p_n : 42, acked = 0, ok, r, bad;
    if (n < 12) n = 12;
    if (n > 250) n = 250;
    OPEN();
    dv_header(h, 0, "DIRECT", "DIRECT", "CQCQCQ", "O705TEST", "LOOP");
    ok = dv_ctl(DVC0_DV, 0, 0, 0, 0, 0) == 1 && dv_cfg_stock() && terminal();
    dv_idle(20);
    if (ok) ok = dv_send(DVQ_NETHDR, h, DV_HDR) == 1;
    if (ok) { dv_idle(20); acked = net_stream(n, 0); }
    if (ok) { dv_wait(&dv.n_eot, 1, 1500); dv_idle(100); }
    r = ok ? loop_check(why, sizeof why, h, n, acked, 1) : 0;
    bad = dv.n_bad + dv.n_badlen + dv.n_unknown;
    dv_field(my, dv.rxhdr + 27, 8);
    dv_ctl(0, 0, 0, 0, 0, 0);
    dv_close();
    if (!ok) return t_fail(c, "a request of the loop was not sent (%u sent): RSPI0", dv.n_sent);
    if (r) return t_fail(c, "%s", why);
    if (bad) return t_fail(c, "framing: %u bad bytes, %u bad lengths, %u unknown frames (last %02x)", dv.n_bad, dv.n_badlen, dv.n_unknown, dv.last_unknown);
    return t_pass(c, "%d rec acked, hdr MY %s CRC ok, msg \"%s\", %u slow, end", n, my, loop_msg, dv.n_slow);
}

/* ---- 4. voice records both ways through the main CPU (terminal mode: the transmitter is not keyed).
 * Encode: TX header 03, control with the transmit bit -> the DSP sends our header back (75) and one record
 * per 20 ms (60: counter, sequence, 9 AMBE bytes from its DDX_DVI input, 3 slow-data bytes); slow-data
 * blocks 07 go in when DSP_DEMP asks. Decode: the same header and records go back as 74 / 70. ---- */
int t_dvvoice(struct tctx *c)
{
    static uint8_t keep[DV_REC_MAX][14];
    uint8_t h[DV_HDR], blk[7]; char why[96]; const char *bad_at = 0;
    int want = p_n ? p_n : 25, nrec = 0, sent07 = 0, acked = 0, r = 0, ended = 0, own_ok = 0, diff = 0, bad;
    uint32_t t0;
    if (want < 5) want = 5;
    if (want > DV_REC_MAX - 4) want = DV_REC_MAX - 4;
    OPEN();
    dv_header(h, 0, "DIRECT", "DIRECT", "CQCQCQ", "O705TEST", "VOIC");
    if (!(dv_ctl(DVC0_DV, 0, 0, 0, 0, 0) == 1 && dv_cfg_stock() && terminal())) bad_at = "set-up requests";
    dv_idle(20);
    if (!bad_at && dv_send(DVQ_TXHDR, h, DV_HDR) != 1) bad_at = "TX header 03";
    if (!bad_at && dv_ctl(DVC0_DV | DVC0_TX, 0, 0, DVC3_STOCK_TERM, 0, 0) != 1) bad_at = "control block (transmit, terminal)";
    for (t0 = ms_now(); !bad_at && dv.n_rec < want && ms_now() - t0 < 2500u + 25u * (uint32_t)want && !test_expired(); ) {
        dv_poll(); bg_poll();
        if (dv_demp() && sent07 < 4) {              /* the DSP's slow-data buffer is empty: next block (stock FUN_20204a54) */
            blk[0] = (uint8_t)(0x40 | sent07); memcpy(blk + 1, loop_msg + 5 * sent07, 5); blk[6] = 0;
            if (dv_send(DVQ_TXSLOW, blk, 7) == 1) sent07++;
        }
    }
    if (!bad_at) {
        dv_ctl(DVC0_DV, 0, 0, DVC3_STOCK_TERM, 0, 0);                   /* transmit bit off: the DSP ends its stream */
        for (t0 = ms_now(); ms_now() - t0 < 1000u && !ended; ) {
            dv_poll(); bg_poll();
            ended = dv.n_rec && dv.n_rec <= DV_REC_MAX && (dv.rec[dv.n_rec - 1][1] & 0x40) && !(dv.status[0] & DVS_TXRUN);
        }
        dv_idle(50);
        nrec = dv.n_rec > DV_REC_MAX ? DV_REC_MAX : dv.n_rec;
        memcpy(keep, dv.rec, sizeof keep);
        own_ok = dv.n_ownhdr && !memcmp(dv.ownhdr, h, DV_HDR) && dv_header_ok(dv.ownhdr);
        for (int i = 1; i < nrec; i++) if (memcmp(keep[i] + 2, keep[0] + 2, 9)) diff++;
    }
    if (!bad_at && nrec >= 3 && ended && own_ok) {                      /* decode path: the same stream back in */
        dv.n_slow = dv.n_rxhdr = dv.n_sync = dv.n_eot = dv.ack_miss = 0; dv.n_ack71 = 0;
        if (dv_send(DVQ_NETHDR, dv.ownhdr, DV_HDR) != 1) bad_at = "network header 74";
        else {
            dv_idle(20);
            acked = net_stream(nrec, (const uint8_t (*)[14])keep);
            dv_wait(&dv.n_eot, 1, 1500); dv_idle(100);
            r = loop_check(why, sizeof why, h, nrec, acked, 0);
        }
    }
    bad = dv.n_bad + dv.n_badlen + dv.n_unknown;
    dv_ctl(0, 0, 0, 0, 0, 0);
    dv_close();
    if (bad_at) return t_fail(c, "%s: not sent (%u requests sent, %u refused)", bad_at, dv.n_sent, dv.n_refused);
    if (!dv.n_ownhdr && !nrec) return t_fail(c, "transmit bit set in terminal mode: no header 75, no record 60 (status %02x %02x, DEMP %u blocks)", dv.status[0], dv.status[1], sent07);
    if (!own_ok) return t_fail(c, "encode: header frame 75 %s (%u records)", dv.n_ownhdr ? "differs from the 03 header / bad CRC" : "missing", nrec);
    if (nrec < 3 || !ended) return t_fail(c, "encode: %d records, %s (status %02x %02x)", nrec, ended ? "too few" : "no end record / status after transmit off", dv.status[0], dv.status[1]);
    if (r) return t_fail(c, "decode: %s", why);
    if (bad) return t_fail(c, "framing: %u bad bytes, %u bad lengths, %u unknown frames (last %02x)", dv.n_bad, dv.n_badlen, dv.n_unknown, dv.last_unknown);
    return t_pass(c, "encode: 75 + %d records (%d AMBE differ, %d slow blocks in); decode: %d acked, header + end back",
                  nrec, diff, sent07, acked);
}

/* ---- 5. the transmit-bit guard: outside terminal mode and without tx-arm a control block with bit 0 / 1
 * of byte 0 is refused before a byte goes out (with tx-arm the test only reports that the guard is open) ---- */
int t_dvguard(struct tctx *c)
{
    int r1, r2, r3; uint16_t sent;
    if (tx_armed) return t_skip(c, "tx-arm is active: the guard is open by the operator's word; nothing sent");
    OPEN();
    dv_ctl(DVC0_DV, 0, 0, 0, 0, 0);
    sent = dv.n_sent;
    r1 = dv_ctl(DVC0_DV | DVC0_TX, 0, 0, 0, 0, 0);
    r2 = dv_ctl(DVC0_DV | DVC0_PTT, DVC1_AP, 0, 0, 0, 0);
    r3 = dv_ctl(DVC0_TX, 0, 0, 0, 0, 0);
    sent = (uint16_t)(dv.n_sent - sent);
    dv_idle(50);
    dv_ctl(0, 0, 0, 0, 0, 0);
    dv_close();
    if (r1 != -1 || r2 != -1 || r3 != -1 || sent) return t_fail(c, "guard let a transmit control block through (%d %d %d, %u sent)", r1, r2, r3, sent);
    if (dv.status[0] & (DVS_TXRUN | DVS_TX)) return t_fail(c, "status %02x shows transmit although nothing was sent", dv.status[0]);
    return t_pass(c, "3 control blocks with transmit bits refused, 0 bytes sent, status %02x %02x", dv.status[0], dv.status[1]);
}

/* ---- 5b. DSP_PD: high = the DSP powers down (its clock drops, the link is silent), low = it wakes, reports
 * its status and answers again. Stock raises the line for about 2.5 s when DV is selected and on band changes;
 * here only the two levels are shown. ---- */
int t_dvpd(struct tctx *c)
{
    uint8_t z = 0; uint16_t nv, ns; uint32_t t0, wake; int silent, woke, alive;
    OPEN();
    dv_pd(1);
    dv_idle(100);
    nv = dv.n_ver;
    dv_send(DVQ_IDENT, &z, 1);
    silent = !dv_wait(&dv.n_ver, (uint16_t)(nv + 1), 300);
    ns = dv.n_status; t0 = ms_now();
    dv_pd(0);
    woke = dv_wait(&dv.n_status, (uint16_t)(ns + 1), 1000); wake = ms_now() - t0;
    dv_idle(20);
    alive = dv_ident();
    dv_close();
    if (!alive) return t_fail(c, "DSP_PD low again: no answer to the identify request (status frame %s)", woke ? "came" : "missing");
    if (!silent) return t_warn(c, "DSP_PD high did not silence the link (identify answered): peer without power-down?");
    if (!woke) return t_warn(c, "DSP_PD high: silent; low: link answers, but no status frame at the wake-up");
    return t_pass(c, "DSP_PD high: link silent; low: status %02x %02x after %u ms, identify answered", dv.status[0], dv.status[1], wake);
}

/* ---- 6. receive monitor (`dv mon [seconds]`): DV receive mode set as stock does, then everything the DSP
 * reports is decoded: sync, header (calls, CRC, flag byte), message, data blocks, end ---- */
int t_dvmon(struct tctx *c)
{
    char my[9], sfx[5], ur[9], r1[9], r2[9], m[21]; uint8_t data[64];
    uint32_t t0, ms = (uint32_t)(p_n ? p_n : 3) * 1000u; uint16_t nh = 0, ne = 0, ns = 0; int nd, got, bad;
    if (ms > 120000u) ms = 120000u;
    OPEN();
    if (!(dv_ctl(DVC0_DV, 0, 0, 0, 0, 0) == 1 && dv_cfg_stock())) { dv_close(); return t_fail(c, "DV receive set-up requests not sent"); }
    for (t0 = ms_now(); ms_now() - t0 < ms && !test_expired(); ) {
        dv_poll(); bg_poll();
        if (dv.n_status != ns) { ns = dv.n_status; dprintf("dv: status %02x %02x%s%s", dv.status[0], dv.status[1], dv.status[0] & DVS_SYNC ? " SYNC" : "", dv.status[0] & DVS_TXRUN ? " TX" : ""); }
        if (dv.n_rxhdr != nh) {
            nh = dv.n_rxhdr;
            dv_field(my, dv.rxhdr + 27, 8); dv_field(sfx, dv.rxhdr + 35, 4); dv_field(ur, dv.rxhdr + 19, 8); dv_field(r1, dv.rxhdr + 11, 8); dv_field(r2, dv.rxhdr + 3, 8);
            dprintf("dv: header MY %s/%s UR %s RPT1 %s RPT2 %s flags %02x %02x %02x CRC %s st %02x", my, sfx, ur, r1, r2,
                    dv.rxhdr[0], dv.rxhdr[1], dv.rxhdr[2], dv_header_ok(dv.rxhdr) ? "ok" : "BAD", dv.rxhdr[41]);
        }
        if (dv.n_eot != ne) {
            ne = dv.n_eot; got = dv_message(m);
            dprintf("dv: end %02x %02x; message \"%s\" (blocks %x), %u slow blocks", dv.eot[0], dv.eot[1], m, got, dv.n_slow);
            if (ms_now() - t0 + 300u < ms) ms = ms_now() - t0 + 300u;   /* one call seen: finish soon */
        }
    }
    got = dv_message(m); nd = dv_data(data, sizeof data);
    dv_field(my, dv.rxhdr + 27, 8); dv_field(sfx, dv.rxhdr + 35, 4);
    bad = dv.n_bad + dv.n_badlen + dv.n_unknown;
    dv_ctl(0, 0, 0, 0, 0, 0);
    dv_close();
    if (bad) return t_fail(c, "framing: %u bad bytes, %u bad lengths, %u unknown frames (last %02x)", dv.n_bad, dv.n_badlen, dv.n_unknown, dv.last_unknown);
    if (!dv.n_rxhdr) return t_pass(c, "DV receive mode set; no call in %u s (%u status frames, sync %u)", ms / 1000u, dv.n_status, dv.n_sync);
    return t_pass(c, "call: MY %s/%s CRC %s, msg \"%s\"%s, %d data bytes, %u blocks, end %u",
                  my, sfx, dv_header_ok(dv.rxhdr) ? "ok" : "BAD", m, got == 0x0F ? "" : " (part)", nd, dv.n_slow, dv.n_eot);
}

/* ---- 7. one raw request (`dv raw <type> [bytes]`), frames printed for 0.5 s ---- */
int t_dvraw(struct tctx *c)
{
    int r; uint16_t f0;
    if (p_rawn < 0) return t_skip(c, "console only: dv raw <type hex> [payload hex bytes]");
    OPEN();
    f0 = dv.n_frames;
    r = dv_send(p_raw[0], p_raw + 1, p_rawn);
    dv_idle(500);
    f0 = (uint16_t)(dv.n_frames - f0);
    dv_close();
    if (r == -1) return t_fail(c, "request %02x refused (transmit-bit guard or size)", p_raw[0]);
    if (r != 1) return t_fail(c, "request %02x not sent: RSPI0 does not shift", p_raw[0]);
    return t_pass(c, "request %02x + %d bytes sent; %u frames back, status %02x %02x, 73 %02x", p_raw[0], p_rawn, f0, dv.status[0], dv.status[1], dv.r73);
}

/* ---- console: dv <sub> [arg] ---- */
static int hexv(int ch) { return ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1; }
void dv_cmd(char *arg)
{
    static const struct { const char *sub, *test; } map[] = {
        { "ver", "dvver" }, { "mode", "dvmode" }, { "loop", "dvloop" }, { "voice", "dvvoice" }, { "guard", "dvguard" }, { "pd", "dvpd" }, { "mon", "dvmon" }, { "raw", "dvraw" },
    };
    char *a = arg; int i, idx;
    while (*a && *a != ' ') a++;
    if (*a) { *a++ = 0; while (*a == ' ') a++; }
    for (i = 0; i < (int)(sizeof map / sizeof map[0]); i++) if (streq(arg, map[i].sub)) break;
    if (i == (int)(sizeof map / sizeof map[0]) || (idx = test_find(map[i].test)) < 0) {
        dprintf("dv ver            boot, version frame, identify request, status");
        dprintf("dv mode           control block: DV / squelch / terminal / access point / off, stock 30 + 31, query 72");
        dprintf("dv loop [n]       terminal mode: header 74 + n records 70 with a test message -> 04 / 08 / 0c back");
        dprintf("dv voice [n]      terminal mode: encode (03, transmit bit -> 75 + n records 60), then decode them (74 / 70)");
        dprintf("dv guard          transmit bits outside terminal mode are refused (unless tx-arm)");
        dprintf("dv pd             DSP_PD high (link silent), low again (status frame, identify answered)");
        dprintf("dv mon [s]        DV receive mode, decode what the DSP reports for s seconds (header, message, data)");
        dprintf("dv raw <type> [bytes]   one request in hex, e.g. dv raw 72 / dv raw 01 10 00 00 aa 00 00");
        dprintf("all of them also as tests: run m_dvdsp (mon / raw: console only)");
        return;
    }
    p_n = 0; p_rawn = -1;
    if (streq(arg, "raw")) {
        int n = 0, hi = -1, v;
        for (; *a && n < 46; a++) {
            if ((v = hexv(*a)) < 0) { if (hi >= 0) { p_raw[n++] = (uint8_t)hi; hi = -1; } continue; }
            if (hi < 0) hi = v; else { p_raw[n++] = (uint8_t)(hi << 4 | v); hi = -1; }
        }
        if (hi >= 0) p_raw[n++] = (uint8_t)hi;
        if (!n) { dprintf("dv raw: type missing"); return; }
        p_rawn = n - 1;
    } else for (; *a >= '0' && *a <= '9'; a++) p_n = p_n * 10 + (*a - '0');
    dv_verbose = 1;
    run_one(idx);
    dv_verbose = 0; p_n = 0; p_rawn = -1;
}
