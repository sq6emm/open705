# Module DV-DSP (IC602, TMS320C5517) - host-side interface

Code: `main/diag/m_dvdsp.h`, `main/diag/m_dvdsp.c` (driver), `main/diag/m_dvdsp_t.c` (tests + console), `main/diag/m_dvdsp_rows.h`.
Tests: `emu/diag/test_m_dvdsp.py`, models `emu/diag/m_dvdsp_model.py`, reference link `emu/diag/m_dvdsp_ref/`.

**2026-12-19: ICOM code is never run (owner rule); our FPGA OWN21D no longer routes IC553 to the C5517 in route 3, so this module cannot boot ICOM's program on our FPGA. The DV-DSP now runs our own program: docs/DVDSP.md.**

**Nothing here has run on a radio.** The vocoder (AMBE), the GMSK modem, header FEC and the on-air slow-data
scrambling stay inside ICOM's DSP image (IC553 region 0); none of it is reimplemented or extracted. Only the
main-CPU side of the link is in this module.

Confidence tags: **[C]** read from the decompiled stock firmware (main 1.40) or the service manual;
**[M]** measured by running ICOM's own DV program (IC553 region 0 of 705E140.dat, md5 of the 2 MiB image
`9c616742...`) on the C55x core + C5517 peripheral model of the project's QEMU machine - standalone
(`tools/c55x/c55x_run.c --master`) and co-simulated with this firmware (tests `ref_*`); **[G]** guess;
**[R]** replicated from stock without knowing the meaning. [M] is a statement about ICOM's program on an
emulated chip, not about hardware.

## 1. Lines

| net | CPU pin | direction | use | tag |
|---|---|---|---|---|
| DSP_CK / STB / SO / SI | P2_12..15 = RSPI0 (alternative 2) | CPU master | framed link, 8-bit, SPBR 3 (8 Mbit/s), SPCMD0 0xE78C | [C] FUN_20200368 |
| DRESDD | P4_8 | out low = reset; **input = released** (R631 pull-up) | DSP reset | [C] FUN_20200534 |
| DSP_PD | P7_14 | out | DSP GP16 + INT0. Low = run. High = power-down: clock falls to 12.288 MHz, the link is dead; low again: wake-up, status frame `02 00 00`, link answers | [C] pin, [M] behaviour |
| DSP_REQ | P3_8 | in | high = the DSP holds a frame | [C] FUN_201ffa44, [M] |
| DSP_DEMP | P3_7 | in | high = the DSP's TX slow-data buffer is empty (send the next 07 block) | [C] FUN_20204a54, [M] |
| FRM / BCLK | P2_9 / P2_8 (FPGA) | - | I2S0 of the DSP, 48 kHz frames | [C] SM p84 |
| boot select | RSPI3 word `02 00 00 30` | CPU -> FPGA | route 3: the C5517 reads IC553 (boot ROM, `09AA` table) | [C] FUN_20119520 |

## 2. Where the data flows

- **PCM never passes the main CPU.** I2S0 of the C5517: input DDX_DVI = the IF-DSP's FM discriminator output
  (receive) or microphone audio (transmit); output DDR_DVO = decoded voice (receive) or the Gaussian-filtered
  NRZ baseband, 10 samples per bit (transmit, R channel), which the IF-DSP FM-modulates. [C block diagram
  SM p77, M c55x_status.md "What the chain showed"]
- **GMSK modem, frame sync, header FEC + CRC, slow-data scrambling, AMBE: all in the C5517.** The CPU's only
  modem control is the control block (request 01). [C: no 70 4F 93 table and no FEC in the main image]
- **Header and slow data pass the main CPU**: TX header as request 03 (39 bytes, no CRC), TX slow data as 07
  blocks; RX header as frame 04 (39 bytes + P_FCS + status), RX slow data as 08 blocks (descrambled, 6 bytes).
- **Coded voice frames (AMBE, 9 bytes) pass the main CPU only in the gateway modes**: terminal mode
  (microphone -> records 60 -> network; network -> records 70 -> speaker) and access point mode (air ->
  60 -> network; network -> 70 -> air). Record: `[ctr][seq 0..20, bit6 = last][AMBE 9][slow data 3]`, the
  3 slow-data bytes as on the air (scrambled with 70 4F 93; frame 0 of 21 carries the sync 55 2D 16).

## 3. Frame format and link rules

`[LEN][type][payload ...][FF]`, LEN = payload + 2 = offset of the FF. Both directions. Idle line = FF. [C, M]

- The CPU sends a request in one SSL assertion. Bytes the DSP sends meanwhile are a frame as well.
- While DSP_REQ is high the CPU clocks single FF bytes (stock: up to 10) until a byte that is not FF (= LEN)
  arrives, then clocks LEN more bytes. `dv_poll()` does exactly this; a frame cut by the end of a transfer is
  finished before anything else is sent.
- Stock accepts LEN only as in the table below (FUN_201ffe0c); the DSP's own table (word 0xfe89) agrees.
- Stock start (FUN_2011d328 + FUN_201fb8e8): boot select 3, DRESDD to input, DSP_PD low, wait for the version
  frame; if none, request 00 once and wait again. `dv_open()`: 2 s + 2 s. [C; the two time-outs are
  constants not read out: 2 s is this module's choice]
- [M] the version frame arrives 181 ms after the reset release, followed by `02 00 00`.

### Requests CPU -> DSP

| type | bytes | content | answer [M] | tag |
|---|---|---|---|---|
| 00 | 1 | 00 (stock never sends another value) | frame 00 + frame 02 | [C] FUN_20201ef0, [M] |
| 01 | 6 | control block, section 4 | none; a status frame when the status changes | [C], [M] |
| 03 | 39 | TX header: flag1-3, RPT2 8, RPT1 8, UR 8, MY 8, suffix 4 | none | [C] FUN_20201dfc |
| 05 | 1 | unknown; stock sends FF after the header | none | [R] |
| 07 | 7 | TX slow-data block: 6 plain bytes (4n + 5 message characters, 3n + n data bytes, 66 filler) + 1 byte | none; DEMP falls | [C] FUN_20204a54, [M] |
| 30 | 16 | `60 00 00 00 2a f8 00 0a 00 50 00 50 00 00 00 01` on entering DV | none | [R] |
| 31 | 10 | `02 78 00 01 00 03 00 05 00 02` on entering DV | none | [R] |
| 40 | 2 | unknown, never seen from stock | none | [C] builder only |
| 70 | 14 | network voice record | 71 `[ctr]` at once | [C], [M] |
| 72 | 0 | query | 73 `[b]`: 00; 07 once a terminal / AP control block was sent (stays 07 until reset) | [C], [M]; meaning of b unknown |
| 74 | 39 | header of a network stream | terminal mode: 02 `08 00`, then 04 = the header + P_FCS + 00 | [C], [M] |
| 76 / 77 | 39 / 14 | the same in ITAP sub-mode 2; 77 answered by 78 | not measured | [C] builders |

### Frames DSP -> CPU

| type | bytes | content | tag |
|---|---|---|---|
| 00 | 20 | "1.11-000" (shown as DV DSP), "1.41-000" (compared with "1.41" by stock, alert 3), 4 strap flags (00) | [C], [M] |
| 02 | 2 | status. byte0: bit3 = receive sync, bit0 = own TX stream running, bit1 = second receiver (IC-9700), bit4 = transmitting [G]. byte1: `80` seen once per network stream before the 8th ack, meaning unknown | [C], [M] |
| 04 | 42 | received header: 39 bytes, P_FCS low / high, status byte (00 good; 10 = from the slow-data resend; bit6 second receiver) | [C], [M] |
| 06 | 2 | per-receiver byte, meaning unknown; never seen in the runs | [C] classifier only |
| 08 | 7 | slow-data block: 6 descrambled bytes + flags (bit7 = receiver) | [C], [M] |
| 09 | 3 | unknown (stock stores 4 bytes at S+0xa0) | [C] classifier only |
| 0c | 2 | end of transmission received (`00 00`); byte1 bit6 = end of own TX per stock, not seen from the program | [C], [M] |
| 41 | 6 | unknown | [C] classifier only |
| 60 | 14 | voice record from the DSP (terminal TX, AP-mode RX) | [C], [M] |
| 71 / 78 | 1 | acknowledge of a 70 / 77 record: its counter | [C], [M for 71] |
| 73 | 1 | answer to 72 | [M] |
| 75 | 42 | header of our own transmission (terminal mode): the 03 header + P_FCS + 00 | [C], [M] |

## 4. Control block (request 01), bytes p[0..5] = stock T+1..T+6

| bit | setter | meaning | tag |
|---|---|---|---|
| p[0] bit0 | FUN_20200ac0 | transmit: the DSP starts its TX stream (status `01`), ends it when cleared (status `00`) | [C], [M] |
| p[0] bit1 | FUN_20200a9c | PTT pressed; alone it starts nothing | [C], [M] |
| p[0] bit3 | FUN_20200a3c | set by stock while a DV signal is received (squelch) | [C], effect unknown |
| p[0] bit4 | FUN_20200a0c | set by stock in DV mode (idle `10`, signal `18`) | [C], effect unknown |
| p[1] bit4 | FUN_20200b48(1) | access point mode | [C] |
| p[1] bit7 | FUN_20200c24 | unknown | [C] setter only |
| p[2] bit7 | FUN_20200c50 | DV fast data | [C] |
| p[3] bit7 | FUN_20200b48(2) | terminal mode | [C], [M] |
| p[3] bits 6,4,3,2; p[5] bit0 | FUN_20200bc4, ac0, c7c, ca0, cc4 | unknown | [C] setters only |
| p[3] = `aa` | live stock trace in terminal mode (`10 00 00 aa 00 00`) | **needed as a whole**: with `80` alone the program sends no header frame 04 and stops acknowledging after 7 records | [R], [M] |

Modes this driver sets (`dv mode`, test `dvmode`): DV receive `10 00 00 00 00 00` + requests 30 / 31, signal
`18 ..`, terminal `10 00 00 aa 00 00`, access point `10 10 00 00 00 00`, off `00 ..`. DD mode and "DV check"
(CI-V 1A D2, FUN_201ff850 reconfigures pins) are not covered.

**Transmit-bit guard** (`dv_ctl_allowed`): a control block with p[0] bit0 or bit1 is sent only when p[3] bit7
(terminal mode) is set or after `tx-arm`. Reason: with the transmit bit the program drives its baseband on
DDR_DVO ([M] R channel rms 0.18 during a terminal-mode TX as well). No RF can result here - SCTXS, the RF
unit and the IF-DSP are not touched by this module, the IF-DSP stays in reset - but the rule keeps the
module from ever being the source of a modulated carrier when another module has the TX chain up.

## 5. Sequences (driver API in `m_dvdsp.h`)

- **Start** `dv_open()`: IC553 head `09AA` read (READ only), FPGA configuration (stock Passive Serial), RSPI3
  boot select 3, DRESDD released, DSP_PD low, RSPI0, version frame (else identify request). `dv_close()`:
  DSP and FPGA in reset, modules off, pins at the idle set - on every path of every test.
- **Loop** `dv loop [n]` / test `dvloop`: control DV, 30, 31, terminal; 74 with a known header; n records 70
  at 20 ms, one outstanding (next after its 71, as stock), AMBE = the silence frame of the JARL standard,
  slow data = a 20-character message scrambled by the CPU; last record with bit6. Expected back: status sync,
  header 04 equal to the one sent with a correct P_FCS, the message from the 08 blocks, 0c, status 00.
- **Voice** `dv voice [n]` / test `dvvoice`: terminal; TX header 03; control with the transmit bit; the DSP
  answers 02 `01`, [M] 253 ms later 75 and then one record 60 per 20 ms (AMBE of whatever DDX_DVI carries);
  07 blocks whenever DEMP is high; transmit bit off: end record (seq | 40, AMBE `55 c8 7a 00 ..`), status 00.
  Then the header and the records go back in as 74 / 70 (decode path), checks as in the loop.
- **Receive** `dv mon [s]` / test `dvmon` (console only, also in `run m_dvdsp`): DV receive mode, then every
  frame is decoded: sync, header (calls, flags, P_FCS check on the CPU), message (4n blocks), data (3n
  blocks), end. A call needs the IF-DSP in DV mode feeding the discriminator (module IF-DSP), not done here.
- **Power-down** `dv pd` / test `dvpd` (`dv_pd(level)`): DSP_PD high, identify request stays unanswered;
  low: status frame ([M] within a few ms), identify answered.
- `dv raw <type> [bytes]`: one request, frames printed for 0.5 s (through the guard).

Test group `m_dvdsp`: `dvver` and `dvguard` are part of `run all` (they need only the version frame);
`dvmode`, `dvloop`, `dvvoice`, `dvpd`, `dvmon`, `dvraw` are TF_NOAUTO (they need a peer that behaves like
ICOM's program; the plain DV peer of the stock test rig gives the version frame only): `run m_dvdsp` or `dv ...`.

## 6. Evidence from ICOM's program [M]

Standalone transcripts (I2S time in ms):

    boot            16 00 "1.11-000" "1.41-000" 00 00 00 00 ff ; 04 02 00 00 ff            (181 ms)
    03 00 00 ff  -> the same two frames                 72 -> 03 73 00 ff
    01 10 00 00 aa 00 00 ; 72 -> 03 73 07 ff ; (later) 01 00.. ; 72 -> 03 73 07 ff
    74 <hdr>     -> 04 02 08 00 ff ; 2c 04 <hdr> <fcs lo hi> 00 ff
    70 ctr ..    -> 03 71 ctr ff (each) ; 04 02 08 80 ff before ack 7 ; 09 08 40 "OPEN7" 00 ff .. (160 ms behind)
    last record  -> 160 ms later 04 0c 00 00 ff ; 04 02 00 00 ff
    03 <hdr> ; 01 12 00 00 aa 00 00 -> nothing ; 01 11 00 00 aa 00 00 -> 04 02 01 00 ff,
                 253 ms later 2c 75 <hdr> 35 e1 00 ff ; 10 60 00 00 <ambe 9> 55 2d 16 ff ; one per 20 ms
    01 10 00 00 aa 00 00 -> 10 60 03 43 55 c8 7a 00.. ff ; 04 02 00 00 ff
    DSP_PD high: clock 12.288 MHz, no answer to 03 00 00 ff ; low: 04 02 00 00 ff, answers again

Co-simulated with this firmware (tests `ref_ver`, `ref_mode`, `ref_loop`, `ref_voice`, `ref_guard`): same
results through the driver, e.g. `ref_voice`: 75 + 29 records, 4 slow blocks taken on DEMP (record 1 carries
`30 00 c3` = scrambled `40 4f 50`), 29 records acknowledged on the way back, header and end frame returned.

## 7. What the emulators model, and what the shared QEMU should show

- Unicorn harness: `MDv` (behaviour written from section 6; [G] parts: the DEMP timing, the 0x66 filler, 78)
  and `RefDv` (ICOM's program itself). The QEMU machine: `RZA1H_DVDSP=c55` = the same C55x model wired to
  RSPI0 / DRESDD / DSP_PD / DSP_REQ / DSP_DEMP and to the SHARC's I2S; default mock `FP705_DVDSP` in rspi2.c.
- Expected there (c55 model): `dv ver` PASS "DV DSP 1.11 (tag 1.41 ...)"; `dv mode` 73 values 00 00 07 07 07;
  `dv loop` and `dv voice` PASS; `/machine/dvdsp` `status` / `log` show the requests 00, 01, 30, 31, 72, 74,
  70, 03, 07 and `gw-mode` terminal during loop / voice. The `/dv` row of live_view.py (rx-start) produces an
  on-air call; `dv mon 20` shows it only if the IF-DSP runs in DV mode (not started by this module), so
  expect "no call" until the IF-DSP module is merged.
- With the **mock** (not c55) expect differences: it answers 73 with 00 always, sends 04 for a 74 header and
  acknowledges 70 one frame (20 ms) later, starts 75 / 60 two frames after the transmit bit - `dv loop` /
  `dv voice` should still pass (ack time-out 300 ms), `dv mode` prints 73 = 00 for every mode.

## 8. Open questions / not verified

- Hardware: everything. In particular whether FRM / BCLK reach the C5517 without the IF-DSP running (the
  records are paced by I2S0; the C55x model clocks I2S0 from the FPGA frame clock), byte spacing on RSPI0
  (the model needs >= 2 us per byte as the QEMU machine provides; RSPI0 at SPBR 3 sends a byte in 1 us).
- Meaning of requests 05, 30, 31, 40; frames 06, 09, 41; 73's value; status byte1 `80`; control bits listed
  as unknown; p[3] bits 5 / 3 / 1 individually.
- 76 / 77 / 78 (ITAP sub-mode 2) and access point mode streams are implemented as requests but not exercised
  against the program. DV fast data (p[2] bit7) not exercised.
- DSP_PD: the level behaviour is measured and tested (`dvpd`); stock's use (high for ~2.5 s when DV is
  selected and on band changes [C, purpose unknown]) is not replicated - the driver keeps it low otherwise.
- Receive from the air end to end (GMSK in, frames 04 / 08 out) is verified in the QEMU project, not by this
  module's tests: `dvmon` is tested against frames in the measured format only.
- Stock's two time-outs in FUN_201fb8e8 and the retry rules of its scheduler (bit priorities) are not copied.
