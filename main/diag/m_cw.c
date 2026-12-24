/* open705 diagnostic firmware - module m_cw: telegraph key on the KEY jack, PRACTICE mode (receive only).
 *
 * Hardware (service manual, docs/CW_KEYER.md 1): KEY jack J51 on the CONNECT board (p88): tip = DOT (straight key), ring =
 * DASH, sleeve = ground; EP51 / EP52 ferrites + C51 / C52 10 nF. Through J1 / J52 (p80) to the MAIN board: dual diode
 * D151 / D152 (LRB706F), pull-ups R151 / R152 2.2 k to 3R3V, series R153 / R154 2.2 k -> SKYS / DSHK, C803 / C802 10 nF at
 * the CPU (p85) = main-CPU ADC AN4 (P1_12) / AN5 (P1_13). Not on the sub-CPU, not on the DSP. Levels: the stock reader
 * FUN_2008de40 (< 373 closed, >= 920 open, four resistor-ladder keypad levels between).
 *
 * Sampling: m_cw_sample() from bg_poll, at most once per millisecond (time from the cycle counter, microseconds), two
 * single conversions (AN4, AN5), the keyer core (cw_keyer.c: debounce, modes, timing by absolute deadlines). The diag
 * image has no timer interrupt: the sample rate is that of bg_poll (status shows the largest gap); element timing does
 * not drift with it, only the edges move by up to one gap. The product samples on the 1 kHz OSTM tick (docs/CW_KEYER.md 2).
 *
 * Side tone: the keyer's key -> IF-DSP word 44 (beep oscillator: 44 tt 00 00 = on at tt x 10 Hz, 44 00 00 00 = fade out
 * 1.25 ms; [I dsp/ICOM_FINDINGS.md 4.2]) through the receiver's own link (mif_raw, receive guard), sent from the MAIN
 * LOOP only (bg_poll can run inside a link transfer). Works on ICOM's program and on ours (22B: c_beep). The proper side
 * tone (word 00 bit 21 + word 43 pitch + word 50 byte 1 level, shaped 2..8 ms) is refused by the receive guard and our
 * 22B has no side-tone generator in receive: docs/CW_KEYER.md 4 (DSP change for the IF-DSP agent). Level: words 50 / 52
 * bytes 2, 1 x level / 100 (mif_set_tone_level) while practice runs; 100 again when it ends.
 *
 * TRANSMIT: never. The TX ban stands; the screen says "TX disabled - practice" while the key is down. */
#include "diag.h"
#include "cw_keyer.h"
#include "m_cw.h"
#include "m_ifdsp.h"
#include "m_radio.h"
#include "fatfs/ff.h"

void adc_open(void); int adc_read(int ch);
void rad_say(const char *fmt, ...);

int (*cw_tx_hook)(int down);
int cw_sampling;                            /* bg_poll calls m_cw_sample() only while this is 1 (practice on): zero cost otherwise */

#define CFG "/OPEN705/CW.CFG"
#define TMP "/OPEN705/CW.TMP"
#define BAK "/OPEN705/CW.BAK"
#define PITCH_MIN 300
#define PITCH_MAX 900

static struct {
    struct cw_cfg c;
    uint16_t pitch;                 /* Hz, 300..900, 10 Hz steps (the beep oscillator's resolution) */
    uint8_t level;                  /* % of the stock beep / side-tone bytes, 0..100 */
    uint8_t echo;                   /* decoded text of the key to the console */
    uint8_t boot;                   /* practice on at start */
} set = { { CW_IAMBIC_B, 20, 50, 30, 0, 1, 1, 2 }, 600, 60, 0, 0 };

static struct {
    int on, loaded, in_sample, adc_ok;
    struct cw_keyer k;
    struct cw_dec d;
    uint32_t last_cyc, frac, us;    /* microsecond clock from the cycle counter */
    uint32_t t_s, gap_max, samples, conv_err;
    int a4, a5, tip, ring, pad, pads;
    volatile uint8_t key;           /* keyer output (bg_poll) */
    uint32_t t_key;                 /* when it changed, us */
    uint8_t tone;                   /* what the IF-DSP was told (1 = beep on) */
    uint8_t lvl_set;                /* the level was applied to the running receiver */
    uint32_t words, word_err, lag_max, lag_sum, lag_n, no_rx;
    uint32_t t_msg;
    char txt[64]; int ntxt;         /* last decoded characters */
    char echo_buf[40]; int necho;
    uint32_t t_echo;
} C;

static uint32_t us_now(void)
{
    uint32_t c = ccnt_read(), d = c - C.last_cyc;
    C.last_cyc = c;
    C.frac += d % (CPU_HZ / 1000000u); C.us += d / (CPU_HZ / 1000000u);
    if (C.frac >= CPU_HZ / 1000000u) { C.frac -= CPU_HZ / 1000000u; C.us++; }
    return C.us;
}

int m_cw_on(void) { return C.on; }

/* ------------------------------------------------------------------ sampling (bg_poll) */
static int level_of(int cls, int prev) { return cls == CWL_CLOSED ? 1 : cls == CWL_OPEN ? 0 : prev; }
void m_cw_sample(void)
{
    uint32_t now; int c4, c5, key, ch;
    if (!C.on || C.in_sample) return;
    C.in_sample = 1;
    now = us_now();
    if (now - C.t_s < 1000u) { C.in_sample = 0; return; }
    if (C.samples && now - C.t_s > C.gap_max) C.gap_max = now - C.t_s;
    C.t_s = now; C.samples++;
    C.a4 = adc_read(4); C.a5 = adc_read(5);
    if (C.a4 < 0 || C.a5 < 0) C.conv_err++;
    c4 = cw_line_class(C.a4); c5 = cw_line_class(C.a5);
    C.tip = level_of(c4, C.tip); C.ring = level_of(c5, C.ring);     /* keypad / undefined levels: the line keeps its state */
    { int p = c4 >= CWL_PAD1 && c4 <= CWL_PAD4 ? c4 - CWL_PAD1 + 1 : c5 >= CWL_PAD1 && c5 <= CWL_PAD4 ? c5 - CWL_PAD1 + 5 : 0;
      if (p && p != C.pad) C.pads++;
      C.pad = p; }                                                  /* (keypad levels: counted for the memory keyer, docs/CW_KEYER.md 7) */
    key = cw_step(&C.k, now, C.tip, C.ring);
    if (key != C.key) { C.key = (uint8_t)key; C.t_key = now; }
    ch = cw_dec_feed(&C.d, cw_unit_us(&C.k.c), now, key);
    if (ch) {
        if (C.ntxt >= (int)sizeof C.txt - 1) { memmove(C.txt, C.txt + 16, sizeof C.txt - 16); C.ntxt -= 16; }
        C.txt[C.ntxt++] = (char)ch; C.txt[C.ntxt] = 0;
        if (set.echo && C.necho < (int)sizeof C.echo_buf - 1) { C.echo_buf[C.necho++] = (char)ch; C.echo_buf[C.necho] = 0; }
    }
    C.in_sample = 0;
}

/* ------------------------------------------------------------------ side tone + display (main loop) */
static void tone(int on)
{
    static uint8_t via_stone;                       /* 08M: the tone now on was keyed through our IF-DSP's side tone */
    uint32_t w = on ? 0x44000000u | (uint32_t)(set.pitch / 10u) << 16 : 0x44000000u;
    int r;
    if (on ? mif_stone_ready() : via_stone) {       /* 08M: word 00 bit 21 (23E / 23F, `ifdsp stone on`); else the beep below */
        r = mif_stone_key(on);
        if (r == MIF_OK) { C.words++; C.tone = (uint8_t)on; via_stone = (uint8_t)on; return; }
        via_stone = 0;
        if (!on) { C.word_err++; C.tone = 0; return; }
    }
    r = mif_raw(w);
    if (r == MIF_OK) { C.words++; C.tone = (uint8_t)on; }
    else { C.word_err++; C.tone = 0; }
}
static void apply_level(void)
{
    if (mif_is_on()) { if (!C.lvl_set && mif_set_tone_level(set.level) == MIF_OK) C.lvl_set = 1; }
    else C.lvl_set = 0;
}
static void practice_note(void)
{
    uint32_t t = ms_now();
    if (C.t_msg && t - C.t_msg < 4000u) return;
    C.t_msg = t ? t : 1;
    if (rad_on) rad_say("TX disabled - practice");
    ui_status("TX disabled - practice (side tone only)");
}
static void load(void);
static void practice_on(void);
void m_cw_poll(void)
{
    if (!C.on) return;                      /* (nothing at all until `cw on`: no SD access, no ADC, no timing change for other modules) */
    m_cw_sample();
    apply_level();
    {
        int want = C.key;
        if (want && tx_armed && cw_tx_hook) cw_tx_hook(1);          /* (never registered in diag: see m_cw.h) */
        if (want != C.tone) {
            if (mif_is_on()) {
                uint32_t lag = us_now() - C.t_key;
                tone(want);
                if (lag > C.lag_max) C.lag_max = lag;
                C.lag_sum += lag; C.lag_n++;
            } else if (want) { C.no_rx++; C.tone = 0; }
        }
        if (!want && tx_armed && cw_tx_hook) cw_tx_hook(0);
        if (want) practice_note();
    }
    if (C.necho && (C.echo_buf[C.necho - 1] == ' ' || C.necho >= 30 || ms_now() - C.t_echo > 3000u)) {
        dprintf("cw: %s", C.echo_buf); C.necho = 0; C.echo_buf[0] = 0; C.t_echo = ms_now();
    }
    if (!C.necho) C.t_echo = ms_now();
}

static void practice_off(int send)
{
    if (!C.on) return;
    C.on = 0; cw_sampling = 0;
    if (send && C.tone && mif_is_on()) tone(0);
    C.tone = 0; C.key = 0;
    if (send && C.lvl_set && mif_is_on()) mif_set_tone_level(100);
    C.lvl_set = 0;
}
void m_cw_fault(void) { practice_off(0); C.in_sample = 0; }

static void practice_on(void)
{
    if (!C.adc_ok) { adc_open(); C.adc_ok = 1; }
    us_now();
    memset(&C.k, 0, sizeof C.k);
    cw_init(&C.k, &set.c);
    cw_dec_init(&C.d, us_now());
    C.t_s = us_now() - 1000u; C.samples = 0; C.gap_max = 0; C.tip = C.ring = 0; C.key = 0; C.tone = 0;
    C.lag_max = C.lag_sum = C.lag_n = 0; C.words = C.word_err = C.no_rx = 0; C.t_msg = 0; C.necho = 0;
    C.on = 1; cw_sampling = 1;
}
static void reconfig(void) { if (C.on) { int t = C.tone; cw_init(&C.k, &set.c); if (t && mif_is_on()) tone(0); } }

/* ------------------------------------------------------------------ CW.CFG */
static const char *const mode_key[CW_NMODES] = { "straight", "bug", "iambic-a", "iambic-b", "ultimatic" };
static int num(const char *s, int lo, int hi, int *v)
{
    int x = 0, n = 0;
    if (!s || !*s) return 0;
    for (; *s; s++) { if (*s < '0' || *s > '9' || ++n > 6) return 0; x = x * 10 + (*s - '0'); }
    if (x < lo || x > hi) return 0;
    *v = x; return 1;
}
static int onoff(const char *s, int *v)
{
    if (streq(s, "on") || streq(s, "1")) { *v = 1; return 1; }
    if (streq(s, "off") || streq(s, "0")) { *v = 0; return 1; }
    return 0;
}
static int mode_of(const char *s)
{
    for (int i = 0; i < CW_NMODES; i++) if (streq(s, mode_key[i])) return i;
    if (streq(s, "a")) return CW_IAMBIC_A;
    if (streq(s, "b")) return CW_IAMBIC_B;
    if (streq(s, "u")) return CW_ULTIMATIC;
    return -1;
}
/* one setting "key value" / "key=value"; 0 ok, -1 unknown key, -2 bad value */
static int set_one(const char *k, const char *v)
{
    int x;
    if (streq(k, "mode") || streq(k, "cwmode")) { if ((x = mode_of(v)) < 0) return -2; set.c.mode = (uint8_t)x; return 0; }
    if (streq(k, "wpm") || streq(k, "cwwpm")) { if (!num(v, CW_WPM_MIN, CW_WPM_MAX, &x)) return -2; set.c.wpm = (uint8_t)x; return 0; }
    if (streq(k, "weight") || streq(k, "cwweight")) { if (!num(v, CW_WEIGHT_MIN, CW_WEIGHT_MAX, &x)) return -2; set.c.weight = (uint8_t)x; return 0; }
    if (streq(k, "ratio") || streq(k, "cwratio")) {
        char b[4]; int n = 0;                                       /* "3.2" or "32" */
        for (const char *p = v; *p && n < 3; p++) if (*p != '.') b[n++] = *p;
        b[n] = 0;
        if (!num(b, CW_RATIO_MIN, CW_RATIO_MAX, &x)) return -2;
        set.c.ratio = (uint8_t)x; return 0;
    }
    if (streq(k, "reverse") || streq(k, "cwrev")) { if (!onoff(v, &x)) return -2; set.c.reverse = (uint8_t)x; return 0; }
    if (streq(k, "dotmem") || streq(k, "cwdotmem")) { if (!onoff(v, &x)) return -2; set.c.dot_mem = (uint8_t)x; return 0; }
    if (streq(k, "dashmem") || streq(k, "cwdashmem")) { if (!onoff(v, &x)) return -2; set.c.dash_mem = (uint8_t)x; return 0; }
    if (streq(k, "debounce") || streq(k, "cwdebounce")) { if (!num(v, 0, CW_DEBOUNCE_MAX, &x)) return -2; set.c.debounce_ms = (uint8_t)x; return 0; }
    if (streq(k, "pitch") || streq(k, "cwpitch")) { if (!num(v, PITCH_MIN, PITCH_MAX, &x) || x % 10) return -2; set.pitch = (uint16_t)x; return 0; }
    if (streq(k, "level") || streq(k, "cwlevel")) { if (!num(v, 0, 100, &x)) return -2; set.level = (uint8_t)x; return 0; }
    if (streq(k, "echo") || streq(k, "cwecho")) { if (!onoff(v, &x)) return -2; set.echo = (uint8_t)x; return 0; }
    if (streq(k, "boot") || streq(k, "cwpractice")) { if (!onoff(v, &x)) return -2; set.boot = (uint8_t)x; return 0; }
    return -1;
}
static int cfg_text(char *o, int cap)
{
    return snprintf_(o, cap, "# open705 CW keyer (diag m_cw; docs/CW_KEYER.md 8). Written by `cw save`.\n"
                     "cwmode=%s\ncwwpm=%u\ncwweight=%u\ncwratio=%u\ncwrev=%u\ncwdotmem=%u\ncwdashmem=%u\ncwdebounce=%u\ncwpitch=%u\ncwlevel=%u\ncwecho=%u\ncwpractice=%u\n",
                     mode_key[set.c.mode], set.c.wpm, set.c.weight, set.c.ratio, set.c.reverse, set.c.dot_mem, set.c.dash_mem, set.c.debounce_ms,
                     set.pitch, set.level, set.echo, set.boot);
}
static void load(void)
{
    static FIL f; static char in[1024];
    UINT n = 0; char *p, *e; int bad = 0, good = 0;
    if (sd_use() || !sd_mounted) return;
    if (f_open(&f, CFG, FA_READ) != FR_OK) return;
    if (f_read(&f, in, sizeof in - 1, &n) != FR_OK) n = 0;
    f_close(&f);
    in[n] = 0;
    for (p = in; *p; p = e) {
        char k[16], v[16]; int kl = 0, vl = 0;
        for (e = p; *e && *e != '\n'; e++) { }
        if (*e) *e++ = 0;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || !*p || *p == '\r') continue;
        while (*p && *p != '=' && kl < 15) k[kl++] = *p++;
        k[kl] = 0;
        if (*p == '=') p++;
        while (*p && *p != '\r' && *p != ' ' && vl < 15) v[vl++] = *p++;
        v[vl] = 0;
        if (set_one(k, v)) bad++; else good++;
    }
    log_printf("cw: \\OPEN705\\CW.CFG read: %d settings, %d lines refused", good, bad);
}
static int save(char *why, int cap)
{
    static FIL f; static char out[640];
    UINT n = 0; int on = cfg_text(out, sizeof out), r, had;
    if (sd_use() || !sd_mounted) { snprintf_(why, cap, "no SD card"); return -1; }
    f_mkdir("/OPEN705");
    had = f_open(&f, CFG, FA_READ) == FR_OK; if (had) f_close(&f);
    if ((r = f_open(&f, TMP, FA_CREATE_ALWAYS | FA_WRITE)) != FR_OK) { snprintf_(why, cap, "CW.TMP not created (%d)", r); return -1; }
    r = f_write(&f, out, (UINT)on, &n);
    if (r == FR_OK) r = f_sync(&f);
    f_close(&f);
    if (r != FR_OK || (int)n != on) { f_unlink(TMP); snprintf_(why, cap, "CW.TMP not written (%d)", r); return -1; }
    if (f_open(&f, TMP, FA_READ) != FR_OK || f_size(&f) != (FSIZE_t)on) { f_close(&f); f_unlink(TMP); snprintf_(why, cap, "CW.TMP read-back failed"); return -1; }
    f_close(&f);
    f_unlink(BAK);
    if (had && (r = f_rename(CFG, BAK)) != FR_OK) { snprintf_(why, cap, "CW.CFG not renamed to CW.BAK (%d)", r); return -1; }
    if ((r = f_rename(TMP, CFG)) != FR_OK) { snprintf_(why, cap, "CW.TMP not renamed (%d; CW.BAK holds the old file)", r); return -1; }
    return on;
}

/* ------------------------------------------------------------------ console */
static void show(void)
{
    const struct cw_cfg *c = &set.c;
    dprintf("cw: practice %s; TX disabled - practice only (side tone; the TX ban stands)", C.on ? "ON" : "off");
    dprintf("cw: mode %s, %u wpm (dot %u ms), weight %u, ratio %u.%u, reverse %s, memory dot %s dash %s, debounce %u ms",
            cw_mode_name(c->mode), c->wpm, cw_unit_us(c) / 1000u, c->weight, c->ratio / 10u, c->ratio % 10u, c->reverse ? "on" : "off",
            c->dot_mem ? "on" : "off", c->dash_mem ? "on" : "off", c->debounce_ms);
    dprintf("cw: side tone %u Hz (IF-DSP word 44 = %08x), level %u %%, echo %s, practice at start %s (stored for the product; diag does not start it)", set.pitch,
            0x44000000u | (uint32_t)(set.pitch / 10u) << 16, set.level, set.echo ? "on" : "off", set.boot ? "on" : "off");
    if (!C.on) return;
    dprintf("cw: jack tip %d (AN4 %d) ring %d (AN5 %d)%s, key %s; keypad level %d (%u changes); samples %u, largest gap %u us, conversion errors %u",
            C.tip, C.a4, C.ring, C.a5, (C.k.blocked[0] || C.k.blocked[1]) ? " - a line closed at start is ignored until it opens" : "",
            C.key ? "DOWN" : "up", C.pad, C.pads, C.samples, C.gap_max, C.conv_err);
    dprintf("cw: marks %u (dots %u dashes %u); side-tone words %u (errors %u), lag max %u us mean %u us; key down without receiver %u%s",
            C.k.marks, C.k.dots, C.k.dashes, C.words, C.word_err, C.lag_max, C.lag_n ? C.lag_sum / C.lag_n : 0u, C.no_rx,
            mif_is_on() ? "" : " - receiver OFF: no side tone (radio on first)");
    dprintf("cw: sent text: \"%s\"", C.txt);
}
static char *tok(char **p)
{
    char *s = *p, *e;
    while (*s == ' ') s++;
    for (e = s; *e && *e != ' '; e++) { }
    if (*e) *e++ = 0;
    *p = e;
    return s;
}
void m_cw_cmd(char *arg)
{
    char *p = arg, *a = tok(&p), *b = tok(&p), *c3 = tok(&p), why[64];
    int r;
    if (!C.loaded) { C.loaded = 1; if (!streq(a, "load")) load(); }  /* \OPEN705\CW.CFG at the first `cw` line (never in the background) */
    if (!*a) {
        dprintf("cw on | off | status | text | adc | save | load");
        dprintf("cw mode straight|bug|iambic-a|iambic-b|ultimatic | wpm 5..50 | weight 25..75 | ratio 2.8..4.5 | reverse on|off");
        dprintf("cw mem dot|dash on|off | debounce 0..10 | pitch 300..900 (10 Hz) | level 0..100 | echo on|off | boot on|off");
        dprintf("PRACTICE ONLY: side tone through the receiver's IF-DSP; nothing transmits (TX ban). docs/CW_KEYER.md");
        return;
    }
    if (streq(a, "on")) {
        if (!C.on) practice_on();
        dprintf("cw: practice ON - %s %u wpm; TX disabled - practice (side tone only)%s", cw_mode_name(set.c.mode), set.c.wpm,
                mif_is_on() ? "" : "; receiver off: no side tone until `radio on`");
        return;
    }
    if (streq(a, "off")) { practice_off(1); dprintf("cw: practice off"); return; }
    if (streq(a, "status")) { show(); return; }
    if (streq(a, "text")) { dprintf("cw: sent text: \"%s\"", C.txt); if (streq(b, "clear")) { C.ntxt = 0; C.txt[0] = 0; } return; }
    if (streq(a, "adc")) {
        int v4, v5;
        if (!C.adc_ok) { adc_open(); C.adc_ok = 1; }
        v4 = adc_read(4); v5 = adc_read(5);
        dprintf("cw: KEY jack tip (dot) AN4 = %d class %d, ring (dash) AN5 = %d class %d (0 open, 1 closed, 2..5 keypad, 6 undefined)",
                v4, cw_line_class(v4), v5, cw_line_class(v5));
        return;
    }
    if (streq(a, "save")) {
        if ((r = save(why, sizeof why)) < 0) dprintf("cw: NOT saved: %s", why);
        else dprintf("cw: settings written to \\OPEN705\\CW.CFG (%d bytes; the old file is CW.BAK)", r);
        return;
    }
    if (streq(a, "load")) { load(); reconfig(); show(); return; }
    if (streq(a, "mem")) {
        if (!streq(b, "dot") && !streq(b, "dash")) { dprintf("cw: usage: cw mem dot|dash on|off"); return; }
        r = set_one(streq(b, "dot") ? "dotmem" : "dashmem", c3);
    } else r = set_one(a, b);
    if (r == -1) { dprintf("cw: unknown sub-command '%s' (cw)", a); return; }
    if (r == -2) { dprintf("cw: usage: value '%s' out of range for %s (cw)", streq(a, "mem") ? c3 : b, a); return; }
    if (streq(a, "level") && C.on && mif_is_on()) { C.lvl_set = 0; apply_level(); }
    reconfig();
    show();
}

/* ------------------------------------------------------------------ test row: the keyer core on this CPU, simulated time */
int t_cwkeyer(struct tctx *c)
{
    static const uint8_t wpm[] = { 5, 20, 50 };
    struct cw_cfg g; struct cw_keyer k; int marks, key, prev;
    for (int m = CW_IAMBIC_A; m <= CW_ULTIMATIC; m++)
        for (unsigned i = 0; i < sizeof wpm; i++) {
            uint32_t u = 1200000u / wpm[i], t_on = 0, first = 0;
            cw_cfg_default(&g); g.mode = (uint8_t)m; g.wpm = wpm[i];
            cw_init(&k, &g); cw_step(&k, (uint32_t)-10000, 0, 0);
            marks = 0; prev = 0;
            for (uint32_t t = 0; t < 22u * u; t += 1000u) {             /* dot paddle held for ten dot periods */
                key = cw_step(&k, t, t < 2000u + 19u * u + u / 2u, 0);
                if (key && !prev) { if (!marks) first = t; t_on = t; marks++; }
                if (!key && prev && (t - t_on + 1000u < u || t - t_on > u + 1000u))
                    return t_fail(c, "%s %u wpm: dot %u us, want %u", cw_mode_name(m), wpm[i], t - t_on, u);
                prev = key;
            }
            if (marks != 10) return t_fail(c, "%s %u wpm: %d dots, want 10", cw_mode_name(m), wpm[i], marks);
            if (t_on - first + 1000u < 18u * u || t_on - first > 18u * u + 1000u) return t_fail(c, "%s %u wpm: drift %u us", cw_mode_name(m), wpm[i], t_on - first);
        }
    for (int m = CW_IAMBIC_A; m <= CW_ULTIMATIC; m++) {                  /* squeeze released in the dash: A ".-", B ".-.", ultimatic ".-" */
        uint32_t u = 60000;
        cw_cfg_default(&g); g.mode = (uint8_t)m;
        cw_init(&k, &g); cw_step(&k, (uint32_t)-10000, 0, 0);
        marks = 0; prev = 0;
        for (uint32_t t = 0; t < 20u * u; t += 1000u) { int s = t < 2000u + 3u * u; key = cw_step(&k, t, s, s); if (key && !prev) marks++; prev = key; }
        if (marks != (m == CW_IAMBIC_B ? 3 : 2)) return t_fail(c, "%s squeeze: %d elements, want %d", cw_mode_name(m), marks, m == CW_IAMBIC_B ? 3 : 2);
    }
    return t_pass(c, "keyer: A/B/ultimatic 5, 20, 50 wpm dot length, no drift; squeeze A=2 B=3 U=2");
}
