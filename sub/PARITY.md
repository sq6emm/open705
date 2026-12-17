# Sub-CPU functional parity: ICOM application 1.20 (0x08002000..0x08004E64) vs open firmware 2.10

Source: `out/agent_tmp/sub_annot.dis` (static reading of ICOM's image; nothing here was run unless the
row says "compared": those are covered by `emu/test_stock_compare.py` / `emu/test_operate.py`). Ours:
`subfw/*.c`. Pin claims cite the service manual sub-CPU sheet, PDF page 86 (`tools/smview.sh`): word list
positions (pt) or the crops `p86 (245,350,110,110)` and `p86 (115,275,160,90)`; "not checked" otherwise.
Guesses are marked **guess**.

## ICOM RAM map used below (from the code)

| RAM | Meaning (writer / reader) |
|---|---|
| 0x200001B0, 22 bytes | command struct `cmd` (FC parser 0x08003A80; cleared at 0x0800229C, size 0x16) |
| 0x20000198, 24 bytes | decoded/pending copy `dec`: [0..1] backlight shadow, [3] = cmd 03, [4] u16 offset, [8] u32 frequency Hz, [12] TX bits 0/1 + pending 0x33-34 (bit 3) / 0x35 (bit 2), [13] pending analog slots, [14] pending identity (bit 1) / ladders (bit 3) + 0D bit 2 level, [15..22] thresholds. memset 0xFF at every (re)init 0x08002296 |
| 0x2000007C, 0x36 | live report image (keys, ladders, analogs, 0x35); 0x200000B4 = "new" image for change detection; both initialised by 0x08004D98 |
| 0x20000044, 0x36 | report send copy built by 0x08003210; 0x20000008 = escaped TX frame |
| 0x200000EC | ADC state: [0] TIM22 slot 1..10, [1] sequence done, [4..7] last key codes, +8 ten 10-bit results, +0x1C DMA buffer, +0x30 key word |
| 0x2000011E | TIM21 soft counters (0.5 ms tick); only +3 (1 ms count) is read (key-scan pacing 0x08004834) |
| 0x200001C8.. | PLL/FPGA state; 0x200001CA = "PLL started" flag (set 0x0800262C). HW_INVENTORY's "cmd+0x1A TX enable byte" is this internal flag, not a command byte |
| 0x2000022C | mode: 0 operate (A1), 1 standby, 2 panel (A4); 0x20000228 = leave-run flag |

## Parity table

| Function | ICOM (address, behaviour, evidence) | Ours | Status | Notes |
|---|---|---|---|---|
| Link frames in | EXTI13 0x080039EC flags edges; 0x08004018 arms SPI1 RX DMA ch2 for **34** bytes (0x080041C4), SCACK PB7 low; on SCTRG rise checks first byte FB/FC, last FE, no OVR, len > 2 | link.c rx_begin/rx_end/parse (63 bytes) | done | ours accepts 35..63-byte frames that ICOM drops; FD frames are ignored by ICOM |
| SPI1 RCC reset before transfer | 0x080039A0, called 0x08003FBA, 0x080041D6 | link.c spi_reset | done | |
| FC parser, struct size | 0x08003A80: offset > 0x15 -> whole frame ignored (0x08003A92); bytes landing above 0x15 skipped (0x08003AFC); FF-escape restored. Plain store (no OR). Side flags: writes to 02..0A set "re-evaluate" (0x2000022E bit 7), 0B..0D set "requests" (bit 2) | link.c parse (CMD_SIZE 22, request bits ORed until served) | done | command bytes / requests 0x16..0x19 **do not exist** in ICOM (struct = 22 bytes, memclr 0x0800229C). Diag README "UNKNOWN 0x16-0x19" can be closed |
| FB mode frames | 0x08004138: A1 from 2 -> leave run + restart; A1 from 1 -> run entry; A1 from 0 -> nothing. A4 from 0 -> restart; from 1 -> run entry; from 2 -> nothing. A3 from 0/2 -> leave run, standby. A2 only when mode = 0 -> 0x080007BC | main.c mode_change | partial | ours: no restart between A1/A4, full report on every mode frame, A2 in any mode (deliberate, PROTOCOL §3). See missing item 5 |
| Leave run / restart | 0x08004244: TIM2 reset+off (0x08004990), USART1 off (0x08002404), ADC/TIM22 off (0x080045AE), TIM21, TIM6 off; then 0x08002290: `dec`=FF, **cmd cleared**, report images re-init, GPIO re-init (all outputs low, PLL CE PC12 low) | main.c mode_change A3, board_run_leave | partial | ours clears cmd only on A3 |
| Run entry | 0x08002244: GPIO init (boot 0x080008F0), TIM21, TIM6, ADC+TIM22, TX state, matrix scan, band table, 0x2000022D/22F forced-report bits, then main loop 0x0800425C | board_run_enter | done | |
| Report 0x00..0x02 | region matrix 0x08004A50 (PB8..15 one-hot, PC0..2 read, debounced 10 equal reads) at every run (re)entry; copied by builder 0x0800321A | board.c matrix_scan | done (compared) | ours also rescans on A4 from mode 2 |
| Report 0x03..0x0E | builder writes constant "120E00101E00" | rep[3..14] = "O705D1200D01" | deliberately different | identity |
| Report 0x0F..0x1E | builder 0x0800328C memclr 16 bytes of the send copy: **always zero**. Nobody writes the live image there (0x08004D98 also zeroes +0x0F..+0x1E). Sent only as part of range 0x00..0x1E | rep[] zeros | done (compared) | close the diag README UNKNOWN: constant zeros |
| Report 0x1F..0x26 raw KI0..3 | written to live image every 4 ms by key scan 0x08004714 (10-bit, packing 0x080045F4: hi = v>>7 & 7, lo = v & 0x7F); sent on 0D bit 3 | keys_scan, pack(v12>>2) | done (compared) | |
| Report 0x27..0x32 analogs | on request 0C bit n: latest TIM22 result -> slot 0x27+2n (0x08003C58..0x08003D50): ALC ch6, VDL ch8, THML ch9, BTSENC ch7, VIN ch4, TEMP ch5 | analog_sample (converts on request) | done (compared) | ICOM value up to 10 ms old; same mapping |
| Report image initial values | 0x08004D98: all ten ladder/analog slots = `07 7F` (1023), keys 0, 0x35 bit 0 = 0; re-run at every (re)entry. First unasked report after entry is built before the first key scan, so it carries `07 7F` in 0x1F..0x32 (from code reading, not run) | main.c mode_change: slots 0x1F..0x32 = `07 7F` at every run-mode entry (2.10) | done | ladders are scanned before the first send in ours (idle ladders read 1023 anyway) |
| Report 0x33..0x34 keys | key word (0x2000011C) -> 0x33, bits 8..14 -> 0x34 (0x0800481C); 0x34 bit 7 = !PC15 (0x08004294); change -> report 0x33..0x34 | keys_scan, status_scan | done (compared) | PC15 = XFCK, PC14 = EXTSPK, crop p86 (115,275,160,90) |
| Report 0x35 | live byte = PC14 (bit 0) + **PD2 (bit 1)** (0x08004302..0x0800431E); any change (either bit) triggers a report; builder sends only bit 0 (0x080032D2) | status_scan (PC14 only) | partial | PD2 -> pad CP903, crop p86 (115,275,160,90); PD2 pull-up (GPIOD PUPDR 0x10). item 8 |
| Report range / sending | range table 0x080034FC chosen by pending bits (0x08003300); sender 0x080033C4 each loop when link idle; offer 0x08003F48 waits **without timeout** for SCTXD low (loop 0x08003F82), gives up only if SCTRG falls; pending bits cleared on success (0x08003448), else retried | main.c transmit, link_send (100 ms timeout) | done | ours does not block the loop (deliberate) |
| Unasked reports | only on change (keys/XFC, 0x35) and a full image (dec = FF) at run (re)entry. No periodic report | pend on change; full image on every mode frame; FD 35 periodic | partial | same-mode FB frame: ICOM sends nothing (item 5) |
| Backlight 00..01 | 0x080049C6: when cmd 00..01 != shadow: TIM2 CCR1 = level, level >= 415 -> 416 (0x080049B6). TIM2 init in boot block 0x08000A58 (ARR 415). No ramp, no dimming on the sub | outputs_apply, backlight_set | done (compared) | BKLV = PA15, crop p86 (115,275,160,90). Ramp/dimming is the main CPU's job |
| Outputs 02 (LEDs, TEMP_PWS, BT lines) | 0x08004356..0x08004396 each loop: bit0 PA11, bit1 PA12, bit2 PB2, bit3 PH0, bit4 PH1 | outputs_apply | done (compared) | PA11 RDS, PA12 TDS, PH0 BT_TEST, PH1 BTHOP: crops p86; PB2 (G5) -> R908 22R -> TEMP_PWS -> Q921 gate, p86 crops (270,120,260,200) and (420,560,260,140): not fed = TEMP full scale (1023). A3 clears the struct in both (emulator: after A3+A4 PB2 low, backlight 0). Ours adds FD 04 blink override |
| 03..05 offset | 0x08003E3A: dec[3] = cmd 03, dec[4] = 04..05 as 4 BCD digits (0x080048CC, 0..9999). 0x08002502: tuning word += / -= offset (bit 2 = subtract) when RX and 03 bit 0, or when 0B bit 0 or 1 set and 03 bit 1. FPGA word only, LO unchanged. Also TX-band frequency 0x200001D8 (0x08003E4A) | op.c with_offset (2.10) | done (compared: test_operate.StockParity) | |
| 06..0A frequency | BCD -> Hz 0x0800490C; 0x0800247A: < 25 MHz word = f, else LO = f - f mod 1 MHz + 39.35 MHz (0x080028D8 registers), word = f mod 1 MHz + 25.162 MHz; resend on any change of f, TX bits, 03, 04..05 | op.c op_poll/op_tune | done (compared) | needs PLL started (0x08002700) |
| 0B bit 0/1 TX bits | dec[12] bits 0/1 (0x08003E14); change -> retune (0x08003C16). Bit 1: only effect found = selects the TX offset path (**guess**: XIT-like) | op.c: bits 0 and 1 select the offset rule and retune (2.10); neither opens a gate | done (compared) | TX: guarded, not opened by stock frames |
| 0B bit 2 / 3 | status (0x35) / keys (0x33..0x34) request, cleared in cmd (0x08003C1E..0x08003C56) | requests_serve | done (compared) | |
| 0C bits 0..5 | one conversion value each (above), cleared | requests_serve | done (compared) | |
| 0D bit 0 | 0x08003D52: **one-shot**: every processed write with bit 0 = 1 sets 0x2000022E bits 6/7 and clears the bit in cmd -> PLL start 0x08002582 (gates off, USART1 re-init 0x080025AA, PLSTB output, CE, table 0x08002F54, powered down) in mode 0; in mode 2 the request waits and is lost at the next restart | op.c: one-shot request (link.c keeps it until op_poll takes it), restart as ICOM (RESET = R0 shadow | 0x2000; known frequency: stays up, regs + calibration) (2.10) | done (compared) | requests left from the mode before are dropped at a mode change |
| 0D bit 1 / 3 | identity range / raw ladders, cleared | requests_serve | done (compared) | |
| 0D bit 2 | level bit (not cleared): change -> dec[14] bit 2, 0x2000022E bit 5 -> 0x080026A2: PLL power-down (0x08002BD8(0)) if bit 2 set **or** f < 25 MHz, else power-up. Cleared in cmd/dec at PLL start (0x08002592). Also blocks TX >= 25 MHz (0x08003650) | op.c op_poll (2.10) | done (compared) | the TX block at 25 MHz and above is ICOM's transmit logic: TX guarded |
| 0D bit 4 | one-shot (0x08003DD0 -> 0x2000022E bit 1) -> 0x080027B2: if PLL powered up, rewrite all LMX2571 registers from the shadow (0x08002CC0) then R0 (0x08002BBC) | op.c pll_rewrite (2.10) | done (compared) | |
| 0D bit 5 | one-shot (0x08003DEC -> 0x2000022E bit 0) -> 0x080027F0: resend the current FPGA tuning word (0x0800244C) | op.c op_poll (2.10) | done (compared) | |
| 0E..15 key thresholds | copied to dec[15..22] every scan (0x08004756); **no default**: all zero (after any restart) -> every ladder decodes "no key" | stock set used when 0E = 0 | deliberately different? | item 7 |
| Key ladders KI0..3 | ADC ch 0, 1, 14, 15 every 4 ms (TIM22 even slots), decode every 4 ms (TIM21 count >= 4, 0x08004834): x = v10 >> 2; >= t0 none; >= t2 code 4 (max t1); >= t4 3 (t3); >= t6 2 (t5); else 1 (t7); above max = between keys; accepted after 2 equal codes; masks/values table 0x08004878 | keys_scan | done (compared) | KI pins not checked |
| XFC PC15 / EXTSPK PC14 | read every main-loop pass (0x0800429A, 0x08004314), not debounced | status_scan every 4 ms | done | crop p86 (115,275,160,90) |
| PWR key | not on the sub (no code reads a power key; pins PH0/PH1 are BT lines) | - | n/a | POWER is a main-CPU pin (HW_INVENTORY) |
| ADC setup | 0x08004472: SMPR = 4, CFGR1 RES = 10 bit + DMAEN, EOS interrupt (IRQ 12), DMA ch1 x10. TIM22 PSC 15 ARR 1999 = 2 ms; ISR 0x0800467E: slot 10 CHSELR 0xC3F3 (all ten), slot 5 0x3F0 (analogs), slots 2/4/6/8 0xC003 (ladders), odd slots none; EOS ISR 0x08004602 copies. No averaging/filtering | board.c adc_on/adc_read: 12 bit single conversions on demand, >> 2 | done (different method) | each analog refreshed every 10 ms in ICOM. VDL PB0, TEMP PA5 (p86 words y 297/302); other ADC pins not checked |
| TIM6 | 0x080037C6: PSC 15, ARR 199 = 200 us; 0x0800382E polls UIF, 0x0800381A restarts. Only use: waits between LMX2571 steps | delay_us | done | |
| TIM21 | 0x080036B4: PSC 15, ARR 499 = 0.5 ms IRQ 20; ISR 0x0800373E keeps 1/2/4/10/100 ms counters; only the 1 ms counter is read (key-scan pacing) | SysTick 1 ms | done | other counters dead |
| TIM22 | ADC scan trigger (above) | - | done | |
| PLL LMX2571 | start table 0x08002F54/0x08002CC0, power 0x08002BD8, LO regs 0x080028D8 + table 0x080029F8, bit-bang 0x08002AD8/0x0800304C on PC9..PC12 | op.c, board.c | done (compared) | PCK PC9, PDAT PC10, PLSTB PC11, RESPL PC12: crops p86 |
| FPGA word (FP_CLK/TXD/STB) | USART1 sync 2 Mbit/s, TXE/TC interrupt IRQ 27 (0x0800285C); strobe PA10 set in TC ISR, cleared next main-loop pass (0x08002822) | board.c fpga_word (polled, 2 us strobe) | done (compared) | PA8/PA9/PA10 = FP_CLK/FP_TXD/FP_STB: crop p86. ICOM's extra zero word at start: PROTOCOL §9 |
| TX gates TXS/VTXS/UTXS | 0x0800361E/0x080035AC: open when mode 0, PLL started, 0B bit 0, SCTXS PB6 high and not (f >= 25 MHz and 0D bit 2); band 0x08004938 (< 74.8 MHz TXS, < 400 MHz +VTXS, else +UTXS); 0x0800498C (in-band check) always returns 0 | diag.c FD 20/21/30/31 only | deliberately not | **TX: guarded, not to be opened by stock frames.** PC6/7/8 = TXS/VTXS/UTXS (p86 words y 292/327/322) |
| Band-edge table | 0x08004A24 copies 0x08004CB0 (1.6, 26, 28, 30, 50, 54, 144, 146, 430, 440 MHz) to 0x20000130; never read | - | n/a | dead code |
| Standby / STOP | 0x08004E0C: PWR_CR LPSDSR, SLEEPDEEP, WFI; only wake source EXTI13 falling (SCTRG, EXTICR4 = port C, NVIC IRQ 7 only). FC frames stored in standby, requests not served; sleeps again after each frame | main.c standby_sleep | done (compared) | no RTC, LPTIM, IWDG |
| Faults | HardFault 0x080035A4 = endless loop; other vectors return (0x0800440E) | Fault_Handler -> updater | deliberately different | |
| USART2, EEPROM, flash, RTC, IWDG, I2C | not touched by the application (no address in the image); PA2 driven low as GPIO | console USART2, FD 06/02 EEPROM | ours extra | |

## Missing items, ranked for normal receive / housekeeping

Each item: ICOM behaviour, then a test for `emu/test_stock_compare.py` style (same frames to both images).

1. **Offset bytes 03..05 on the tuning word.** dec[3] = cmd[3], off = BCD(04,05) 0..9999 (0x080048CC).
   In 0x0800247A after the word w is computed (0x08002502..0x08002530): `tx = 0B bit0 | 0B bit1`;
   apply if (tx && 03 bit1) || (!tx && 03 bit0); w = 03 bit2 ? w - off : w + off. LO unchanged. Any change
   of 03, 04..05 or the TX bits re-sends the word. Test: A1, `FC 0D 01`, `FC 03 01 12 34 00 07 07 40 00 00`
   (7.074 MHz): FPGA word 7 075 234; with 03 = 05: 7 072 766; 03 = 02 and TX bit 0: offset only with the
   TX bit. (The TX bit itself must still open no gate here.)
2. **0D bit 0 is one-shot.** 0x08003D52 clears it in cmd after setting the request; every processed frame
   that writes 0D with bit 0 = 1 restarts the PLL (0x08002582..0x08002698: gates recomputed off, USART1
   re-initialised, CE, reset, table, powered down) in mode 0. Requests made in mode 2 are not executed and
   are discarded by the next restart. Test: A1, `FC 0D 01` twice -> two start sequences (PLL word count
   x2); `FC 0D 02` -> none.
3. **0D bit 2 = PLL power-down request (level).** On change: power-down via R23/R0 (0x08002BD8(0)) if
   bit 2 = 1 or f < 25 MHz, else power-up; only after PLL start; bit 2 is cleared in cmd and dec at each PLL
   start. Test: A1, start, 145 MHz, then `FC 0D 04` -> R23 = 0304, R0 = 1042; `FC 0D 00` -> 0344/0042.
4. **0D bit 4 / bit 5 (one-shot, mode 0, after PLL start).** Bit 4: if the PLL is powered up, rewrite every
   register from the shadow in the order of 0x08002CC0 (R60, R58, R53, R47, R46, R42..R39, R35, R34, R33..R25,
   R24, R23..R17, R16..R9, R8..R6, R5..R1) then R0 = shadow 0x20000200. Bit 5: resend the last tuning word.
   Test: compare the PLL / FPGA serial words after `FC 0D 11` and `FC 0D 21`.
5. **Mode-frame semantics (0x08004138).** A1 in mode 2 or A4 in mode 0: leave run (TIM2 off -> backlight
   dark, outputs low, PLL CE low, ADC/timers off), cmd struct cleared, report images re-initialised, run
   re-entered (matrix scan, full report). Same-mode A1/A4: no effect, no report. A2 outside mode 0:
   ignored (ours: deliberate updater entry; keep, but document). Test: A4, backlight 100, `FC 02 01`, A1 ->
   ICOM CCR1 0 and PA11 low; then A1 again -> no frame.
6. **Report image initial contents.** 0x08004D98 at every (re)entry: slots 0x1F..0x32 = `07 7F`, 0x33/0x34
   = 0. First unasked report after entry has `07 7F` in ladders and analogs (keys scanned later; analogs
   only on request). Test: compare bytes 0x1F..0x32 of the first report after A1 and after A1->A4.
7. **Thresholds 0E..15 all zero -> no key decoded** (0x08004756 copies them every scan; ours substitutes
   the stock set). Decide: keep ours (main firmwares send the set) or match. Test: no thresholds, press a
   ladder key -> ICOM key word 0.
8. **0x35 bit 1 = PD2 (CP903 pad, pull-up).** Change of PD2 triggers a 0x35 report whose sent value is
   still bit 0 only. Test: toggle PD2 in the model -> one `FC 35 xx` from ICOM.
9. Minor link limits: RX DMA 34 bytes (longer frames dropped by ICOM); report offer without timeout (keep
   ours). TX gate logic of 0x0800361E: **TX: guarded, not to be opened by stock frames.**

## Added in 2.10 (after this inventory)

| Function | ICOM | Ours | Status | Notes |
|---|---|---|---|---|
| FP_STB pulse (PA10) | high from the USART1 TC interrupt (0x0800289A) to the next main-loop pass (0x08002834): ~30 us in emulation | board.c fpga_word: 40 us (2.00: 2 us) | done (test_operate.ReceiveLines) | every other sub-driven line identical to ICOM for receive at 0.475 .. 433 MHz (same test). The RF front end (IC152..IC156) is loaded by the MAIN CPU (RFSTB/MCK/MDAT/RESL, p85 -> J161 -> p89) |
| TEMP divider | byte 02 bit 2 only; not fed = full scale | same | done | emulator models the divider (unfed 4095, RC settle); main/diag/m_power.c re-feeds on full scale |
| Watchdogs | none (HardFault = endless loop) | IWDG from the first run mode, link watchdog, reset-to-updater (PROTOCOL §10) | ours extra | test_safety |

Items 1-4 and 6 of the list above are implemented (2.10); 5, 7, 8, 9 stay as described (PROTOCOL §9).
