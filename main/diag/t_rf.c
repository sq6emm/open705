/* open705 diagnostic firmware - group rf: the RF/PA serial bus in receive-only patterns (rfbus).
 * The transmitter stays off: RESL is never raised, DMSTB / DPSTB stay inputs, SCTXS / TRAS stay low,
 * nothing is sent to the sub-CPU (see rf_bus.c for the reasoning and the frame allow-list).
 *
 * Sequence (docs/RX_CONTROL.md 5.2, steps as numbered there), PWRS on with the stock idle pin set:
 *   2  40 zero bits + RFSTB, 24 zero bits + PASTB                    (stock FUN_2011f254, RESL low)
 *   5  RF frame 00 1D 4C 48 32 + RFSTB   (6.9..13.9 MHz band-pass, pre-amplifier and attenuator off)
 *   4  PA frame 02 55 55 + PASTB (all relay reset coils), 30 ms, 00 00 00 + PASTB  (stock FUN_2011f2fc)
 *   2  again: both chains zero = the state the test leaves
 *   6  RXS (P3_13) high for 20 ms, low again, read back on the pin
 * With RESL low the frames reach the register latches but no output: nothing is selected and no
 * relay coil is pulsed. What the test proves is the bus as far as the CPU can see it: every edge of
 * MDAT / MCK / RFSTB / PASTB and RXS follows its latch on the pin (PPR with PBDC = 1; where the port
 * model does not loop outputs back - the QEMU machine - "latch ok, pins n/a": rf_bus.c). There is no
 * line back from the registers to the CPU in the notes (no QS read-back, no relay sense).
 * NOT sent BY THIS TEST (0.5 text; since 0.6 the other bands, the relay set frames, VRXS / URXS and RESL
 * high are done by rf_path.c - test `bands` and the `band` commands - from the stock tables, see RF_PATH.md):
 *   - any other band / pre-amplifier / attenuator selection: the band table 0x20307A9C (29 x 0x18
 *     bytes) is named, its bytes are not in the notes;
 *   - the relay SET frame 44 00 08 (L3 + HF_VU): coil time given as "about 12 ms / 32 ms", and
 *     "set = in circuit" is marked as code logic, not a measurement;
 *   - VRXS / URXS high: band-table gated (byte +9), values not in the notes;
 *   - anything with RESL high (needs DMSTB / DPSTB driven: tx group only). */
#include "diag.h"
#include "rf_bus.h"

#define B_RXS 0x2000u                   /* P3_13 */

static int rxs_set(int level, struct tctx *c)
{
    uint16_t want = level ? B_RXS : 0, lat, pin;
    REG32(GPIO_PSR(3)) = ((uint32_t)B_RXS << 16) | want;          /* stock: PSR3 = 0x20002000 in receive */
    delay_us(5);
    lat = REG16(GPIO_P(3)) & B_RXS; pin = REG16(GPIO_PPR(3)) & B_RXS;
    if (lat == want && (pin == want || (!rfb_rb && !pin)) && !(REG16(GPIO_PM(3)) & B_RXS)) return 0;    /* rfb_rb: rf_bus.c, rfb_pin_rb() */
    t_fail(c, "RXS (P3_13) driven %d reads %d (latch %d, PM3 %04x)", level, pin != 0, lat != 0, REG16(GPIO_PM(3)));
    return -1;
}

int t_rfbus(struct tctx *c)
{
    static const uint8_t rf_rx[5] = { 0x00, 0x1D, 0x4C, 0x48, 0x32 }, pa_rst[3] = { 0x02, 0x55, 0x55 }, pa_zero[3] = { 0, 0, 0 };
    int r, rx;
    unsigned edges;
    if (rfb_open() != RFB_OK) return t_fail(c, "%s", rfb_error());
    r = rfb_idle();
    if (r == RFB_OK) r = rfb_rf(rf_rx);
    if (r == RFB_OK) r = rfb_pa(pa_rst);
    if (r == RFB_OK) { wait_ms((boot_flags & BF_QUICK) ? 3 : 30); r = rfb_pa(pa_zero); }
    if (r == RFB_OK) r = rfb_idle();
    else rfb_idle();                                            /* a failed line: still try to leave both chains zero */
    edges = rfb_edges;
    rfb_close();
    if (r != RFB_OK) return t_fail(c, "%s", rfb_error());
    if (test_expired()) return t_fail(c, "aborted (Ctrl-C / time limit); both chains left zero, RESL low");
    REG16(GPIO_PBDC(3)) = REG16(GPIO_PBDC(3)) | B_RXS;
    rx = rxs_set(1, c);
    if (!rx) wait_ms((boot_flags & BF_QUICK) ? 2 : 20);
    if (rxs_set(0, c)) rx = -1;
    REG16(GPIO_PBDC(3)) = REG16(GPIO_PBDC(3)) & (uint16_t)~B_RXS;
    if (rx) return T_FAIL;
    log_printf("rfbus: RESL stays low in this test; bands / relays / pre-amp / attenuator with outputs enabled: test `bands`, commands band / bpf / lpf / preamp / att");
    if (!rfb_rb) return t_pass(c, "RF 001d4c4832, PA 025555 latched, RESL low; both 0; RXS 1/0; %u edges, latch ok, pins n/a", edges);
    return t_pass(c, "RF 001d4c4832, PA 025555 latched, RESL low (outputs off); both 0; RXS 1/0; %u edges ok", edges);
}
