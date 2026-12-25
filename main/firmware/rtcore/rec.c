/* open705 product firmware - the TAPE RECORDER (GitHub issue 7): the heard and the sent audio into WAV files on the SD card, and their
 * playback to the speaker. GPL-3. Thumb-2 (main/firmware/Makefile), main loop only, integer only. docs/API.md 33.
 *
 * Source: DCX_REC with the IF-DSP 27C recorder bit (word 7E 0C 00 02, dsp/CONTRACT.md 7.2; rtcore/apath.c apath_rec sends it):
 * receiving, the receive audio the speaker mixer gets (the demodulator after the squelch / AF gate, the RX equalizer, beeps and side
 * tone) BEFORE the AF level - the AF knob and MUTE do not change the recording; keyed, the modulation the voice chain takes (the
 * microphone after its gain, USB MOD or the CPU's stream: DIGI / FreeDV transmissions), CW keyed = silence. The DSP low-passes both
 * (8th-order Butterworth, -3 dB 4.5 kHz, -35 dB at 7.5 kHz). rtcore/txa.c runs SSIF0 for it (receiving: beside the playback and the IQ
 * stream; keyed: with the transmit stream or alone - zeros on DCR_PLAY, which the microphone mix adds as 0) and hands every finished
 * DMA set to rec_feed: every 4th frame's R slot = 12 kS/s 16 bit.
 * Why 12 kS/s: the 48 kHz frame divided by an integer; the DSP's low pass is the anti-alias filter for its 6 kHz Nyquist; 8 kS/s would
 * cut AM / FM audio at 4 kHz and fold 4..5 kHz back (the same low pass has only -20 dB at 6 kHz); 16 / 24 kS/s add nothing the low pass
 * lets through. 24 kB/s = 86 MB an hour. The playback path (apath_rx_play) takes 12 kS/s as it is.
 *
 * File: \OPEN705\REC\YYYYMMDD_HHMMSS.WAV (the radio's UTC at the start; REC_nnnn.WAV while the time is not known), RIFF / WAVE PCM 16-bit
 * MONO 12000 Hz, receive and transmit in ONE file in time order. Mono, not a stereo "TX channel": the stock recorder's form, half the
 * size; the transmissions are marked instead: a "cue " chunk + LIST / adtl labels "TX" / "RX" after the data, one cue point at every
 * key-up / un-key (written when the file is closed; at most REC_CUES a file). MENU > Audio > Recorder > Record TX off: the keyed time is
 * left out (the cue marks the join).
 * Never in the main loop's way: rec_feed copies into a 1.4 s ring (.rings); rec_poll writes one 8 kB chunk a pass (as rtcore/ota.c),
 * the header (RIFF / data sizes) + f_sync every REC_HDR_MS - a file cut short by a pulled card or a dead battery is valid up to then.
 * Stop: MENU, the QUICK list, `rec stop`, auto-split (MENU > Audio > Recorder > Split: a new file every 10 / 30 / 60 min - seamless, the
 * ring goes on - and at REC_MAX_BYTES), card full / write error (the file closed with its header), card removed (rtcore/sd.c: nothing
 * written any more, the last header stays), every power-off and reset of our own (power.c state_flush -> rec_finish: the rest of the
 * ring written, header, close, synchronously).
 * Playback: a mono 16-bit PCM WAV at 8 / 12 / 16 / 24 / 48 kHz from \OPEN705\REC to the speaker / phones (apath_rx_play: the CPU audio
 * after the AF gate, before the AF level - the volume follows AF), the receiver muted meanwhile (apath_rx_mute, restored after), x 2
 * (the recording holds the receiver's nominal level 0.5 as int16 16384, the playback path plays int16 full scale at 0.5). Receive only:
 * a key-up stops it. NO transmission of a recording (TX safety, issue 7: not added).
 * Settings (rtcore.c): rec=1|0, play=<name>|0, reclist=1 (rescan) - actions; recsplit=0|10|30|60, rectx=0|1 - stored; recstat, reclist,
 * recfile<n> = "<name>,<bytes>" - read only. Console `rec start|stop|stat|ls`, `play <name>|stop`. */
#include "rt.h"
#include "tx.h"
#include "api.h"
#include "fatfs/ff.h"
#include "apath.h"

void txa_cap(int on);                       /* rtcore/txa.c: SSIF0 for DCX_REC (the recorder) */
int  apath_rec(int on);                     /* rtcore/apath.c: 7E 0C bit 1; returns 1 = the IF-DSP has it, 0 = not, -1 = not known yet */
int  apath_rx_muted(void);
int  sd_free_kb(uint32_t *kb);
int  eepcfg_get(struct o705_setting *s);
void utc_civil(uint32_t unix_s, int *y, int *mo, int *d, int *h, int *mi, int *s);

#define RQ          16384u                  /* ring, samples: 1.37 s (a card may stay busy 250 .. 500 ms: SD write time-out) */
#define CH          4096u                   /* samples a write: 8 kB, one f_write a main-loop pass */
#define RATE        12000u
#define REC_HDR_MS  5000u
#define REC_CUES    64u
#define REC_MAX_BYTES 0x7FF00000u           /* a new file before 2 GiB (FAT32 4 GiB, players' signed sizes) */
#define REC_MIN_KB  4096u                   /* free space a recording needs to start */
#define RL          12u                     /* recordings listed (the newest) */
#define DIR_        "/OPEN705/REC"
enum { S_IDLE, S_REC, S_PLAY };

static int16_t rq[RQ] __attribute__((section(".rings"), aligned(32)));
static int16_t pb[1024] __attribute__((aligned(4)));
static struct {
    uint8_t st, want, stop, is_tx, tx_on, cap_asked, pmute;
    uint16_t ncue, split, num;
    uint32_t h, t, base;                    /* ring: samples pushed / written for ever; the file's first sample */
    uint32_t ph, t0, tf, thdr, lost, files, pleft, prate, ppos, pn, pt0, tq, tw;
    uint32_t cue[REC_CUES];
    char name[24];
    const char *why;
    FIL f;
} R;                                        /* (zero-initialised: BSS, not image bytes; the defaults in rec_cfg_load) */
static struct { char name[24]; uint32_t bytes; } L[RL];
static int nl = -1;                         /* listed recordings, -1 = not read yet */
uint32_t rec_poll_us_max;                   /* (tests) the longest rec_poll pass */

static void w32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static uint32_t r32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static int wr(const void *p, uint32_t n) { UINT bw; return f_write(&R.f, p, n, &bw) == FR_OK && bw == n ? 0 : -1; }
static uint32_t data_bytes(void) { return 2u * (R.t - R.base); }
static uint32_t cue_bytes(void) { return R.ncue ? 12u + 24u * R.ncue + 12u + 16u * R.ncue : 0u; }   /* "cue " + LIST adtl labl */

/* the 44-byte header at the start, the file pointer back at the end of the data; riff = with the cue chunks (final) or without */
static int hdr(int final)
{
    uint8_t b[44];
    memcpy(b, "RIFF\0\0\0\0WAVEfmt \x10\0\0\0\x01\0\x01\0", 24);
    w32(b + 4, 36u + data_bytes() + (final ? cue_bytes() : 0u));
    w32(b + 24, RATE); w32(b + 28, 2u * RATE); b[32] = 2; b[33] = 0; b[34] = 16; b[35] = 0;
    memcpy(b + 36, "data", 4); w32(b + 40, data_bytes());
    if (f_lseek(&R.f, 0) != FR_OK || wr(b, 44) || f_lseek(&R.f, 44u + data_bytes()) != FR_OK) return -1;
    return 0;
}
static int cues(void)                       /* after the data: "cue " with every key-up / un-key, LIST adtl labl "TX" / "RX" */
{
    uint8_t b[24];
    if (!R.ncue) return 0;
    memcpy(b, "cue ", 4); w32(b + 4, 4u + 24u * R.ncue); w32(b + 8, R.ncue);
    if (wr(b, 12)) return -1;
    for (uint32_t i = 0; i < R.ncue; i++) {
        w32(b, i + 1u); w32(b + 4, R.cue[i]); memcpy(b + 8, "data", 4); w32(b + 12, 0); w32(b + 16, 0); w32(b + 20, R.cue[i]);
        if (wr(b, 24)) return -1;
    }
    memcpy(b, "LIST", 4); w32(b + 4, 4u + 16u * R.ncue); memcpy(b + 8, "adtl", 4);
    if (wr(b, 12)) return -1;
    for (uint32_t i = 0; i < R.ncue; i++) {                 /* odd ids: the key-ups (the feed starts in receive: is_tx 0) */
        memcpy(b, "labl\x07\0\0\0", 8); w32(b + 8, i + 1u); memcpy(b + 12, (i & 1u) ? "RX\0\0" : "TX\0\0", 4);
        if (wr(b, 16)) return -1;
    }
    return 0;
}

/* ---- recording ---------------------------------------------------------------------------------------------------------------- */
void rec_feed(const uint32_t *f, uint32_t n, int tx)   /* rtcore/txa.c: n DCX_REC frames (L, R) of a finished DMA set; tx = keyed */
{
    uint32_t k;
    if (R.st != S_REC || R.stop) return;
    tx = tx != 0;
    if (tx != R.is_tx) { R.is_tx = (uint8_t)tx; if (R.ncue < REC_CUES) R.cue[R.ncue++] = R.h - R.base; }
    if (tx && !R.tx_on) { R.ph = 0; return; }
    for (k = R.ph; k < n; k += 4u) {
        if (R.h - R.t >= RQ) { R.lost++; continue; }
        rq[R.h++ % RQ] = (int16_t)(f[2u * k + 1u] >> 16);
    }
    R.ph = k - n;
}
static void stop_hw(void) { txa_cap(0); apath_rec(0); }
static void fail(const char *why) { R.why = why; R.st = S_IDLE; R.want = R.stop = 0; stop_hw(); log_printf("rec: stopped: %s", why); }
static int open_file(void)
{
    FRESULT fr = FR_EXIST;
    char p[48];
    f_mkdir("/OPEN705"); f_mkdir(DIR_);
    if (api_utc_base.source != O705_UTC_NONE) {
        uint32_t ms = (uint32_t)(ms_now() - api_utc_base.at_ms) + api_utc_base.ms;
        int y, mo, d, h, mi, s;
        utc_civil(api_utc_base.unix_s + ms / 1000u, &y, &mo, &d, &h, &mi, &s);
        snprintf_(R.name, sizeof R.name, "%04d%02d%02d_%02d%02d%02d.WAV", y, mo, d, h, mi, s);
        snprintf_(p, sizeof p, DIR_ "/%s", R.name);
        fr = f_open(&R.f, p, FA_WRITE | FA_CREATE_NEW);
    }
    for (int i = 0; fr == FR_EXIST && i < 40; i++, R.num++) {   /* (no time, or that second taken: a counter; at most 40 names a pass) */
        snprintf_(R.name, sizeof R.name, "REC_%04u.WAV", (unsigned)R.num % 10000u);
        snprintf_(p, sizeof p, DIR_ "/%s", R.name);
        fr = f_open(&R.f, p, FA_WRITE | FA_CREATE_NEW);
    }
    if (fr != FR_OK) return -1;
    R.base = R.t; R.ncue = 0; R.tf = R.thdr = ms_now(); R.files++;
    if (R.is_tx && R.ncue < REC_CUES) R.cue[R.ncue++] = 0;   /* (a new file while keyed starts with its TX mark) */
    if (hdr(0)) { f_close(&R.f); return -1; }
    nl = -1;                                                /* (the list again when it is asked) */
    log_printf("rec: %s%s", p, R.files > 1 ? " (split)" : "");
    return 0;
}
static int close_file(void)                 /* the rest of the ring (not past its head), the cues, the final header */
{
    int e = 0;
    while (R.h != R.t && !e) {
        uint32_t i = R.t % RQ, n = R.h - R.t;
        if (n > RQ - i) n = RQ - i;
        if (n > CH) n = CH;
        e = wr(rq + i, 2u * n); R.t += n;
        wdt_feed();
    }
    if (!e) e = cues();
    if (!e) e = hdr(1);
    if (f_close(&R.f) != FR_OK) e = -1;
    return e;
}
uint32_t rec_split_ms;                       /* (tests) the split time in ms instead of recsplit minutes; 0 = recsplit */
static int split_due(void) { uint32_t l = rec_split_ms ? rec_split_ms : R.split * 60000u; return (l && ms_now() - R.tf >= l) || data_bytes() >= REC_MAX_BYTES; }
static void rec_start_poll(void)
{
    uint32_t kb;
    int c;
    if (!sd_mounted) { R.want = 0; R.why = "no SD card"; return; }
    if (sd_free_kb(&kb) == 1 && kb < REC_MIN_KB) { R.want = 0; R.why = "SD card full"; return; }
    if (!rx_running() && !tx_rx_busy()) { R.want = 0; R.why = "receiver off"; return; }
    if ((c = apath_rec(1)) <= 0) {                          /* (the IF-DSP asked first: 27C or newer; not known while keyed / starting) */
        if (!R.cap_asked) { R.cap_asked = 1; R.tw = ms_now(); }
        if (c == 0 || ms_now() - R.tw > 5000u) { apath_rec(0); R.want = 0; R.cap_asked = 0; R.why = c ? "the IF-DSP did not answer" : "the IF-DSP has no recorder (27C needed)"; log_printf("rec: %s", R.why); }
        return;
    }
    R.cap_asked = 0;
    R.h = R.t = 0; R.ph = 0; R.lost = 0; R.files = 0; R.is_tx = (uint8_t)(tx_rx_busy() != 0); R.stop = 0;
    if (open_file()) { R.want = 0; R.why = "the file could not be created"; apath_rec(0); return; }
    R.want = 0; R.st = S_REC; R.t0 = ms_now(); R.why = "recording";
    txa_cap(1);
}
static void rec_run(void)
{
    uint32_t i = R.t % RQ, n = R.h - R.t;
    txa_cap(1); apath_rec(1);                               /* (kept wanted: a receiver restart / an un-key brings them back) */
    if (n >= CH) {                                          /* one chunk a pass (R.t stays a multiple of CH until the end) */
        if (wr(rq + i, 2u * CH)) { (void)close_file(); fail("SD card full or write error"); return; }
        R.t += CH;
        return;                                             /* (nothing else on this pass: the card had its time) */
    }
    if (R.stop) {
        int e = close_file();
        R.st = S_IDLE; R.stop = 0; stop_hw();
        R.why = e ? "stopped (the last write failed)" : "stopped";
        log_printf("rec: %s %s, %u s, %u lost", R.why, R.name, (unsigned)((ms_now() - R.t0) / 1000u), (unsigned)R.lost);
        return;
    }
    if (split_due()) {                                      /* seamless: the ring goes on into the next file */
        uint32_t h = R.h; R.h = R.t;                        /* (close_file writes nothing past R.t: the rest is the next file's) */
        if (close_file()) { R.h = h; fail("SD card full or write error"); return; }
        R.h = h;
        if (open_file()) fail("the next file could not be created");
        return;
    }
    if (ms_now() - R.thdr >= REC_HDR_MS) {
        R.thdr = ms_now();
        if (hdr(0) || f_sync(&R.f) != FR_OK) { fail("SD card write error"); return; }
    }
}
/* rtcore/sd.c: the card went - no FatFs call any more (the volume is gone); the file keeps its last header */
void rec_card_gone(void)
{
    if (R.st == S_IDLE && !R.want) return;
    if (R.st == S_PLAY) apath_rx_mute(R.pmute);
    fail("SD card removed");
}
/* power.c state_flush: every power-off and every reset of our own - the file closed now, synchronously */
void rec_finish(void)
{
    if (R.st == S_REC && sd_mounted) { int e = close_file(); log_printf("rec: closed at power-off / reset%s", e ? " (write failed)" : ""); }
    if (R.st == S_PLAY) { f_close(&R.f); apath_rx_mute(R.pmute); }
    R.st = S_IDLE; R.want = 0; R.why = "power-off / reset";
    stop_hw();
}

/* ---- playback ----------------------------------------------------------------------------------------------------------------- */
static int play_open(const char *nm)
{
    uint8_t b[256]; UINT got = 0;
    uint32_t o = 12, rate = 0, fsz;
    int found = 0;
    char p[64];
    for (int i = 0; nm[i]; i++) if (nm[i] == '/' || nm[i] == '\\' || i > 40) return O705_EINVAL;   /* (a name in \OPEN705\REC only) */
    if (R.st != S_IDLE || R.want) return O705_EBUSY;
    if (!sd_mounted) return O705_ESTATE;
    if (tx_rx_busy() || !rx_running()) return O705_ESTATE;
    snprintf_(p, sizeof p, DIR_ "/%s", nm);
    if (f_open(&R.f, p, FA_READ) != FR_OK) return O705_ERANGE;
    fsz = (uint32_t)f_size(&R.f);
    if (f_read(&R.f, b, sizeof b, &got) != FR_OK || got < 44 || memcmp(b, "RIFF", 4) || memcmp(b + 8, "WAVE", 4)) goto bad;
    while (o + 8u <= got) {                                 /* the chunks within the first 256 bytes: fmt, then data */
        uint32_t sz = r32(b + o + 4);
        if (!memcmp(b + o, "fmt ", 4) && o + 24u <= got) {
            rate = r32(b + o + 12);
            if (b[o + 8] != 1 || b[o + 9] || b[o + 10] != 1 || b[o + 11] || b[o + 22] != 16) goto bad;   /* PCM, mono, 16 bit */
        } else if (!memcmp(b + o, "data", 4)) {
            o += 8u;
            if (!sz || sz > fsz - o) sz = fsz - o;          /* (a file cut short: its header older than its data) */
            R.pleft = sz / 2u; found = 1; break;
        }
        if (sz > got) goto bad;                             /* (a chunk past the first 256 bytes before the data: not ours) */
        o += 8u + sz + (sz & 1u);
    }
    if (!found || !R.pleft || (rate != 8000u && rate != 12000u && rate != 16000u && rate != 24000u && rate != 48000u)) goto bad;
    if (f_lseek(&R.f, o) != FR_OK) goto bad;
    R.prate = rate; R.pn = R.ppos = 0; R.pt0 = ms_now(); R.tq = 0;
    snprintf_(R.name, sizeof R.name, "%s", nm);
    R.pmute = (uint8_t)apath_rx_muted(); apath_rx_mute(1);
    R.st = S_PLAY; R.why = "playing";
    log_printf("rec: playing %s (%u Hz, %u s)", p, (unsigned)rate, (unsigned)(R.pleft / rate));
    return O705_OK;
bad:
    f_close(&R.f);
    return O705_EINVAL;
}
static void play_end(const char *why)
{
    f_close(&R.f); apath_rx_mute(R.pmute);
    R.st = S_IDLE; R.why = why;
    log_printf("rec: playback %s", why);
}
static void play_run(void)
{
    if (tx_rx_busy()) { play_end("stopped: transmitting"); return; }
    if (R.ppos == R.pn) {
        UINT got = 0; uint32_t n = R.pleft < 1024u ? R.pleft : 1024u;
        if (!n) { if (!R.tq) R.tq = ms_now(); else if (ms_now() - R.tq > 400u) play_end("done"); return; }   /* (the queue plays out) */
        if (f_read(&R.f, pb, 2u * n, &got) != FR_OK || got < 2u) { play_end("read error"); return; }
        n = got / 2u; R.pleft -= n; R.pn = n; R.ppos = 0;
        for (uint32_t i = 0; i < n; i++) { int32_t v = 2 * (int32_t)pb[i]; pb[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }
    }
    R.ppos += (uint32_t)apath_rx_play(pb + R.ppos, (int)(R.pn - R.ppos), (int)R.prate);
}

/* ---- the list of \OPEN705\REC (the newest RL by name: the names are the start times) ------------------------------------------ */
static void list_read(void)
{
    DIR d; FILINFO fi;
    nl = 0;
    if (!sd_mounted || f_opendir(&d, DIR_) != FR_OK) return;
    for (int scanned = 0; scanned < 2000 && f_readdir(&d, &fi) == FR_OK && fi.fname[0]; scanned++) {
        int n = (int)strlen(fi.fname), j;
        if ((fi.fattrib & AM_DIR) || n < 5 || n >= (int)sizeof L[0].name || strcmp(fi.fname + n - 4, ".WAV")) continue;
        for (j = nl; j > 0 && strcmp(fi.fname, L[j - 1].name) > 0; j--) if (j < (int)RL) L[j] = L[j - 1];
        if (j >= (int)RL) continue;
        snprintf_(L[j].name, sizeof L[j].name, "%s", fi.fname); L[j].bytes = (uint32_t)fi.fsize;
        if (nl < (int)RL) nl++;
        if (!(scanned & 63)) wdt_feed();
    }
    f_closedir(&d);
}

/* ---- control ------------------------------------------------------------------------------------------------------------------ */
int rec_start(void)
{
    if (R.st == S_REC || R.want) return O705_OK;
    if (R.st == S_PLAY) return O705_EBUSY;
    if (!sd_mounted) { R.why = "no SD card"; return O705_ESTATE; }
    R.want = 1; R.cap_asked = 0;
    return O705_OK;
}
int rec_stop(void)
{
    if (R.st == S_REC) R.stop = 1;
    else if (R.st == S_PLAY) play_end("stopped");
    R.want = 0;
    return O705_OK;
}
void rec_poll(void)
{
    uint32_t t0;
    static uint8_t loaded;
    if (!loaded) { loaded = 1; rec_cfg_load(); }            /* (as rtcore/rbn.c: the stored keys at the first pass) */
    if (R.st == S_IDLE && !R.want) return;                  /* (20261225: idle = no clock read: this runs every main-loop pass) */
    t0 = rt_us_now();
    if (R.st == S_IDLE && R.want) rec_start_poll();
    else if (R.st == S_REC) rec_run();
    else if (R.st == S_PLAY) play_run();
    t0 = rt_us_now() - t0;
    if (t0 > rec_poll_us_max) rec_poll_us_max = t0;
}
static void hms(char *o, int cap, uint32_t s) { snprintf_(o, cap, "%u:%02u:%02u", (unsigned)(s / 3600u), (unsigned)(s / 60u % 60u), (unsigned)(s % 60u)); }
static int stat_text(char *o, int cap)                      /* recstat: "REC 0:01:23 20261225_101112.WAV" | "PLAY 0:00:12 / 0:01:00 x.WAV" | "idle: why" */
{
    char a[16], b[16];
    if (R.st == S_REC) { hms(a, sizeof a, (ms_now() - R.t0) / 1000u); return snprintf_(o, cap, "REC %s %s", a, R.name); }
    if (R.st == S_PLAY) { hms(a, sizeof a, (ms_now() - R.pt0) / 1000u); hms(b, sizeof b, (ms_now() - R.pt0) / 1000u + R.pleft / R.prate); return snprintf_(o, cap, "PLAY %s / %s %s", a, b, R.name); }
    return snprintf_(o, cap, "%s: %s", R.want ? "starting" : "idle", R.why ? R.why : "not started");
}
static int keyis(const char *kv, const char *k, const char **v) { while (*k) if (*kv++ != *k++) return 0; if (*kv != '=') return 0; *v = kv + 1; return 1; }
static int dnum(const char *v, int *x) { int n = 0; if (!*v) return 0; for (; *v; v++) { if (*v < '0' || *v > '9' || n > 9999) return 0; n = n * 10 + (*v - '0'); } *x = n; return 1; }
/* SETTINGS_PUT: 0 not ours, 1 done, 2 a stored key (rtcore.c commits it, then rec_cfg_load), < 0 = -error */
int rec_put(const char *kv)
{
    const char *v; int x, r;
    if (kv[0] != 'r' && kv[0] != 'p') return 0;
    if (keyis(kv, "rec", &v)) { if (!streq(v, "1") && !streq(v, "0")) return -O705_ERANGE; r = v[0] == '1' ? rec_start() : rec_stop(); return r == O705_OK ? 1 : -r; }
    if (keyis(kv, "play", &v)) { if (streq(v, "0")) { if (R.st == S_PLAY) play_end("stopped"); return 1; } r = play_open(v); return r == O705_OK ? 1 : -r; }
    if (keyis(kv, "reclist", &v)) { list_read(); return 1; }
    if (keyis(kv, "recsplit", &v)) return dnum(v, &x) && (x == 0 || x == 10 || x == 30 || x == 60) ? 2 : -O705_ERANGE;
    if (keyis(kv, "rectx", &v)) return streq(v, "0") || streq(v, "1") ? 2 : -O705_ERANGE;
    if (keyis(kv, "recstat", &v) || (kv[0] == 'r' && kv[1] == 'e' && kv[2] == 'c' && kv[3] == 'f')) return -O705_EDENIED;
    return 0;
}
void rec_cfg_load(void)
{
    struct o705_setting s; int x;
    R.split = 30; R.tx_on = 1;                                      /* (the defaults: a new file every 30 min, TX recorded) */
    memset(&s, 0, sizeof s); memcpy(s.kv, "recsplit", 9);
    if (eepcfg_get(&s) == O705_OK && dnum(s.kv + 9, &x)) R.split = (uint16_t)x;
    memset(&s, 0, sizeof s); memcpy(s.kv, "rectx", 6);
    if (eepcfg_get(&s) == O705_OK && s.kv[6]) R.tx_on = s.kv[6] == '1';
}
/* SETTINGS_GET of the live keys: 1 = answered in kv */
int rec_get(char *kv, int cap)
{
    int n;
    if (kv[0] != 'r' || kv[1] != 'e' || kv[2] != 'c') return 0;
    if (streq(kv, "recstat")) { n = snprintf_(kv, cap, "recstat="); stat_text(kv + n, cap - n); return 1; }
    if (streq(kv, "reclist")) { if (nl < 0) list_read(); snprintf_(kv, cap, "reclist=%d", nl); return 1; }
    if (streq(kv, "recsplit")) { snprintf_(kv, cap, "recsplit=%u", (unsigned)R.split); return 1; }
    if (streq(kv, "rectx")) { snprintf_(kv, cap, "rectx=%u", (unsigned)R.tx_on); return 1; }
    if (kv[3] == 'f' && kv[4] == 'i' && kv[5] == 'l' && kv[6] == 'e' && dnum(kv + 7, &n)) {
        if (nl < 0) list_read();
        if (n < nl) snprintf_(kv, cap, "recfile%d=%s,%u", n, L[n].name, (unsigned)L[n].bytes); else snprintf_(kv, cap, "recfile%d=", n);
        return 1;
    }
    return 0;
}
int rec_console(const char *cmd, const char *a, char *o, int cap)
{
    int n, r;
    while (*a == ' ') a++;
    if (streq(cmd, "play")) {
        if (!*a || streq(a, "stop")) { if (R.st == S_PLAY) play_end("stopped"); return snprintf_(o, cap, "play: stopped"); }
        r = play_open(a);
        return snprintf_(o, cap, "play: %s: %s", a, r == O705_OK ? "playing (`play stop` ends it)" : r == O705_EBUSY ? "refused: recording or playing" :
                         r == O705_ESTATE ? "refused: no card, receiver off or transmitting" : r == O705_ERANGE ? "no such file in \\OPEN705\\REC" : "not a mono 16-bit PCM WAV at 8 / 12 / 16 / 24 / 48 kHz");
    }
    if (streq(a, "start")) { r = rec_start(); return snprintf_(o, cap, "rec: %s", r == O705_OK ? "starting (`rec stat`)" : r == O705_EBUSY ? "refused: playing" : "refused: no SD card"); }
    if (streq(a, "stop")) { rec_stop(); return snprintf_(o, cap, "rec: stopping"); }
    if (streq(a, "ls")) {
        list_read();
        n = snprintf_(o, cap, "rec: %d recording%s in " DIR_ " (newest first, at most %u)", nl, nl == 1 ? "" : "s", RL);
        for (int i = 0; i < nl && n < cap - 48; i++) n += snprintf_(o + n, cap - n, "\n %s %u bytes", L[i].name, (unsigned)L[i].bytes);
        return n;
    }
    if (*a && !streq(a, "stat")) return snprintf_(o, cap, "rec: usage: rec start|stop|stat|ls; play <name>|stop");
    n = snprintf_(o, cap, "rec: "); n += stat_text(o + n, cap - n);
    n += snprintf_(o + n, cap - n, "\nrec: file %s, %u samples (%u kB) at %u Hz, files %u, cues %u, lost %u, ring %u waiting, tx %s, split %u min, poll max %u us",
                   R.name[0] ? R.name : "-", (unsigned)(R.t - R.base), (unsigned)(data_bytes() / 1024u), RATE, (unsigned)R.files, (unsigned)R.ncue,
                   (unsigned)R.lost, (unsigned)(R.h - R.t), R.tx_on ? "recorded" : "left out", (unsigned)R.split, (unsigned)rec_poll_us_max);
    return n;
}
