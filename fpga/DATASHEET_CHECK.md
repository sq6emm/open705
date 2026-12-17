# IC521 FPGA: data-sheet check of the [R] facts (2026-12-07)

Every fact tagged [R] in `STATUS.md` (list of 19), `M2_DISCOVERY.md` 2.2 / 2.3 and
`SCHEMATIC_AUDIT.md` 4.1 was looked up in the manufacturer's document. Nothing below is from
memory: a fact whose document could not be fetched is UNVERIFIED. Schematic statements were
re-read on crops (`tools/smview.sh crop`, cited as `pNN x y w h dpi`). No file in `fpga/` other
than this one and `docs/datasheets/` was changed.

**Second pass, same day (sections 7 to 9 and the notes marked "second pass").** The findings were
applied to the design and the documents; every statement acted on was read again in the document
or on a crop first. The three Analog Devices sheets were obtained after all (archived copies of
the manufacturer's files, section 0), so facts 10, 12 and 13 are no longer unverified. The Q1056
symbol was settled on an enlarged crop (section 3.1). One statement of the first pass is
corrected: IC502's input (section 7.1).

## 0. Documents

In `fpga/docs/datasheets/` (fetched 2026-12-07 with Docker; nothing about the project was sent):

| Short name | File | Document, revision | Source |
|---|---|---|---|
| HB | `c10lp-51003_handbook_683777.html` | Cyclone 10 LP Core Fabric and General Purpose I/Os Handbook (doc 683777, C10LP51003), version 2026.11.26 | docs.altera.com public API (`/api/khub/maps/gJ8jPznbVvuZ0ftQpuXsQA`), all 248 topics in one file |
| DS | `c10lp-51002_datasheet_683251.html` | Cyclone 10 LP Device Datasheet (doc 683251, C10LP51002), version 2026.07.03 | same API, map `_PQecBN7YCFyCsTJRrWoHQ`, 49 topics |
| PCG | `c10lp_pin_connection_guidelines.html` | Cyclone 10 LP Device Family Pin Connection Guidelines (PCG-01022), 2020.11.09 | same API, map `HhE6grz6vL91bIMsa7zjew` |
| TPS62300 | `tps62300.pdf` | TI SLVS528E, rev. November 2007 | ti.com/lit/ds/symlink/tps62300.pdf |
| TPS62110 | `tps62110.pdf` | TI SLVS585E, rev. June 2015 | ti.com/lit/ds/symlink/tps62110.pdf |
| C5517 | `tms320c5517.pdf` | TI SPRS727C, rev. April 2014 | ti.com/lit/ds/symlink/tms320c5517.pdf |
| IS25 | `is25lp016d.pdf` | ISSI IS25LP016D / IS25WP016D, Rev. B16 | issi.com/WW/pdf/25LP-WP016D.pdf |
| RUM | `rum002n02.pdf` | ROHM RUM002N02, 2016.06.30 Rev.001 | fscdn.rohm.com (`rum002n02t2l-e.pdf`) |
| LDTA | `ldta114ee_lrc_mirror.pdf` | Leshan Radio (LRC) LDTA114EET1G Series, Rev.O | **mirror copy** (static.chipdip.ru); LRC's own URLs returned 404 / an error page |
| RZA1H | `rza1h_datasheet.pdf` | Renesas R01DS0479EJ0100 Rev.1.00, Dec 25 2024 | renesas.com/en/document/dst/rza1h-group-rza1m-group-datasheet |
| SHARC | (local) `adsp-21477_21478_21479.pdf` | ADI ADSP-21477/21478/21479 Rev. E, March 2024 | local copy |
| ADP2370 | `adp2370_2371_archive.pdf` | ADI ADP2370/ADP2371 Rev. E (10/2019), 32 pages | **archived copy** of `www.analog.com/media/en/technical-documentation/data-sheets/ADP2370_2371.pdf` (web.archive.org capture 2022-01-19, raw file); second pass |
| AD9266 | `ad9266_archive.pdf` | ADI AD9266 Rev. B, 32 pages | **archived copy** of `.../data-sheets/AD9266.pdf` (capture 2022-01-21); the 2022-09-28 capture is cut at 1 MiB and was not kept; second pass |
| AD9706 | `ad9704_9705_9706_9707_archive.pdf` | ADI AD9704/AD9705/AD9706/AD9707 Rev. F (6/2022), 42 pages | **archived copy** of `.../data-sheets/AD9704_9705_9706_9707.pdf` (capture 2023-05-14, stored gzip-compressed, unpacked here); second pass |

The Intel PDFs (intel.com, cdrdv2-public.intel.com, Arrow mirror) answered 403 / reset; the
Altera documentation site serves the same documents as HTML topics, which is what was saved. The
HB/DS/PCG "pages" below are therefore section and table numbers, not PDF pages.

**Not obtained in the first pass**: everything from Analog Devices (ADP2370, AD9266, AD9706).
www.analog.com reset the connection, www-cce.cldnet.analog.com and wcm-cce.cldnet.analog.com
timed out (3 attempts, also through the web-fetch tool). AK4951: the AKM URL returned 404.
A request with imitated browser headers was refused by the permission system and not repeated.

**Second pass** (Docker `curl` container, user agent `curl/8`, nothing about the project sent):
www.analog.com still does not answer (4 URLs: `/media/en/technical-documentation/data-sheets/`
with both spellings, `/static/imported-files/data_sheets/`, the product page; time-out after 40 s
with HTTP/1.1, "HTTP/2 stream was not closed cleanly" with HTTP/2; `analog.com` redirects to the
same host). The Internet Archive holds unmodified captures of exactly those manufacturer URLs
(`web.archive.org/web/<year>id_/<url>` returns the stored file): all three were fetched from
there. They are the manufacturer's PDFs (title, revision and page count in the table above), but
**not fetched from the manufacturer's server**, like the LDTA114EE mirror. AK4951: not retried
(not part of this pass): still UNVERIFIED.

## 1. The [R] facts

Numbers = the list in `STATUS.md` ("Data-sheet facts to check before M3").

| # | Statement as we wrote it | What the document says | Verdict |
|---|---|---|---|
| 1 | Every user I/O is tri-stated with the weak pull-up on from power-up to the end of configuration and while nCONFIG is low; open whether this holds for dedicated clock inputs (T8, T9) and dual-purpose balls | HB 6.3.2.2: "During POR, the device resets, holds nSTATUS and CONF_DONE low, and tri-states all user I/O pins (for PS and FPP configuration schemes only). [...] The user I/O pins and dual-purpose I/O pins have weak pull-up resistors, which are always enabled (after POR) before and during configuration. When the device exits POR, all user I/O pins continue to tri-state. While nCONFIG is low, the device is in reset." HB 6.3.2: "When this pin is pulled low, the nSTATUS and CONF_DONE pins are pulled low and all I/O pins are tied to an internal weak pull-up." HB 6.1.2.1: "In user mode, the user I/O pins no longer have weak pull-up resistors and function as assigned in your design." HB 9.2.2: "The weak pull-up resistors are not enabled prior to POR." **Clock pins**: HB 5.6.3: "supports programmable weak pull-up resistors only on user I/O pins but not on dedicated configuration pins, dedicated clock pins, or JTAG pins"; DS Table 11: "All I/O pins have an option to enable weak pull-up except the configuration, test, and JTAG pins." | **PARTLY**: true for user I/O and dual-purpose balls (stated explicitly). Not for dedicated clock inputs: no pull-up is documented on them, so T8 / T9 (and every other DIFFCLK ball) must be treated as having none, at any time. Also new: no pull-up before POR ends |
| 2 | R_PU 7..41 k at VCCIO 3.3 V, 10..108 k at 1.8 V | DS Table 11: R_PU "before and during configuration, as well as user mode if you enable the programmable pull-up resistor option": 3.3 V ±5 %: 7 / 25 / 41 kΩ (min / typ / max); 1.8 V ±5 %: 10 / 57 / 108 kΩ. Footnote 21: "Pin pull-up resistance values may be lower if an external source drives the pin higher than VCCIO." Footnote 22: min at –40 °C, VCCIO +5 %; max at 100 °C, VCCIO –5 %, VI = 0 V | **CONFIRMED** (typ 25 k / 57 k added) |
| 3 | State of DCLK and DATA0 after passive-serial configuration; what the fitter's DCLK option does when MSEL selects PS | HB 6.1.2.1: "To ensure DCLK and DATA[0] are not left floating at the end of configuration, the external processor must drive them high or low [...] The DATA[0] pin is available as a user I/O pin after configuration. In the PS scheme, the DATA[0] pin is tri-stated by default in user mode and must be driven by the external host device." HB Table 45: DCLK dedicated, "Input ... PS, FPP" / "Output ... AS". PCG: DCLK "Do not leave this pin floating. Drive this pin either high or low. You can configure DCLK as a user I/O only after active serial configuration." HB 6.3.1 note: "You must also select the configuration scheme in the Configuration page of the Device and Pin Options dialog box [...] Based on your selection, the option bit in the programming file is set accordingly." | **PARTLY**: DCLK is an input in PS and can never be a user pin there; DATA0 is tri-stated in user mode. The effect of the Quartus "DCLK after configuration" option under PS is not described in any of the three documents; that the scheme must be stated in the project (as the .qsf now does) is confirmed |
| 4 | MSEL[2:0] = 100: passive serial, fast POR, which voltage | HB Table 44 (devices without MSEL[3]: "E144, M164, and U256"): PS, MSEL[2..0] = 100, POR delay Fast, configuration voltage standard 3.3/3.0/2.5 V (000 = PS standard POR). DS Table 3 footnote 5: "The POR time for fast POR ranges between 3 and 9 ms. Each individual power supply must reach the recommended operating range within 3 ms." | **CONFIRMED** (section 4) |
| 5 | nSTATUS, CONF_DONE released (open drain) in user mode; INIT_DONE (G16), nCEO (F16), CRC_ERROR, CLKUSR, DEV_OE, DEV_CLRn inactive when their options are off | PCG: nSTATUS, CONF_DONE "Bidirectional (open-drain)", "should be pulled high by an external 10-KΩ pull-up"; CONF_DONE "drives low before and during configuration. Once all configuration data is received without error and the initialization cycle starts, CONF_DONE is released." INIT_DONE: "dual-purpose pin and can be used as an I/O pin when not enabled as INIT_DONE". nCEO: "Output that drives low when device configuration is complete. This pin can be used as a regular I/O if not used for device configuration." CLKUSR: "If this pin is not enabled for use as a user-supplied configuration clock, it can be used as a user I/O pin." DEV_OE / DEV_CLRn: "I/O (when option off), Input (when option on)". CRC_ERROR: "can be used as regular I/O if not used for CRC error detection"; PCG note: "CRC error detection is only supported in Cyclone 10 LP devices with VCCINT 1.2 V, and not in Cyclone 10 LP devices with VCCINT 1.0 V." HB 9.3: "The hot-socketing circuit does not include the CONF_DONE, nCEO, and nSTATUS pins [...] it is an expected behavior for these pins to drive out during power-up and power-down sequences." | **CONFIRMED**. Two additions: CRC error detection does not exist on our 1.0 V part; nCEO (F16, not connected) may drive during power-up, harmless |
| 6 | Input thresholds of 3.3-V LVCMOS and 1.8 V; behaviour at a mid level; PCI clamp diode on 3.3 V inputs | DS Table 14: 3.3-V LVCMOS VIL max 0.8 V, VIH min 1.7 V (max 3.6 V); 1.8 V: VIL max 0.35 × VCCIO, VIH min 0.65 × VCCIO (max 2.25 V). DS Table 3: VI –0.5 .. 3.6 V; Table 1: VI abs max 4.2 V. HB 5.6.7: PCI clamp diode "available and enabled by default in the Quartus Prime software" for 3.3 / 3.0 / 2.5 V standards; "For the 3.3 V LVTTL, 3.3 V LVCMOS, 3.0 V LVTTL, and 3.0 V LVCMOS I/O standards, you must enable the PCI clamp diode." DS Table 3: IDiode max 10 mA. Schmitt inputs only on "TDI, TMS, TCK, nSTATUS, nCONFIG, nCE, CONF_DONE, and DCLK" (DS, Table 13) | **PARTLY**: thresholds and clamp confirmed. The behaviour of an ordinary input between 0.8 V and 1.7 V is not specified (no hysteresis on user inputs): such a read-back is undefined, the documents state no damage limit for it |
| 7 | Internal oscillator (`cyclone10lp_oscillator`) frequency range | HB Table 54: "Internal Oscillator Frequency 80 MHz" (error-detection clock); HB 7.4.2: "80 MHz internal oscillator"; HB 6.1.1.1 (AS): "uses a 40-MHz internal oscillator to generate the DCLK. There are some variations in the internal oscillator frequency because of the processes, voltage, and temperature (PVT) conditions". DS Table 37: AS DCLK 20 to 40 MHz, typ 33 | **PARTLY**: 80 MHz nominal is in the handbook; no min / max for it, and the user-mode primitive itself is not described in HB / DS / PCG. Keep treating its frequency as not guaranteed |
| 8 | TPS62300 pin 8 MODE/SYNC: thresholds; low = automatic power-save / PWM, high = forced PWM; sync range; internal pull; intermediate level | TPS62300 p.6: "This pin must not be left floating and must be terminated. [...] MODE/SYNC = LOW (GND): The device is operating in fixed frequency pulse width modulation mode (PWM) at high-load currents and in pulse frequency modulation mode (PFM) at light load currents. MODE/SYNC = HIGH (VIN): Low-noise mode enabled, fixed frequency PWM operation forced." p.4: high-level input voltage min 1.3 V, low-level max 0.4 V, input leakage 0.01 typ / 1 µA max ("= GND or VIN"). p.5: synchronization range 2.65 .. 3.35 MHz, duty cycle 20 .. 80 %. p.3: abs max "Voltage at EN, MODE/SYNC –0.3 V to VI + 0.3 V" (VI here = H5R3V) | **CONFIRMED**. No internal pull (hence the board's 100k). Between 0.4 V and 1.3 V the mode is not defined |
| 9 | TPS62110 pin 5 SYNC: thresholds, static low / high, sync range, default | TPS62110 p.4: "SYNC = HIGH: Low-noise mode enabled, fixed-frequency PWM operation is forced. SYNC = LOW (GND): Power save mode enabled, PFM/PWM mode enabled". p.7: VIH min 1.5 V, VIL max 0.3 V, trip-point hysteresis 170 mV typ; synchronization range **800 .. 1400 kHz**, duty 30 .. 90 %; leakage 0.01 / 0.2 µA at GND or VIN, **10 typ / 20 µA max for 0.6 V ≤ V(SYNC) ≤ 4 V**. p.5: abs max –0.3 .. 20 V, recommended max 17 V. p.12 (9.3.6): "synchronize the converter to an external clock within a frequency range from 0.8 MHz to 1.4 MHz only" | **CONFIRMED** for the modes. **Our own 3.072 MHz on DCCLK1_N is outside this range**: see 1.1 |
| 10 | ADP2370 pin 4 SYNC and pin 2 FSEL: thresholds, static low / high, sync range, default | First pass: document not obtained. **Second pass, ADP2370 Rev. E**: Table 1 (p.4): "Frequency Synchronization Range, FSEL = 0 V: 400 .. 800 kHz; FSEL = VIN: 0.8 .. 1.6 MHz"; "Synchronization Threshold High 1.2 V (min), Low 0.4 V (max), Hysteresis 200 mV"; "Typical Sync Duty Cycle Range, VIN (1.2 MHz), 3.2 V <= VIN <= 5 V, FSEL = VIN: 20 .. 55 %; 5 V <= VIN <= 15 V: 20 .. 70 %"; "SYNC Pin Leakage Current 0.05 / 1 µA"; oscillator 1.0 / 1.2 / 1.4 MHz (FSEL = VIN). Pin table (p.7): "FSEL: High = 1.2 MHz, low = 600 kHz"; "SYNC: [...] synchronize the device to an external 600 kHz to 1.2 MHz clock or forces PWM mode when it is held high. SYNC held low forces automatic PWM/PSM operation." Theory of operation: "Connecting the SYNC pin to a voltage greater than 1.2 V forces the device to operate permanently in the PWM mode"; "Connecting the SYNC pin to a voltage less than 0.4 V allows the part to operate in either PWM or PSM modes"; "connect FSEL to the input voltage when the external frequency is in the range of 800 kHz to 1600 kHz. FSEL has an internal pull-down resistor and defaults to the 600 kHz mode when FSEL is unconnected"; "the rising edge synchronizes the regulator"; "When the clock signal stops, the device automatically switches back to the internal clock". Abs. max (Table 4): SYNC, FSEL -0.3 .. +17 V. As drawn (`p80 40 130 350 380 300`): FSEL of IC2 / IC3 through R6 / R11 10k to VIN = high | **CONFIRMED** (second pass): low = automatic PWM / PSM, high = forced PWM, sync 0.8 .. 1.6 MHz with FSEL high as on the board. The pin table's "600 kHz to 1.2 MHz" and Table 1's 0.4 .. 1.6 MHz differ inside the sheet; Table 1 is the specification |
| 11 | All three: SYNC / MODE static low for minutes at the FPGA's load is inside the ratings (ripple, minimum load) (second pass: ADP2370 confirmed too: Table 1 specifies the quiescent current "IQ-PSM, FSEL = VIN, SYNC = 0 V, no load: 13.5 µA"; "During PSM mode the part operates with reduced switching frequency and with a minimal quiescent current to maintain high efficiency"; no minimum load or time limit) | TPS62300 p.4: the whole electrical table is specified at "MODE/SYNC = GND"; quiescent current row "IO = 0 mA. PFM mode enabled, device not switching"; p.5: "Power-save mode ripple voltage, IO = 1 mA, MODE/SYNC = GND: 0.025 VO VP-P" (typ); p.16: "Connecting this pin to GND enables the automatic PWM and power-save mode operation. [...] which maintains high efficiency over a wide load current range." TPS62110 p.6: quiescent current "IO = 0 mA, SYNC = GND"; p.12: "Connecting the SYNC pin to the GND pin enables the power save mode."; p.13: in power save "the output voltage is regulated to a typical value between the nominal output voltage and 0.8% above the nominal output voltage". No minimum load and no time limit in either sheet | **PARTLY**: confirmed for the five TI converters; ADP2370 (IC2, IC3) unverified |
| 12 | AD9266: internal pulls on CSB, SCLK/DFS, SDIO/PDWN; pin mode undriven; DCO and data active without SPI | First pass: not obtained. **Second pass, AD9266 Rev. B**: Table 8 (p.9): "CSB: SPI Chip Select. Active low enable, 30 kΩ internal pull-up"; "SCLK/DFS: [...] 30 kΩ internal pull-down. Data Format Select in Non-SPI Mode (DFS) [...] DFS high = twos complement output; DFS low = offset binary output"; "SDIO/PDWN: [...] 30 kΩ internal pull-down. Non-SPI Mode Power-Down (PDWN)". Table 3 (p.6): logic inputs high 1.2 V .. DRVDD + 0.3 V, low 0 .. 0.8 V; CSB input resistance 26 kΩ, the others 30 kΩ. "Configuration without the SPI" (p.26): "connect the CSB chip select to DRVDD, which disables the serial port interface"; Table 14: SDIO/PDWN "AGND (default): Normal operation", SCLK/DFS "AGND (default): Offset binary enabled". p.22: "The CMOS data outputs are valid on the rising and falling edge of DCO." | **CONFIRMED**: with the three pins undriven the chip's own resistors give CSB high (pin mode), PDWN low (running), DFS low (offset binary); DCO and data run without any SPI write. Detail in section 8 |
| 13 | AD9706: data pin order (DB11 = pin 27 .. DB0 = pin 7), pin 1, pulls on the data inputs | First pass: not obtained. **Second pass, AD9704/05/06/07 Rev. F**: Table 10 (p.12): "28 to 32, 1, 2, 4 to 6: DB10 to DB1"; "7: DB0 (LSB)"; "27: DB11 (MSB)"; "3: DVDD"; "8, 9: NC". Figure 4 (p.12, top view): pins 1 .. 8 down the left side (DB5, DB4, DVDD, DB3, DB2, DB1, DB0, NC), pins 32 .. 25 along the top from left to right (DB6 .. DB11, DCOM, SLEEP/CSB): pin 1 is the top-left corner, counting anticlockwise. Table 3 (3.3 V): logic 1 current -10 .. +10 µA, logic 0 current max 10 µA | **CONFIRMED**: the twelve data pins are contiguous round one corner in bit order, DB11 (27) .. DB6 (32), DB5 (1), DB4 (2), [DVDD 3], DB3 .. DB0 (4 .. 7). No pull resistor on the data inputs (the leakage limit excludes one). Detail in section 8 |
| 14 | ADSP-21478: DAI / DPI pins high-impedance in reset, internal pull-ups; behaviour with CLKIN static | SHARC Table 11, p.17: "DAI_P20–1: I/O/T (ipu), State During/After Reset: High-Z"; "DPI_P14–1: I/O/T (ipu), High-Z". p.16: "The range of an ipu resistor can be 26 kΩ to 63 kΩ. [...] The three-state voltage of ipu pads will not reach to full the VDD_EXT level; at typical conditions the voltage is in the range of 2.3 V to 2.7 V." | **PARTLY**: pins confirmed. "CLKIN static" was not looked up |
| 15 | TMS320C5517: McBSP FSX / FSR and SPI pins in reset | C5517 5.7.3.2, p.71: "All pins are in Hi-Z state when RESET is applied, and pins are held in Hi-Z state for the first two clock cycles after RESET is de-asserted". The "Z Group" lists MMC0_CMD/I2S0_FS/GP[1]/McBSP_FSX, MMC0_D2/GP[4]/McBSP_FSR, the McBSP data / clock pins, I2S2_FS/.../SPI_CS0, I2S2_RX/.../SPI_RX; "Z, Low Group": SPI_CLK, .../SPI_TX, MMC0_CLK/.../McBSP_CLKX | **CONFIRMED** |
| 16 | AK4951: slave mode (LRCK, BICK inputs) after power-down / reset | Document not obtained (404) | **UNVERIFIED** |
| 17 | LDTA114EE (Q1056): built-in resistors and polarity; RUM002N02 (Q1051, Q1054): gate threshold | LDTA p.1: "PNP Silicon [...] a series base resistor and a base-emitter resistor"; pin 1 base (input) through R1, pin 2 emitter (ground), pin 3 collector (output); p.2: LDTA114EET1G R1 = 10 k, R2 = 10 k; p.3: R1 7.0 / 10 / 13 kΩ, R1/R2 0.8 / 1.0 / 1.2, hFE min 35. RUM p.2: "Gate threshold voltage VGS(th), VDS = 10V, ID = 1mA: 0.3 .. 1.0 V"; VGSS ±8 V | **PARTLY**: the part data is confirmed, but what M2_DISCOVERY 2.3 / 2.4 derived from it ("AMS goes to the input of Q1056, common terminal on ground") does not match the drawing: section 3 |
| 18 | IS25LP016D: SO high-impedance while CE# is high | IS25 p.9 (pin descriptions): "When CE# is high the device is deselected and output pins are in a high impedance state." | **CONFIRMED** |
| 19 | RZ/A1H: input thresholds of P2_9 behind R735 + R536 | RZA1H Table 3.2, p.55: VIH min 2.2 V, VIL max 0.8 V; Schmitt inputs VT+ "PVCC × 0.66", VT– 0.8 V, VT+ – VT– min 0.2 V. P2_9 is listed "I(s)/O" (Schmitt). FPGA side, DS Table 14: 3.3-V LVCMOS VOH = VCCIO – 0.2 V, VOL = 0.2 V at 2 mA | **CONFIRMED**: FRM driven by the FPGA meets both thresholds with > 0.6 V margin |

Counts of the first pass: **CONFIRMED 8** (2, 4, 5, 8, 9, 15, 18, 19), **PARTLY 7** (1, 3, 6, 7,
11, 14, 17), **UNVERIFIED 4** (10, 12, 13, 16), **WRONG 0** in the list of 19. Two statements
outside the list are wrong (1.1).

After the second pass: **CONFIRMED 12** (2, 4, 5, 8, 9, 10, 11, 12, 13, 15, 18, 19), **PARTLY 6**
(1, 3, 6, 7, 14, 17), **UNVERIFIED 1** (16, AK4951: the AKM data sheet is missing). The four
that were unverified and the document each needed: 10 = ADP2370/ADP2371 data sheet (now
`adp2370_2371_archive.pdf`), 12 = AD9266 data sheet (`ad9266_archive.pdf`), 13 =
AD9704/05/06/07 data sheet (`ad9704_9705_9706_9707_archive.pdf`), 16 = AKM AK4951EN data sheet
(still missing; 404 at AKM).

### 1.1 Statements in our files that the documents contradict

| Where | Statement | Document | Verdict |
|---|---|---|---|
| `SPEC.md` l.265, `rtl/timing.v` l.7 | DCCLK1_P / DCCLK1_N = 3.072 MHz (same clock as DCCLK2) | TPS62110 (DCCLK1_N, IC1) p.7 / p.12: synchronization range 800 .. 1400 kHz, "0.8 MHz to 1.4 MHz only". ADP2370 (DCCLK1_P, IC2 + IC3): unverified (the search-engine summary names it a 1.2 MHz / 600 kHz part). TPS62300 (DCCLK2_P / _N): 2.65 .. 3.35 MHz, so 3.072 MHz fits there | **WRONG for DCCLK1** (it was tagged G). DCCLK1 must be a clock of about 1 MHz (e.g. 64.512 MHz / 64 = 1.008 MHz), and P / N feed different converters, not one pair. **Fixed in the second pass** (section 7): `rtl/dcsync.v`, power-on state static low |
| `M2_DISCOVERY.md` 2.3 / 2.4, `SCHEMATIC_AUDIT.md` l.149 | AMS drives "the input of Q1056", whose "common terminal is on ground" | Crop `p86 890 545 130 60 1000`: section 3 | **WRONG** as a description of the load |
| `SCHEMATIC_AUDIT.md` 4.1, `SPEC.md` l.496 | MSEL2 on 1R8V taken as a normal "1" | HB 6.3.1: "hardwire the MSEL pins to VCCA or GND without pull-up or pull-down resistors"; PCG: "These pins are internally connected through a 9-KΩ resistor to GND"; HB Table 45: MSEL powered by VCCINT | Not our wiring to change, but Icom's "1" is 1.8 V, not the documented VCCA (2.5 V): section 4 |
| `M2_DISCOVERY.md` 2.3 | divider 2.3 .. 3.1 V (one 100k), 1.8 .. 2.9 V (two) | With R_PU 7 .. 41 k and VCCIO ±5 %: 2.2 .. 3.2 V and 1.7 .. 3.0 V; DCCLK1_N down to 1.64 V because of the TPS62110 pin current (section 2) | Slightly too narrow, conclusion unchanged |

## 2. Decision A: the five nets with 100k board pull-downs

### 2.1 State of the FPGA pins during Icom's own configuration

As drawn (`p83 740 170 180 110 400`, `p83 540 590 220 180 400`): nCE (J3) to ground; MSEL = 100 =
passive serial; nCONFIG has R582 100k to ground (audit 4.1). So from the end of POR (3 .. 9 ms
after the rails are up, DS Table 3 note 5), for as long as the CPU keeps nCONFIG low, and during
the whole configuration, B6, A6, F8, E8 and G16 are **tri-stated with the weak pull-up on**:

- HB 6.3.2.2: "The user I/O pins and dual-purpose I/O pins have weak pull-up resistors, which are
  always enabled (after POR) before and during configuration."
- HB 6.3.2: "When this pin [nCONFIG] is pulled low, the nSTATUS and CONF_DONE pins are pulled low
  and all I/O pins are tied to an internal weak pull-up."
- The condition "for PS and FPP configuration schemes only" (tri-state during POR) is met; the
  nCE-high case concerns the AS bus only.
- Before POR ends there is **no** pull-up (HB 9.2.2: "The weak pull-up resistors are not enabled
  prior to POR"): at every cold start the converters first run with SYNC low on the 100k.
- F8 / E8 are dual-purpose (DATA3 / DATA2, FPP only) and G16 is INIT_DONE: covered by "dual-purpose
  I/O pins". B6 / A6 are ordinary I/O. None is a dedicated clock ball.

### 2.2 Resulting voltage and what the converters do

V = VCCIO × R_board / (R_board + R_PU), R_PU 7 / 25 / 41 kΩ (DS Table 11); R_PU is not a linear
resistor (footnote 22 defines it at VI = 0 V), so these are estimates.

| Net | Board pull | V with R_PU 7 k / 25 k / 41 k (3.3 V) | Worst case (VCCIO –5 %, 41 k) | Converter input | At that level | At solid low |
|---|---|---|---|---|---|---|
| DCCLK1_P | R7 100k | 3.08 / 2.64 / 2.34 V | 2.22 V | ADP2370 SYNC ×2 | unverified | unverified |
| DCCLK1_N | R2 100k | 3.08 / 2.64 / 2.34 V | 2.22 V; **1.64 V** with the pin's 20 µA (TPS62110 p.7: "0.6 V ≤ V(SYNC) ≤ 4 V: 10 / 20 µA") | TPS62110 SYNC, VIH 1.5 V | high: "fixed-frequency PWM operation is forced" (p.4, 9.4.2: "a voltage greater than 1.5 V forces the converter to operate permanently in the PWM mode"); margin 0.14 V in the worst case | 100k × 0.2 µA = 0.02 V < VIL 0.3 V: "Power save mode enabled, PFM/PWM mode enabled" |
| DCCLK2_P | R45 ‖ R203 = 50k | 2.89 / 2.20 / 1.81 V | 1.72 V | TPS62300 MODE/SYNC ×2, VIH 1.3 V | high: "fixed frequency PWM operation forced" (p.6) | 50k × 1 µA = 0.05 V < VIL 0.4 V: PWM at high load, PFM at light load |
| DCCLK2_N | R504 ‖ R507 = 50k | 2.89 / 2.20 / 1.81 V | 1.72 V | TPS62300 ×2 (FPGA 1.8 V and 1.0 V) | high: forced PWM | low: automatic PWM / PFM |
| NASBS | R1086 100k | 3.08 / 2.64 / 2.34 V | 2.22 V | gate of Q1051 (RUM: VGS(th) 0.3 .. 1.0 V) | Q1051 on | Q1051 off |

So during Icom's configuration phase the five TI converters see a logic high (forced PWM on their
own oscillator), afterwards the FPGA's clock (synchronised = also fixed-frequency PWM: TPS62300
p.16 "During synchronization, the mode is set to fixed-frequency operation"; TPS62110 p.12 "the
power save mode is disabled, and the devices stay in forced PWM mode"). With the pins as plain
inputs they see a solid low for the session: automatic PWM / power-save.

### 2.3 Recommendation: keep the plain inputs (no change)

1. **Low is a defined, documented static state with margin** on every TI converter (0.02 V
   against 0.3 V, 0.05 V against 0.4 V), and it is the pin state TI specifies its tables at
   (TPS62300 p.4 header: "EN = VI, MODE/SYNC = GND"). The divider level is "high" only by
   worst-case arithmetic: 0.14 V above the TPS62110 threshold at the corner, and for the two
   ADP2370 on one 100k nothing can be said (no document, internal pin current unknown).
2. **The FPGA's own read-back stays a logic level.** With the pull-up the nets sit at 1.7 .. 3.2 V
   against VIH min 1.7 V (DS Table 14): at the corner the level poll is undefined, and the abort
   rule "a DCCLK channel or NASBS reads high" would lose its meaning.
3. Low is also what every converter sees while it brings the FPGA rails up (no pull-up before
   POR), so starting and carrying the unconfigured FPGA in this mode is part of every power-on.
4. NASBS low keeps Q1051 off, as the board does without an FPGA.

**Is SYNC low for several minutes harmless?** For the five TI converters yes, it is an operating
mode without a time limit or minimum load, costing only light-load behaviour:

- TPS62300 (IC41, IC201, IC501, IC502), p.16: "Connecting this pin to GND enables the automatic
  PWM and power-save mode operation. The converter operates in fixed frequency PWM mode at
  moderate to heavy loads and in the PFM mode during light loads, which maintains high efficiency
  over a wide load current range."
- TPS62110 (IC1), p.12: "Connecting the SYNC pin to the GND pin enables the power save mode. The
  converter operates in the PWM mode at moderate-to-heavy loads, and in the PFM mode during light
  loads, which maintains high efficiency over a wide load current range."
- ADP2370 (IC2, IC3): **unverified**. The only evidence is the board itself: R7 holds their SYNC
  low whenever the FPGA is unpowered or in POR.

One consequence to know, not a reason to change the choice: in power-save mode the output is
less quiet. TPS62300 p.16: "the converter only operates when the output voltage trips below a set
threshold voltage (–1.5% VO(NOMINAL)) [...] the average output voltage is slightly lower than its
nominal value"; p.5: ripple 0.025 × VO p-p typ at 1 mA. IC502 makes the FPGA core rail, whose
window is 0.97 .. 1.03 V (DS Table 3, 1.0-V operation). A typical –1.5 % / 25 mV p-p stays inside
±3 %, but only typical values are given. The PFM / PWM boundary by TI's equation 1 (VI 5.3 V, L
2.2 µH, 3 MHz) is about 60 mA at 1.0 V and 90 mA at 1.8 V, so the lightly loaded M2 design will
run IC502 in PFM. If the core rail sagged below the POR trip point the FPGA would reset (HB 9.4:
"If the VCCINT or VCCA voltage sags below the POR trip point during user mode, the POR circuit
resets the device"), which CONF_DONE low / LED DS521 lit shows. Recommended extra observation in
M3 step 3: FPGA1R0V and FPGA1R8V on a scope once, if the owner has a probe on them.

Owner decision 4(a) in STATUS.md can be closed as "accepted on data-sheet grounds for the TI
parts; ADP2370 open".

## 3. Decision B: AMS

### 3.1 What the net drives as drawn

Crops `p86 860 290 300 320 330` and `p86 890 545 130 60 1000`:

- **Gate of Q1054** (RUM002N02, N-channel, source on ground). Its drain goes through R1058 1.8k
  to the inverting-input node of IC1051 (R1055 470k / R1057 47k / C1057). VGS(th) 0.3 .. 1.0 V.
- **Q1056 (LDTA114EE)**. The symbol is a triangle with a transistor inside: the base bar's lead
  leaves the flat side **to ground**, the lead with the emitter arrow leaves the right side **to
  AMS**, the apex goes through R1068 2.7k to the base of Q1055 (KTC2875, emitter on ground,
  collector to R1060 / C1059). Read this way Q1056 is a high-side PNP switch: emitter = AMS,
  base through R1 10k to ground, R2 10k from base to emitter, collector feeding Q1055's base.
  This is my reading of the symbol; it is the only one in which the part can conduct (a PNP with
  its emitter on ground and a 0 .. 3.3 V input never turns on). Our files describe it the other
  way round.
  **Second pass: settled on `p86 890 530 150 90 1200`** (1200 dpi, the symbol about 170 pixels
  wide). Inside the triangle there is a short horizontal bar near the flat (bottom) side; a
  vertical lead runs from the middle of that bar through the flat side to the ground symbol.
  Two oblique lines leave the bar: the left one, without an arrow, ends on the left edge of the
  triangle; the right one carries a filled arrow head **pointing at the bar** and ends on the
  right edge exactly where the long horizontal AMS wire arrives. The apex of the triangle is the
  third terminal: its wire goes up and left through R1068 2.7k to the base of Q1055. So: the
  bar is the base (through the built-in R1 to its lead, on ground), the arrowed terminal is the
  emitter (arrow towards the base = PNP, as the LDTA114EE is), the remaining terminal is the
  collector. The first-pass reading stands: **emitter on AMS, base lead on ground, collector
  to R1068 / Q1055**. In the wider crop (`p86 860 290 300 320 330`) Q1055 (KTC2875, NPN) has its
  emitter on ground and its collector on C1059 1 µF, whose other end goes through R1060 0R to
  the node between D1052 and R1061 1.8k (R1061's other end is pin 7, the output of the lower
  IC1051 amplifier); Q1054's gate is on the AMS wire (junction dot at the right), its source on
  ground and its drain on R1058 1.8k, whose other end is the node R1055 470k / R1057 47k / C1057
  at pin 2 of the upper IC1051 amplifier. AMS high therefore does two things: Q1054 puts 1.8k
  from that node to ground, and Q1056 / Q1055 put C1059 (1 µF) from the D1052 / R1061 node to
  ground (a slower time constant on that detector line). With AMS at 3.3 V the pin sources about 1.2 mA (0.07 mA in R2, 0.27 mA base current
  through R1, 0.94 mA through R1068 into Q1055's base; LDTA p.2: R1 = R2 = 10 k).
- No resistor to a rail, no other driver. Either reading gives the same DC load: **R1 + R2 =
  20 kΩ (14 .. 26 k) from AMS to ground at all times** (LDTA p.2 / p.3), plus, in the reading
  above, the transistor itself once AMS exceeds about 1.2 V (0.6 V across R2).

Levels:

| FPGA pin | AMS | Q1054 | Q1056 / Q1055 | FPGA read-back |
|---|---|---|---|---|
| plain input | 0 V through 20k; at most 10 µA × 26 k = 0.26 V with the worst-case pin leakage (DS Table 5) | off (below VGS(th) min 0.3 V) | off / off | low (< VIL 0.8 V) |
| weak pull-up (= Icom's configuration phase) | about 1.1 .. 1.4 V: the 20k alone would give 2.4 / 1.5 / 1.1 V (R_PU 7 / 25 / 41 k), and Q1056 clamps the net near 1.2 .. 1.35 V by taking the pull-up current into R1068 / Q1055 | at or above threshold: partly to fully on | partly on / partly on | **undefined** (between VIL 0.8 V and VIH 1.7 V) |
| driven high (stock, when Icom asserts it) | 3.3 V | on | on / on (about 0.9 mA into Q1055's base path) | - |

### 3.2 Safe pin mode: plain input, no pull-up

The weak pull-up cannot hold this net high; it parks it in the middle, with two transistors half
on and the FPGA input in its undefined band. That state exists in the stock radio only for the
configuration time. As a plain input the board's own 20 k gives a solid low: Q1054, Q1056 and
Q1055 off, a defined read-back, no current from the FPGA. Neither state can key the transmitter
(the circuit is on the detector / APC op-amp side; TXS is not involved), so this is about a
defined state, not about a hazard.

**Change AMS (C15, channel 33) from "weak pull-up" to "plain input"; expected read-back low.**
It then belongs to the same group as the five pull-down nets. Because the load is known from one
symbol reading, treat a high AMS as "finish the read-out, then review", not as an abort.
Owner decision 4(b) in STATUS.md is answered by this.

HF_FILS (C16) stays as it is: its far end is not drawn, nothing new was found.

## 4. MSEL as drawn against the handbook

Crop `p83 540 590 220 180 400`: H13 (MSEL0) and H12 (MSEL1) join and go to the ground symbol;
G12 (MSEL2) goes to the vertical rail flagged **1R8V** (the 3R3V rail next to it ends at
VCCIO6, E14 / G14). MSEL[2:0] = 100.

- HB Table 44 (the table for packages without MSEL[3], U256 named): **PS, 100, POR delay Fast,
  configuration voltage standard 3.3/3.0/2.5 V**. Bank 1 (DCLK, DATA0, nCONFIG, nSTATUS, nCE)
  is on 3R3V [C]: the voltage standard fits. "The configuration voltage standard applies to the
  VCCIO supply of the bank in which the configuration pins reside."
- **Our .qsf setting `CYCLONEIII_CONFIGURATION_SCHEME "PASSIVE SERIAL"` matches**, and stating it
  is required: "You must also select the configuration scheme in the Configuration page [...]
  Based on your selection, the option bit in the programming file is set accordingly."
- Deviation of the board from the handbook, for the record: MSEL2 is on 1.8 V, the handbook wants
  VCCA (2.5 V) or GND. The input is powered from VCCINT (HB Table 45) and has 9 kΩ to ground
  (PCG), so 1.8 V is a high and costs 0.2 mA; the stock radio configures this way every day. It
  means MSEL2 is only "1" once IC501's 1.8 V is up, and the POR circuit does not watch banks 2 / 3
  (HB 9.4: it monitors VCCINT, VCCA and VCCIO of banks 1, 5, 6, 8). Consequence for us in 5.2.
- **Compressed or uncompressed**: the handbook ties neither to an MSEL code or to the POR type.
  HB 6.4: "Cyclone 10 LP devices receive compressed configuration bitstream and decompress the
  data in real-time during configuration"; HB 6: "Ability to decompress configuration data from
  external configuration device or storage"; the only exclusion is JTAG (HB 6.1.4: "You cannot
  use the Cyclone 10 LP decompression if you are configuring your Cyclone 10 LP device using
  JTAG-based configuration"). So for PS both forms are legal. The uncompressed 10CL025 file is
  5 748 552 bits = 718 569 bytes (HB Table 42), which is more than the 524 280 bytes Icom's loader
  streams: for the flash path **compressed is mandatory by size** (the STATUS statement stands,
  for that reason); for the RAM load of M3 either works, keep `ON_CHIP_BITSTREAM_DECOMPRESSION ON`
  (258 031 bytes) so that M3 exercises the same form as the flash path later.
- Fast POR: 3 .. 9 ms, supplies must reach their range within 3 ms (DS Table 3 note 5); HB 6.2.1:
  "If your system exceeds the fast or standard POR time, you must hold nCONFIG low until all the
  power supplies are stable." R582 does this on the board; our probe must do it too (5.2).
- .rbf byte order (HB 6.1.2.1): "send the LSB of each data byte first".

## 5. What changes

### 5.1 Listen-only bitstream (M2)

1. **AMS: remove `WEAK_PULL_UP_RESISTOR ON`** (`quartus/ic705_disc.qsf`), i.e. 8 nets with the
   weak pull-up and 6 plain inputs instead of 9 / 5. Follow-ups in the same change: `model/m2_map.py`
   (`STOCK_OUT`: AMS plain, expected low), `quartus/check_pins.py` (AMS must have no pull-up),
   `check_expected_levels()` (AMS low, review level), the 2.3 table, a new VERSION word and CRC,
   the emulator model's CRC.
2. Nothing else. The five pull-down nets stay plain inputs (decision A). The pull-ups on DFR_*,
   RBT_DI_IF, RBT_DI_DV, MCLK, BCLK, HF_FILS are allowed (ordinary / dual-purpose I/O, not clock
   balls) and R_PU is as assumed.
3. No pull-up can ever be put on T8 / T9 or any other DIFFCLK ball (fact 1): the idea of a second
   variant "with pull-ups on the balls found undriven" (M2_DISCOVERY 2.2) does not apply to them.
4. Text only: R_PU typ 25 k / 57 k; divider ranges 2.2 .. 3.2 V and 1.7 .. 3.0 V; the oscillator
   remains "nominal 80 MHz, no guaranteed range".

### 5.2 Load procedure (probe, M3), DS Table 40 (1.0 V core column) and HB 6.1.2.1 / 6.3.2

| Step | Requirement | Source |
|---|---|---|
| Before releasing nCONFIG | hold nCONFIG low until 3R3V, FPGA1R0V, FPGA2R5V **and 1R8V** are stable and POR is over: at least 10 ms after PWRS (POR 3 .. 9 ms; MSEL2 hangs on 1R8V) | DS Table 3 note 5, HB 6.2.1, section 4 |
| nCONFIG low pulse | at least 500 ns (tCFG) | DS Table 40 |
| nCONFIG low -> CONF_DONE low, nSTATUS low | within 500 ns each: after the pulse both must read low | tCF2CD, tCF2ST0 |
| nCONFIG high -> nSTATUS high | at most 230 µs (tCF2ST1). **Not high after 1 ms: abort** | DS Table 40 |
| First DCLK rising edge | at least 230 µs after nCONFIG high (tCF2CK) and at least 2 µs after nSTATUS high (tST2CK) | DS Table 40 |
| DCLK | at most **66 MHz** for the 1.0 V device (not 133); high and low time at least 6.4 ns; may be stopped at any time ("no maximum DCLK period") | DS Tables 39 / 40, HB 6.1.2.1 |
| DATA0 | setup 8 ns before the rising DCLK edge, hold 0; LSB of each byte first | DS Table 40, HB 6.1.2.1 |
| After CONF_DONE goes high | **two more DCLK falling edges are required** to start initialisation; then wait at least **650 µs** (tCD2UM 300 .. 650 µs, internal oscillator; 3 192 cycles) before the first read-out frame | HB 6.1.2.1, 6.3.2.5, DS Table 40 |
| INIT_DONE | cannot be observed (option off, G16 = NASBS with a pull-down): use the 650 µs wait, make it 2 ms | PCG, HB 6.3.2.6 |
| End | leave DCLK and DATA0 at a level, not floating: R585 / R584 100k to 3R3V do it when the CPU releases them | HB 6.1.2.1, PCG |
| Error | nSTATUS goes low on a data error and "the CONF_DONE signal stays low"; an nSTATUS low pulse can be as short as 45 µs (tSTATUS 45 .. 230 µs) when the device restarts by itself. Restart only with nCONFIG low for at least 500 ns | HB 6.3.2.4, DS Table 40 |

### 5.3 Abort criteria (STATUS.md, M3)

- Keep "nSTATUS falls" but do not rely on catching it by polling: add **"all bytes sent and
  CONF_DONE still low: abort"** (HB 6.1.2.1: "If all configuration data is sent, but CONF_DONE or
  INIT_DONE has not gone high, the external device must reconfigure") and read nSTATUS once more
  after the last byte. The 3 s limit can stay as the outer bound.
- Add: nSTATUS not high within 1 ms after nCONFIG is released: abort before any DCLK.
- "A DCCLK channel or NASBS reading high or counting edges": unchanged, and now backed by the
  thresholds (the board's low is 0.02 .. 0.05 V).
- AMS: expected low, review level (section 3). HF_FILS: still no expectation.
- CONF_DONE low or the LED DS521 coming on during the session = core rail brown-out or
  reconfiguration: abort (section 2.3).

### 5.4 Full design (not M2, before M4)

- **DCCLK1_P / DCCLK1_N must not be 3.072 MHz.** TPS62110: 0.8 .. 1.4 MHz only. Until the ADP2370
  sheet is read (search-engine summary only: 1.2 MHz / 600 kHz part), no clock at all should be driven on
  DCCLK1_P. DCCLK2_P / _N at 3.072 MHz is inside the TPS62300 range (2.65 .. 3.35 MHz, duty
  20 .. 80 %; the P-channel switch turns on at the falling clock edge).
- CRC error detection cannot be enabled on this part (1.0 V core): leave it off.
- Unused-pin setting for M4: unchanged recommendation (as M2).

## 6. Still unverified

- ~~ADP2370, AD9266, AD9706~~: read in the second pass (rows 10, 12, 13; sections 7, 8), from
  archived copies of the manufacturer's files.
- **AK4951** reset state (slave mode after power-down): the AKM data sheet is still missing.
- **Which sync frequency Icom's bitstream drives on each DCCLK net, and the phase between P and
  N**: no document and no firmware note says it (section 7.3). Only a measurement on the radio
  running Icom's bitstream can (section 7.5).
- ADSP-21478 with CLKIN static; the `cyclone10lp_oscillator` frequency limits; the effect of the
  Quartus DCLK option under PS; the behaviour of a user input held between VIL and VIH.
- ~~The Q1056 symbol reading (section 3.1) is mine from one crop~~: settled in the second pass
  on a 1200 dpi crop (3.1). What stays an inference is the internal resistor arrangement of the
  drawn symbol: the drawing shows no resistors, the LDTA114EE sheet does.
- The LDTA114EE sheet is a mirror copy of the LRC document, not from LRC's server.

## 7. DC-DC sync outputs: every converter, its range, what we drive (second pass)

### 7.1 Net by net, as drawn

Read again on `p80 40 130 350 380 300` (IC1, IC2, IC3), `p80 640 120 300 170 300` (IC41),
`p81 40 100 420 130 300` (IC201), `p83 50 90 340 150 300` (IC501), `p83 50 440 340 130 300`
(IC502), `p83 95 115 80 140 900` (the supply lines of IC501 / IC502):

| Net (FPGA ball, pin name) | Series / pull | Converter, pin | Input of the converter | Output |
|---|---|---|---|---|
| DCCLK1_N (A6, DIFFIO_T7n) | R1 0R, R2 100k to ground | IC1 TPS62110RSAR, pin 5 SYNC | VCC (battery / external supply) through L6; EN on VIN | H5R3V (L1 10 µH) |
| DCCLK1_P (B6, DIFFIO_T7p) | R5 0R, R7 100k to ground (one resistor for both) | IC2 and IC3 ADP2370ACPZ, pin 4 SYNC; FSEL (pin 2) through R6 / R11 10k to VIN | H5R3V through L2 / L4 | through L3 / L5 2.7 µH (H3R3V, H1R18V per docs/HW_FACTS.md; not re-read here) |
| DCCLK2_P (F8, DIFFIO_T10p/DATA3) | R45 100k (p.80), R203 100k (p.81) to ground | IC41 TPS62300DRC pin 8 MODE/SYNC; IC201 TPS62300DRC pin 8 | H5R3V through L41 / L201 | 3R3V (L42, L43); 1R2V of the IF-DSP (EN = PWRS) |
| DCCLK2_N (E8, DIFFIO_T10n/DATA2) | R504 100k, R507 100k to ground | IC501 TPS62300DRC pin 8; IC502 TPS62300DRC pin 8 | IC501: H5R3V through L501. IC502: through L503 from the vertical line flagged "1R8V" | 1R8V; FPGA1R0V |

**IC502's input, a drawing ambiguity.** The line that feeds L503 carries the flag "1R8V" twice,
but on `p83 95 115 80 140 900` that same line starts at the H5R3V port, has its junction dot at
L501 and runs on down; the 1R8V port's own line crosses it without a dot. The wire says H5R3V,
the flag says 1R8V. The TPS62300 needs 2.7 .. 6 V at VIN (TPS62300 p.4), so 1.8 V cannot be its
input: **IC502 runs from H5R3V; the flag is a drawing error** [C wire, D range]. This matters
for one limit: "Voltage at EN, MODE/SYNC: -0.3 V to VI + 0.3 V" (TPS62300 p.3). With VI = H5R3V
a 3.3 V sync signal is inside it; with VI = 1.8 V it would not be. To be confirmed with a
meter on L503 (owner, any time).

### 7.2 What each converter accepts

| Converter | Document | Sync range | Duty of the clock | High / low threshold | Edge | Static low | Static high | Pin limit |
|---|---|---|---|---|---|---|---|---|
| TPS62110 (IC1) | tps62110.pdf p.7, 9.3.6, 9.4.2 | **0.8 .. 1.4 MHz** ("only") | 30 .. 90 % | 1.5 V / 0.3 V, 170 mV hysteresis | "detects the rising edge of the first clock" | power-save (PFM / PWM) | forced PWM, own 1 MHz (0.9 .. 1.1) | 20 V abs., 17 V recommended |
| ADP2370 (IC2, IC3), FSEL = VIN | adp2370_2371_archive.pdf Table 1, pin table, "Synchronizing" | **0.8 .. 1.6 MHz** | typ. 20 .. 55 % (VIN <= 5 V), 20 .. 70 % (VIN >= 5 V) | 1.2 V / 0.4 V, 200 mV hysteresis | "the rising edge synchronizes the regulator" | automatic PWM / PSM | forced PWM, own 1.2 MHz (1.0 .. 1.4) | 17 V abs. |
| TPS62300 (IC41, IC201, IC501, IC502) | tps62300.pdf p.4, p.5, p.16 | **2.65 .. 3.35 MHz** | 20 .. 80 % | 1.3 V / 0.4 V | "P-channel MOSFET turnon is synchronized to the falling edge" | automatic PWM / PFM | forced PWM, own 3 MHz (2.65 .. 3.35) | VI + 0.3 V |

All three leave synchronisation by themselves when the clock stops (TPS62110 9.3.6: "no rising
edge [...] for a duration of four clock cycles"; ADP2370: "When the clock signal stops, the
device automatically switches back to the internal clock"), and all three disable power-save
while synchronised.

FPGA side: 3.3-V LVCMOS, VOH = VCCIO - 0.2 V, VOL = 0.2 V at 2 mA (DS Table 14): 2.94 V / 0.2 V
at VCCIO - 5 % against the highest threshold 1.5 V and the lowest 0.3 V. The 100k / 50k
pull-downs load the pin with 33 / 66 µA.

### 7.3 What Icom most plausibly drives: no evidence, only inference

Searched: `docs/` (RX_CONTROL.md, DSP_FPGA_BOOT.md, HW_FACTS.md, STATUS.md,
BOARD_PHOTOS.md), `ifdsp/docs/ref/dsp_mock.md`, `sharc_core.md`, the local RE notes (not published),
the 705-qemu emulator tree (`docs/`, `re/`) for DCCLK, sync, switching frequency, spur, TPS62, ADP2370.

- **Nothing in the firmware notes selects a sync frequency.** The words the CPU sends on the bus
  the FPGA listens to are decoded in RX_CONTROL.md 4.1: word 02 = boot-select (bits 7, 5:4),
  audio route (9:8), "below 25 MHz" (bit 2), mode class (1, 0); 13 = dial frequency / 100 Hz;
  12 / 30 / 31 = scope. No word carries a converter frequency and no per-band spur table was
  found (the only DC-DC items are the rail enables in `boot-power-on-operate-init-shutdown.md`
  and the EN wiring in HW_FACTS.md). The sub-CPU's FP link carries the tuning frequency only
  (SPEC 5). So the stock FPGA either sends fixed clocks, or derives a choice by itself from
  words it already sees (dial frequency in word 13, PSVS on ball A7): **not known** [G].
- **Inference from the parts** [D + G]: the only clock the FPGA has is 64.512 MHz. IC1 and
  IC2 / IC3 share the window 0.8 .. 1.4 MHz, the four TPS62300 need 2.65 .. 3.35 MHz. Integer
  divisions that fall inside: /64 = 1.008 MHz (also /63 = 1.024 MHz = 3.072 / 3) and
  /21 = 3.072 MHz = BCLK (also /20, /22 .. /24). "DCCLK1 about 1 MHz, DCCLK2 about 3 MHz" is
  what the net names (two clocks, not four) and the part choice suggest. The exact divisors,
  and whether Icom moves them with the band, are guesses.
- PSVS (CPU P7_3 "power save", FPGA ball A7) may be the signal on which the stock FPGA stops
  the clocks and lets the converters go to power-save [G, nothing supports it but the name].

### 7.4 Why _P and _N

- The names follow the FPGA pin pairs: DCCLK1_P / _N sit on DIFFIO_T7p / T7n (B6 / A6),
  DCCLK2_P / _N on DIFFIO_T10p / T10n (F8 / E8) [C, SPEC 1, `p83 735 465 230 150`].
- They are **not differential pairs**: each net is single-ended, has its own pull-down to
  ground and ends on a CMOS logic input of a different converter (7.1) [C].
- Most plausible purpose [G]: two phases of one clock, 180 degrees apart, so that the
  converters on P and on N do not switch at the same instant (input ripple of H5R3V is shared
  by IC2, IC3, IC41, IC201, IC501, IC502). TI describes exactly this use: TPS62300 p.16,
  "This creates the ability for multiple converters to be connected together in a master-slave
  configuration for frequency matching". Complementary outputs are the cheapest way to get the
  two phases. On DCCLK2 a complement is certain to be legal for both nets (same part, duty
  20 .. 80 %). On DCCLK1 it is legal as well: 50 % duty satisfies the ADP2370 on P (20 .. 55 %)
  and the TPS62110 on N (30 .. 90 %).
- Whether Icom's N really is the inverse of P, the same clock, or something else: measure
  (7.5).

### 7.5 What we drive now, and what must be measured

`rtl/dcsync.v` (new), configured by our own command word `A7 mm n1 n2` on the CPU's RSPI3 bus
(`cmd_snoop.v`; 0xA7 is not an opcode of Icom's protocol):

| Net | Converters | Allowed (data sheet) | Window the RTL accepts (5 % clear of each limit) | After reset / power-on | By command |
|---|---|---|---|---|---|
| DCCLK1_P | IC2, IC3 ADP2370 | 0.8 .. 1.6 MHz, duty 20 .. 55 % | clk / 49 .. 76 = 1.3166 .. 0.8488 MHz, duty 49.0 .. 50 % | **static low** | low, high, or the clock |
| DCCLK1_N | IC1 TPS62110 | 0.8 .. 1.4 MHz, duty 30 .. 90 % | the same divider, inverse of P, duty 50 .. 51.0 % | **static low** | low, high, or the clock |
| DCCLK2_P | IC41, IC201 TPS62300 | 2.65 .. 3.35 MHz, duty 20 .. 80 % | clk / 21 .. 23 = 3.072 .. 2.8049 MHz, duty 47.6 .. 50 % | **static low** | low, high, or the clock |
| DCCLK2_N | IC501, IC502 TPS62300 | 2.65 .. 3.35 MHz, duty 20 .. 80 % | the same divider, inverse of P | **static low** | low, high, or the clock |

- Default = static low: no frequency can be justified as "what Icom does", and low is the state
  the board itself gives the converters (pull-downs) and a documented mode of all seven.
  Suggested first values once a frequency is wanted: n1 = 64 (1.008 MHz), n2 = 21 (3.072 MHz),
  i.e. the word `A7 55 40 15`.
- A divider outside the window gives static low, never a clock. Divider and modes change only
  at a period boundary: no short period, no short pulse (simulated with 1500 random words).
- Static check in `quartus/check_pins.py --full` (part of `quartus/build.sh`): recomputes the
  windows from the data-sheet numbers above and checks the RTL structure that enforces them.

**To be measured on the real radio, under Icom's bitstream** (owner, oscilloscope or counter,
high-impedance probe, radio in normal receive; no bitstream of ours is involved):

1. Frequency and duty cycle on each of the four nets: at R5 / R1 (0R, p.80, DCCLK1_P / _N), at
   IC41 pin 8 or R45 (DCCLK2_P), at R504 or R507 (DCCLK2_N). Is it a clock at all, or a level?
2. Phase of N against P on both pairs (two channels).
3. Whether any of it changes with band (HF / 50 / 144 / 430 MHz), with mode, with transmit, and
   with power save.
4. L503: 5.3 V or 1.8 V (7.1).

**The discovery bitstream cannot make this measurement.** Its counters do have the resolution
(32-bit count of rising edges per gate, +-1 edge: 1 Hz with a 1 s gate, 100 Hz with a 10 ms
gate; the neighbouring divisors /63, /64, /65 are 16 kHz apart and /20, /21, /22 are 150 kHz
apart, so even a 10 ms gate timed to 1 % by the CPU separates them). But on these four nets the
FPGA is the only driver: once our bitstream is loaded Icom's is gone, the balls are inputs and
the nets sit on their pull-downs. Channels 56 .. 59 are expected to read low and count 0, and
anything else is the abort criterion. What M3 does show on these channels: that nothing else
drives the nets, and (by the read-out working and CONF_DONE staying high) that the FPGA's
own rails hold with IC501 / IC502 in power-save.

## 8. ADC and DAC digital interface against the full design's guessed pin assignment (second pass)

Only what the data sheets say; which ball goes to which pin is still a guess (SPEC 1 to 3).

### 8.1 AD9266 (Rev. B)

| Item | Data sheet | Our design / consequence |
|---|---|---|
| Data pins | Table 8: pins 14 .. 21 = "D1_D0 (LSB) to (MSB) D15_D14"; 22 DCO; 23 MODE/OR; 13 DRVDD "1.8 V to 3.3 V" | 8 data balls + DCO on bank 3 [G]. Pin order along the package is D1_D0 (14) .. D15_D14 (21), DCO (22), OR (23): consistent with a bus routed in order (SPEC 3) |
| Interleaving | Figure 2 (p.8): per sample the pin shows D1 (odd bit) first, then D0; "The CMOS data outputs are valid on the rising and falling edge of DCO" (p.22) | `adc_capture.v` takes the odd bits on one DCO edge, the even bits on the other: matches |
| Timing | Table 4: tPD 1.84 / 3 / 3.90 ns, tDCO 1.86 / 3 / 4.04 ns, tSKEW (DCO to data) -0.53 / 0.1 / +0.72 ns, pipeline delay 8 cycles | the .sdc models +-1.2 ns: covers tSKEW with 0.5 ns left for the board |
| DCO position | Register 0x17 (Table 16): bit 7 "Enable DCO delay", bits 2:0 delay "000 = 0.56 ns ... 110 = 3.92 ns, 111 = 4.48 ns", default 0x00 | without an SPI write the DCO edge sits **on** the data transition (tSKEW about 0). Our capture assumes 0x17 = 0x86 (3.92 ns = a quarter period). Nobody is known to write it: the capture phase is the first thing to verify with real data (M3 pair sampler, three phases) |
| Format | Table 14 / pin 5: "DFS low = offset binary output" (default, 30 k pull-down); register 0x14 bits 1:0 "00 = offset binary" | `P_ADC_OFFSET_BINARY` = 1: matches the default |
| Control pins and their defaults | CSB (4): 30 k pull-up; SCLK/DFS (5): 30 k pull-down; SDIO/PDWN (6): 30 k pull-down (Table 8; Table 3: 26 k / 30 k). With CSB high: pin mode; "SDIO/PDWN: DRVDD = chip power-down mode, AGND (default) = normal operation" (Table 14; Table 11 calls the same state "outputs disabled") | our guess drives CSB (P2), SCLK (J2), SDIO (J1). Idle state required: CSB high, SCLK low, SDIO not driven or low, because **a high on SDIO with CSB high powers the ADC down**. `rtl/boot_ctrl.v` lines 72 .. 75 do that (CSB = not bridge, SCLK gated to 0, SDIO output enable only inside a bridged write) |
| Output enable | "Digital Output Enable Function (OEB)": only "When using the SPI interface [...] the programmable external MODE pin", register 0x08 bits 6:5; default of pin 23 is OR output (0x2A bit 0 = 1) | P1 = OR is an input in our design: right for the default. If Icom programs pin 23 as MODE / OEB, P1 would have to be driven low: unknown |
| Logic levels | Table 3: inputs high 1.2 V .. **DRVDD + 0.3 V**, low 0 .. 0.8 V; outputs at DRVDD 1.8 V: 1.79 V / 0.05 V at 50 µA | DRVDD = 1.8 V (bank voltage): the three control balls must stay 1.8 V outputs; a 3.3 V level would exceed the input limit |

### 8.2 AD9706 (AD9704/05/06/07 Rev. F)

| Item | Data sheet | Our design / consequence |
|---|---|---|
| Data pins | Table 10 / Figure 4: DB11 (MSB) = 27, DB10 .. DB6 = 28 .. 32, DB5 = 1, DB4 = 2, DVDD = 3, DB3 .. DB0 = 4 .. 7; 8, 9 NC | the 12 bits lie in order round the pin-1 corner. This supports "a bus in bit order" (H-layout or its reverse, SPEC 3), not the H-design order; still not proof |
| Latch | p.36: "edge-triggered master/slave latch. The DAC output updates on the rising edge of the clock"; register 0x02 bit 4 DCLKPOL default 0 = "data latched on DATACLK rising edge always" | `duc.v` launches on the rising edge of clk_sys: one period to the next rising DAC clock edge |
| Setup / hold | Table 3 (3.3 V): tS 1.4 ns at 25 C, **1.6 ns** over -40 .. +85 C; tH 0.3 / **0.6 ns**; latch pulse width 2.8 ns | SPEC said 1.3 / 0.7 ns (an older revision, recalled). `quartus/ic705_fpga.sdc` now uses 1.6 ns + 0.5 ns skew for setup and keeps 0.7 ns + 0.5 ns for hold |
| Levels | Table 3: logic 1 min 2.1 V, logic 0 max 0.9 V at DVDD 3.3 V; input current within +-10 µA | 3.3-V LVCMOS from banks 4 / 5 fits. No pull on the data inputs: with the FPGA unconfigured they float (as M2_DISCOVERY 2.2 assumes) |
| Format | pin 16 MODE/SDIO in pin mode: "Connect to DCOM for straight binary, and DVDD for twos complement"; register 0x02 bit 7 DATAFMT default 0 = unsigned binary | `P_DAC_OFFSET_BINARY` = 1 matches the SPI default; in pin mode it depends on a strap we cannot see |
| Mode pins | pin 17 PIN/SPI/RESET: "Active high for pin mode operation, and active low for SPI mode"; pin 25 SLEEP/CSB: "In pin mode, active high powers down chip"; pin 15 CMODE/SCLK: "Connect to CLKCOM for single-ended clock receiver"; "The CMODE/SCLK, MODE/SDIO, and SLEEP/CSB pins are not latched at power-up" | none of these is an FPGA ball in our guess (the IF-DSP's SCS_DAC / DACTLS go there, SPEC 3). No default is given for them in the sheet: they must be driven or strapped on the board |
| Power-down | pin mode: SLEEP high; SPI mode: register 0x00 bits PDN / Sleep / CLKOFF | not under FPGA control in our guess |

## 9. What was changed on these findings (second pass)

- M2 bitstream: AMS plain input, expected low, review level (decision B, section 3): revision
  3, VERSION 0x4D320340.
- M3 procedure and abort criteria: section 5.2 / 5.3 moved into STATUS.md and M2_DISCOVERY.md.
- Full design: `rtl/dcsync.v`, power-on state static low, run-time word 0xA7 (section 7.5);
  DAC setup time in the .sdc (8.2).
- SPEC.md / M2_DISCOVERY.md / STATUS.md: the PARTLY and WRONG statements corrected, tags [D]
  for facts read in a saved document.
