# IC-705 touch screen: multi-touch / pinch zoom? (2026-12-09)

Question: can the waterfall be zoomed with a two-finger pinch?

**Verdict: true multi-touch is not possible. A pinch can not even be emulated reliably with the
fitted hardware. Use single-touch gestures and the knobs for zoom (see the end of this file).**

## 1. Panel technology: 4-wire resistive (verified in the service manual)

IC-705_SM.pdf, PDF page 78 (SECTION 11 SCHEMATIC DIAGRAM 11-1). Seen with
`tools/smview.sh crop 78 520 90 400 160 250`:

- Connector J21 (to DS1, FRONT UNIT), pins 1..4 are named **YU, XL, YD, XR**: Y-up, X-left,
  Y-down, X-right. These are the four electrodes of a 4-wire resistive panel. A capacitive panel
  would have a touch IC on its own flex with I2C/SPI lines here, not four electrode lines.
- These four lines go through R41..R44 (10 ohm) with C41..C44 (0.001 uF to ground) straight to
  the **X+, Y+, X-, Y-** pins (6, 7, 8, 9) of IC41.
- PDF page 8 (parts location) labels IC41 "TOUCH SCREEN CONTROLLER (IC41)" next to J21.
- PDF page 46 / 54 (spare parts list): LCD DS1 = M9-2367TXW-1 (order no. 5030004620). The list
  does not name the touch layer or IC41's type; IC41 is identified only on the schematic.

Icom's own Basic Manual, "About the touch screen" (manual page 4) says:
"Tablet PC operations such as flick, pinch in, and pinch out cannot be performed on this touch
screen" and warns against pressing hard or using fingernails (typical for a resistive film).
https://www.manualslib.com/manual/1875929/Icom-Ic-705.html?page=4

## 2. Controller: IC41 UC6528XBNQ4G, ADS7843-type (verified in the service manual)

PDF page 78, IC41 "UC6528XBNQ4G", 16 pins + pad 17, supply LCD3R3V:

| pin | name | net / connection |
|----:|------|------------------|
| 1 | BUSY | TWBUSY (R46 100 k) |
| 2 | DIN | TWDTX |
| 3 | CS | TWCS |
| 4 | DCLK | TWDCLC |
| 5 | AVDD | LCD3R3V |
| 6..9 | X+, Y+, X-, Y- | J21 XR/XL/YU/YD via R41..R44 |
| 10 | VSS | GND |
| 11, 12 | IN3, IN4 | **tied to GND** |
| 13 | VREF | LCD3R3V |
| 14 | DVDD | LCD3R3V |
| 15 | PENIRQ | TWPIRQ |
| 16 | DOUT | TWDRX (R45 100 k) |

The pin set (X+/Y+/X-/Y-, IN3, IN4, PENIRQ, BUSY, DIN/DOUT/CS/DCLK, VREF) is exactly the TI
ADS7843 pin set (in QFN numbering: SSOP pin + 4). The ADS7843 measures only X, Y and the two
auxiliary inputs IN3/IN4; it has no pressure (Z1/Z2) mode (that came with the ADS7846/TSC2046).
Here IN3 and IN4 are grounded, so there is not even an auxiliary sense path.

Main CPU side, PDF page 85: TWDCLC = P3_4 (Y5), TWDTX = P3_5 (AA4), TWDRX = P3_6 (AB3),
TWCS = P3_10 (T20), TWBUSY = P3_11 (T21), TWPIRQ = P3_12 (T22). Plain GPIO, bit-banged SPI. The
CPU's own ADC is not involved in touch.

UC6528 datasheet: not publicly found (web search for the part number returns nothing). Nothing
indicates a dual-touch feature. The controllers that do offer two-touch / pinch on 4-wire panels
(TI TSC2013-Q1 "pinch, rotate, and zoom over a standard four-wire interface", Semtech
SX8651/SX8653, ROHM BU21024, ADI AD7879 + external op-amps) need extra measurement modes (plate
current / IX-IY, triplets, Z) that an ADS7843-type chip does not have.

## 3. Our driver (main/probes/panel/touch.c, used by main/diag/ui.c, main/bootloader/core/menu.c, main/diag/t_watch.c)

- `touch_pen()`: reads TWPIRQ (P3_12), low = pressed.
- `touch_read()`: two 12-bit differential conversions, command **0xD0** (X) and **0x90** (Y), each
  preceded by 0.3 ms settling, the same as the stock driver (per our RE notes in
  docs/HW_INVENTORY.md: stock uses only 0xD0 / 0x90).
- `touch_to_screen()`: linear calibration to 480 x 272 (stock DEFAULT constants, axes inverted).
- main/diag/ui.c polls every 40 ms (25 Hz); main/diag/m_radio_ui.c: a tap on the scope tunes there; SPAN
  key cycles 48/24/12/6 kHz (long = scope rate).

Data available per sample: one (X, Y) pair and a pen-down bit. Nothing else.

## 4. Why a pinch cannot work, and why emulation is unreliable

With two fingers on a 4-wire resistive panel the top film touches the bottom film at two points;
the ratiometric X/Y measurement then returns roughly the **midpoint** of the two contacts (weighted
by pressure). A symmetric pinch (both fingers moving apart or together) keeps the midpoint
constant, so it is invisible in the X/Y data. The only trace of a second finger is a sudden jump
of the reported point when it lands or lifts, which is indistinguishable from a fast single-finger
move. The extra measurements dual-touch controllers use to estimate finger separation are not
available on IC41 (no Z mode in the ADS7843 command set, IN3/IN4 grounded).

Open, untested (would need the radio, with the owner's consent): whether the UC6528 silently
implements the ADS7846 Z1/Z2 commands (0xB0 / 0xC0). Even if it did, Z only gives an apparent
touch resistance that drops with a second contact; that is a weak, pressure-dependent hint of
"two fingers", not a usable separation, so a robust pinch would still not result.

## 5. Recommended zoom controls for the waterfall (single touch + knobs)

1. **MULTI knob (DIAL-C) while the scope is shown** = zoom (span 48 -> 24 -> 12 -> 6 kHz and back),
   centred on the tuned frequency. Most precise, no screen wear. Push MULTI = back to the default span.
   Note: main/diag/m_radio_ui.c currently uses MULTI for band down/up; in the panorama view it would
   be remapped to zoom (band change stays on the BAND key).
2. **Tap-and-hold then vertical drag on the waterfall** (one-finger zoom, like Google Maps
   double-tap-drag): hold ~400 ms to arm (beep), drag up = zoom in, down = zoom out, release
   ends; short tap still tunes. Horizontal drag while armed could pan / fine-tune.
3. **Double-tap on the spectrum** = zoom in one step centred on the tapped frequency (and tune
   there); double-tap on the span label / scale = zoom out. Needs ~300 ms tap window; at 25 Hz
   polling that is fine.
4. Keep the **SPAN key** (short = next span, long = rate), possibly add "-" / "+" zoom keys
   (or the left/right half of the SPAN key) for one-step zoom in either direction.
5. Optional: a slim zoom slider on the scope edge (drag along it), which suits a resistive panel
   because it needs only one contact point.

Resistive-panel notes for all of these: use a stylus-friendly hit size (>= 32 px), debounce the
first and last samples of a stroke (they are noisy at light pressure), and filter jumps > ~40 px
between 40 ms samples as glitches.
