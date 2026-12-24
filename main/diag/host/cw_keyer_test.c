/* Host unit tests of the CW keyer core (main/diag/cw_keyer.c): timing at several speeds, iambic A and B, memories, weight,
 * ratio, bug, straight key with contact bounce, paddle reverse, a line closed at start (mono plug), late sampling.
 *   main/diag/host/run_cw_tests.sh          (Docker, gcc:13; nothing on the host)
 * The simulated sampler calls cw_step() every `step_us` (1000 = the 1 kHz tick of docs/CW_KEYER.md 2). Marks are
 * recorded as [start, end) in microseconds of the sample that saw the key change. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../cw_keyer.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("  FAIL %s:%d: ", __func__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

struct ev { uint32_t t_us; int tip, ring; };          /* line levels from t_us on (1 = closed) */
struct mark { uint32_t on, off; };
#define MAXM 512
static struct mark mk[MAXM]; static int nm;
static int closed_at_start;                             /* 1: the script's levels at t = 0 are the first thing the keyer sees */

/* run the keyer over a script of line changes; returns marks in mk[] */
static void run(const struct cw_cfg *c, const struct ev *ev, int nev, uint32_t until_us, uint32_t step_us)
{
    struct cw_keyer k; int tip = 0, ring = 0, j = 0, key = 0;
    cw_init(&k, c); nm = 0;
    if (!closed_at_start) cw_step(&k, (uint32_t)-10000, 0, 0);     /* the keyer has seen both lines open before t = 0 */
    for (uint32_t t = 0; t <= until_us; t += step_us) {
        while (j < nev && ev[j].t_us <= t) { tip = ev[j].tip; ring = ev[j].ring; j++; }
        int kk = cw_step(&k, t, tip, ring);
        if (kk && !key && nm < MAXM) { mk[nm].on = t; mk[nm].off = 0; nm++; }
        if (!kk && key && nm) mk[nm - 1].off = t;
        key = kk;
    }
    if (key && nm) mk[nm - 1].off = until_us;
}
static int near(uint32_t got_us, uint32_t want_us, uint32_t tol_us) { return got_us + tol_us >= want_us && got_us <= want_us + tol_us; }
static char elem(int i, uint32_t u) { return (mk[i].off - mk[i].on) > 2 * u ? '-' : '.'; }
static void pattern(char *o, int cap, uint32_t u) { int n = 0; for (int i = 0; i < nm && n < cap - 1; i++) o[n++] = elem(i, u); o[n] = 0; }

static struct cw_cfg cfg(int mode, int wpm)
{
    struct cw_cfg c; cw_cfg_default(&c); c.mode = (uint8_t)mode; c.wpm = (uint8_t)wpm; return c;
}

/* 1. dot and dash timing at 5, 13, 20, 35, 50 wpm, both iambic modes: a paddle held for ten elements */
static void t_speeds(void)
{
    static const int wpm[] = { 5, 13, 20, 35, 50 };
    for (int m = CW_IAMBIC_A; m <= CW_IAMBIC_B; m++)
        for (unsigned i = 0; i < sizeof wpm / sizeof wpm[0]; i++) {
            struct cw_cfg c = cfg(m, wpm[i]);
            uint32_t u = 1200000u / (uint32_t)wpm[i], deb = c.debounce_ms * 1000u;
            /* dots: hold the dot paddle from 0 to 10 periods (2u each) minus half a unit */
            struct ev e1[] = { { 0, 1, 0 }, { deb + 19 * u + u / 2, 0, 0 } };
            run(&c, e1, 2, 40 * u, 1000);
            CHECK(nm == 10, "%s %d wpm: %d dots, want 10", cw_mode_name(m), wpm[i], nm);
            for (int j = 0; j < nm; j++) {
                CHECK(near(mk[j].off - mk[j].on, u, 1000), "%d wpm dot %d: %u us, want %u", wpm[i], j, mk[j].off - mk[j].on, u);
                CHECK(near(mk[j].on, deb + 2u * (uint32_t)j * u, 1000), "%d wpm dot %d starts %u us, want %u (no drift)", wpm[i], j, mk[j].on, deb + 2 * j * u);
            }
            /* dashes: hold the dash paddle for 5 dash periods (4u each) */
            struct ev e2[] = { { 0, 0, 1 }, { deb + 4 * 4 * u + u, 0, 0 } };
            run(&c, e2, 2, 40 * u, 1000);
            CHECK(nm == 5, "%s %d wpm: %d dashes, want 5", cw_mode_name(m), wpm[i], nm);
            for (int j = 0; j < nm; j++) {
                CHECK(near(mk[j].off - mk[j].on, 3 * u, 1000), "%d wpm dash %d: %u us, want %u", wpm[i], j, mk[j].off - mk[j].on, 3 * u);
                CHECK(near(mk[j].on, deb + 4u * (uint32_t)j * u, 1000), "%d wpm dash %d starts %u, want %u", wpm[i], j, mk[j].on, deb + 4 * j * u);
            }
        }
}

/* 2. squeeze from the start, released during the first dash: A = ".-", B = ".-." */
static void t_squeeze(void)
{
    static const int wpm[] = { 13, 20, 30, 45 };
    for (unsigned i = 0; i < sizeof wpm / sizeof wpm[0]; i++) {
        uint32_t u = 1200000u / (uint32_t)wpm[i]; char p[64];
        struct cw_cfg a = cfg(CW_IAMBIC_A, wpm[i]), b = cfg(CW_IAMBIC_B, wpm[i]);
        uint32_t deb = a.debounce_ms * 1000u;
        struct ev e[] = { { 0, 1, 1 }, { deb + 2 * u + u, 0, 0 } };    /* released one unit into the dash (dash mark 2u..5u) */
        run(&a, e, 2, 30 * u, 1000); pattern(p, sizeof p, u);
        CHECK(!strcmp(p, ".-"), "iambic A %d wpm squeeze: %s, want .-", wpm[i], p);
        run(&b, e, 2, 30 * u, 1000); pattern(p, sizeof p, u);
        CHECK(!strcmp(p, ".-."), "iambic B %d wpm squeeze: %s, want .-.", wpm[i], p);
        /* held squeeze: alternation in both modes, "C" = -.-. : dash first, dot joins during the first dash */
        struct ev c2[] = { { 0, 0, 1 }, { deb + u, 1, 1 }, { deb + 4 * u + 6 * u + u / 2, 0, 0 } };   /* release in the 4th element (dot, 10u..11u) */
        run(&a, c2, 3, 30 * u, 1000); pattern(p, sizeof p, u);
        CHECK(!strcmp(p, "-.-."), "iambic A %d wpm 'C': %s, want -.-.", wpm[i], p);
        run(&b, c2, 3, 30 * u, 1000); pattern(p, sizeof p, u);
        CHECK(!strcmp(p, "-.-.-"), "iambic B %d wpm 'C' released in the last dot: %s, want -.-.- (one extra opposite)", wpm[i], p);
    }
}

/* 3. dot / dash memory: a short tap of the other paddle during an element */
static void t_memory(void)
{
    uint32_t u = 60000; char p[64];
    for (int m = CW_IAMBIC_A; m <= CW_IAMBIC_B; m++) {
        struct cw_cfg c = cfg(m, 20); uint32_t deb = c.debounce_ms * 1000u;
        struct ev e[] = { { 0, 0, 1 }, { deb + 30000, 1, 1 }, { deb + 60000, 1, 0 }, { deb + 90000, 0, 0 } };   /* dash; dot tapped 30..90 ms */
        run(&c, e, 4, 20 * u, 1000); pattern(p, sizeof p, u);
        CHECK(!strcmp(p, "-."), "%s dot memory on: %s, want -.", cw_mode_name(m), p);
        c.dot_mem = 0;
        run(&c, e, 4, 20 * u, 1000); pattern(p, sizeof p, u);
        CHECK(!strcmp(p, m == CW_IAMBIC_B ? "-." : "-"), "%s dot memory off: %s, want %s", cw_mode_name(m), p, m == CW_IAMBIC_B ? "-. (B squeeze)" : "-");
        c.dot_mem = 1;
        struct ev d[] = { { 0, 1, 0 }, { deb + 20000, 1, 1 }, { deb + 40000, 0, 0 } };                /* dot; dash tapped during the dot mark */
        run(&c, d, 3, 20 * u, 1000); pattern(p, sizeof p, u);
        CHECK(!strcmp(p, ".-"), "%s dash memory on: %s, want .-", cw_mode_name(m), p);
        c.dash_mem = 0;
        run(&c, d, 3, 20 * u, 1000); pattern(p, sizeof p, u);
        CHECK(!strcmp(p, m == CW_IAMBIC_B ? ".-" : "."), "%s dash memory off: %s", cw_mode_name(m), p);
    }
}

/* 4. weight and ratio */
static void t_weight_ratio(void)
{
    struct cw_cfg c = cfg(CW_IAMBIC_B, 25); uint32_t u = 48000, deb = c.debounce_ms * 1000u;
    c.ratio = 45;
    struct ev e[] = { { 0, 0, 1 }, { deb + u, 0, 0 } };
    run(&c, e, 2, 20 * u, 1000);
    CHECK(nm == 1 && near(mk[0].off - mk[0].on, 216000, 1000), "ratio 4.5 at 25 wpm: %d marks, %u us, want 216000", nm, nm ? mk[0].off - mk[0].on : 0);
    c.ratio = 30; c.weight = 60;
    struct ev d[] = { { 0, 1, 0 }, { deb + 3 * u, 0, 0 } };
    run(&c, d, 2, 20 * u, 1000);
    CHECK(nm == 2 && near(mk[0].off - mk[0].on, 57600, 1000) && near(mk[1].on - mk[0].on, 96000, 1000),
          "weight 60: %d marks, mark %u us (want 57600), period %u (want 96000)", nm, nm ? mk[0].off - mk[0].on : 0, nm > 1 ? mk[1].on - mk[0].on : 0);
    CHECK(cw_mark_us(&c, CW_DASH) == 48000u * 3u + 9600u, "weight 60 dash mark %u", cw_mark_us(&c, CW_DASH));
    c.weight = 80; CHECK(cw_cfg_check(&c) != 0, "weight 80 accepted");
    c.weight = 50; c.wpm = 4; CHECK(cw_cfg_check(&c) != 0, "4 wpm accepted");
    c.wpm = 51; CHECK(cw_cfg_check(&c) != 0, "51 wpm accepted");
    c.wpm = 20; c.ratio = 27; CHECK(cw_cfg_check(&c) != 0, "ratio 2.7 accepted");
}

/* 5. bug: automatic dots, the dash paddle keys by hand for exactly as long as it is held */
static void t_bug(void)
{
    struct cw_cfg c = cfg(CW_BUG, 20); uint32_t deb = c.debounce_ms * 1000u;
    struct ev e[] = { { 0, 1, 0 }, { deb + 290000, 0, 0 }, { 600000, 0, 1 }, { 1100000, 0, 0 } };
    run(&c, e, 4, 1500000, 1000);
    CHECK(nm == 4, "bug: %d marks, want 3 dots + 1 manual", nm);
    if (nm == 4) CHECK(near(mk[3].off - mk[3].on, 500000, 1000), "bug manual dash %u us, want 500000", mk[3].off - mk[3].on);
}

/* 6. straight key with contact bounce (100 us sampling): one mark per press, length as held */
static void t_straight(void)
{
    struct cw_cfg c = cfg(CW_STRAIGHT, 20); struct ev e[64]; int n = 0;
    for (int i = 0; i < 8; i++) e[n++] = (struct ev){ 10000u + (uint32_t)i * 150u, !(i & 1), 0 };        /* close: bounces 1.2 ms */
    e[n++] = (struct ev){ 10000u + 8 * 150u, 1, 0 };
    for (int i = 0; i < 8; i++) e[n++] = (struct ev){ 210000u + (uint32_t)i * 150u, i & 1, 0 };          /* open: bounces */
    e[n++] = (struct ev){ 210000u + 8 * 150u, 0, 0 };
    run(&c, e, n, 400000, 100);
    CHECK(nm == 1, "straight with bounce: %d marks, want 1", nm);
    if (nm == 1) CHECK(near(mk[0].off - mk[0].on, 200000, 1500), "straight mark %u us, want ~200000", mk[0].off - mk[0].on);
    struct ev r[] = { { 0, 0, 1 }, { 10000, 0, 0 } };                                                   /* ring ignored */
    run(&c, r, 2, 100000, 1000);
    CHECK(nm == 0, "straight: the ring line keyed %d marks", nm);
    c.debounce_ms = 0;
    run(&c, e, n, 400000, 100);
    CHECK(nm > 1, "debounce 0 should pass the bounces (%d marks)", nm);
}

/* 7. paddle reverse; 8. a line closed when the keyer starts (mono plug in a paddle jack) is blocked until it opens */
static void t_reverse_block(void)
{
    uint32_t u = 60000; char p[64];
    struct cw_cfg c = cfg(CW_IAMBIC_B, 20); c.reverse = 1; uint32_t deb = c.debounce_ms * 1000u;
    struct ev e[] = { { 0, 0, 0 }, { 10000, 1, 0 }, { 10000 + deb + u, 0, 0 } };
    run(&c, e, 3, 20 * u, 1000); pattern(p, sizeof p, u);
    CHECK(!strcmp(p, "-"), "reverse: tip gave %s, want -", p);
    c.reverse = 0; closed_at_start = 1;
    struct ev m[] = { { 0, 0, 1 }, { 100000, 1, 1 }, { 100000 + u, 0, 1 }, { 1000000, 0, 0 }, { 1100000, 0, 1 }, { 1100000 + deb + u, 0, 0 } };
    run(&c, m, 6, 2000000, 1000); pattern(p, sizeof p, u);
    CHECK(!strcmp(p, ".-"), "ring closed at start: %s, want . (ring blocked) then - after it opened", p);
    c.mode = CW_STRAIGHT;
    struct ev s[] = { { 0, 1, 0 }, { 300000, 0, 0 }, { 400000, 1, 0 }, { 500000, 0, 0 } };
    run(&c, s, 4, 600000, 1000);
    CHECK(nm == 1 && near(mk[0].on, 400000 + deb, 1000), "straight key held at start: %d marks (want 1, from 400 ms)", nm);
    closed_at_start = 0;
}

/* 9. late sampling (7 ms steps): element starts still land on the 2u grid (deadlines, no drift) */
static void t_late(void)
{
    struct cw_cfg c = cfg(CW_IAMBIC_A, 40); uint32_t u = 30000;
    struct ev e[] = { { 0, 1, 0 }, { 39 * u, 0, 0 } };
    run(&c, e, 2, 60 * u, 7000);
    CHECK(nm == 20, "7 ms sampling: %d dots, want 20", nm);
    if (nm == 20) CHECK(near(mk[19].on, 7000 + 38 * u, 7000), "20th dot at %u us, want %u +- 7 ms", mk[19].on, 7000 + 38 * u);
}

/* 10. ADC classes (stock FUN_2008de40 thresholds) */
static void t_classes(void)
{
    CHECK(cw_line_class(0) == CWL_CLOSED && cw_line_class(372) == CWL_CLOSED, "closed");
    CHECK(cw_line_class(373) == CWL_UNDEF && cw_line_class(919) == CWL_UNDEF && cw_line_class(920) == CWL_OPEN && cw_line_class(1023) == CWL_OPEN, "open");
    CHECK(cw_line_class(412) == CWL_PAD1 && cw_line_class(514) == CWL_PAD1 && cw_line_class(515) == CWL_UNDEF, "pad 1");
    CHECK(cw_line_class(576) == CWL_PAD2 && cw_line_class(700) == CWL_PAD3 && cw_line_class(880) == CWL_PAD4 && cw_line_class(881) == CWL_UNDEF, "pads");
    CHECK(cw_line_class(-1) == CWL_UNDEF, "conversion error");
}

/* 11. decoder of the sent key: "CQ DE SP6" keyed on a straight key with ideal timing at 20 wpm, and "H5" from held paddles */
static const char *morse(char ch)
{
    static const char *const t[][2] = { { "C", "-.-." }, { "Q", "--.-" }, { "D", "-.." }, { "E", "." }, { "S", "..." }, { "P", ".--." }, { "6", "-...." },
                                        { "H", "...." }, { "5", "....." } };
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) if (t[i][0][0] == ch) return t[i][1];
    return "";
}
static void t_decoder(void)
{
    struct cw_cfg c = cfg(CW_STRAIGHT, 20); struct ev e[256]; int n = 0; uint32_t u = 60000, t = 100000;
    const char *txt = "CQ DE SP6";
    for (const char *p = txt; *p; p++) {
        if (*p == ' ') { t += 4 * u; continue; }                       /* 3 after the letter + 4 = 7 */
        for (const char *m = morse(*p); *m; m++) { e[n++] = (struct ev){ t, 1, 0 }; t += (*m == '-' ? 3 : 1) * u; e[n++] = (struct ev){ t, 0, 0 }; t += u; }
        t += 2 * u;
    }
    struct cw_keyer k; struct cw_dec d; char out[64]; int no = 0, j = 0, tip = 0;
    cw_init(&k, &c); cw_step(&k, (uint32_t)-10000, 0, 0); cw_dec_init(&d, 0);
    for (uint32_t s = 0; s < t + 10 * u; s += 1000) {
        while (j < n && e[j].t_us <= s) tip = e[j++].tip;
        int ch = cw_dec_feed(&d, cw_unit_us(&c), s, cw_step(&k, s, tip, 0));
        if (ch && no < 63) out[no++] = (char)ch;
    }
    out[no] = 0;
    CHECK(!strcmp(out, "CQ DE SP6 "), "decoded '%s', want 'CQ DE SP6 '", out);
    c = cfg(CW_IAMBIC_A, 20);                                          /* paddles: 4 dots = H, pause, 5 dots = 5 */
    struct ev h[] = { { 0, 1, 0 }, { 2000 + 7 * u + u / 2, 0, 0 }, { 2000 + 10 * u, 1, 0 }, { 2000 + 10 * u + 9 * u + u / 2, 0, 0 } };
    cw_init(&k, &c); cw_step(&k, (uint32_t)-10000, 0, 0); cw_dec_init(&d, 0); no = 0; j = 0; tip = 0;
    for (uint32_t s = 0; s < 40 * u; s += 1000) {
        while (j < 4 && h[j].t_us <= s) tip = h[j++].tip;
        int ch = cw_dec_feed(&d, cw_unit_us(&c), s, cw_step(&k, s, tip, 0));
        if (ch && no < 63) out[no++] = (char)ch;
    }
    out[no] = 0;
    CHECK(!strcmp(out, "H5 "), "paddles decoded '%s', want 'H5 '", out);
}

/* 11. ultimatic: a contact promises one element of its own type, in contact order; with nothing promised the element
 * just sent repeats while its paddle stays closed. dot_mem / dash_mem do not apply.
 */
static void t_ultimatic(void)
{
    struct cw_cfg c = cfg(CW_ULTIMATIC, 20);
    uint32_t u = 60000, deb = c.debounce_ms * 1000u;
    char p[40];

    struct ev e1[] = { { 0, 0, 1 }, { deb + 17 * u, 0, 0 } };
    run(&c, e1, 2, 20 * u, 1000); pattern(p, sizeof p, u);                    /* one paddle held: its element repeats */
    CHECK(strcmp(p, "-----") == 0, "held paddle: %s, want -----", p);

    struct ev e2[] = { { 0, 0, 1 }, { deb + u, 1, 1 }, { deb + 2 * u, 0, 1 }, { deb + 7 * u, 0, 0 } };
    run(&c, e2, 4, 12 * u, 1000); pattern(p, sizeof p, u);                    /* hold dash, flick dot, release dot: -.- */
    CHECK(strcmp(p, "-.-") == 0, "squeeze then release: %s, want -.-", p);
    CHECK(near(mk[0].off - mk[0].on, 3 * u, 1000) && near(mk[1].off - mk[1].on, u, 1000), "dash then dot length: %u and %u us", mk[0].off - mk[0].on, mk[1].off - mk[1].on);

    struct ev e3[] = { { 0, 1, 0 }, { deb + u, 1, 1 }, { deb + 2 * u, 0, 1 }, { deb + 3 * u, 1, 1 }, { deb + 4 * u, 0, 1 }, { deb + 9 * u, 0, 0 } };
    run(&c, e3, 6, 14 * u, 1000); pattern(p, sizeof p, u);                    /* flick dot again while dash is held: .-.- */
    CHECK(strcmp(p, ".-.-") == 0, "flick seizure: %s, want .-.-", p);

    struct ev e5[] = { { 0, 0, 1 }, { deb + u, 1, 1 }, { deb + 3 * u / 2, 0, 1 }, { deb + 2 * u, 1, 1 }, { deb + 5 * u / 2, 0, 1 }, { deb + 7 * u, 0, 0 } };
    run(&c, e5, 6, 12 * u, 1000); pattern(p, sizeof p, u);                    /* two flicks of the same paddle promise one element */
    CHECK(strcmp(p, "-.-") == 0, "double flick: %s, want -.-", p);

    struct ev e4[] = { { 0, 1, 0 }, { deb + u, 1, 1 }, { deb + 20 * u, 0, 0 } };
    run(&c, e4, 3, 17 * u, 1000); pattern(p, sizeof p, u);                    /* both held: the last one touched keeps sending */
    CHECK(strcmp(p, ".----") == 0, "both held: %s, want .----", p);

    /* three contacts inside one element: dot, dash, dot promise only two elements */
    struct cw_cfg c10 = cfg(CW_ULTIMATIC, 10);
    uint32_t u10 = 120000, d10 = c10.debounce_ms * 1000u;
    struct ev e6[] = { { 0, 0, 1 }, { d10 + u10, 1, 1 }, { d10 + 3 * u10 / 2, 0, 1 }, { d10 + 2 * u10, 1, 1 }, { d10 + 5 * u10 / 2, 1, 0 },
                       { d10 + 11 * u10 / 4, 1, 1 }, { d10 + 23 * u10 / 8, 0, 1 }, { d10 + 47 * u10 / 16, 1, 1 }, { d10 + 12 * u10, 0, 0 } };
    run(&c10, e6, 9, 16 * u10, 1000); pattern(p, sizeof p, u10);
    CHECK(strcmp(p, "-.--") == 0, "three contacts in one element: %s, want -.--", p);

    c.dot_mem = c.dash_mem = 0;                                               /* the memories are the mode, not a setting */
    run(&c, e2, 4, 12 * u, 1000); pattern(p, sizeof p, u);
    CHECK(strcmp(p, "-.-") == 0, "memory switches off: %s, want -.-", p);
}

int main(void)
{
    struct { const char *n; void (*f)(void); } t[] = {
        { "speeds", t_speeds }, { "squeeze", t_squeeze }, { "memory", t_memory }, { "weight_ratio", t_weight_ratio }, { "bug", t_bug },
        { "straight", t_straight }, { "reverse_block", t_reverse_block }, { "late", t_late }, { "classes", t_classes }, { "decoder", t_decoder },
        { "ultimatic", t_ultimatic } };
    int bad = 0;
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) {
        int f0 = fails; t[i].f();
        printf("%s cw_keyer/%s\n", fails == f0 ? "PASS" : "FAIL", t[i].n); bad += fails != f0;
    }
    printf("TOTAL cw_keyer: %d/%d passed (%d checks, %d failed)\n", (int)(sizeof t / sizeof t[0]) - bad, (int)(sizeof t / sizeof t[0]), checks, fails);
    return bad ? 1 : 0;
}
