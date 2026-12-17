# Module m_boot: IC553 backup, FPGA / IF-DSP boot from the SD card, discovery read-out

Files: `m_boot.c` (commands, files, guards), `main/drivers/dspfpga.c` (pin side; until M1.2 `m_boot_glue.h` inside `t_dsp.c`), `main/drivers/bootimg.c` (CRC, allow-list look-up, the no-ICOM rule), `m_boot.h`.
Tests: `emu/diag/test_m_boot.py` (suite `diag-m_boot`), models in `emu/diag/bootrig.py`.
State 2026-12-08: **emulator only. None of these commands has run on a radio.**

Tags: [SM] read on a crop of the service manual (`tools/smview.sh crop <page> x y w h`), [D] data-sheet fact as
checked in `fpga/DATASHEET_CHECK.md`, [A] assumption that only the radio can settle, [E] shown in emulation.

## 1. Rules

- **IC553 is never written.** The only opcodes this image can send through RSPI4 are READ 03 and RDID 9F
  (`df_flash_begin()` refuses every other). The one place where the flash is selected without a READ is the
  bit-banged IF-DSP boot (section 4): its data input is held low there, so it decodes opcode 00. The test suite
  checks after every test that the flash model saw only 03 / 9F on RSPI4 and only 00 on the bit-banged bus.
- **Sources are RAM only.** `fpga load` / `dsp load` change where the next bring-up takes its image from, until
  `... load icom` or a restart. A restart of the image (or of the radio) always boots ICOM's images from IC553.
- **SD card only with PWRS off** (SD transfers outlast the 131 ms watchdog period that guards PWRS): files are read
  into RAM first, results written after the rails went off.
- No word to the sub-CPU, no transmit word, SCTXS / RESL / strobes untouched (the rails are taken through
  `rails_get()`, the stock idle pin set).

## 2. Commands

| Command | What it does |
|---|---|
| `ic553 backup` | PWRS on, FPGA held in reset by nCONFIG low, both DSPs in reset; JEDEC id; the whole flash READ twice at 16 Mbit/s (first pass into RAM, second for its CRC); rails off; written as `\DIAG\IC553.TMP`, read back, then renamed to `IC553.BIN` (an earlier `IC553.BIN` becomes `IC553.OLD`: a backup is never truncated). Prints size, CRC-32, MD5. No file when the bus is dead or the passes differ; a file that reads back differently stays `.TMP` |
| `ic553 extract` | `\DIAG\IC553.BIN` (must be 2 097 152 bytes) -> four files, nothing on the radio is switched |
| `fpga load <file> [LOAD-OWN-IMAGE]` | .rbf from the card into RAM, format check, CRC against the built-in list, then a trial configuration (passive serial from RAM, CONF_DONE, FPGA back to reset, rails off). On success it stays the FPGA boot source of every later bring-up (`run fpga`, `run ifdsp`, `ifdsp on`, audio ...) |
| `fpga load icom`, `fpga status` | source = IC553 0x180008 again / show the source |
| `dsp load <file> [addr] [LOAD-OWN-IMAGE]` | boot stream from offset `addr` of the file (default 0, at most 0x3FFF8 bytes, trailing ff dropped), format check, CRC against the list, then a trial boot: FPGA from its current source, stream bit-banged from RAM with the HSK0 / HSK1 rules of the stock loader, boot select 2, the six identity words; everything back to reset, rails off. On success it stays the IF-DSP boot source. A second word that is neither a number (decimal or `0x..`) nor `LOAD-OWN-IMAGE` is refused: "addr ... is not a number" (until 2026-12-08 it was taken as a wrong confirmation word and the file loaded from offset 0) |
| `dsp load icom`, `dsp status` | source = IC553 0x040008 again / show the source (and a kept program) |
| `dsp load <file> [addr] [LOAD-OWN-IMAGE] keep`, `dsp pins <ms>`, `dsp word <hex>`, `dsp release` | keep a program the SHARC took but that did not start, look at HSK0 / HSK1, send one receive word; section 4a |
| `fpga disc <file> [version=<word>] [LOAD-OWN-IMAGE]` | discovery bitstream (section 5) |

File names: `\DIAG\X`, `/DIAG/X` or a bare name (taken in `\DIAG`).

Refusals (printed, nothing switched): transmitter group armed; transmit module not idle; PWRS on (receiver,
receive path, audio: `ifdsp off`, `rfoff` first); no card; file missing; format check; CRC not in the list and
the confirmation word `LOAD-OWN-IMAGE` missing. `ic553 backup` has the same guards (armed, transmit, PWRS, card).
`fpga disc` refuses ICOM's own bitstream outright: on it P3_0..2 are the live command port. Two checks: the CRC of
the built-in list (no rails), and then, inside the PWRS session before anything is configured, IC553 region 3 itself
(section 5, step 2a) - so the refusal also holds on a radio whose IC553 has another FPGA version.

The other way round: **the transmitter never runs behind a source from the SD card.** While `fpga load` or
`dsp load` has an image in RAM (also ICOM's own one, loaded from a file), the transmit module refuses to start
(m_tx.c, before the sub-CPU leaves mode 2: also when it would take over a receiver started from such a source),
and its IF-DSP bring-up `m_tx_dsp_boot()` refuses before PWRS. `fpga load icom` / `dsp load icom` first.
(ECC review 2026-12-08, finding HIGH 1; test `tx_boot_refuses_ram`.)

A failed trial (nSTATUS, no CONF_DONE, no boot, no identity) puts the source back to IC553.

### Files of `ic553 extract`

| File | Content | Loadable |
|---|---|---|
| `\DIAG\DV_I.BIN` | region 0, 0x000000 + 0x40000, as stored | no (the C5517 loads itself) |
| `\DIAG\SHARC_I.LDR` | region 1 from 0x040008 (behind the 8-digit tag) to its last byte that is not ff, rounded up to 4 | `dsp load SHARC_I.LDR` |
| `\DIAG\DATA_I.BIN` | region 2, 0x080000 + 0x100000, as stored | no (read by the running SHARC from IC553) |
| `\DIAG\FPGA_I.RBF` | region 3 from 0x180008 to its last byte that is not ff, **every byte bit-reversed** = the order of a Quartus .rbf (LSB first on the wire) | `fpga load FPGA_I.RBF` |

Own bitstreams proven on the radio also load with `fpga load` without the word (list `allow_own`, never used by
`fpga disc` or `ic553 extract`): open705 fpga r9, `OWN10.RBF` 358 482 bytes CRC-32 `20d6ee67` (VERSION 46440908), and r8,
`OWN9.RBF` 359 465 bytes `1364aedf` (2026-12-08; module RADIO's autostart takes them without `fpgacrc=`). `fpga opt`
decodes the A8 gain code (bits 11..10) as gain = code XOR 1 for r9 (00 = x2 default, 11 = x4) and as XOR 2 for older
images (00 = x4). The decode is keyed on the CRC of the loaded bitstream; for an unknown CRC both meanings are printed. Also r10 `OWN11.RBF` 08fdcffd and r11 0d3e9980 (368 116 bytes, VERSION 46440b08). Own IF-DSP programs load without the word:
O705RX19B 357b5a7d and 19A 7fe90e75 (58 584 bytes); `dsp word` still treats them as own programs.
`fpga dbg` reads 32..43 from VERSION 46440a08 and 32..60 from 46440b08. Words 44..59 are the DSP's ADC SPI words, printed
as reg=val; word 60 holds the number of replays and of captured words.
`fpga adcreplay <0-5> test|icom CONFIRM` (07H; r11 0d3e9980 and r12 4125958d `OWN13.RBF` 367 249 bytes VERSION 46440c08
allowed). `test` sends a8ck0000: only 001480 + 00ff01, i.e. output format offset binary; `fpga dbg` word 34 shows the format.
`icom`, or `<k> CONFIRM` alone, sends a88k0000 (candidate CSB/SCLK/SDIO balls: 0 J2/N1/P1, 1 J2/P1/N1, 2 J1/N1/P1,
3 J1/P1/N1, 4 P2/N1/P1, 5 P2/P1/N1). It is sent only with an own bitstream whose VERSION is known to be >= 46440b08 (from
the CRC table or the last `fpga dbg`) and with the receiver on. The `fpga opt` mask is unchanged.
Built-in list of ICOM's images (the only ones that count as ICOM's): FPGA 348 812 bytes CRC-32 `82eb6ea3`, IF-DSP stream
144 348 bytes CRC-32 `28d03a6a` - both computed from the IC553 image inside the official 705E 1.40 update file
(`emu/dspfpga.dsp_image()`), FPGA 3.00 / IF-DSP program 3.06. A radio whose IC553 holds another version gets
"NOT in the built-in list" from `ic553 extract`, and its own images then need the word.
`dsp load IC553.BIN 0x40008` and `dsp load <region image> 8` give the same CRC as `SHARC_I.LDR`.

Format checks. `.rbf`: 65 536 .. 524 280 bytes; 32 x ff, then `6a f7 f7 f7 f7 f7 f7` (both ICOM's stream and the
streams Quartus writes for the 10CL025 start so). DSP stream: at least 1 024 bytes after the trailing ff; not 8
ASCII digits at the offset (a region image: the message names the right `addr`); not `09 aa` (C5517 table); not
16 x ff; the first 256 bytes not all 00. ICOM's stream and the streams of `dsp/` share no other head.

## 3. FPGA from RAM

Wiring [SM]: `p83 735 150 230 135` IC521 H2 DATA0 = RBT_DI, H1 DCLK = RBT_CK, F4 nSTATUS, H5 nCONFIG, no series
resistors; `p83 740 600 260 170` IC553 SI = RBT_DO, SCK = RBT_CK (CE# and SO are unnamed stubs, taken as RBT_CS /
RBT_DI); `p85 500 410 130 62` P4_0 = RBT_CK, P4_1 = RBT_CS, P4_2 = RBT_DO, P4_3 = RBT_DI; `p85 500 262 130 100`
P2_2 = RBT_CFG, P2_3 = RBT_ST, P2_7 = RBT_BT.

Sequence (`mb_fpga_ram()`), with the device limits it keeps [D: `fpga/DATASHEET_CHECK.md` 5.2]:

| Step | Here | Limit |
|---|---|---|
| nCONFIG low after PWRS | idle set drives it low before PWRS; 60 ms + 30 ms pass before the first use | >= 10 ms |
| nCONFIG pulse | low 100 us; nSTATUS and CONF_DONE must read low, else stop | >= 500 ns |
| nSTATUS after nCONFIG high | polled for 1 ms; not high: **abort before any DCLK** | <= 230 us |
| first DCLK | 300 us after nSTATUS was seen high | >= 230 us after nCONFIG, >= 2 us after nSTATUS |
| DCLK / DATA0 | P4_0 / P4_3 port outputs, RBT_CS high (IC553 deselected), RBT_DO high; each level written twice: data stable one register write before the rising edge; LSB first | 66 MHz, 6.4 ns high / low, set-up 8 ns [A: one port write takes longer] |
| error | nSTATUS low at a check (every 64 bytes, after the last byte, at the end): abort | |
| end of data | up to 4096 more ff bytes (`MB_TAIL`); CONF_DONE still low: **abort** "all bytes sent, CONF_DONE still low" | handbook 6.1.2.1; radio: the part needs 69..76 bytes past the file (below) |
| after CONF_DONE | 512 more bytes of clock, DATA0 released, pins inputs (R583..R586 hold them), 100 ms | 2 falling edges, 650 us |

**The ff tail (radio, 2026-12-08, `out/radio2/fpga_ram.txt`).** `fpga load FPGA_I.RBF` failed on the radio: "all bytes
sent, CONF_DONE still low (348876 bytes clocked)" = the file's 348 812 bytes + the 64 ff bytes of the tail then. On the
same radio the stock path from IC553 (`run fpga`, 8-byte chunks from 0x180008) has CONF_DONE after 348 888 bytes, so the
part needs 348 881 .. 348 888 bytes: 69 .. 76 bytes behind the used length that `ic553 extract` writes (trailing ff
stripped). Behind the used length IC553 holds ff (the region is erased there), so sending ff is sending the stock
stream; the tail is now 4096 bytes (`MB_TAIL`, about 50 x the need seen). `ic553 extract` is unchanged: its file is
what the built-in CRC list (`82eb6ea3`, 348 812 bytes) identifies, and how many ff the part takes is the loader's
business, not the file's. Every path that sends a file-length bitstream goes through `mb_fpga_ram()` (`fpga load`
trial, `run fpga` / `ifdsp` / audio from a RAM source, `fpga disc`); the stock flash path reads on into the region.
Rig: `bootrig` FPGA `tail` = bytes the part takes after the stream; test `fpga_tail` runs with 76 (with 64 it fails
exactly as the radio did). The emulator tests that pin "348816" for the stock path model a part with no tail; that
number was never the radio's (`docs/DSP_FPGA_BOOT.md` 7 predicted 348 816 = 348 812 rounded up to the 8-byte burst; the
radio shows 348 888).

ICOM's path from IC553 (`df_fpga_config_flash()`, the stock sequence FUN_2011d1d4) is **unchanged**. Compared with
the table it differs in two places, both as stock does it: nSTATUS is awaited for up to 3 s instead of 1 ms, and
the READ data starts right after nSTATUS is high (the stream begins with 32 x ff = 8 us at 32 Mbit/s, so the
230 us of tCF2CK are not kept; every radio configures this way at each power-on). Its other steps satisfy the limits.

## 4. IF-DSP from RAM

Stock: boot select 1 (`02000090`), READ `03 04 00 08` on RSPI4 with SSL kept low, DRESD released, 0x40000 bytes
clocked in 32-bit words; the SHARC listens to the flash output behind the FPGA; HSK0 low pauses, HSK1 low ends.

From RAM (`mb_sharc_ram()`): the same wires as port pins. RBT_CS is driven **low** for the stream, as stock's SSL
is (taken as the SHARC's slave select behind the FPGA, `fpga/SPEC.md` 5 [A]). That also selects IC553, so:

- RBT_DO (the flash's SI) is driven low before RBT_CS falls and stays low: the flash decodes **opcode 00**, which
  is no instruction of the IS25LP016D, and keeps SO released [A: recalled from the data sheet, not checked]. No
  other opcode can be formed from a line that never changes.
- Before the CPU drives RBT_DI, 32 clocks are given with RBT_DI as an input and the line is read at each: R584
  (100k to 3R3V) holds it high when nobody drives it. **One low sample = something drives DATA0: nothing is
  driven, the boot is given up** ("RBT_DI is driven by another part"). A part that drove it *high* would not be
  seen by this check.
- Then RBT_DI becomes an output, DRESD is released, the words go out MSB first; after the end of the file ff.
  Bounds as in the stock loop: 10 s, 0x40000 counted bytes + 0x4000 pauses, 2 s per pause.
- At the end: RBT_DI input, RBT_CS high, all four pins inputs, then boot select 2 (the SHARC reads region 2
  from IC553 itself, as always: the DSP data is not replaced by this command).

What only the radio can show [A]: that ICOM's FPGA passes port-driven RBT_CK / RBT_DI to the SHARC as it passes
RSPI4's; that the flash stays silent on opcode 00; bit timing (two port writes per bit, about 2 Mbit/s or more).
If any of it does not hold, the trial ends with "IF-DSP boot: ..." and the source goes back to IC553.

### 4b. `fpga dbg`: the debug block of OUR FPGA design (2026-12-08)

fpga/SPEC.md 4.5, fpga/rtl/dbg_port.v: read with the discovery read-out's framing (`disc_frame`, magic **A9**, address 0,
read only - bit 7 of the address byte clear): DSPCK / DSPCS / DSPR = P3_0..2 port outputs, FRM = P2_9 a port input,
RSPI3 off for the frame (its registers only touched while its module clock runs). 32 words (dbg_port.v has 32 since
2026-12-08; words 0..15 decoded as the SPEC table: ID 705DF0D1, VERSION, DC-DC, last command word, route / words committed,
dropped frames / A8 options, DSPCS / DSPCK counts, route-1 follower (entries, release reason, phase, flags, words seen),
RBT_CK / RBT_CS edges, the CPU's command on RBT_DO (expect 03040008), first stream word (000000A5), loader TAG / COUNT,
MCLK count, live pins / PLL lock; 16..31 the receive chain: last FP-link word / Hz, good / bad FP frames, NCO increment,
tuning in use, ADC samples / max / min / FIFO re-syncs / OR, DCO periods, DDC outputs, peak |I| |Q|, last I / Q, WFM
level, HF_FILS + dial from word 13, tuned-from-dial / FP-frame-seen flags, demodulator byte, scope D) - one frame of 32
words from address 0 (dbg_port.v increments the address; the same as two frames at 0 and 16). From FPGA revision 4
(VERSION >= 46440408 in word 1; an older bitstream is never asked for more) also an A9 frame at 32 (9 words) and one at
64 (32 words), in the same pin window: word 5 bits 15..8 adc_opt; 32 raw bits toggled / last raw sample; 33 raw bits seen
1 / always 1; 34 ADC format (offset binary / two's complement, manual / automatic, decided, D15 != D14 count of 4096); 35
DFR_RXIF frames sent; 36 / 37 last L / R word; 38 / 39 peak |I| / |Q| sent; 40 A9 reads / frame holds; 64..95 the raw
snapshot = 64 signed 16-bit samples, oldest first (word 64 + j = {sample 2j, 2j + 1}), printed 8 per line from the
first read only. Read twice; the second read is shown only where it
differs (counters can tear by one). Afterwards every pin, PIBC / PMC / PM and RSPI3's SPCR are put back as they were.
- With the receiver ON (`ifdsp on` on our design) it is safe: the console command runs in the main loop, where every
  word of the receiver is sent too - no word is in flight; RSPI3 is switched off for the frame (SPCR 0, the pins to port
  mode) and put back. What it does disturb: FRM (P2_9) is SSIF0's word clock while an audio session streams - for the
  ~0.3 ms of the frame the CPU's SSI does not see it (a click at most); the FPGA's command snooper sees 16 + 32 x 32 bits
  in one DSPCS frame, which it never takes as a word (SPEC 4.5).
- Console `fpga dbg`: only while the FPGA source is our own image (`fpga load <own .rbf>`) - ICOM's design has no read-out
  and P3_0..2 are its command port: refused with no frame - and the FPGA is configured now (PWRS, CONF_DONE, nSTATUS high:
  receiver on it, or a program kept by `dsp load ... keep`, which `fpga dbg` does not end).
- Automatic in test `ifdsp` (t_dsp.c `t_ifdsp`) when the FPGA source is our own image: after `dl_off()` and before
  `dsp_end()` (which pulls nCONFIG low), and also when the SHARC did not start (why it did not), into the test log.
- Test: test_m_boot.py `fpga_dbg` (model of the A9 frame in emu/diag/bootrig.py `Disc` for design "own").

### 4d. A9 frames and the SHARC; `fpga dcdc` (DIAG06Z, 2026-12-08)

- **A9 frames kept aligned for the IF-DSP.** DSPCK / DSPCS / DSPR also go to IC202 (SM p81, the IF-DSP's DPI pins), and
  ICOM's program 3.06 takes whatever arrives there as 4-byte command records. A plain A9 frame is 16 + 32 n clocks
  (4 n + 2 bytes): it shifted the record alignment for good, and its data phase gave the DSP 00000000 records (word 00
  with the receive bit 22 clear) - radio: after one `fpga dbg` the USB audio stayed dead until `ifdsp off / on`. Now
  (`dbg_frame()`, main/drivers/dspfpga.c) every A9 frame of `fpga dbg` and of the automatic read in test `ifdsp` (also the frames
  at 32 and 64) has 16 more clocks after the data (a multiple of 32), and DSPR carries `00 00` after the header and then
  `a9 00 00 00` records: the DSP sees `a9 aa 00 00`, `a9000000`, ... (an opcode it does not act on); our design ignores
  DSPR after the header. `fpga disc` keeps its frames: there both DSP resets are DRIVEN low for the whole read-out, so no
  DSP takes anything from these wires. Emulator: emu/diag/bootrig.py turns an A9 frame of our design that is not a
  multiple of 32 clocks, or whose records after the header are not `a9000000`, into a board violation (every suite).
- **`fpga dcdc a7000000 | a7aa0000 | a7553615`**: one A7 word to OUR design's DC-DC sync outputs (fpga/rtl/dcsync.v). SM
  p80: DCCLK1_P -> IC2 / IC3 ADP2370 (FSEL high), DCCLK1_N -> IC1 TPS62110, DCCLK2_P -> IC41 TPS62300; DCCLK2_N -> IC501 /
  IC502 TPS62300 (dcsync.v, p83) - the converters on these nets are not all TPS62300. Three exact words only, each a
  documented mode of every part (fpga/DATASHEET_CHECK.md rows 8..10): `a7000000` all static low (automatic PWM / power
  save; power-on state), `a7aa0000` all static high (forced PWM), `a7553615` all clocks: DCCLK1 = 64.512 MHz / 54 =
  1.195 MHz (TPS62110 0.8 .. 1.4 MHz, ADP2370 0.8 .. 1.6 MHz, duty ~50 %), DCCLK2 = / 21 = 3.072 MHz (TPS62300 2.65 ..
  3.35 MHz). Anything else is refused. Only with our own bitstream and the receiver on; sent like `fpga opt` (own path,
  the receive guard is not widened; `dsp word` refuses A7 and A8). `ifdsp off` sends `a7000000` first when another word
  was set (the FPGA reset that follows clears it anyway). Test: test_m_boot.py `fpga_dcdc`.

### 4c. `fpga opt <hex> [EXPERT]`: option word A8 of OUR FPGA design (2026-12-08)

fpga/SPEC.md 4.5 (revision 4): `A8 00 cc oo`, 16 option bits - bit 0 SPI_DS_I pass-through (refused unless the word
`EXPERT` follows), bits 1..3 test pattern on DFR_RXIF instead of the DDC output (`02` +1 kHz at -20 dBFS, `0a` +1 kHz at
-62 dBFS, `06` / `0e` -1 kHz, `00` off), bit 4 the pattern as a real tone (I = cos, Q = 0, +-1 kHz at -26 dBFS), bit 5 ADC
format manual with bit 6 = offset binary (0 = two's complement; bit 5 clear = automatic), bits 9..8 ADC pair mode 0..3;
revision 6 (2bc151b0, VERSION 46440608, fpga/STATUS.md eighth pass): bits 11..10 DFR gain code (gain index = code XOR 2,
DFR_RXIF = DDC x 2^index: code 00 = x4 = +12 dB, the default), bits 13..12 L-word status byte (0 nibble cycle of the WFM
level as before, 1 nibble cycle of 0, 2 always 00, 3 always F0), bits 15..14 pattern frequency (1 / 2 / 3 kHz, 3 = DC with
I = Q = 0.1 FS). Bits 10..15 are accepted whenever the FPGA source is an own image (diag knows the VERSION only from a
`fpga dbg` read) and the console then says that older images ignore them. Bit 7 and bits 16..23 must be 0 (mask ff7f) or
the word is refused. A value up to ffff or the whole word a800xxxx (hex, `0x`
optional): `fpga opt 0312` = `fpga opt 0xa8000312`. A decoded line says what was sent. Sent on RSPI3 the way the receiver's link sends a word
(RSPI3 as `dl_init` set it: 8-bit frames, SPCMD0 e70c; HSK0 low first; 5 us idle before, 30 us after - more than the
2.6 us the FPGA's strict commit needs). Only when the FPGA's boot source is our own image (ICOM's FPGA would take A8 as
an unknown command) AND the receiver is on (the FPGA configured, the link set up). This is a separate path in
main/drivers/dspfpga.c `mb_opt_send()` that takes the A8 byte with bits 0..3 and nothing else; the receiver's word guard
(`mif_allowed` / `dl_allowed`) is NOT widened. Test: test_m_boot.py `fpga_opt`.

### 4a. A program that is taken but does not start: `keep`, `dsp pins`, `dsp word` (2026-12-08)

Radio: own programs 05A / 06A are taken by the SHARC ("HSK1 went low (boot accepted)"), but HSK1 never rises after
boot select 2 (`020000a0`), so the trial reset everything at once and nothing could be looked at
(proposal: dsp/RADIO_TEST.md, last section). Read-only / receive-only instruments:

- `dsp load <file> [addr] [LOAD-OWN-IMAGE] keep`: a failure AFTER the SHARC took the stream (HSK1 went low after at
  least one word: boot select 2 not answered, or the identity words not answered) leaves it RUNNING - DRESD high,
  FPGA configured and in boot select 2, PWRS + watchdog guard held, the SD image stays the boot source (so the
  transmit bring-up refuses as for every SD source). Console: `KEPT for analysis ...`. A success, or a failure before
  the stream was taken, ends exactly as without `keep`.
- It ends (FPGA + DSP in reset, rails off, source = IC553 again, line `dsp: kept IF-DSP program ended (<why>)`) on
  `dsp release`; any console line other than `dsp pins|word|status|release` (before the line runs: `run ...`,
  `tx ...`, `ifdsp ...`, `dsp load ...`, ...); RE-RUN ALL; POWER held 2 s; the time limit `mb_keep_ms` = 10 min
  (main loop); any job that starts the IF-DSP / FPGA frame (`dsp_begin()`: audio page, background receiver); a CPU
  fault. While kept, the transmit module's start refuses ("an own IF-DSP program is kept"), and the background
  time-signal receiver does not start.
- `dsp pins <ms 1..2000>`: HSK0 (P7_6) and HSK1 (P7_7) sampled every 10 us, paced by the CPU cycle counter (DIAG06W
  waited 10 us after each read: 66 samples per ms = 15 us on the radio; HSK0 bursts 20.8 us apart need <= 10 us; PIBC7
  bits 6 / 7 on for the time, restored), edges with time stamps: summary line (samples and their real spacing
  "(x.y us apart)", start / end levels, edge counts per pin), since DIAG06Z EVERY stored edge six to a line as `ms:HSK0HSK1` (512 = 86 lines; the 64 KiB console queue holds them, drained every 12 lines; probe 10P needs ~15 frames x 34 edges per `dsp pins 2000`), then a summary (stored edges, last one, shortest / longest gap);
  512 edges stored. Reads only; without a kept program it says so and reads the pins as they are.
- Word arguments are HEX by default (`0x` optional, either case; diag `parse_hex32`), since DIAG06X also for `fpga opt`,
  `ifdsp raw`, `fpga disc version=` and `peek <addr>` (radio 2026-12-08: `dsp word 22001300` had gone out as 014fb694).
- `dsp word <hex>`: only with a program kept. Never the TRANSMIT set: word 00 with any of bits 23 TX, 21 keyer carrier,
  20 tone, 19, 16 CW key, 15 FSK key, 10 routing, 4 TX modulation, 3 tone key (mask 00B98418 = the receive guard's
  00998418 plus bit 21 of m_txmod's W00_KEY); 58 / 59 (TX audio level / monitor) not zero; A8 (our FPGA's option word:
  `fpga opt`). With an OWN program kept (its CRC not in the allow list) every other 32-bit word goes (the probe words of
  dsp/RADIO_TEST.md 06P: 7e000000, 22001300, ...); with ICOM's program kept only what the receiver's guard
  (`mif_allowed`, M_IFDSP.md 7) lets through or one of the boot-select words `020000x0` of df_mux (select 1..3, flag
  0/1). The receive guard itself is unchanged. Sent exactly as df_mux sends:
  `df_rspi3_setup()` (8-bit frames, SPCMD0 e70c, 2 Mbit/s), four bytes, no HSK0 wait; then 5 ms of HSK0 / HSK1 edges;
  then, if HSK0 is high, one read (`ffffffff` clocked, as `dl_poll`) and the reply word printed.
- Test: test_m_boot.py `dsp_keep` (SHARC model that takes the stream and never raises HSK1: keep, status, transmit
  refusal, edges of a toggling HSK0, word guard and wire, reply read, release / other command / time limit / test run /
  `tx on` end it, `keep` with a program that starts = ordinary success).

## 5. `fpga disc`: the listen-only discovery bitstream (M3 of `fpga/STATUS.md`)

**Code and emulator only. It needs the owner present; the bitstream is never in the built-in list.**

1. Guards as `fpga load`; the file is checked and needs `LOAD-OWN-IMAGE`; a file whose CRC is in the built-in list is refused.
2. PWRS on; DRESD (P7_5) and DRESDD (P4_8) are driven low and their port registers read back: not outputs low =
   refused before anything is loaded. [SM: P7_5 = DRESD `p85 650 425 110 30` (pin J1), P4_8 = DRESDD `p85 500 410 130 62`; R325 47k pulls DRESD up, `p81 880
   465 270 100`, so the pin must be an output]. They stay low to the end.
2a. **IC553 region 3, read now** (READ only, nCONFIG low and CONF_DONE low checked first, both DSPs in reset): bytes from
   0x180008 in 4 KiB READs, bit-reversed, compared with the file. Refused ("this file is the bitstream in IC553 region 3")
   when one is a prefix of the other (ICOM's stream, ICOM's stream with bytes behind it, or its start); refused too when
   region 3 cannot be read (erased, 00.., RSPI4 stuck): then ICOM's bitstream could not be put back either. Nothing is
   configured on a refusal, rails off, no `DISC.BIN`. Usually the first 4 KiB already differ (the READ stops there).
   Chosen over comparing with `\DIAG\FPGA_I.RBF`: that file need not exist, may be from another radio or version, and
   a refusal that depends on a file the user may delete is no guard; reading the flash costs about 0.3 s inside the
   PWRS session that is open anyway (no extra rail cycle). (ECC review 2026-12-08 MEDIUM; test `disc_region3`.)
3. Configuration from RAM (section 3).
4. Read-out pins (`fpga/M2_DISCOVERY.md` 1.2, 2.6; [SM] `p85 500 262 130 100`): P3_0 DSPCK, P3_1 DSPCS, P3_2 DSPR
   port outputs (idle low / high / low), P2_9 FRM a port input with its buffer on, P3_3 input. RSPI3 is never
   enabled. Frames: SPI mode 0, MSB first, `a7`, address byte, 32-bit words; FRM sampled before each rising edge.
5. Link proof: ID three times (`705d15c1`), VERSION, SCRATCH / NSCRATCH, one frame with first byte `5a` that must
   read `ffffffff`. **Any failure: no further frame**, go to 8. VERSION: with `version=<word>` exactly that word
   (take it from `fpga/model/m2_map.py` of the build that made the .rbf); without it any `4d32xx40`.
6. 256 LEVEL polls (LEVEL0 + LEVEL1 in one frame, irregular spacing), a gate of 100 ms and one of 1 s (CLR, gate,
   STATUS in the middle of the first, all 64 counters, the four correlator words).
   **CONF_DONE and nSTATUS are read again** after the configuration, before every poll, before and after every frame of
   a gate and all the time while a gate is open. Either one low = the FPGA lost its configuration: "fpga disc: ABORT:
   CONF_DONE fell before LEVEL poll 101 of 256 / nSTATUS fell in the 100 ms gate ...: the FPGA lost its configuration -
   no further frames", no verdict, go to 8 (ICOM's bitstream from IC553). `DISC.BIN` keeps `lost` / `lost_phase`.
   (ECC review 2026-12-08 MEDIUM; test `disc_lost`: CONF_DONE dropped in poll 100, nSTATUS in the 100 ms gate,
   CONF_DONE in the 1 s gate; no DSPCS edge after the drop.)
7. Evaluation, from the table `disc_expect[]` in `m_boot.c` = `EXPECT_LEVEL` / `ABORT_PORTS` of `fpga/model/m2_map.py`
   (test `disc_table` compares the two at test time; when the model changes, the test fails until the table follows):
   ABORT if NASBS (35) or DCCLK1_P/N, DCCLK2_P/N (56..59) is high in any poll or counts an edge; "review" if a
   pulled-up stock output (26, 27, 28, 37, 45, 48, 49) is not high in every poll or AMS (33) is high in any; hidden
   balls that toggle are listed with their rate; HF_FILS (34) is printed without a verdict.
8. On every path: nCONFIG low, the read-out pins back as the idle set had them, **ICOM's bitstream configured
   from IC553** (CONF_DONE checked), FPGA to reset, rails off; then `\DIAG\DISC.BIN` is written.

`\DISC.BIN`, little-endian 32-bit words (`struct mb_disc`): "O7DC", layout 2, CRC and length of the bitstream;
conf_done, bytes clocked, ms, nstatus_fell; ID x3, VERSION, SCRATCH, NSCRATCH, wrong-magic word, link_ok; STATUS
in the gate, number of polls; 256 x (LEVEL0, LEVEL1); gate ms x2; CNT[64] x2; correlator[4] x2; restore: done,
bytes, CRC; (layout 2, 2692 bytes) lost (bit 0 CONF_DONE low, bit 1 nSTATUS low), lost_phase (1 after configuration,
2 polls, 3 gate 100 ms, 4 gate 1 s). Layout 1 (2684 bytes) ended after the restore words.

Not done by this command (session steps 7..9 of `fpga/STATUS.md`): correlator runs on chosen pairs, the pair
sampler per ADC pin, the run with a generator.

## 6. Tests (`scripts/test_all.sh diag-m_boot`)

backup, backup_refused, extract, fpga_load, fpga_guards, dsp_load, dsp_guards, disc_table, disc, disc_wrong_id,
disc_criteria, disc_guards, q_live, tx_boot_refuses_ram, fresh_start, fpga_tail, disc_lost, disc_region3, dsp_addr,
ps_timing (20). The tests never type `tx-arm`; the armed guard is tested by
setting the flag in the emulated RAM. `q_live` runs on the QEMU-like rig (dsprig `qemu=True`): there, as on the live emulator,
port-driven DCLK reaches no FPGA and an undriven RBT_DI reads low (bootrig.attach), so both loads fail and fall back to IC553.

**Passive-serial timing in the rig** (`bootrig.attach`, every test, every configuration with a bit-banged DCLK): nCONFIG
released >= 10 ms after PWRS and low >= 500 ns, first DCLK >= 230 us after nCONFIG high (tCF2CK) and >= 2 us after
nSTATUS high (tST2CK), >= 2 DCLK falling edges after CONF_DONE, >= 650 us from CONF_DONE to the first use (read-out frame,
RSPI3 word; tCD2UM) - fpga/DATASHEET_CHECK.md 5.2. A miss is a violation: every test fails on it. The clock of these
checks is the machine's cycle count without the rig's 8.3 ms per-chunk steps, i.e. only the waits the firmware times
itself: a lower bound of real time. (With the plain machine time a chunk step inside the 512 post-clock bytes hid a
deleted 100 ms wait - the first mutation run below passed for that reason.) Mutation check 2026-12-08, one deletion
per build: `pr_delay_us(300)` before the first DCLK -> "first DCLK 0 us after nCONFIG high"; the DF_POST_CLOCKS loop ->
"1 DCLK falling edges after CONF_DONE"; `pr_delay_ms(100)` after CONF_DONE -> "RSPI3 word 50 us / read-out frame 300 us
after CONF_DONE": `ps_timing` and `fpga_load` FAIL in each. Not covered: the 100 us nCONFIG pulse inside `mb_fpga_ram()`
(nCONFIG is already low from the idle set, >= 90 ms, so deleting it breaks no limit and rightly fails nothing); tCF2CD /
tCF2ST0 (status lines falling within 500 ns of nCONFIG low) are not modelled; DCLK high / low >= 6.4 ns and data set-up
8 ns are below the rig's resolution (one port write = no time) [A, radio only].

Review items of 2026-12-08 (ECC, M_BOOT.md 6 of that night) closed: re-reading CONF_DONE / nSTATUS in `fpga disc`
(`disc_lost`), the region-3 refusal (`disc_region3`), `dsp load` with an unparsable addr (`dsp_addr`), timing in the
model (`ps_timing` + the checks above). Radio finding of the same morning: the ff tail (section 3, `fpga_tail`).
Second ECC review (the diff of these fixes): no CRITICAL / HIGH / MEDIUM; LOW 1 fixed (CONF_DONE / nSTATUS also read
before the SCRATCH write and the wrong-magic frame of the link proof); LOW 2 accepted: the region-3 refusal (like the
DRESD refusal) happens inside the PWRS session with both DSP resets driven low, and `mb_close()` gives everything back
(the idle checks of every test).
