/* open705 diagnostic firmware - the serial bus of the RF unit and PA unit shift registers.
 *
 * NOTHING could be compiled in from a probe: main/probes/rx_tune (and audio_common/dsplink.c behind it)
 * drives only the IF-DSP command link and says so ("sends nothing to the RF unit, the PA unit or the
 * sub-CPU"); docs/RX_CONTROL.md section 5 is headed "NOT driven by any probe yet". This file is
 * therefore new code written from that section (one static pass, confidence [M]) and from the pin
 * set of main/probes/common/rails.c, which is used unchanged.
 *
 * Bus (RX_CONTROL.md 5.1): MDAT P6_0, MCK P6_1; RFSTB P6_2 latches 40 bits into IC152..IC156 (RF
 * unit), PASTB P6_5 latches 24 bits into IC601..IC603 (PA-A unit: latching relays). Byte 0 first, LSB
 * first, data valid on the rising MCK edge, then a strobe pulse. Stock plays the PSR6 words by DMA
 * paced by MTU2 channel 2 (rate not in the notes); here every edge is a PSR6 write followed by 2 us
 * (74HC4094: far inside its limits) and a read-back of the output latch (P6) and of the pin (PPR6,
 * with the pin in bidirectional mode for the time of the test, as rails.c reads SCTXS).
 *
 * Pin read-back (RZ/A1H hardware manual, port chapter, table "PPRn read value"; the QEMU machine cites
 * it as table 54.4 in gpio.c gpio_ppr()): for a pin in port mode (PMC = 0)
 *     output (PM = 0), PBDC = 0   PPR returns the Pn latch - NOT the pin
 *     output (PM = 0), PBDC = 1   PPR returns the level on the pin
 *     input  (PM = 1), PIBC = 1   PPR returns the level on the pin (PIBC = 0: not the pin)
 * so the only read of an output that says anything about the wire is PPR with PBDC = 1; that is what
 * every read-back here does (rfb_open() sets PBDC6 for the four lines, rfb_wire() sets it for one pin
 * for the time of the read), and P is read next to it to tell "latch wrong" from "wire wrong".
 * One environment answers that read differently: the QEMU machine's port model returns, for an output
 * with PBDC = 1, only what OTHER parts drive onto the pin (gpio.c gpio_ppr(): `ext`, built from
 * pin_level / pin-in; the pin's own output is not looped back), i.e. 0 for a line it drives high.
 * rfb_pin_rb() finds out which world this is from pins that are high anyway: the outputs the idle set
 * drives high (DSP_CK, DSP_STB, DSP_SO, DSPCS, PSC) are read the same way; if at least one of them reads
 * high, PPR follows outputs and every line is judged on the pin, strictly. If all of them read low
 * (five independent nets: on a radio that does not happen with a working port block), a line driven
 * high that reads low is accepted on its latch alone and the result line says so ("pins n/a"); a line
 * driven low that reads high is a failure in both worlds (somebody else drives it).
 *
 * What keeps this receive-only (rfb_open / rfb_rf / rfb_pa / rfb_idle = test `rfbus`; the receive path of 0.6
 * that does raise RESL is at the end of this file and in rf_path.c):
 *  - RESL (P10_6) is NOT raised by these. RESL low = outputs of both chains off and both DACs in reset,
 *    the state the rails set leaves and the state in which stock itself shifts its first frames
 *    (FUN_2011f254). Raising it needs DMSTB / DPSTB driven high first-thing (RX_CONTROL.md 5.2 step
 *    3), and those two pins are never driven outside the tx group. So the frames are latched into
 *    the registers and nothing is switched: no filter is selected, no relay coil gets a pulse.
 *  - rfb_open() refuses unless RESL is an output and low and DMSTB / DPSTB are inputs.
 *  - rfb_rf() / rfb_pa() send only the frames the notes give for receive; everything else is refused
 *    in code, and a PA frame with the HTX set coil (PA byte 1 bit 1) is refused before the list. */
#include "diag.h"
#include "rails.h"
#include "rf_bus.h"

#define B_MDAT  0x0001u
#define B_MCK   0x0002u
#define B_RFSTB 0x0004u
#define B_DMSTB 0x0008u
#define B_PASTB 0x0020u
#define B_DPSTB 0x0040u
#define B_BUS   (B_MDAT | B_MCK | B_RFSTB | B_PASTB)
#define B_RESL  0x0040u                 /* P10_6 */
#define T_HALF  2u                      /* us per half clock period / strobe phase */

unsigned rfb_edges;
uint8_t rfb_rb = 1;                     /* last rfb_pin_rb(): 1 = PPR (PBDC = 1) shows the wire of an output */
static char err[72];
static uint8_t opened;

static const uint8_t rf_ok[][5] = {
    { 0x00, 0x00, 0x00, 0x00, 0x00 },   /* idle (FUN_2011f254) */
    { 0x00, 0x1D, 0x4C, 0x48, 0x32 },   /* 6.9..13.9 MHz band-pass, HFRXFS, DIRCTS, RX IF routing; pre-amplifier and attenuator off (5.2 step 5) */
};
static const uint8_t pa_ok[][3] = {
    { 0x00, 0x00, 0x00 },               /* idle */
    { 0x02, 0x55, 0x55 },               /* every relay reset coil (5.2 step 4, FUN_2011f2fc) */
};

const char *rfb_error(void) { return err[0] ? err : "ok"; }
static const char *line_name(uint16_t m)
{
    return m == B_MDAT ? "MDAT (P6_0)" : m == B_MCK ? "MCK (P6_1)" : m == B_RFSTB ? "RFSTB (P6_2)" : "PASTB (P6_5)";
}

/* Does PPR with PBDC = 1 show the level of a driven output here? Reference: outputs that are high now. */
int rfb_pin_rb(void)
{
    static const struct { uint8_t port; uint16_t m; } ref[] = { { 2, 0x7000u }, { 3, 0x0002u }, { 11, 0x0001u } };  /* idle set: DSP_CK/STB/SO, DSPCS, PSC */
    int n = 0, high = 0;
    for (unsigned i = 0; i < sizeof ref / sizeof ref[0]; i++) {
        unsigned p = ref[i].port;
        uint16_t c = ref[i].m & (uint16_t)~REG16(GPIO_PM(p)) & (uint16_t)~REG16(GPIO_PMC(p)) & REG16(GPIO_P(p)), old, v;
        if (!c) continue;                                       /* not a port output driven high just now */
        old = REG16(GPIO_PBDC(p));
        REG16(GPIO_PBDC(p)) = old | c;
        delay_us(5);
        v = REG16(GPIO_PPR(p)) & c;
        REG16(GPIO_PBDC(p)) = old;
        for (int b = 0; b < 16; b++) { if (c >> b & 1) n++; if (v >> b & 1) high++; }
    }
    rfb_rb = (n == 0 || high > 0);                              /* no reference at hand: judge on the pin */
    if (!rfb_rb) log_printf("pins: %d outputs driven high read low on PPR with PBDC=1: PPR shows no driven output here (emulator port model); "
                            "lines driven high are judged on their latch", n);
    return rfb_rb;
}

/* level on the wire of a port-mode output: PPR with the pin in bidirectional mode for the read */
int rfb_wire(int port, uint16_t bit)
{
    uint16_t old = REG16(GPIO_PBDC(port)), v;
    REG16(GPIO_PBDC(port)) = old | bit;
    delay_us(5);
    v = REG16(GPIO_PPR(port)) & bit;
    REG16(GPIO_PBDC(port)) = old;
    if (!v && !rfb_rb && !(REG16(GPIO_PM(port)) & bit) && !(REG16(GPIO_PMC(port)) & bit)) v = REG16(GPIO_P(port)) & bit;    /* see rfb_pin_rb() */
    return v != 0;
}

/* one line to a level, then both read-backs */
static int drive(uint16_t m, int level)
{
    uint16_t want = level ? m : 0, lat, pin;
    REG32(GPIO_PSR(6)) = ((uint32_t)m << 16) | want;
    delay_us(T_HALF);
    lat = REG16(GPIO_P(6)) & m; pin = REG16(GPIO_PPR(6)) & m;
    if (lat == want && (pin == want || (!rfb_rb && !pin))) return RFB_OK;       /* !rfb_rb: only "reads high while driven low" can be seen */
    if (!err[0]) snprintf_(err, sizeof err, "%s driven %d reads %d (latch %d) at clock edge %u", line_name(m), level, pin != 0, lat != 0, rfb_edges);
    return RFB_E_LINE;
}

int rfb_open(void)
{
    uint16_t pin;
    err[0] = 0; rfb_edges = 0; opened = 0;
    if (!rails_pwrs_is_on()) { snprintf_(err, sizeof err, "PWRS is off: the RF / PA units have no supply"); return RFB_E_STATE; }
    if ((REG16(GPIO_PM(10)) & B_RESL) || (REG16(GPIO_P(10)) & B_RESL)) { snprintf_(err, sizeof err, "RESL (P10_6) is not driven low"); return RFB_E_STATE; }
    if ((REG16(GPIO_PM(6)) & (B_DMSTB | B_DPSTB)) != (B_DMSTB | B_DPSTB)) { snprintf_(err, sizeof err, "DMSTB / DPSTB are not inputs (PM6 %04x)", REG16(GPIO_PM(6))); return RFB_E_STATE; }
    if ((REG16(GPIO_PM(6)) & B_BUS) || (REG16(GPIO_P(6)) & B_BUS)) { snprintf_(err, sizeof err, "bus lines are not outputs low (P6 %04x PM6 %04x)", REG16(GPIO_P(6)), REG16(GPIO_PM(6))); return RFB_E_STATE; }
    rfb_pin_rb();
    REG16(GPIO_PBDC(6)) = REG16(GPIO_PBDC(6)) | B_BUS;          /* PPR6 shows the wire of these four outputs */
    delay_us(5);
    pin = REG16(GPIO_PPR(6)) & B_BUS;
    if (pin) {
        uint16_t m = (pin & B_MDAT) ? B_MDAT : (pin & B_MCK) ? B_MCK : (pin & B_RFSTB) ? B_RFSTB : B_PASTB;
        snprintf_(err, sizeof err, "%s reads high while driven low (PPR6 %04x)", line_name(m), pin);
        REG16(GPIO_PBDC(6)) = REG16(GPIO_PBDC(6)) & (uint16_t)~B_BUS;
        return RFB_E_STATE;
    }
    opened = 1;
    return RFB_OK;
}

void rfb_close(void)
{
    REG32(GPIO_PSR(6)) = (uint32_t)B_BUS << 16;
    REG16(GPIO_PBDC(6)) = REG16(GPIO_PBDC(6)) & (uint16_t)~B_BUS;
    opened = 0;
}

int rfb_bits(const uint8_t *b, int nbits)
{
    int r = RFB_OK;
    if (!opened) return RFB_E_STATE;
    for (int i = 0; i < nbits && r == RFB_OK; i++) {
        r = drive(B_MDAT, (b[i >> 3] >> (i & 7)) & 1);
        if (r == RFB_OK) r = drive(B_MCK, 1);
        rfb_edges++;
        if (drive(B_MCK, 0) != RFB_OK && r == RFB_OK) r = RFB_E_LINE;
    }
    if (drive(B_MDAT, 0) != RFB_OK && r == RFB_OK) r = RFB_E_LINE;
    return r;
}

static int frame(const uint8_t *f, int nbits, uint16_t strobe)
{
    int r = rfb_bits(f, nbits);
    if (r != RFB_OK) return r;                                  /* no strobe after a bad shift: the old latch content stays */
    r = drive(strobe, 1);
    if (drive(strobe, 0) != RFB_OK && r == RFB_OK) r = RFB_E_LINE;
    return r;
}

static int listed(const uint8_t *f, const uint8_t *tab, int rows, int n)
{
    for (int i = 0; i < rows; i++) {
        int k = 0;
        while (k < n && f[k] == tab[i * n + k]) k++;
        if (k == n) return 1;
    }
    return 0;
}

int rfb_rf(const uint8_t f[5])
{
    if (!listed(f, &rf_ok[0][0], sizeof rf_ok / sizeof rf_ok[0], 5)) {
        if (!err[0]) snprintf_(err, sizeof err, "RF frame %02x%02x%02x%02x%02x is not a documented receive frame (not sent)", f[0], f[1], f[2], f[3], f[4]);
        return RFB_E_DENIED;
    }
    return frame(f, 40, B_RFSTB);
}

int rfb_pa(const uint8_t f[3])
{
    if ((f[1] & 0x02u) || !listed(f, &pa_ok[0][0], sizeof pa_ok / sizeof pa_ok[0], 3)) {
        if (!err[0]) snprintf_(err, sizeof err, "PA frame %02x%02x%02x is not a documented receive frame (not sent)", f[0], f[1], f[2]);
        return RFB_E_DENIED;
    }
    return frame(f, 24, B_PASTB);
}

/* ---- 0.6: the receive path (rf_path.c) - outputs enabled the way stock has them in receive ----
 * RESL high enables the outputs of both chains and releases the reset of both DACs. What keeps the DACs
 * silent then is their chip selects held HIGH (stock FUN_2011f58c drives DMSTB / DPSTB high right after
 * RESL; here they are driven high and read back BEFORE RESL rises, so there is no instant with RESL high
 * and a select floating). No DAC word is ever sent on this path: the selects never go low, the registers
 * keep their reset value. The stock DAC set-up words (FUN_2011f58c: 009 / FFC / FFF to each DAC) and the
 * zero words of FUN_2011f398 are NOT replicated.
 * Frames: anything the receive tables produce, minus the transmit routing bits - an RF frame with TXIFS
 * (byte 4 bit 7) or HFTXFS (byte 2 bit 7) and a PA frame with the HTX set coil (byte 1 bit 1) are refused
 * here, whatever the caller computed. */
#define B_DSTB (B_DMSTB | B_DPSTB)
int rfb_outputs_on(void)
{
    uint16_t pin, lat;
    if (!opened) return RFB_E_STATE;
    REG32(GPIO_PSR(6)) = ((uint32_t)B_DSTB << 16) | B_DSTB;     /* level first, then direction */
    REG16(GPIO_PM(6)) = REG16(GPIO_PM(6)) & (uint16_t)~B_DSTB;
    REG16(GPIO_PBDC(6)) = REG16(GPIO_PBDC(6)) | B_DSTB;
    delay_us(5);
    pin = REG16(GPIO_PPR(6)) & B_DSTB; lat = REG16(GPIO_P(6)) & B_DSTB;
    REG16(GPIO_PBDC(6)) = REG16(GPIO_PBDC(6)) & (uint16_t)~B_DSTB;
    if (lat != B_DSTB || (pin != B_DSTB && rfb_rb)) {
        REG16(GPIO_PM(6)) = REG16(GPIO_PM(6)) | B_DSTB;
        REG32(GPIO_PSR(6)) = (uint32_t)B_DSTB << 16;
        if (!err[0]) snprintf_(err, sizeof err, "%s driven high reads low: outputs NOT enabled (RESL stays low)", !(pin & B_DMSTB) ? "DMSTB (P6_3)" : "DPSTB (P6_6)");
        return RFB_E_LINE;
    }
    REG32(GPIO_PSR(10)) = ((uint32_t)B_RESL << 16) | B_RESL;    /* stock: PSR10 = 0x00400040 */
    delay_us(5);
    if (!(REG16(GPIO_P(10)) & B_RESL) || !rfb_wire(10, B_RESL)) {
        rfb_outputs_off();
        if (!err[0]) snprintf_(err, sizeof err, "RESL (P10_6) driven high reads low");
        return RFB_E_LINE;
    }
    return RFB_OK;
}

void rfb_outputs_off(void)
{
    REG32(GPIO_PSR(10)) = (uint32_t)B_RESL << 16;               /* outputs off, DACs in reset - first */
    REG16(GPIO_PM(6)) = REG16(GPIO_PM(6)) | B_DSTB;             /* selects released: inputs, as the idle set has them */
    REG32(GPIO_PSR(6)) = (uint32_t)B_DSTB << 16;
}

int rfb_outputs_are_on(void)
{
    return rails_pwrs_is_on() && (REG16(GPIO_P(10)) & B_RESL) && !(REG16(GPIO_PM(10)) & B_RESL)
        && !(REG16(GPIO_PM(6)) & B_DSTB) && (REG16(GPIO_P(6)) & B_DSTB) == B_DSTB;
}

/* the bus again while the outputs are enabled (every console command of the receive path) */
int rfb_reopen(void)
{
    err[0] = 0; opened = 0;
    if (!rfb_outputs_are_on()) { snprintf_(err, sizeof err, "outputs are not enabled (PWRS / RESL / DAC selects: P10 %04x P6 %04x PM6 %04x)", REG16(GPIO_P(10)), REG16(GPIO_P(6)), REG16(GPIO_PM(6))); return RFB_E_STATE; }
    if ((REG16(GPIO_PM(6)) & B_BUS) || (REG16(GPIO_P(6)) & B_BUS)) { snprintf_(err, sizeof err, "bus lines are not outputs low (P6 %04x PM6 %04x)", REG16(GPIO_P(6)), REG16(GPIO_PM(6))); return RFB_E_STATE; }
    REG16(GPIO_PBDC(6)) = REG16(GPIO_PBDC(6)) | B_BUS;
    opened = 1;
    return RFB_OK;
}

int rfb_rx_rf(const uint8_t f[5])
{
    if ((f[4] & 0x80u) || (f[2] & 0x80u)) {
        if (!err[0]) snprintf_(err, sizeof err, "RF frame %02x%02x%02x%02x%02x has a transmit routing bit (TXIFS / HFTXFS): not sent", f[0], f[1], f[2], f[3], f[4]);
        return RFB_E_DENIED;
    }
    return frame(f, 40, B_RFSTB);
}

int rfb_rx_pa(const uint8_t f[3])
{
    if (f[1] & 0x02u) {
        if (!err[0]) snprintf_(err, sizeof err, "PA frame %02x%02x%02x has the HTX set coil: not sent", f[0], f[1], f[2]);
        return RFB_E_DENIED;
    }
    return frame(f, 24, B_PASTB);
}

int rfb_idle(void)
{
    int r = rfb_rf(rf_ok[0]), r2 = rfb_pa(pa_ok[0]);
    return r != RFB_OK ? r : r2;
}
