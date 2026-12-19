/* open705 - host tests of main/firmware/dg/aprs_*.c (APRS frame codec, HDLC, AFSK modem, parser, station list): emu/fw/test_fw_aprs.py
 * builds and runs this in gcc:13 (`host` case). Prints one "ok <name>" / "FAIL <name>: why" line per check, "DONE <fails>" last.
 * Writes <outdir>/aprs_tx.s16 (48 kS/s mono audio of a beacon from the firmware's modulator) for the reference decoder (multimon-ng). */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include "aprs.h"
#include "dstar.h"

static int fails;
#define CHECK(name, cond, ...) do { if (cond) printf("ok %s\n", name); else { fails++; printf("FAIL %s: ", name); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint32_t rng = 12345;
static double urand(void) { rng = rng * 1103515245u + 12345u; return ((rng >> 8) & 0xFFFFFF) / 16777216.0; }
static double gauss(void) { double u = urand() + 1e-12, v = urand(); return sqrt(-2 * log(u)) * cos(6.283185307 * v); }

/* the firmware's AFSK frequency samples (48 kS/s) -> FM IQ at 12 kS/s (phase integrated at 48 k, every 4th), carrier offset, noise
 * (snr_db = carrier to noise in the 12 kHz of the stream) */
static int fm_iq(const int16_t *f, int n, int32_t *iq, double off_hz, double snr_db)
{
    double ph = 0, sig = 0.5, sd = sig / sqrt(2) * pow(10, -snr_db / 20); int m = 0;
    for (int i = 0; i < n; i++) {
        ph += 2 * M_PI * (f[i] + off_hz) / 48000.0;
        if (i % 4 == 0) {
            double I = sig * cos(ph) + (snr_db < 90 ? sd * gauss() : 0), Q = sig * sin(ph) + (snr_db < 90 ? sd * gauss() : 0);
            iq[2 * m] = (int32_t)(I * 2147483647.0 * 0.9); iq[2 * m + 1] = (int32_t)(Q * 2147483647.0 * 0.9); m++;
        }
    }
    return m;
}
static uint8_t got[8][APRS_MAXFRAME]; static int got_n[8], ngot;
static void on_frame(void *u, const uint8_t *f, int n) { (void)u; if (ngot < 8) { memcpy(got[ngot], f, n); got_n[ngot++] = n; } }

static int ds_kind[16], ds_n; static char ds_txt[16][200];
static void on_ds(void *u, int kind, const uint8_t *p, int n)
{
    (void)u;
    if (ds_n >= 16) return;
    ds_kind[ds_n] = kind; if (n > 199) n = 199; if (p) memcpy(ds_txt[ds_n], p, n); ds_txt[ds_n][p ? n : 0] = 0; ds_n++;
}
static int loop(const char *info, double off, double snr, int dev, int *frames_out)
{
    static uint8_t fr[400], bits[8000]; static int16_t fs[400000]; static int32_t iq[2 * 110000];
    struct afsk_tx t; struct afsk_rx r; int n, nb, ns, m;
    n = ax25_encode("SQ6EMM-9", "APZ705", "WIDE1-1,WIDE2-1", info, fr, sizeof fr);
    nb = hdlc_bits(fr, n, 30, 3, bits, sizeof bits);
    afsk_tx_init(&t, bits, nb, dev);
    memset(fs, 0, sizeof fs);
    ns = afsk_tx_run(&t, fs + 4800, 300000) + 9600;           /* 100 ms of carrier before and after */
    m = fm_iq(fs, ns, iq, off, snr);
    ngot = 0; afsk_rx_init(&r, on_frame, 0);
    afsk_rx_iq(&r, iq, m);
    *frames_out = ngot;
    return ngot == 1 && got_n[0] == n && !memcmp(got[0], fr, n);
}

int main(int argc, char **argv)
{
    char tnc[400], path[300]; struct ax25_frame a; struct aprs_pkt p; uint8_t fr[400]; int n, k;
    const char *outdir = argc > 1 ? argv[1] : "/tmp";
    /* CRC-16/X.25 check value of "123456789" */
    CHECK("crc", ax25_crc((const uint8_t *)"123456789", 9) == 0x906E, "%04x", ax25_crc((const uint8_t *)"123456789", 9));
    /* encode / decode */
    n = ax25_encode("SQ6EMM-9", "APZ705", "WIDE1-1,WIDE2-1", "!5106.12N/01702.33E>open705", fr, sizeof fr);
    CHECK("encode", n == 14 + 14 + 2 + 27, "n %d", n);
    CHECK("decode", ax25_decode(fr, n, &a) == 0 && !strcmp(a.src, "SQ6EMM-9") && !strcmp(a.dst, "APZ705") && a.ndigi == 2, "src %s dst %s nd %d", a.src, a.dst, a.ndigi);
    ax25_tnc2(&a, tnc, sizeof tnc);
    CHECK("tnc2", !strcmp(tnc, "SQ6EMM-9>APZ705,WIDE1-1,WIDE2-1:!5106.12N/01702.33E>open705"), "%s", tnc);
    CHECK("badcall", ax25_encode("SQ6EMM-16", "APZ705", 0, "x", fr, sizeof fr) < 0 && ax25_encode("TOOLONGC", "APZ705", 0, "x", fr, sizeof fr) < 0, "bad call taken");
    /* modem loopback */
    k = 0;
    CHECK("loop_clean", loop("!5106.12N/01702.33E>open705 loopback", 0, 99, 3000, &k), "frames %d", k);
    CHECK("loop_offset", loop("!5106.12N/01702.33E>offset 1.5 kHz", 1500, 99, 3000, &k), "frames %d", k);
    CHECK("loop_dev", loop("!5106.12N/01702.33E>dev 1.8 kHz", -800, 99, 1800, &k), "frames %d", k);
    CHECK("loop_noise", loop("!5106.12N/01702.33E>noisy one: SNR 12 dB in 12 kHz", 300, 12, 3000, &k), "frames %d", k);
    { int okc = 0; for (int i = 0; i < 10; i++) okc += loop(">noise trial", 0, 8, 3000, &k); printf("info 8dB %d/10\n", okc); CHECK("loop_8db", okc >= 3, "%d/10 at 8 dB", okc); }
    /* parser */
    aprs_parse("!5106.12N/01702.33E>open705", 27, "APZ705", &p);
    CHECK("p_unc", p.type == AP_POS && p.has_pos && abs(p.lat - 51102000) < 20 && abs(p.lon - 17038833) < 20 && p.sym == '>' && !strcmp(p.comment, "open705"), "%d %d %c %s", p.lat, p.lon, p.sym, p.comment);
    aprs_parse("=4903.50N/07201.75W-PHG2360/A=001234 hi", 39, "APRS", &p);
    CHECK("p_alt", p.has_alt && p.alt_m == 376 && p.lat > 0 && p.lon < 0 && p.msgr, "alt %d", p.alt_m);
    aprs_parse("/092345z4903.50N/07201.75W>088/036", 34, "APRS", &p);
    CHECK("p_time_cse", p.has_pos && p.course == 88 && p.speed_kmh == 66, "cse %d spd %d", p.course, p.speed_kmh);
    aprs_parse("!/5L!!<*e7>7P[", 14, "APRS", &p);       /* APRS 1.0.1 ch 9 example: 49 30' 00" N, 72 45' 00" W, symbol '>' */
    CHECK("p_comp", p.has_pos && abs(p.lat - 49500000) < 50 && abs(p.lon + 72750000) < 50 && p.sym == '>', "%d %d", p.lat, p.lon);
    { const char mi[] = "`(_fn\"Oj/]comment"; aprs_parse(mi, (int)strlen(mi), "S32UVT", &p); }   /* 33 25.64 N, 112 07.74 W (5th character P..Z: +100) */
    CHECK("p_mice", p.type == AP_MICE && abs(p.lat - 33427333) < 200 && abs(p.lon + 112129000) < 200, "%d %d %s", p.lat, p.lon, p.mice);
    aprs_parse(";LEADER   *092345z4903.50N/07201.75W>088/036", 45, "APRS", &p);
    CHECK("p_obj", p.type == AP_OBJ && !strcmp(p.name, "LEADER") && p.has_pos && !p.killed, "%d %s", p.type, p.name);
    aprs_parse(")AID #2!4903.50N/07201.75WA", 27, "APRS", &p);
    CHECK("p_item", p.type == AP_ITEM && !strcmp(p.name, "AID #2") && p.has_pos, "%d %s", p.type, p.name);
    aprs_parse(">Net Control Center", 19, "APRS", &p);
    CHECK("p_status", p.type == AP_STATUS && !strcmp(p.comment, "Net Control Center"), "%s", p.comment);
    aprs_parse(":SQ6EMM-9 :Hello there{42", 26, "APRS", &p);
    CHECK("p_msg", p.type == AP_MSG && !strcmp(p.to, "SQ6EMM-9") && !strcmp(p.text, "Hello there") && !strcmp(p.msgid, "42"), "%s|%s|%s", p.to, p.text, p.msgid);
    aprs_parse(":SQ6EMM-9 :ack42", 16, "APRS", &p);
    CHECK("p_ack", p.type == AP_ACK && !strcmp(p.msgid, "42"), "%d %s", p.type, p.msgid);
    aprs_parse("!4903.50N/07201.75W_220/004g005t077r000p000P000h50b09900", 56, "APRS", &p);
    CHECK("p_wx", p.type == AP_WX && strstr(p.wx, "25.0C") && strstr(p.wx, "990.0hPa") && strstr(p.wx, "W220/6km/h"), "%s", p.wx);
    aprs_parse("$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W*6A", 66, "GPS", &p);
    CHECK("p_nmea", p.type == AP_NMEA && abs(p.lat - 48117300) < 10 && abs(p.lon - 11516667) < 10 && p.course == 84, "%d %d %d", p.lat, p.lon, p.course);
    aprs_pos_text(51102000, -17038833, '/', '>', tnc, sizeof tnc);
    CHECK("pos_text", !strcmp(tnc, "5106.12N/01702.33W>"), "%s", tnc);
    /* station list, distance */
    { uint16_t b; uint32_t d = aprs_dist_m(51000000, 17000000, 52000000, 17000000, &b); CHECK("dist", d > 110900 && d < 111400 && b == 0, "%u %u", d, b);
      d = aprs_dist_m(51000000, 17000000, 51000000, 18000000, &b); CHECK("dist_e", d > 69800 && d < 70300 && b == 90, "%u %u", d, b); }
    memset(&aprs_db, 0, sizeof aprs_db); strcpy(aprs_db.mycall, "SQ6EMM-9");
    aprs_db_set_me(51100000, 17030000, 1);
    {
        char at[10], ai[6]; int i;
        n = ax25_encode("SP6ABC", "APRS", "WIDE1-1", ":SQ6EMM-9 :test msg{7", fr, sizeof fr); ax25_decode(fr, n, &a);
        aprs_db_frame(&a, 1000, 0, SRC_APRS, at, ai);
        CHECK("db_msg", aprs_db.nmsg == 1 && !strcmp(at, "SP6ABC") && !strcmp(ai, "7") && !strcmp(aprs_db.msg[0].text, "test msg"), "%d %s %s", aprs_db.nmsg, at, ai);
        n = ax25_encode("SP6ABC", "APRS", "WIDE1-1,WIDE2-1", "!5110.00N/01710.00E-home", fr, sizeof fr); ax25_decode(fr, n, &a);
        i = aprs_db_frame(&a, 2000, 0, SRC_APRS, at, ai);
        CHECK("db_pos", i >= 0 && aprs_db.st[i].has_pos && aprs_db.st[i].dist_m > 11500 && aprs_db.st[i].dist_m < 12700 && !strcmp(aprs_db.st[i].comment, "home") && aprs_db.nst == 1, "%u %s nst %d", aprs_db.st[i].dist_m, aprs_db.st[i].comment, aprs_db.nst);
        aprs_msg_add("SQ6EMM-9", "SP6ABC", "hi", "3", 1, 3000);
        n = ax25_encode("SP6ABC", "APRS", 0, ":SQ6EMM-9 :ack3", fr, sizeof fr); ax25_decode(fr, n, &a);
        aprs_db_frame(&a, 4000, 0, SRC_APRS, at, ai);
        CHECK("db_ack", aprs_db.msg[1].out && aprs_db.msg[1].acked, "acked %d", aprs_db.msg[1].acked);
    }
    /* the reference decoder's input: a beacon from the firmware's modulator, as audio (f / dev), 48 kS/s s16 */
    {
        static uint8_t bits[8000]; static int16_t fs[300000]; struct afsk_tx t; FILE *o;
        snprintf(path, sizeof path, "%s/aprs_tx.s16", outdir);
        o = fopen(path, "wb");
        n = ax25_encode("SQ6EMM-9", "APZ705", "WIDE1-1,WIDE2-1", "!5106.12N/01702.33E>open705 reference", fr, sizeof fr);
        int nb = hdlc_bits(fr, n, 30, 3, bits, sizeof bits), ns;
        memset(fs, 0, sizeof fs);
        afsk_tx_init(&t, bits, nb, 3000); ns = afsk_tx_run(&t, fs + 4800, 290000) + 9600;
        for (int i = 0; i < ns; i++) fs[i] = (int16_t)(fs[i] * 8);
        if (o) { fwrite(fs, 2, ns, o); fclose(o); }
        CHECK("ref_file", o != 0, "%s", path);
    }
    /* D-STAR: header FEC with bit errors, D-PRS sentence, the whole GMSK transmission through FM IQ into the receiver */
    {
        uint8_t h[DSTAR_HDR_BYTES], h2[DSTAR_HDR_BYTES], hb[DSTAR_HDR_BITS]; struct dstar_hdr ph; char line[200];
        dstar_hdr_make(h, "DIRECT", "DIRECT", "CQCQCQ", "SQ6EMM", "705");
        dstar_hdr_encode(h, hb);
        for (int i = 0; i < 20; i++) hb[(i * 97 + 13) % DSTAR_HDR_BITS] ^= 1;         /* 20 scattered bit errors */
        CHECK("ds_hdr_fec", dstar_hdr_decode(hb, h2) == 0 && !memcmp(h, h2, sizeof h), "decode failed");
        dstar_hdr_parse(h2, &ph);
        CHECK("ds_hdr_parse", ph.crc_ok && !strcmp(ph.my, "SQ6EMM") && !strcmp(ph.ur, "CQCQCQ") && !strcmp(ph.sfx, "705"), "%s %s %s", ph.my, ph.ur, ph.sfx);
        dprs_make("SQ6EMM>API705,DSTAR*:!5106.12N/01702.33E>D-PRS test", line, sizeof line);
        CHECK("dprs_crc", dprs_check(line) && !dprs_check("$$CRC0000,SQ6EMM>API705:!x"), "%s", line);
    }
    {
        static uint8_t bits[20000]; static int16_t fs[220000]; static int32_t iq[2 * 60000]; char line[200];
        uint8_t h[DSTAR_HDR_BYTES]; struct gmsk_tx g; static struct dstar_rx r; int nb, ns, m;
        dstar_hdr_make(h, "DIRECT", "DIRECT", "CQCQCQ", "SQ6EMM", "705");
        dprs_make("SQ6EMM>API705,DSTAR*:!5106.12N/01702.33E>D-PRS test", line, sizeof line);
        nb = dstar_tx_bits(h, line, "open705 D-PRS beacon", 42, bits, sizeof bits);
        CHECK("ds_bits", nb == 128 + 15 + 660 + 42 * 96 + 48, "nb %d", nb);
        gmsk_tx_init(&g, bits, nb);
        memset(fs, 0, sizeof fs);
        ns = gmsk_tx_run(&g, fs + 2400, 210000) + 4800;
        m = fm_iq(fs, ns, iq, 400, 25);
        ds_n = 0; dstar_rx_init(&r, on_ds, 0);
        dstar_rx_iq(&r, iq, m);
        printf("info dstar headers %u bad %u frames %u syncs %u ends %u events %d\n", r.headers, r.hdr_bad, r.frames, r.syncs, r.ends, ds_n);
        CHECK("ds_loop_hdr", ds_kind[0] == DSTAR_EV_HEADER && r.headers == 1, "headers %u", r.headers);
        { int gps = -1, txt = -1; for (int i = 0; i < ds_n; i++) { if (ds_kind[i] == DSTAR_EV_GPS) gps = i; if (ds_kind[i] == DSTAR_EV_TEXT) txt = i; }
          CHECK("ds_loop_gps", gps >= 0 && dprs_check(ds_txt[gps]) && strstr(ds_txt[gps], "D-PRS test"), "%s", gps >= 0 ? ds_txt[gps] : "-");
          CHECK("ds_loop_text", txt >= 0 && !strncmp(ds_txt[txt], "open705 D-PRS beacon", 20), "%s", txt >= 0 ? ds_txt[txt] : "-"); }
        CHECK("ds_loop_end", r.ends == 1, "ends %u", r.ends);
    }
    printf("DONE %d\n", fails);
    return fails != 0;
}
