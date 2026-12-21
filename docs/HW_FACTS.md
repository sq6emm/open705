# IC-705 hardware facts used by the service image

Sources: `IC-705_SM.pdf` (service manual, "SM pNN" = PDF page), the stock firmware 705E140
(decompiled; function addresses are RAM addresses of the main image), and the A/B boot stage
(`emu/bootsel705_asm.py`, hardware-proven). The full RE notes live in the 705 tree:
`RECOVERY_BOOTLOADER_PLAN.md` (local RE notes, not published).

## Pins the image touches (and nothing else)

| Net | CPU pin | Use | Evidence |
|---|---|---|---|
| `PWRDS` | P10_3 | Power LED DS81 (HT-191UYG) via R81 150R + Q81 (RUM002N02), R84 100k pull-down, fed from H3R3V. Pure indicator. | SM p78 DISPLAY UNIT; SM p85 (label at P10_3); boot stage blinks it (HW-proven) |
| `PWRK` | P8_7 | [POWER] switch S102 to GND, low = pressed. Needs the input buffer PIBC8.7. | SM p78, p85; boot stage reads PPR8.7 (HW-proven) |
| `SDPWS` | P11_3 | SD card rail SD3R3V via Q801/Q802, high = on | SM p85; stock: PM11 = 0x0EF0 (FUN_2011c458), PSR11 = 0x00080008 (SD init near 0x2012642c) |
| SD_CD, WP | P11_4, P11_5 | SDHI function pins (card detect = SD_INFO1 bit 5) | stock pin sequence, alt function 2 |
| SD_D1,D0,CLK,CMD,D3,D2 | P11_6..P11_11 | SDHI0, alt function 2 (PFC=1, PFCE=0, PFCAE=0, PIPC=1; PBDC=1 except CLK) | SM p85; stock FUN_20125c28 |
| `UPWS` | P7_13 | USB3R3V (hub TUSB2046 + codec) via Q1191/Q1192, high = on | SM p87; stock PSR7 = 0x20002000 (0x20122864..) |
| VBUS sense | P3_9 | input, low = USB VBUS present | stock FUN_2011c158 / FUN_2011d6ec |
| USB0 DP0/DM0 | AA12/AB12 | hub port 2 -> native RZ/A1H USB function ch0 (0xE8010000), full speed | SM p87, p85; stock HAL FUN_20245bd4 |
| SPIBSC0 | P9_2..P9_7 | IS25LP128F IC704 (already muxed by the boot stage) | SM p85; boot stage |
| `LCD_PWS`, `LCD_ON` | P8_15, P6_7 | boot screen (since 1.1): LCD3R3V + backlight converter input from the hold rails; panel DISP | SM p78, p85; `main/probes/common/lcd.h` |
| LCD pixel bus | P6_8..15, P10_8..15, P11_12..15 | VDC5 channel 0, stock register sequence (`main/probes/common/lcd_seq.h`) | stock FUN_2019971c / 20199058 / 2019931c |
| sub-CPU link | P5_2..P5_4 (SCIF3), P7_11 SCTRG, P7_9 SCACK | backlight only: frames `FB A4 A4 FE`, `FC 00 00 LL FE`, `FB A3 A3 FE` | `main/probes/common/subcpu.h` (allow-list in `sub_tx`) |

Never driven or accessed: `PWRS` P7_15 (switched rails, RF, PA), `SCRES` P10_7 (sub-CPU reset), `SCTXS` P4_9
(TX request to the sub-CPU), RIIC (EEPROMs IC705/IC706 GT24C1024 = calibration; RTC; MAX14656; BQ25703A
charger), all RSPI buses (FPGA / DSPs / WLAN), BT, GPS.

Boot screen (image 1.1, `main/bootloader/core/disp.c`): the image compiles the UI probes' own files `main/probes/common/lcd.c`
and `subcpu.c` (one copy of the register values and of the frame allow-list) and does what the
`display_lcd` probe does: LCD_PWS, 100 ms, the stock VDC5 sequence, sub-CPU wake + backlight level 40;
on every exit backlight 0, sub-CPU standby, LCD off. Differences to the probe: the frame buffer is in
the image's bss; no identity / analog requests are sent (reports the sub-CPU offers are read and
dropped); **the on-chip watchdog is not armed** (the probes arm it while they run; in the image
nothing else would feed it, e.g. during SD or flash work) - every wait in that code has its own time
or count bound instead. Why no PWRS is needed and why mode 2 of the sub-CPU cannot key the
transmitter: `docs/PROBES.md` section 2 - with the same caveat as there: the sub-CPU statement comes
from one analysis of its firmware and is not verified on hardware. With PWRS off there is no supply
for RF, PA bias circuits, FPGA or DSPs in any case.

## What keeps the radio powered under an own image (no latch to hold)

- VCC comes from DC-IN (protection Q1/IC1/Q2-Q4) or the battery through the BQ25703A NVDC charger
  IC2 on the PA-A unit; the charger's own BATFET/ACFET drive the path (SM p94 PA-A UNIT 3/3,
  SM p76 block diagram). No CPU pin is in that path.
- The CPU rails are "hold" rails: IC1 TPS62110 (VCC -> H5R3V) has **EN tied to VIN**; IC2 / IC3
  ADP2370 (H5R3V -> H3R3V / H1R18V) have **EN tied to VIN** (SM p80 MAIN UNIT 1/8). They run
  whenever VCC is present. The stock "power off" is CPU deep standby, not a rail switch.
- `PWRS` (P7_15) only enables the *switched* rails: IC31 5 V, IC41 3R3V, IC501/IC201/IC502, IC351,
  IC411 (SM p76, p80) and the PA-unit 5 V regulator IC151 NJM2884 (SM p94). Left at its reset state
  (input) those rails stay off: no RF, PA, DSP, FPGA or LCD power under the service image.
- Consequence: **nothing has to be driven to stay powered**; the image never touches PWRS or the
  charger (and before 1.1 not the sub-CPU either; 1.1 sends it the three backlight frames above). Hardware evidence: the boot stage already runs for up to 13 s (3 s hold
  + 10 s blink) without driving any of them.
- Not determined: charger behaviour while the service image runs. The BQ25703A is on the
  `RTC_SCL/RTC_SDA` I2C bus (SM p94) and the image never talks to it, so charging is whatever the
  chip does without a host (expect: no charging). The CPU runs at full clock without standby, so
  **a battery drains while the service image is active** - use external DC for long sessions.
- No external watchdog on the CPU reset net (RES: IC703 detector, S701, R727 - SM p85). The on-chip
  WDT is not started by the boot stage; the image uses it only for `reset` (stock sequence
  FUN_200780b4: WRCSR=0x5A5F, WTCNT=0x5AFE, WTCSR=0xA55F, 0xA57F).

## SDHI0 (stock driver "RENESAS RZ/A1 SD Driver Ver4.0x", Icom layer 0x20125be4..)

STBCR12 (0xFCFE0444, 8-bit) = 0xF0 + dummy read; 16-bit registers at 0xE804E000, SD_BUF0 32-bit;
init SD_INFO1_MASK=0x031D, SD_INFO2_MASK=0x8B7F, SOFT_RST 6 then 7, SD_OPTION=0x00BE (low nibble 8),
1-bit bus = SD_OPTION bit 15; clock SD_CLK_CTRL = 0x0140 (P1/256) for identification, 0x0101 (P1/4)
for data; command encodings (ACMD = 0x40|n, CMD8 = 0x0408), SD_ARG0/ARG1 16-bit halves, response end
= SD_INFO1 bit 0, access end = bit 2, BRE/BWE = SD_INFO2 0x0100/0x0200, errors 0x807F, flags cleared
by writing the complement; multi-block via SD_STOP = 0x0100 + SD_SECCNT (controller auto-CMD12),
ACMD23 before CMD25; block addressing decided from CSD_STRUCTURE. P1 clock = 64 MHz (48 MHz x 8 / 6).
SDPWS direction: the stock power-on port configuration FUN_2011c458 writes PM11 = 0x0EF0 (P11_0..3
outputs) and P11 = 0x0001; the standby configuration FUN_2011c158 writes PM11 = 0x0EFD (P11_3 input);
the SD init writes PSR11 = 0x00080008. The image's "P11_3 output, high" is the stock running state.

SD speed limits (2026-12-21, SM p.85 MAIN UNIT 7/8, read with tools/smview.sh): microSD socket J831; DAT2/DAT3/CMD/CLK/DAT0/DAT1/CD =
nets SD_D2 P11_11, SD_D3 P11_10, SD_CMD P11_9, SD_CLK P11_8, SD_D0 P11_7, SD_D1 P11_6, SD_CD P11_4 - all four data lines wired (4-bit
bus), each through 22 R (R846..R852); 100k pull-ups to SD3R3V on DAT0..3 / CMD (R840..R844); card detect = switch contact CDB with 47k
R845 (CDA to ground); WP (P11_5) has no switch: 100k R726 to ground = never write-protected; TVS RCLAMP1521P on every line (D832..D838)
and on VDD (D831). VDD = SD3R3V = H3R3V through P-FET Q802 (RZF020P01TL), gate by N-FET Q801 (RUM002N02) from SDPWS (P11_3, R835 22R,
R836 100k pull-down). 3.3 V only: no 1.8 V switch, so no UHS-I; SDR25 high speed (<= 50 MHz) is the ceiling, and with P1 = 64 MHz and
the SD_CLK_CTRL divider (smallest /2) 32 MHz is the fastest clock. The product firmware switches to it (CMD6, sdhi.c SDHI_FAST,
20261221v89) with a read check and a fall-back to 16 MHz; the bootloader stays at 16 MHz default speed. USB: micro-USB -> MAX14656
(IC1251) -> TUSB2046B (IC1221, a USB 1.1 hub, SM p.87) -> CPU DP0/DM0: full speed 12 Mbit/s whatever USB0 could do (high speed is
impossible on this board).

## USB0 (stock HAL vtable 0x2033d7f0, init FUN_20245bd4)

STBCR7 (0xFCFE0430) &= 0xFD + dummy read; BUSWAIT=3; SUSPMODE=0; SYSCFG0 = UPLLE (UCKSEL stays 0 =
48 MHz USB_X1, X701 - SM p85/p10); >=1 ms; SUSPMODE=0x4000; USBE; **HSE never set: full speed**;
D+ pull-up (DPRPU) gated by INTSTS0.VBSTS; SET_ADDRESS handled by the controller; FIFO access 32-bit.
The stock device is two CDC-ACM functions (descriptor tables in the .data image, IDs possibly patched at run time); the service image
enumerates as its own single CDC-ACM device. MAX14656 (IC1251, in the D+/D- path) is only ever READ
by stock, so enumeration works with it at power-on defaults. Details: `main/bootloader/core/usb/`.

## Stock SD updater (what an install writes, and its pre-flight)

Stock FUN_2006dab0 + pre-flight (0x2006c5xx..): header u32 @0x38 main length 0x9C0000, @0x3C aux
flash offset 0xC00000, @0x40 aux length 0x3C0000; it LZSS-decodes the first 0x80 bytes of the main
image and requires main[0x40:0x50] == the radio's model key (FUN_2002f2f0; E model
`JEBA88IP1BQAY3AV`) and compares main[0x58:0x60] (`4.52-E00`) with a minimum version (FUN_20078004);
then, if the .dat's boot stage carries `SX4075 V0.10-000` at 0x4F00: differential 64 KiB writes of
block 0, of the **inactive** slot (selector 0x2038089d) and of the shared area, marker last.
The service image therefore carries the official 32-byte ID block at +0x40 (taken from the user's
own .dat at build time). Model: `tools/install_regions.py`.

## Raw-write deny-list of the debug monitor (`main/bootloader/core/sec.c`)

Always refused: `0x18000000-0x1FFFFFFF` (XIP windows) and the whole mirror of the low gigabyte
`0x40000000-0x7FFFFFFF` (XIP mirror 0x58000000, RAM mirror 0x60000000, SPIBSC registers 0x7FEFA000;
never used by the stock firmware as a peripheral path, denied as a whole instead of block by block).
Needs the session token: SPIBSC0/1 `0x3FEFA000-0x3FEFBFFF`, RIIC0-3 `0xFCFEE000-0xFCFEEFFF`, SCIF3
`0xE8008800-0xE8008FFF`, USB0 `0xE8010000-0xE80101FF`, ports `0xFCFE3000-0xFCFE7FFF`, CPG/WDT
`0xFCFE0000-0xFCFE0FFF`, deep standby `0xFCFF1800-0xFCFF18FF`, RSPI0-4 `0xE800C800-0xE800EFFF`
(0x800 per channel; RSPI4 at `0xE800E800` is referenced 9 times in the stock image), and the
image's own RAM `0x20000000-0x200FFFFF`.
