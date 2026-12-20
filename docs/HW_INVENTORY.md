# IC-705 hardware inventory for a diagnostic firmware (main RZ/A1H + sub STM32L051)

Read-only research; nothing was modified, no containers started. Almost everything below is schematic + stock-firmware RE + emulation. Only four things are hardware-proven: the A/B boot stage (Power LED blink, POWER key read), a patched stock main run on a real radio (J diag, 2026-11-16), a real-chip dump of the sub flash, and the QSPI flash dump.

**Accelerometer: found.** IC753 Kionix KX123-1039, on the main CPU, RIIC2 (MO_SCL P1_4 / MO_SDA P1_5, 4.7k pull-ups), 7-bit address 0x1F, INT1 → MO_INT → P7_12 (100k pull-down; function 8 = IRQ4, GIC 36). INT2 goes only to test point P751; TRIG is grounded. Stock 1.40 never reads it: P1_4/P1_5 stay GPIO outputs high, there is no RIIC2 literal in the image, and P7_12 is never read. A diagnostic must mux P1_4/5 to function 1 itself. WHO_AM_I is 0x20 per the datasheet; the real chip's value has never been read (0x1B would be a KX122).

Source keys (local RE notes, not published):
- PM = 705-qemu/docs/research/pin_map.md
- HS = 705-qemu/docs/HARDWARE_STATUS.md
- CF = 705-qemu/docs/CUSTOM_FIRMWARE.md
- SC = 705-qemu/docs/SUBCPU.md
- SP = 705-qemu/docs/research/stm32_peripherals.md
- TJ = 705-qemu/docs/research/tx_jacks.md
- UC = 705-qemu/docs/research/usb_charging.md
- FS = 705-qemu/docs/research/fpga_design_spec.md
- FI = 705-qemu/docs/FINDINGS.md
- HF = open705/docs/HW_FACTS.md
- PR = open705/docs/PROBES.md
- DF = open705/docs/DSP_FPGA_BOOT.md
- RX = open705/docs/RX_CONTROL.md
- ST = open705/docs/STATUS.md
- LV = qemu7300/live_view.py

Evidence codes: SCH = service manual page, RE = stock firmware RE, HW = run on a radio, EMU = emulation only.

## 1. Table A — main CPU (IC701 RZ/A1H)

"PWRS" in the rail column means the function needs P7_15 high, which powers the whole signal path. Per-pin detail (ball, stock config, reader functions) is in PM §1.

| Function | Pins / peripheral | Stock routine | Safe diagnostic | Rails | Hazard | Evid. | QEMU exposure |
|---|---|---|---|---|---|---|---|
| Clock | Clock mode 1 from X701 48 MHz on USB_X1; I 384, P1 64, P0 32 MHz; FRQCR 0x1035 / FRQCR2 0x0001 | loader | Check OSTM against MTU2 ratio; SCIF baud | hold | none | SCH p85, RE (CF §3) | CPG is storage only; fixed P0/P1 |
| Reset | RES = IC703 detector + S701; no external watchdog | – | Read WRCSR.WOVF after a WDT reset | – | – | SCH p85 (HF) | system reset |
| WDT | WTCSR/WTCNT/WRCSR at 0xFCFE0000; stock reset sequence WRCSR=0x5A5F, WTCNT=0x5AFE, WTCSR=0xA55F, 0xA57F | FUN_200780b4 | Interval mode (GIC 138), then a deliberate reset | hold | reboot | RE (HF) | wdt.c, hwtest t_wdt, `RZA1H_DEBUG=wdt` |
| Timers | OSTM0/1 (GIC 134/135), MTU2 | 1 ms tick CMP=32000 | Cross-check tick sources | hold | – | RE | t_ostm, t_mtu2 |
| RAM | 10 MiB on-chip: 0x20000000 128 KiB retention + 0x20020000; no external RAM | – | Pattern test above the image | hold | – | CF §3 | plain RAM |
| QSPI flash | IC704 IS25LP128F on SPIBSC0, P9_2..7, 0x3FEFA000; XIP at 0x18000000 | FUN_2007824c; erase/program FUN_2006926c / 20069108 (06, D8, 02) | RDID = 9D 60 18, read SR, CRC of regions; writes only to a scratch region | hold | cal_keep 0x600000+ is unique per radio; never write below 0x10000 | SCH p85, RE, dump HW | spibsc.c; persistence via `-global rza1h-spibsc.save-file`; SR QE bit was reported as 00 (ST) and spibsc.c was changed today — verify |
| Settings/cal EEPROMs | IC705/IC706 GT24C1024 on P1_0/P1_1 (RIIC0, stock also bit-bangs), 0x50..0x53 | FUN_2005bc8c..2005e35c, FUN_2005c3b4 | Read-only: ACK scan, read header, checksum | hold (assumed; rail not confirmed) | writes destroy calibration | SCH p85, RE | RIIC0 + bit-bang bridge, persistent images; `RZA1H_RIIC_GENERIC=0123` for a custom driver |
| microSD | SDHI0 at 0xE804E000, P11_4..11 fn2; power SDPWS P11_3; stock uses 1-bit bus | FUN_20125c28, FUN_20125be4.. | CMD0/8/ACMD41, CID/CSD, read sector 0, write a log file | SDPWS | card data | SCH p85, RE (HF) | sdhi.c honours SDPWS and pin mux; LV `/sd_*`; QMP eject |
| USB device | USB0 0xE8010000 full speed via hub TUSB2046 IC1221; UPWS P7_13 powers hub and codec; /VBUS sense P3_9 (low = present) | FUN_20245bd4, FUN_20122848, FUN_2011d6ec | Enumerate CDC-ACM, echo test | UPWS | – | SCH p87, RE | usb0.c with virtual host; UPWS gates visibility; TCP 50705/50706; t_usb |
| USB audio codec | PCM2901 IC1191 on hub port 4, analogue only to IC301 | – | Host sees an audio device when UPWS is high; loopback needs the DSP | UPWS + PWRS | – | SCH p87 (RX §1.1) | TCP 50708 (AF) / 50709 (MOD) |
| USB charger detect | MAX14656 IC1251, RIIC1 0x35; USB_INT P5_10 (never read by stock) | FUN_2001a344 | Read device ID and status | hold (assumed) | – | SCH p87, RE (UC) | model on RIIC1 |
| USB1, video in, LVDS, on-chip RTC | tied off / NC | – | none possible | – | – | SCH (PM §2) | – |
| LCD | VDC5 ch0, RGB565 480x272 in 531x288, clock P1/7; P6_8..15, P10_8..15, P11_12..15; LCD_PWS P8_15, LCD_ON P6_7 | FUN_2019971c, 20199058, 201995bc, 20367e38 | Colour bars with orientation marker | LCD_PWS (hold rails) | – | SCH p78/80, RE; EMU | vdc5.c (needs LCD_PWS, LCD_ON, LCD_CLK mux); screenshots; t_vdc5 |
| Touch | IC41 UC6528 (ADS7846 type) bit-banged: TWDCLC P3_4, TWDTX P3_5, TWDRX P3_6, TWCS P3_10, TWBUSY P3_11, TWPIRQ P3_12; commands 0xD0 X, 0x90 Y | FUN_2008e524, 2008f5c4, 2011cc88 | PENIRQ level, raw X/Y, draw the point | LCD_PWS | – | SCH p78, RE | ads7843.c `/machine/touch`; LV `/touch?x=&y=&down=` |
| Backlight | not a main pin: sub PA15 (Table B) | FUN_20061bfc, 20121c88 | via sub link | LCD_PWS + sub | – | SCH p78/86 | `/machine/sub backlight` |
| Light sensor | BH1620 IC62 → PHOTOL AN0 (P1_8) | FUN_20061c88 | Read AN0 | LCD_PWS | – | SCH p78 | `/machine/adc an0`; LV `/pa?light=` |
| LEDs | PWRDS P10_3 green, STBYDS P10_2 orange, BATTDS P10_5 charge | FUN_200610e0, 200613c0 | Blink codes | hold | – | SCH p78; P10_3 HW | `/machine/gpio led-state` |
| POWER key | PWRK P8_7, low = pressed, needs PIBC8.7; fn4 = IRQ5, deep-standby wake | FUN_2008b064, 200795f4, 2007cef4 | Read level and IRQ5 | hold | – | SCH, HW | LV `/pwrkey?ms=`, `/poweroff` |
| Main dial | MAINDAK/MAINDBK P10_0/1 → MTU2 ch1 phase counting (TMDR_1=4) | FUN_2008cd54 | Read TCNT_1 | 5VA (PWRS) | – | SCH p78, RE | LV `/dial?n=` (`dial-turn`) |
| Small encoders | DIAL A P8_0/1 (PBT), B P8_8/9 (AF/RF), C P8_10/11 (MULTI), GPIO | FUN_2008cd9c, 2008e2f0 | Quadrature decode | 3R3V pull-ups (PWRS) | – | SCH, RE | LV `/knob?name=pbt|afrf|multi&n=` |
| Mic PTT | MICPTT P5_5, active high (SM p81: Q251 collector, R264 47k pull-down) | FUN_2011df28 | product v12: sampled in the 1 kHz IRQ, 20 ms debounce, EV_KEY MICPTT -> PTT(source mic) through the API lease; ignored until seen released after power-on | MIC8V (PWRS) | TX only via the RT-core API (txenable, lease) | SCH p81, RE | `/machine/pa ptt`; LV `/pa?ptt=1` |
| SEND jack | SENI P5_1 in (active high); TRAS P5_0 out (closes SEND) | FUN_20122428, 2012249c | Read SENI; keep TRAS low (diagnostics). Product fw 20261218v29: TRAS high while transmitting, SENI = PTT input (docs/API.md 24) | – | TRAS keys external amplifiers | SCH p80/88 | `/machine/pa send`; TRAS visible in `/machine/gpio nets` |
| KEY jack | SKYS AN4 (P1_12), DSHK AN5 (P1_13): <373 closed, ≥920 open | FUN_2008de40 | Show ADC values | 3R3V | – | SCH, RE | LV `/pa?key-dot=`, `key-dash=` |
| Mic UP/DN | MUDL AN6 (P1_14) windows 312–397 UP, 509–597 DN | FUN_2008dbf0 | Show ADC | 3R3V | – | RE | LV `/pa?mic-up=` |
| Main ADC | AN0 PHOTOL, AN1 IDL (PA current, 0.058 V + 0.667 V/A), AN2 FORL, AN3 REFL, AN4/5 key, AN6 MUDL, AN7 BTVIN (0.359·VBAT) | FUN_2011def0, 200b5478 | Read all eight | AVcc; sources partly PWRS | – | SCH p85/93, RE (TJ §2) | `/machine/adc anN`; t_adc |
| Rail switches | PWRS P7_15; UPWS P7_13; LCD_PWS P8_15; LCD_ON P6_7; SDPWS P11_3; PSVS P7_3; GPSPWS P11_1; WI_PWS P2_0; BTPWS P4_10; HIZS P10_4 | FUN_2011c458 / c7ac / c158 | Toggle one at a time, read back | – | PWRS powers the RF/PA 5 V; HIZS effect on the charger path is not understood — leave low | SCH p80, RE | `/machine/gpio nets`, `regs`; consumers gated (PM §6); test pinpower.py |
| Supply sense | DCIN P7_8 (active low), BTDET P5_9 (active low), VBUS P3_9 — all deep-standby wake sources | FUN_2011d5ec, 20078198 | Read levels | hold | – | SCH p80 | LV `/power_cfg?mode=&dc=&bat=&usb=` |
| Charger | BQ25703A (IC2 on PA-A) on RIIC1 0x6B; CHG_OK P9_0, PROCHOT P9_1 | FUN_2000c4f8.., 2000d5b0 | Read manufacturer/device ID and ADC registers only | hold | writes change charging; without a host, expect no charging | SCH p94, RE (UC §4d) | bq25703a.c |
| Fuel gauge / battery data | BAT_TX P8_12, BAT_RX P8_13: never enabled by stock, BAT_RX unconnected on the schematic. No gauge IC is documented | – | UNKNOWN | – | – | SCH (PM) | – |
| RTC | RX8130CE IC751 on RIIC1 0x32; /IRQ → P8_2 = IRQ0 | FUN_200e3fe4, 200e4334 | Read time; 1 Hz update IRQ | hold (assumed) | writing the time | SCH p85, RE | rx8803.c model |
| Accelerometer | KX123 as above | none | WHO_AM_I, COTR, XYZ, DRDY on P7_12 / IRQ4, tap/tilt | 3R3V (SM p85, checked 20261220: Vdd / IO Vdd through EP751, pull-ups R756 / R757, ADDR + nCS all on 3R3V, not on the hold rail H3R3V; 3R3V comes from the PA-A unit, p94 J101 pin 32 -> p80 J51 pin 9 - its regulator and any PWRS dependence not traced). Product fw 20261220v79: rtcore/accel.c, MOTION screen | – | SCH p85, RE "unused"; EMU | kx123.c `/machine/kx123` (accel, orientation, tap, motion, int1); test tools/tests/bm_kx123.py; example tools/baremetal/main.c |
| GPS | module on SCIF2 (P4_14 TxD2, P4_15 RxD2, fn7); PSC P11_0, GPSPWS P11_1, GPS_RST P11_2. Module IC181 GSU-141A (SM p78, checked 20261220) | FUN_20123714, 20123cc0; init @GSTP, @GVI, @GSOP… | Power up, @GVI version, count NMEA | GPSPWS | – | SCH p87, RE (FI) | `/machine/gps`; LV `/gps?fix=&lat=&lon=&alt=&sats=` |
| WLAN | CC3120MOD IC1101 on RSPI1 (P4_4..7 fn2); WI_PWS P2_0, WI_NHIB P2_1, WI_NRESET P2_4, WI_IRQ P2_5 (GIC 445); module flash bus WI_FL_* P8_3..6 (RSPI2, unused) | FUN_2024ee5c, 20251824 | Power up, wait for init-complete event, read version; no radio | WI_PWS | 2.4 GHz emission if started | SCH p87, RE | cc3120.c `/machine/cc3120`; RSPI2 path not modelled |
| Bluetooth | HRM1016 IC1131 on SCIF4 (P7_1/P7_2), frames `FE F1 .. FD`; BTPWS P4_10, BTRST P4_11, BTPTT P5_6, CPU_DEMP P5_7, BT_DEMP P5_8 | FUN_20010ae8, 200148a4 | Power up, version query | BTPWS | emission | SCH p87, RE | bt_hrm1016.c; TCP 50710–50712 |
| FPGA config | IC521 10CL025 passive serial from IC553 IS25LP016D on RSPI4 (P4_0..3 fn7); nCONFIG P2_2, nSTATUS P2_3, CONF_DONE P2_7, SCEN P1_7 | FUN_2011d1d4 | IC553 JEDEC ID; configure and watch CONF_DONE | PWRS | with PWRS on, the PA is kept dark only by RESL low, DAC strobes idle and SCTXS low | SCH p83, RE; EMU | fake_fpga.c handshake; open705 probes fpga_cfg |
| IF-DSP | ADSP-21478 IC202: RSPI3 (P3_0..3 fn8), HSK0 P7_6, HSK1 P7_7, DRESD P7_5; audio SSIF0 (P2_8..11), DCX_LAN P2_6, DCX_FMT P7_10. Clock comes from the FPGA | FUN_2011d3e0, 20119304, 201196a0 | Boot, read identity words | PWRS + FPGA | it drives the T/R switch lines TXFS/RXATTS | SCH p81, RE; EMU | mock by default, real program with `RZA1H_IFDSP=sharc`; probes dsp_boot |
| DV-DSP | TMS320C5517 IC602: RSPI0 (P2_12..15 fn2), DSP_REQ P3_8, DSP_DEMP P3_7, DRESDD P4_8 (input = released), DSP_PD P7_14 (INT0 + GP16, no power switch; own program since 20261219v02: docs/DVDSP.md) | FUN_2011d328, 20200368 | Version frame | PWRS + FPGA | – | SCH p84, RE | `/machine/dvdsp`; `RZA1H_DVDSP=c55` |
| Audio | Codecs AK4951 IC251/IC301, amp TPA0211, AFOS enable — all controlled by the IF-DSP only; main sends SSIF0 play data and DSP words (beep = opcode 0x44) | FUN_200ff40c | Beep / tone via the DSP | PWRS + FPGA + DSP | – | SCH p81 (RX §1) | TCP 50707 audio chardev; LV `/audio`; probes audio_tone |
| Reference trim | REFV P8_14 PWM1G (alt. function 6) → R411 18k / R412 100k / R413 47k → VCONT of X411 (TCXO 64.512 MHz, VCC REF3R3V = PWRS rail) | FUN_2011b394 (power-on), FUN_2011b458 (on change) | Set as stock whenever PWRS rises (20261220v78, `main/drivers/refosc.c`): PWM ch1 512 counts, duty = cal block +0x118 (ROM default 255); released before PWRS drops | PWRS | a wrong duty detunes the reference (~18 ppb/step, measured 2026-12-20 +-30 %: stock duty 252 leaves ~-0.3 ppm, `ref off` -> stock +4.2 ppm) | SCH p82, RE | `/machine/adjhw`; emu `models/timers.py Pwm` |
| V/UHF PLL | LMX2571 is on the sub; main only reads UNLK P0_4 (high = locked) | FUN_2011e804 | Read UNLK | PWRS | – | SCH p90 | `/machine/synth locked`, `force-unlock` |
| RF/PA serial bus | MDAT P6_0, MCK P6_1; RFSTB P6_2 (5×74HC4094: band filters, preamp, attenuator), PASTB P6_5 (3×4094: latching LPF relays, HTX, HF_VU), DMSTB P6_3 (IC111 DAC: POCV, DRIV, ICCV, MICBS), DPSTB P6_6 (IC131 DAC: FIDV/DIDV bias, VUT1V/2V, TRAPV), RESL P10_6 (output enable + DAC reset); RXS/VRXS/URXS P3_13..15 | FUN_2011ebbc, 2011ec88, 2011f254, 2011f58c, 2011f2fc, 201224c4 | Receive-only patterns (RX §5.2); relay click test with the reset pattern | PWRS | Never strobe DPSTB/DMSTB with non-zero bias or power; never the HTX set coil; keep RESL low unless needed | SCH p89–94, RE; EMU | `/machine/rfbus rf|pa|dac|filters` |
| TX chain | SCTXS P4_9 (TX request to sub), TRAS, DAC values, IF-DSP TX | FUN_2012269c / 201224c4 | **None: keep off.** Assert SCTXS = 0 and read it back | – | The final drain supply (Q945) is live whenever DC or battery is present, independent of PWRS | SCH p93/94 (DF §4) | `/machine/pa tx`, `po-mw`, `sub-txs` should all stay 0 |
| Protections | No SWR or over-current check in main firmware (analogue loops); Vd, battery and THML limits are in software; TX inhibit ≥25 MHz when UNLK | FUN_200625a8, 2000e428 | Display VDL / THML / IDL | – | – | RE (TJ §3.3) | PA model |
| Tuner jack | TCON P1_6 in, ESTA P4_12 out (active low), EKEY P4_13 in; SCIF1 on P4_12/13 (fn7) for AH-705 | FUN_2010b3dc, 2010b544 | Read TCON/EKEY; leave ESTA idle high | – | a tune start asks for carrier | SCH p80 | LV `/pa?tuner-type=ah705|ah4`, `tuner=` |
| SP jack detect | on the sub (PC14) | – | via sub report | – | – | SCH | LV `/pa?ext-speaker=` |
| Debug | JTAG pads (MTRST/MTCK/MTMS/MTDI/MTDO); SCIF0 is not wired on the board | – | – | – | – | SCH (PM §2, CF §4) | SCIF0 = `-serial` console (emulator only); gdb stub |
| CI-V / REMOTE jack | none on the board; CI-V goes over USB CDC, BT and WLAN | – | – | – | – | CF §4 | TCP 50705 |
| Fan | no evidence in any source | – | – | – | – | none | – |

## 2. Table B — sub CPU (IC901 STM32L051R8H6, TFBGA64)

General facts (SC, PM §3, PR §2.1):
- Powered from H3R3V, a hold rail: it is alive whenever DC or battery is present.
- Clock is HSI16; there is no crystal.
- Stock image is 64 KiB: boot block 0x08000000–0x08000F54 (reset 0x08000E71, strings "0.00-000", "ICOM4075S"), a word at 0x1FFC, application 0x08002000–0x08004E64 ("1.20-E00"). The vectors point at stubs at 0x08002001 onwards. Checked directly in a local dump of the stock sub-CPU flash (not published).
- Peripherals used: SPI1, USART1 (synchronous), ADC1 + DMA1, TIM2, TIM6, TIM21, TIM22, EXTI. What TIM6/21/22 each do is UNKNOWN.

| Function | Pins | Stock behaviour (flash address) | Safe diagnostic | Needs | Hazard | Evid. | QEMU `/machine/sub` |
|---|---|---|---|---|---|---|---|
| Link to main | PB3 SCK, PB5 MOSI, PB4 MISO (AF0 SPI1 slave, CPOL 1, CPHA 1, LSB first); PC13 SCTRG (EXTI13 falling); PB7 SCACK; PB6 SCTXS in; NRST = SCRES | 0x08003A20, 0x08003F48, 0x08004074 | echo / identity | – | – | SCH p85/86, RE, EMU | real code executed; `RZA1H_DEBUG=subspi`, `sublink` |
| Front keys | KI0 PA0 (IN0), KI1 PA1 (IN1), KI2 PC4 (IN14), KI3 PC5 (IN15), 6.8k pull-ups; decode v = ADC>>2 against 8 thresholds; XFC PC15 active low | 0x08004714 | Raw ladder values + decoded keys | ladder pull-ups are on 3R3V (PWRS) | – | SCH p78/86, RE | `key-<name>`, `adc-ch0/1/14/15`; LV `/btn?name=&down=` or `&ms=` |
| Backlight | PA15 AF5 TIM2_CH1 → TPS61160 CTRL; 38.5 kHz, duty = level/416, level 0..100 | 0x080049C6 | Ramp 0→100 | LCD_PWS | – | SCH, RE | `backlight` (‰) |
| RX/TX LEDs | PA11 RDS green, PA12 TDS red | 0x0800435E / 6C | Blink | – | – | SCH | `led-state` |
| TX supply switches | PC6 TXS, PC7 VTXS, PC8 UTXS (pulled down); rise only in mode 0 with a TX command and SCTXS high | 0x080035AC, 0x0800361E | **Hold low; read back ODR** | – | keys the PA supply | SCH p86/93, RE | `/machine/pa sub-txs` |
| V/UHF PLL | PC9 PCK, PC10 PDAT, PC11 PLSTB, PC12 RESPL (CE): LMX2571, 24-bit words; used ≥25 MHz, LO = floor(f/1 MHz)·1 MHz + 39.35 MHz | 0x08003064 | Write registers, check lock via main UNLK | PWRS | an LO alone is harmless | SCH p90, RE | `/machine/synth`; `RZA1H_DEBUG=lmx2571` |
| Tuning word to FPGA | PA8 FP_CLK, PA9 FP_TXD (AF4 USART1 sync, BRR 0x10), PA10 FP_STB; 4-byte big-endian word, bits 29..0 = Hz | 0x080025EA, 0x0800285C | Send a receive frequency | PWRS + FPGA | – | SCH p83, RE (FS §5) | `RZA1H_DEBUG=fplink` |
| ADC metering | IN4 PA4 VIN (330k/68k), IN5 PA5 TEMP (NTC, powered by PB2 TEMP_PWS), IN6 PA6 ALCL, IN7 PA7 BTSENC, IN8 PB0 VDL, IN9 PB1 THML | DMA scan | Read and print all | TEMP needs PB2 high; ALCL/VDL/THML sources need PWRS | – | SCH p86; scalings partly hypothetical (SC) | `adc-chN`, `adc-state` |
| Region diode matrix | PB8..15 IMS0..7 out, PC0..2 IMR0..2 in (100k pull-downs) | 0x08004A50 | Scan, print 3 bytes | – | – | SCH, RE | `RZA1H_SUB_REGION` |
| SP jack detect | PC14 EXTSPK, high = plug | 0x08004286 | Read | – | – | SCH | `/machine/pa ext-speaker` |
| BT module lines | PH0 BT_TEST, PH1 BTHOP (stock drives low) | 0x08004386 / 94 | Leave low | – | effect on the module UNKNOWN | SCH p87 | `nets` |
| Service connector | PA2 SUBTXD, PA3 SUBRXD (USART2), PA13/14 SWD, BOOT0 (100k to GND) on CP901; PD2 → pad CP903 (read 16× at 0x080042E6, purpose UNKNOWN) | USART2 unused by stock | Debug console on USART2 | – | – | SCH | chardev `-global stm32l0-sub.usart2=<id>`; LV sub console |
| Power modes | Standby after reset: STOP mode, outputs low, woken by SCTRG | 0x0800220C, 0x08002350 | Enter and wake | – | – | RE (one analysis) | STOP modelled (m0-lowpower patch) |
| Internal flash / EEPROM | 64 KiB + 2 KiB data EEPROM at 0x08080000 (stock does not touch the flash controller in normal operation) | – | EEPROM write/read counter | – | – | RM0377 model | `RZA1H_SUB_FLASH`, `RZA1H_SUB_EEPROM`, `peek` |

No I2C device and no other sensor hangs on the sub: PB6..PB15 are GPIO and the I2C buses are empty (SP). PC3 is not bonded on this package.

Diagnostics available in QEMU: `/machine/sub nets`, `gpio-regs`, `gpio-access-log` (`RZA1H_SUB_GPIO_TRACE=1`), `pin`, `peek`, `reset-flags`. The sub can also run alone: `-M stm32l051-sub -kernel image.bin`.

## 3. Sub-CPU firmware programming path

**What the evidence shows**

- **The sub image is inside ICOM's E .dat.** Part "aux2" is 18,995 bytes LZSS → 65,536 bytes for flash 0x08000000. Part "aux1" is 939 bytes → 896 bytes of Thumb code for sub RAM 0x20000008 (entry 0x200002B1). J .dat files carry neither. Sources: 705/publish/IC705_DAT_FORMAT.md lines 29–41 and 104–112; 705/decoded_firmware/README.md.
- **A copy sits inside the main flash slot.** FUN_2006c1f4 tests a table at flash 0x18262000 (slot A) or +0x5F0000 (slot B), matching "embedded aux length table DAT 0x262064". Source: 705/notes_features/updater_rtc_pass4.txt.
- **Stock re-flashes the sub automatically.** FUN_2006c1f4 sets flag 0x203802D7 when the embedded table is non-zero, the reported first version differs from "1.20-E00", and the second differs from "0.00-000". FUN_2006c2bc (in the operate start-up path) then calls FUN_2006b78c. Source: 705/notes_qemu/CODEX_BOOT_PROGRESS.md lines 119–131.
- **The programmer runs entirely over the SCIF3 link** (decompilation in 705/notes_features/main_helpers_audit.txt, "FUNCTION 2006b78c"; literals 0xFEA2A2FB, "ICOM4075S", "0.00-000"):
  1. Send `FB A2 A2 FE`, wait for 0x55 ('U'). On timeout, send the 9 bytes "ICOM4075S" (apparently the entry when only the boot block answers) and retry.
  2. Send 0x00, expect 0x00. Send 0x55, expect 0xAA.
  3. Send one key byte derived from the 9 bytes at image[u16 at image+0x1FFC], expect 0xAA.
  4. Send "0.00-000" (8 bytes), expect 0xAA.
  5. Send a 2-byte big-endian length; both bytes are echoed.
  6. Send the aux1 stub, enciphered with the .dat autokey; expect 0xAA.
  7. Talk to the stub in 256-byte blocks, each acknowledged with 0xFB: command 8 over 0x0000–0x1FFF, command 0 over 0x0000–0x1FFF and then 0x2000–0xFFFF, a checksum over 0..0xFFFF, then a reset command.
  - Byte transport is FUN_2006b350 / 2006b4ac (send) and FUN_2006b4e8 (receive, one handshake per byte).
- **The stub has no validation.** No magic, CRC, region or version check; command 0 = program 256 bytes, 1 = additive checksum, 8 = read back, F = reset. Source: 705/notes_qemu/J_TX_CORRECTED.md lines 88–91.
- **Sub side:** `FB A2` is accepted in mode 0 only and enters 0x080007BC in the boot block (SC line 47; PR line 185).
- **No BOOT0 control from the main CPU.** BOOT0 has only R913 to GND and the CP901 pad. The main can pulse NRST (SCRES P10_7), but stock was never seen driving it (PM).
- **SWD works on a real unit:** the real-chip dump 705/private/705_EUR_sub_STM32_0x08000000.bin was read out that way, so read protection was not blocking on that radio.

**Verdict**

An own sub firmware can very probably be installed without a debugger, in two ways:
- (a) Own main-CPU code speaks the FUN_2006b78c protocol and uploads ICOM's aux1 stub.
- (b) Repack aux2 into a .dat or flash slot with a different reported version and let stock do it.

Three constraints follow:
- An own sub image should keep ICOM's boot block (0x0000–0x1FFF) and the `FB A2` / "ICOM4075S" entry, or the only way back is SWD at CP901.
- Any sub image that does not report "120E00" is overwritten by the stock main at its next start. This is also the legitimate way back to stock.
- This path has never been executed, on hardware or in emulation: the sub version never changed across 1.10–1.40.

**UNKNOWN**

- Whether the stub also rewrites the boot block (the state machine walks 0x0000–0x1FFF with commands 8 and 0; the compare helper FUN_2006b198 is not analysed).
- The exact key-byte derivation (FUN_2006b654) and the stub's block frame format (FUN_2006b01c).
- Which sub mode is needed before `FB A2`, and the timeouts.
- Behaviour after an interrupted update.
- Option bytes / read-protection level on other units.
- Whether the ST ROM bootloader is reachable (BOOT0 pad plus USART2 on PA2/PA3 would fit the ST USART2 bootloader, but nothing confirms it).
- One contradiction: CODEX_BOOT_PROGRESS says the second version is compared with "0.00-000", while the real sub reports "101E00" (FI line 186). Both hold if "0.00-000" only marks a boot-block-only state, but that is not verified.

**QEMU**

- The sub is not a behavioural model. stm32l0_sub.c runs the real 64 KiB image (boot block included) on a Cortex-M0+ core in its own address space, with RM0377-level peripherals including the flash controller (unlock keys, word / half-page program, page erase, option bytes) and persistence in `RZA1H_SUB_FLASH` (FI lines 272–279; SP).
- A main-driven reprogramming run should therefore work in principle, but it is untested: FI line 165 says "SUB CPU / WLAN / DSP parts not exercised". No test sends `FB A2`.
- Not modelled: the ST ROM bootloader, and BOOT0 high.
- Direct ways to load an own sub image in QEMU: `RZA1H_SUB_FW=<image>`, or the live page `/fw_upload` sub slot (raw binary or Intel HEX, tested by 705-qemu/tools/tests/fw_upload.py with fwup/sub_hello.c), console on `/fw_console?ch=sub`.

## 4. Sub ↔ main protocol (stock application)

**Physical layer** (PR §2.1; open705/probes/common/subcpu.c and subcpu.h; SC)
- SCIF3 at 0xE8008800, clock-synchronous, main is clock master: SCSMR 0x80, SCBRR 7 = 2 Mbit/s, LSB first.
- SCSCK P5_2 and SCRXD P5_4 are function 5 permanently. SCTXD P5_3 is function 5 only while sending; otherwise a GPIO output, idle high.
- SCTRG P7_11 is an output, idle high. SCACK P7_9 is an input.
- Stock uses DMAC1 ch7 for transmit and MTU2 ch4 TGRC (TCNT_4 + len·0x80) for the frame end; the probes poll instead.

**Main → sub transaction**
1. Wait for SCACK high (stock: 20 × 10 µs).
2. Drive SCTRG low. The sub's EXTI13 handler arms its receive DMA (buffer 0x2000015C) and pulls SCACK low (stock waits 200 µs polled, 16 ms with DMA).
3. Enable TE, send the bytes, wait for TEND.
4. Disable SCIF, SCTXD back to GPIO high, SCTRG high.

**Sub → main transaction**
1. The sub pulls SCRXD low (PB4 as GPIO) when a report is ready, only while SCTXD is high.
2. The main drives SCTXD low as GPIO ("go"), waits about 50 µs, then sets RE and clocks bytes in.
3. The sub shifts `FC <offset> <data…> FE` by DMA from 0x20000008.
4. After FE the main stops RE, flushes the FIFO and raises SCTXD; the sub sees the rising edge on PB5 (EXTI5).
- Stock polls PPR5 bit 4 with an MTU2 TGFB_0 timeout (FUN_201214f8, FUN_20120c20).

**Framing**
- Mode command: `FB cc cc FE`.
- Data: `FC <offset> <bytes> FE`. Any byte ≥ 0xFB is sent as `FF 0x` (low nibble; receiver restores 0xF0 | x).
- The sub reports changes only (dirty bits at 0x20000198).
- Several FC frames in one SCTRG transaction occur in stock (`fc 02 04 00 00 00 01 45 00 00 00 01 fe` + `fc 02 06 fe`); whether both are always parsed is an open question (PM §6).

**Mode commands**

| Frame | Effect | Note |
|---|---|---|
| (reset) | standby (mode 1): STOP, outputs low, frames stored but not applied | PR |
| `FB A4 A4 FE` | mode 2: backlight, key scan, reports; no TX gate, no PLL/FPGA handler | sent by stock in its start-up / standby path (FUN_20120bdc) |
| `FB A1 A1 FE` | mode 0: full operate, TX gate and PLL armed | sent by stock a few ms after PWRS (FUN_20120960(0) via FUN_20120b50) |
| `FB A3 A3 FE` | standby, command struct cleared | – |
| `FB A2 A2 FE` | updater (mode 0 only) | §3 |

Conflict to resolve before relying on it: SC calls A4 "mode 2 = operate" and A1 "mode 0", while PR says A1 is the operate mode and A4 has no TX gate. PR itself states this comes from one unverified analysis. After a mode frame, wait about 10 ms (the sub re-initialises with SCTRG masked).

**Command struct** (sub RAM 0x200001B0; written by `FC <offset>`)

| Offset | Meaning | Evidence |
|---|---|---|
| 0x00–0x01 | backlight level, big-endian, 0..100 (stock maximum) | FUN_20061bfc; sub 0x080049C6 |
| 0x02 | output bits: bit 0 PA11 RX LED, bit 1 PA12 TX LED, bit 2 PB2 TEMP_PWS, bits 3/4 PH0/PH1 BT lines | bit → port from sub 0x08004356 (705/docs/history/SUB_CPU_RE.md), ports → nets from PM §3 (0x0800435E..0x08004394). The same note's "PA/relay" reading is wrong. Exact bit ↔ pin within GPIOA and GPIOH is not verified |
| 0x03 | offset / split flags | SUB_CPU_RE |
| 0x04–0x05 | IF offset | SUB_CPU_RE |
| 0x06–0x0A | operating frequency, BCD; triggers PLL retune and FPGA tuning word in mode 0 | sub 0x08003DE0 |
| 0x0B | bits 0–1 TX request, bit 2 request status byte, bit 3 request key bytes | PR §2.2 |
| 0x0C | analog request mask; 0x3F = all six values | FUN_201214f8 |
| 0x0D | bit 0 PLL init, bit 1 identity request, bit 3 raw ladder values (stock never sets), bits 2/4/5 "band bits" (exact meaning UNKNOWN) | FUN_201211b4 |
| 0x0E–0x15 | key thresholds `E6 CC B9 8D 74 48 35 19` | FUN_201211b4 |
| 0x16–0x19 | UNKNOWN (stock's whole-struct frame carries 24+ data bytes) | SP line 73 |
| 0x1A | TX enable byte (sub 0x200001CA), read by the TX switch routine | PM §6 |

TXS/VTXS/UTXS rise only with all of: mode 0, 0x0D bit 0, a frequency in 0x06–0x0A, 0x0B bit 0, cmd+0x1A non-zero, and SCTXS high. A diagnostic sub firmware should simply never drive PC6–PC8.

**Report image** (0x36 bytes, sub builder 0x08003210; main copy at 0x204994E0+0x73)

| Offset | Content |
|---|---|
| 0x00–0x02 | region diode matrix rows |
| 0x03–0x0E | identity "120E00" + "101E00" |
| 0x0F–0x1E | 16 bytes, UNKNOWN |
| 0x1F–0x26 | raw KI0..KI3, each 2 bytes: (hi & 7) << 7 | (lo & 0x7F) of a 10-bit value |
| 0x27–0x32 | six analog values in the same packing: ALC, VDL, THML, BTSENC, VIN, TEMP |
| 0x33–0x34 | 16 keys, 1 = pressed. Bit order: PBT push, MULTI push, RIT, MENU, AF/RF push, CALL, VOX, FUNCTION, M.SCOPE, QUICK, EXIT, SPEECH, AUTOTUNE, SCAN, MPAD, XFC |
| 0x35 | bit 0 = EXTSPK level |

**Unknown on hardware:** clock polarity/phase and bit order of the real link, handshake latencies, behaviour after a frame broken off mid-way (PR §2.4 U1, U2, U9). The whole protocol has only run in emulation (QEMU with the real sub image, and the Python model open705/emu/uimodel/board.py).

## 5. Priorities and gaps

**First diagnostic firmware, in order (value × QEMU fidelity)**

1. Start-up, Power LED codes, POWER key, WDT, OSTM/MTU2 tick — hardware-proven base; all modelled.
2. Console and log: USB CDC (UPWS, VBUS sense) plus SD log. SCIF0 exists only in the emulator, so use it for QEMU output only.
3. QSPI flash ID and CRCs (read-only); SD card identify and FAT read/write.
4. LCD test picture (LCD_PWS, LCD_ON, VDC5), then touch raw values.
5. KX123: WHO_AM_I, XYZ, tilt/tap via IRQ4 — best-modelled new function; reference code in tools/baremetal/main.c and bm_kx123.py.
6. RIIC1 read-only: RTC time and 1 Hz IRQ0, BQ25703A IDs and ADC, MAX14656 ID. RIIC0 EEPROM read-only.
7. Main ADC AN0..AN7 and the supply-sense pins (DCIN, BTDET, VBUS, CHG_OK).
8. Sub link with the stock sub in mode 2 (A4): identity, backlight ramp, raw ladders, six analogs, EXTSPK. Then the own sub firmware (USART2 console, LEDs, ADC, matrix, backlight, PC6–8 held low), loaded in QEMU by `RZA1H_SUB_FW`.
9. Encoders and main dial, front keys (needs PWRS for the pull-ups) — first step with PWRS; use the stock idle pin set (RESL low, DAC strobes idle, SCTXS low; main/probes/common/rails.c).
10. GPS power-up and NMEA; WLAN/BT power-up and version only.
11. IC553 ID, FPGA configuration, DSP identity; later a beep and a receive-only RF bus pattern.
12. Last, and only after an independent second analysis: the main-driven sub reprogramming (§3).

**Never in a diagnostic:** SCTXS high, TRAS high, ESTA low, DPSTB/DMSTB writes with non-zero FIDV/DIDV/POCV/DRIV, the HTX set relay, `FB A1` combined with TX bits, HIZS, charger register writes, flash writes below 0x10000 or into cal_keep, EEPROM writes.

**No evidence at all**
- Fan or any thermal actuator.
- A fuel-gauge IC; the purpose of BAT_TX/BAT_RX.
- GPS module part number.
- SCEN's real function; the meaning of PSVS.
- Sub PD2/CP903 strap; effect of BT_TEST/BTHOP.
- Sub report bytes 0x0F–0x1E; command bytes 0x16–0x19.
- What TIM6/TIM21/TIM22 do in the sub.
- HIZS polarity and effect on the charger path.
- Charger behaviour with no host.
- The real KX123 WHO_AM_I and its supply rail.
- Which rail feeds the RTC, EEPROMs and charger I2C pull-ups ("hold" is assumed above).
- Any sensor other than KX123, BH1620 and the NTCs/detectors listed.
- MD_BOOT2 (P7_0) strap: 10k to H3R3V, purpose not analysed.
- Whether any of this has been observed on real hardware beyond the four items named at the top.
