# IC-705 board photos: IC markings read from the available pictures

Status 2026-12-07. Read-only pass over every photograph found in the project trees. Crops are under
`out/photos/` (local, not published). Tooling: `tools/img/img.sh` (Pillow in the `o705-img:1` container, no network).

## Bottom line

- **Only one photograph of a circuit board exists in the project**, and it is not the owner's: a third-party
  teardown picture of the MAIN unit, **component side with the main CPU ("Top view" in the service manual)**,
  2000 x 1125 px, watermarked, PCB revision **B-8984F**.
- **IC471 (RX ADC) and IC401 (TX DAC): not readable, because they are not in any photo.** Both sit on the
  other side of the MAIN board (service manual p61, "Bottom view"), immediately beside the FPGA IC521.
  The same is true of IC521, IC202, IC602, IC553, IC1191, IC1221, IC273, IC441-IC444 and the whole
  RX ADC / TX DAC block. Nothing about the AD9266 / AD970x hypotheses is confirmed or contradicted here.
  **Update 2026-12-08:** not a hypothesis any more - the owner confirms from their own photo that the RX ADC
  is an **AD9266**, and had read the TX DAC as **AD9706BCP** earlier (fpga/SPEC.md section 1).
- All of the owner's own phone photos (16 files) show the **front panel and display** of the assembled
  radio (adjust-mode menus, spectrum scope, transverter tests). None shows a board.
- No photo of the RF, PA-A, FILTER, CONNECT, DISPLAY or DIAL units exists.

## Photos found

| File | What it shows | Use for markings |
|---|---|---|
| `IC705_MAIN_board_original.jpg` (local RE tree) | MAIN unit B-8984F, CPU side, bare board on a mat, taken upside down relative to the manual drawing (rotate 180 deg to match SM p60). Shield frames fitted but open-windowed; two gold cans (MP401, MP441) closed. Third-party source per the README beside it. | Yes, the only one |
| `IC705_MAIN_board_annotated.png` (local RE tree) | Same picture with coloured boxes | No new information |
| `IC705_IS25LP128_flash_zoom.png` (local RE tree), `..._pins_numbered.png` | Enlargements of IC704 cut from the same picture | Same marking as below |
| `IC705_flash_dump.pdf` (local RE tree) | Embedded images: the same board picture (p5), the pin-numbered flash enlargement (p6), a schematic crop of the CPU JTAG pins (p7), icons | No new photo |
| owner's own photos `PXL_*.jpg` (7, private, not published) | Front panel, ADJUST MODE screens (version page, FRONT, Preset, TX/ID, REF, RX menus) | None (no board) |
| `.../mscope/PXL_*.jpg` (3), `.../10GHZ-1st test/PXL_*.jpg` (3) | Front panel, scope and transverter-offset display tests | None |
| `.../photos_trv.zip` (3 jpg, not extracted) | Front panel, transverter display tests | None |
| `.../a060403d-*.jpeg`, `.../WhatsApp Image *.jpeg` (3) | Version screen again; an IC-9700 front panel | None |
| `.../freq_pads`, `frequency_issue`, `trv`, `trv_test` (png) | Screen captures | Ignored |
| local RE tree `docs/images/*` | Service-mode screen photos and a screenshot | None |

Zip archives `Photos-1-001 (1).zip` and `wyswietlacz-zdjecia.zip` (Polish for "display photos") contain the same files as
`photos_extracted/` and `mscope/`.

## Markings read (MAIN unit B-8984F, CPU side)

Designators come from the service manual layout p60 (B-8984G top view; the F board matches it in every
place checked) and part names from the schematic pages given. Crops: `out/photos/main_top/gRC_*.jpg` is a
4 x 3 grid of the whole board, rotated upright, 2.6x; `out/photos/main_top/zoom/*.jpg` are single parts.
Source resolution is about 14 px per mm, so marks on SOT/DFN parts are at or below the limit.

| Ref | Location (board upright as SM p60) | Marking, verbatim | Interpreted part | Confidence | Crop |
|---|---|---|---|---|---|
| IC701 | centre-left, large BGA | `RENESAS` / `R7S721001VC` / `BG07187` / `1930` / `JAPAN` | Renesas RZ/A1H R7S721001VCBG (SM p85), date 2019 wk 30 | high | `zoom/IC701_cpu.jpg` |
| IC704 | between J71 and J81 | `IS25LP128` / `FBLE 1825` / `P1K389L1` | ISSI IS25LP128F-JBLE, SOIC-8, 2018 wk 25 ("FBLE": B could be 8) | high | `zoom/IC704_flash.jpg` |
| IC705, IC706 | below IC704, two small leadless parts | two lines of three characters, something like `086` / `410` | GT24C1024 per SM p85; marking itself not legible | low | `zoom/IC705_IC706.jpg` |
| IC901 | upper centre, 64-ball BGA | ST logo, `e3`-type mark / `MYS 935` / `99282 VG` / `L051R8H6` | STM32L051R8H6 (TFBGA64, not the LQFP "R8T6"), 2019 wk 35; agrees with SM p86 | high | `zoom/IC901_stm32.jpg` |
| IC251, IC301 | left, two 32-pin QFN | `4951A` / `931A` (both) | AKM AK4951AEN x2, 2019 wk 31 | high | `g13_x1420_y345.jpg` |
| IC1101 | top left, large can module | `TEXAS INSTRUMENTS` / `M/N: CC3120MODRNMMOB` / `LTC: 94000JZ 00FM` / `2372005231-07L1` / `FCC ID: Z64-CC3120MOD` / `IC: 451I-CC3120MOD` / `CMIIT ID: 2017DJ2946 (M)` / `R 201-170387` | TI CC3120MOD WLAN module | high | `g23_x1420_y690.jpg` |
| IC1131 | top left corner, small can module on blue carrier | carrier: `ATZ2568-500010` / `94V-0 ... V1.0`; can: `007-AC0179` / `FCC ID: VIYHRM101?` / `IC: 7305A-HRM101?` / `Model: HRM101?` | Bluetooth module HRM1016 per SM p87; the last digit reads as 6 or 8 at this resolution | medium | `zoom/IC1131_bt_module.jpg` |
| IC111 | lower centre, 16-pin SSOP | `H2226` / `9405` | ROHM BH2226FV 8-channel 8-bit D/A (SM p80 draws it unnamed with DA2..DA8, CSB, CLK, DI pins). Part-number expansion from memory, not looked up | medium | `zoom/IC111_H2226.jpg` |
| IC191 | lower left, 8-pin | `C04` / `B7R` (blurred) | SN74LVC3G04DCT (SM p80) | medium | `zoom/IC191_C04.jpg` |
| IC31 | lower right, SOT-23-5 | `94MS` (second character uncertain) | XC6209F502MR 5 V LDO per SM p80; marking not decoded | low | `zoom/IC31_sot_94MS.jpg` |
| IC781, IC782, IC1003, IC1051, IC1052 (five MSOP-8) | centre and right | `TI 98` or `TI 99` / `1GNX` | TLV9002IDGK dual op-amp (SM p85, p86), 2019 | medium-high | `g11_x480_y345.jpg`, `g10_x0_y345.jpg`, `g20_x0_y690.jpg` |
| IC353 | top right, left of gold can MP441, SOT-23-5 | `LLYB` | LP5907MFX-2.8 (SM p82: LP5907MFX on the 2R8VA rail); voltage code from memory | medium | `g21_x480_y690.jpg` |
| IC417 | upper centre-right, above J411, SOT-23-5 | `LLUB` | LP5907MFX (SM p82, 3R3V rail); suffix/voltage not decoded with certainty | medium | `g21_x480_y690.jpg` |
| X1221 | right, large black crystal | `6.000` / `YOKE 9J` | 6.000 MHz crystal for the USB hub TUSB2046 (hub itself is on the other side) | high | `g10_x0_y345.jpg` |
| X1191 | right, small metal-lid crystal | not legible | CR-1020 per SM p87 (USB codec clock) | - | `zoom/X1191_xtal.jpg` |
| X701 | below the CPU, small metal-lid crystal | two lines, not legible | CR-1017 per SM p85 (CPU clock) | - | `zoom/X701_xtal.jpg` |
| IC1251 | right edge beside J52, small leadless part in a white outline | not legible | charger / USB detection IC, unnamed in SM p87 (pins CD+/CD-, TD+/TD-, UR/UT, BAT, SCL/SDA, INT) | - | `zoom/IC1251_qfn.jpg` |
| IC1, IC2, IC3, IC41, IC201, IC501, IC502 | inside the five open-window shield frames | hidden by the shield cross-bars or too small | TPS62110, ADP2370 x2, TPS62300 x4 per SM p80/81/83; not confirmable from this photo | - | `zoom/MP1_shield_IC1.jpg`, `MP2_shield_IC2_IC3.jpg`, `MP41_shield.jpg`, `MP501_shield.jpg` |
| X411, IC412-IC414 (reference oscillator CR-1089 and SN74LVC1G04 buffers, SM p82) | under shield frame MP412, right | a small metal-lid part is visible through the window, no legible text | reference frequency not readable | - | `zoom/MP412_shield_inside.jpg` |
| under gold cans MP401, MP441 | right | closed cans | unknown from the photo | - | `g10_x0_y345.jpg`, `g20_x0_y690.jpg` |

Not on this side of the board, therefore unread: FPGA IC521 (10CL025...), IF-DSP IC202 (ADSP-21478),
DV-DSP IC602 (TMS320C5517), IC553 (IS25LP016D), IC273 (TPA0211), IC1191 (PCM2901), IC1221 (TUSB2046),
SDRAM, IC411 (LP5907), IC441-IC444, IC371/IC372, the GPS receiver. On other boards, never photographed:
PLL LMX2571 and RF switches (RF unit), PA devices (PA-A unit), fuel gauge.

## IC471 and IC401

**Not readable: neither part appears in any photo.** They are on the bottom side of the MAIN unit
(SM p61; IC401 at about x 753 / y 465 pt and IC471 at x 754 / y 528 pt on that page), in a column directly
beside the FPGA IC521, each a square QFN with a row of small resistor arrays between it and the FPGA.
The layout drawing shows **no soldered shield can over either of them**; the nearest can outline (MP371)
covers the IC371/IC372 filter area further out, and MP442 is a small can at the board edge.

Photo needed to settle it:

1. MAIN unit removed from the chassis, **the side opposite the main CPU** (the side with the big FPGA BGA,
   the two DSP BGAs and the microphone/phone jacks).
2. Close-up, perpendicular, of the area between the FPGA and the nearest board corner: IC401, IC471,
   and the neighbours IC443 (24-pin QFN), IC444, IC442, IC441, IC411, IC351, IC352.
3. Raking light from one side (laser-etched QFN marks disappear in flat light); one frame per chip filling
   at least a third of the picture, plus one overview of the whole side for position reference.
4. If a frame or foil does cover them on the real board (the F/G/H/I revisions may differ), lift only that
   one and photograph before and after.
5. Second priority on the CPU side: lift the lids of gold cans MP401 and MP441 and of shield MP412 to read
   the reference oscillator X411 (frequency marking) and the clock buffers.

## Differences from the service manual

- **PCB revision B-8984F.** The service manual documents only B-8984G, B-8984H and B-8984I (with serial
  ranges, p60-p65). The photographed board is an earlier revision than any in the manual; placement on the
  CPU side matches the G drawing wherever compared.
- Date codes cluster in mid-2019 (CPU 1930, codecs 931, sub-CPU 935, op-amps 98/99; flash 1825), i.e. a
  board built in the second half of 2019, an early production or pre-production unit.
- Sub-CPU package is BGA (`STM32L051R8H6`), as drawn in the schematic; any note assuming the LQFP R8T6
  should be corrected.
- Bluetooth module model digit (HRM1016 in the manual) could not be confirmed; it may read HRM1018.
- No unpopulated footprint of any significance was noticed on this side apart from the bare test-pad arrays.

## Debug and recovery access visible on the CPU side

- **CP901, "8PIN-JIGU" (SM p86):** a row of eight bare rectangular pads along the board edge next to the
  sub-CPU IC901 (upper centre of the upright board; `g22_x960_y690.jpg`, top). Schematic: pin 1 VCC,
  2 SUBTXD, 3 SUBRXD, 4 BOOT0, 5-8 GND. This is a factory jig port for the STM32 serial bootloader and the
  most accessible recovery point seen. No silkscreen text. Pin 1 end must be confirmed by continuity.
- **CP903** round pad beside IC901 (SM p86, on ball B5 / PD2). SWDIO / SWCLK of IC901 run into a bus in
  the schematic; their endpoint was not traced here.
- **CP706** round pad on the main CPU clock output CKIO (SM p85). Main-CPU JTAG nets MTCK / MTMS / MTDI /
  MTDO / MTRST exist with pull-ups; their endpoint (connector or pads) was not traced in this pass.
- FPGA JTAG (FPTCK / FPTMS / FPTDI / FPTDO) goes through buffers IC551 / IC552 (74LVC2G17, the two SOT
  parts directly under the 10-pin connector J551, `g21_x480_y690.jpg`), which suggests J551 is the FPGA
  programming connector. Unverified; check the connector pin list before relying on it.
- Other small 10-pin connectors on this side: J201, J552, J601, J701, J901. IF-DSP JTAG (DSTCK...) and
  DV-DSP JTAG (DV_TCK...) nets exist on SM p81 and p84; whether they land on these connectors was not
  established and an older project note says they do not.
- Round bare test pads (CP06S type) are visible near the CPU (two), near the codecs, and one beside the
  silkscreen text `NTP-` / `NMK-T` with a triangle marker at the lower edge near the CPU. That text is the
  only silkscreen legend on the side besides connector and shield designators, `B-8984F MAIN` and the
  corner numerals `1` and `2`. **No pad is labelled JTAG, SWD or UART in silkscreen.**

## Limits of this pass

- One 2000 px third-party picture of a different board revision than the manual; markings on SOT, DFN and
  crystal lids are below its resolution.
- Marking-to-part expansions flagged "from memory" (BH2226FV, LP5907 voltage codes, TLV9002 code) were not
  checked against datasheets; nothing was sent to the network.
