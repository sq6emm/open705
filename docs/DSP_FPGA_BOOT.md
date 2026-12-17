# IC-705: FPGA configuration, DSP boot and the first handshake on the main-CPU links

Stock firmware 705E 1.40, main application at 0x20005000 (function names `FUN_<address>` are RAM
addresses; decompilation in the local RE notes, not published). "SM pNN" = PDF page of
`IC-705_SM.pdf`. Markers: **[C]** read from code or data, **[SM]** read from the schematic,
**[E]** observed by executing the stock code in the emulator (`emu/dspfpga/stock.py`),
**[A]** assumption that only hardware can confirm. Nothing here was run on a radio.

## Summary

- **The FPGA is configured by the main CPU, at every power-on of the radio** - function `FUN_2011d1d4`, called from
  the operate initialisation `FUN_2007b168`. Passive Serial mode: the CPU drives nCONFIG (P2_2), reads nSTATUS
  (P2_3) and CONF_DONE (P2_7), and the data **do not pass through the CPU**: the CPU sends the flash IC553 the read
  command `03 18 00 08` over RSPI4 and only clocks; the flash output is wired directly to the FPGA's
  DATA0, the RSPI4 clock to DCLK. Hence the reversed bit order of the bitstream in IC553.
- **The C5517 (DV DSP) loads itself** from IC553 through the FPGA: the CPU sets the FPGA "boot select" = 3
  (word `02000030` over RSPI3), releases the DRESDD reset (P4_8 as input, pull-up R631) and waits up to
  2 s for the version frame over RSPI0.
- **The SHARC (IF-DSP) is loaded by the main CPU**: boot select = 1 (`02000090`), read command
  `03 04 00 08` over RSPI4 in 32-bit frames, release of the DRESD reset (P7_5), then the CPU clocks
  0x40000 bytes and the SHARC listens to the flash output behind the FPGA (SPI-slave boot). HSK0 (P7_6) pauses
  the clocking, HSK1 (P7_7) going low ends the load; then select = 2 (`020000a0`) and HSK1
  high = DSP running.
- **"DSP ready"** = class-F replies to the identity words `E000000x` over RSPI3 (versions: DSP
  program 3.06, FPGA 3.00, DSP data 3.00) plus the C5517 version frame "1.41" over RSPI0.
- **IC553 = the `dsp` image from the .dat file** (header field 0x54/0x58, 2 MiB after decompression). It is written
  only by the SD updater (`FUN_2006ab5c`, also over RSPI4, region by region, when the version differs). In normal
  operation the CPU does not read it into RAM - it only clocks it during the FPGA configuration and the SHARC boot.
- **Power:** everything (FPGA, both DSPs, IC553) hangs on rails switched by **PWRS (P7_15)**.
  Without PWRS not even the flash ID can be read. The probes switch PWRS on with the pin state that stock
  sets at start-up (`FUN_2011c458`), with the transmit request line SCTXS held low; the
  keying lines TXS/VTXS/UTXS belong to the sub-CPU, to which the probes send nothing.
- **Probes:** `main/probes/fpga_cfg` (IC553 read: ID, headers, CRC; FPGA configuration from IC553 or from
  an image in RAM) and `main/probes/dsp_boot` (FPGA + C5517 + SHARC + identification). Every step with rails
  requires a word to be typed on the console; nothing is written. Usage: `docs/PROBES.md`.
- **Emulation:** the same board model (`emu/dspfpga`) executes the probes and **the original stock code**
  (its own loader functions). The event traces (pins, RSPI configuration, flash commands, RSPI3
  words) are identical: 34/34 events. Tests 14/14.
- **What is not known without hardware:** whether the SHARC and the C5517 have a clock right after the FPGA configuration (MCLK
  comes from the FPGA), the real behaviour of HSK0/HSK1, how many bytes the SHARC actually accepts, the
  C5517 frame format beyond the version frame, timings. List in section 8.

## 1. Parts, nets, pins

| Part | Ref | Supply (all switched by PWRS) | Source |
|---|---|---|---|
| FPGA 10CL025ZU256I8G | IC521 | FPGA1R0V (IC502), FPGA2R5V (IC503 from 3R3V), FPGA1R8V/1R8V (IC501), FPGA3R3V (3R3V) | [SM p83] |
| IF-DSP ADSP-21478 | IC202 | 1R2V (IC201, EN = PWRS), IFDSP3R3V (3R3V) | [SM p81] |
| DV-DSP TMS320C5517 | IC602 | DV1R3V (IC601 from 1R8V), 1R8V, 3R3V | [SM p84] |
| Flash IS25LP016D | IC553 | 3R3V; WP# and HOLD# tied to VCC | [SM p83] |

| Net | CPU pin | Direction (stock) | Function | Source |
|---|---|---|---|---|
| RBT_CFG | P2_2 | out | FPGA nCONFIG, R582 100k to GND | [SM p83, p85] |
| RBT_ST | P2_3 | in | FPGA nSTATUS, R581 10k to 3R3V | [SM p83, p85] |
| RBT_BT | P2_7 | in | FPGA CONF_DONE, R587 10k to 3R3V | [SM p83, p85] |
| RBT_CK / CS / DO / DI | P4_0..P4_3 | RSPI4 (alternative 7) only while used, else inputs | IC553 SCK / CE# / SI / SO; RBT_CK = DCLK, RBT_DI = DATA0; R583-R586 100k pull-ups | [SM p83, p85], [C] FUN_2011cdec |
| SCEN | P1_7 | in | FPGA I/O; stock runs the three loaders only if it reads high | [SM p83], [C] FUN_2007b168 |
| DSPCK / DSPCS / DSPR / DSPX | P3_0..P3_3 | RSPI3 (alternative 8) | command port into the FPGA / IF-DSP | [SM p83], [C] FUN_20119304, [E] |
| HSK0, HSK1 | P7_6, P7_7 | in | IF-DSP handshake lines (also at the FPGA) | [SM p81, p83, p85] |
| DRESD | P7_5 | out | SHARC reset, low = reset | [SM p81], [C] |
| PSVS | P7_3 | out, high | to FPGA (pin A7) and IF-DSP page; function not determined | [SM p81, p83] |
| DSP_CK / STB / SO / SI | P2_12..P2_15 | RSPI0 (alternative 2) | C5517 link | [SM p84], [C] FUN_20200368 |
| DRESDD | P4_8 | out low = reset; **input = released** (R631 47k to 3R3V, R632 22R to RESET) | C5517 reset | [SM p84], [C] FUN_20200534 |
| DSP_PD | P7_14 | out, low | C5517 pin INT0 | [SM p84] |
| DSP_REQ | P3_8 | in | from the C5517 (100k pull-down) | [SM p84] |
| PWRS | P7_15 | out | enable of the switched rails | [SM p80] |
| SCTXS | P4_9 | out | TX request to the sub-CPU, 1 = transmit ([C] T/R function `FUN_2012269c`: `PSR4 = tx * 0x200 + 0x2000000`) | [SM p85, p86] |

MCLK, the clock input of both DSPs (SHARC CLKIN, C5517 CLKIN), is an FPGA output (bank 8 pin A2)
[SM p81, p83, p84]: **the DSPs have no clock before the FPGA is configured.**

## 2. IC553 content and where it comes from

IC553 holds the 2 MiB image that the .dat file carries as its fourth part: container header
`+0x54` = stored size, `+0x58` = 0x200000 target size; the part follows the main body, its MD5, the
two auxiliary parts and their MD5; it has its own MD5, the autokey restarts (base 0x64, first
plain byte 0xFF) and the payload is LZSS [C, decoder script in the local RE tree (not published); implemented
again in `emu/dspfpga/__init__.py: dsp_image()`]. For 705E140.dat:

| Region | Range | Tag | Used | CRC-32 of the whole region |
|---|---|---|---|---|
| 0 C5517 boot tables (`09AA`), DV DSP "1.41" | 0x000000-0x03FFFF | - | all | `7635f2fc` |
| 1 SHARC program "3.06" | 0x040000-0x07FFFF | `30601120` | 0x233E4 | `71d52029` |
| 2 DSP data "3.00" | 0x080000-0x17FFFF | `30001000` | 0xCD046 | `330b2fd8` |
| 3 FPGA bitstream "3.00" | 0x180000-0x1FFFFF | `30001010` | 0x55294 | `eb7a7e41` |

Region 3 after the 8-byte tag: 32 x 0xFF, then 0x56 = bit-reversed 0x6A, i.e. a plain Altera .rbf
(preamble + sync) stored with reversed bit order in every byte: the flash shifts bit 7 first, the
FPGA takes the first bit as bit 0. 348,812 bytes from 0x180008.

Writers and readers [C]:
- **Only the SD updater writes IC553**: `FUN_2006dab0` -> `FUN_2006a218` (prepares the bus) ->
  `FUN_2006ab5c` (LZSS-decodes the part 64 KiB at a time; per region whose version differs:
  erase `FUN_2006a3f4`, page program 0x02 `FUN_2006a450`, read-back 0x03 `FUN_2006a47c`). Region table
  0x202e2218 = {0, 0x40000, 0x80000, 0x180000, 0x200000}.
- `FUN_2006a218` first sets nCONFIG **low** (`PSR2 = 0x00040000`), DRESD low (`PSR7 = 0x00200000`),
  P4_8 latch low and then RSPI4 in 8-bit mode: the updater talks to IC553 with the FPGA held in
  reset. This proves that IC553 sits directly on the RBT wires of the CPU and needs no configured
  FPGA - which the read-only check of the probes relies on.
- No copy exists in the main flash: the user's 16 MiB dump contains none of the region tags and no
  24-byte window of the bitstream (checked against `inputs/dump1.bin`).
- The main CPU never copies IC553 to RAM in normal operation. It issues the READ command and
  clocks; the consumers are the FPGA (configuration) and the SHARC (boot stream). The C5517 reads
  the flash itself through the FPGA.

Correction of earlier notes (local RE notes, not published): `DSP705_RE.md` ("the main CPU does not read the DSP flash at boot",
"FUN_2006a218 is the only RSPI4 user") and the [G] in `OPTION_C_PROBE_PLAN.md` ("the chips boot
themselves") are wrong for the FPGA and the SHARC: `FUN_2011cdec` is a second RSPI4 set-up routine,
used by `FUN_2011d1d4` and `FUN_2011d3e0`. The open question of `docs/FPGA_DSP_TOOLCHAINS.md` ("which
stock code configures the FPGA") is answered here. Consequence for open705: **own main-CPU firmware
must run these three loaders itself**, otherwise FPGA and both DSPs stay dead.

## 3. The stock sequence

Order inside the operate initialisation `FUN_2007b168` [C]:

    FUN_2011c458(0)        port set-up incl. PWRS = 1                               (3.1)
    ... display / EEPROM / RTC / task set-up ...
    20 x FUN_20005b6c(500)                                   10 ms   (delay argument = microseconds)
    FUN_2011eb90, FUN_2011efc4, FUN_2011f254                 RF-unit serial bus (not analysed here)
    PSR10 = 0x00400040     RESL (P10_6) high
    FUN_2011f58c, FUN_2011f398, FUN_2011f2fc ; FUN_20005b6c(100)
    FUN_20119304           RSPI3 set-up                                             (3.5)
    FUN_20121c24(0), FUN_20121c88 ; FUN_20005b6c(20000) ; FUN_201211b4    sub-CPU link start
    FUN_20200668, FUN_20200368        RSPI0 set-up                                  (3.3)
    ...
    if (PPR1 & 0x80) {     SCEN high
        FUN_2011d1d4()     FPGA configuration                                       (3.2)
        FUN_2011d328()     C5517 start                                              (3.3)
        FUN_2011d3e0()     SHARC boot                                               (3.4)
    }
    ...
    FUN_2011e7b4, FUN_2011afe4
    FUN_201196a0, FUN_20119664, FUN_201196dc     identity words -> version slab     (3.5)

The result of `FUN_2011d1d4` (1 = CONF_DONE seen) is not used by the caller. Wrong or missing
versions only raise the modal alerts 2 / 3 later (`FUN_200799d8`).

### 3.1 Port set-up `FUN_2011c458(0)` (the pins of this subsystem)

One 16-bit write per register, ports in ascending order, per port P, PIBC, PBDC, PM, PMC, PIPC:

| Port | P | PM (1 = input) | Meaning for this subsystem |
|---|---|---|---|
| 2 | 0x7000 | 0x87E8 | nCONFIG out **low**; nSTATUS, CONF_DONE in; WLAN power/inhibit/reset low; DSP_CK/STB/SO high |
| 3 | 0x0402 | 0x1BC8 | DSPCK 0, DSPCS 1, DSPR 0; RXS/VRXS/URXS low |
| 4 | 0x1000 | 0xE0FF | RBT_CK/CS/DO/DI inputs; DRESDD out low; **SCTXS out low**; BT off; ESTA high |
| 5 | 0x0008 | 0x07F6 | TRAS low, SCTXD high |
| 6 | 0x0000 | 0x0058 | MDAT, MCK, RFSTB, PASTB low (serial bus of the RF/PA shift registers) |
| 7 | 0x8808 (+UPWS kept) | 0x17D7 | **PWRS high**, PSVS high, SCTRG high, DRESD low, DSP_PD low; HSK0/HSK1 in |
| 10 | bit 3 high, rest low | 0x0083 | RESL low (set high later, see above) |

[E]: executing the function gives exactly these pin states (`out/emu_dspfpga.json`, test `stock`).

### 3.2 FPGA configuration `FUN_2011d1d4` (Passive Serial)

1. `PSR2 = 0x00040004` (nCONFIG high); wait until nSTATUS reads high.
2. `PSR2 = 0x00040000` (nCONFIG low); wait until nSTATUS reads low.
3. `FUN_2011cdec(0)`: STBCR10 bit 3 = 0 (RSPI4 clock on); SPCR 0, SSLP 0, SPPCR 0x20, SPCKD/SSLND/SPND 0,
   SPSCR 0, **SPBR 0, SPDCR 0x20, SPCMD0 0x0780** (8-bit frames, mode 0, SSL kept asserted), SPBFCR
   0xF0 then 0x30; interrupts 282-284 disabled; P4_0..3 to alternative 7 (PBDC 0, PFC 0, PFCE 1,
   PFCAE 1, PIPC 1, PMC 1). Bit rate P1/2 = 32 MHz.
4. `FUN_2011cf84(0, 0x180008, 30)`: bytes `03 18 00 08` into SPDR, `SPCR = 0xC8`, wait for SPSR.TEND.
   The READ command is sent **while nCONFIG is still low**.
5. `PSR2 = 0x00040004` (nCONFIG high); wait until nSTATUS reads high.
6. `FUN_2011d01c(0x80000)`: eight 0xFF bytes by hand, receive FIFO drained; DMAC channel 1
   (CHCFG 0x01300261, DMARS 0x132 = RSPI4 receive) copies 0x80000-8 received bytes into one dummy
   byte at 0x20380b44; SPDCR.TXDMY = 1 lets the RSPI clock by itself as long as the DMA drains it.
7. Poll: CONF_DONE (PPR2 bit 7) high -> `FUN_2011d0fc` (TXDMY off, DMA stopped), `FUN_20005b6c(100000)`
   = 100 ms, result 1. DMA finished without CONF_DONE -> result 0. Time-out: counter 0x20380bce
   reaches 30 (a slow periodic tick; period not determined).
8. `FUN_2011d128`: SPCR 0, P4_0..3 back to port inputs, RSPI4 clock off; nCONFIG stays high.

[E]: the stock code clocks 352,264 bytes in the model (CONF_DONE after 348,812; the DMA runs on
until the poll notices), result 1.

### 3.3 C5517 start `FUN_2011d328`

1. `FUN_20119520(3, 0)`: RSPI3 word `02 00 00 30` (3.5) = boot select 3.
2. `FUN_20005b6c(1000)` (1 ms).
3. `FUN_20200534`: `PMSR4 = 0x01000100` = P4_8 becomes an **input**: R631 pulls the C5517 reset high.
4. `PSR7 = 0x40000000`: DSP_PD (C5517 INT0) low.
5. `FUN_201fb8e8`: runs the RSPI0 link state machine until the version report arrived, 2 s limit,
   then one retry of 0.4 s (`DAT_201fbd50/54`). `FUN_20202650` returns the "version seen" flag.

The C5517 ROM boot loader reads the `09AA` table at flash address 0, the second-stage loader in it
the table at 0x10000 (`DSP705_RE.md`, local RE notes, not published); the path flash <-> C5517 is inside the FPGA [A, from the
boot-select word and the schematic: the C5517 SPI pins go to the FPGA only].

RSPI0 link (`FUN_20200368`): STBCR10 bit 7 = 0, P2_12..15 alternative 2, SPBR 3, SPDCR 0x20,
SPCMD0 0xE78C, DMA channel 5 both ways, interrupts 271 and 46. Frames `LEN type payload FF`
(`FP705_DSPREADY_RUNBOOK.md`, local RE notes, not published): the first frame stock sends is the version request `03 00 00 FF`; the
answer is type 0, LEN 0x16, DV DSP version text at payload offset 8 ("1.41" expected by
`FUN_200799d8`).

### 3.4 SHARC boot `FUN_2011d3e0`

1. `FUN_20119520(1, 1)`: word `02 00 00 90` = boot select 1; 1 ms.
2. `FUN_2011cdec(1)`: RSPI4 as in 3.2 but **SPBR 1, SPDCR 0x60, SPCMD0 0x0380** = 32-bit frames, 16 MHz.
3. `FUN_2011cf84(1, 0x40008, 20)`: one word `0x03040008`, `SPCR = 0xC8`, wait TEND.
4. `PSR7 = 0x00200020`: DRESD high (SHARC out of reset); 0.5 ms; receive FIFO drained.
5. Handlers: 283 (SPRI4) -> 0x2011d378, 521 (pin interrupt TINT105 = P7_6 = HSK0) -> 0x2011d35c.
   `SPCR = 0xE8`, `SPDR = 0xFFFFFFFF` (first word).
6. SPRI4 handler, per received word: read SPDR; **HSK0 high**: if counter < 0x40000 then counter += 4
   and `SPDR = 0xFFFFFFFF`, else counter = -1 (done). **HSK0 low**: enable interrupt 521 and return;
   its handler writes the next `0xFFFFFFFF` without counting.
7. Main loop: leaves when **HSK1 is low**, or on the time-out (counter 0x20380bce >= 20), or when
   the transfer is done and a second tick counter passed 100.
8. `FUN_2011d128` (RSPI4 off), `FUN_20119520(2, 1)`: word `02 00 00 A0` = boot select 2.
9. Wait while HSK1 is low (same time-outs). Return 0.

So the SHARC is booted as an SPI slave: it sees the flash output behind the FPGA while the CPU is
the clock master; the stream is flash 0x40008 onward, at most 0x40004 + 4 bytes per pause.

### 3.5 RSPI3: the FPGA / IF-DSP command port, and "DSP ready"

Set-up `FUN_20119304`: STBCR10 bit 4 = 0; P3_0..3 alternative 8 (PFC, PFCE, PFCAE, PIPC, PMC all 1)
[E]; SPCR 0x08, SPPCR 0x20, SPBR 1, SPDCR 0x20, SPCMD0 0xE70C (8-bit frames, SSL negated between
bytes, clock divided by 8), SPBFCR 0xF2 then 0x32; interrupt 280 (SPRI3) -> `FUN_2011913c`; MTU2
interrupt 162 and the pin interrupt 521 (HSK0) -> `FUN_20118e68` pace the state machine.

A word is four bytes, MSB first, sent with `SPCR = 0xE8`:

| Word | Sender | Meaning |
|---|---|---|
| `02 00 00 (flag<<7 \| sel<<4)` | `FUN_20119520` -> 0x20118e00, sent directly | boot select: 3 = C5517 on the flash, 1 = SHARC listens to the flash, 2 = run |
| `E0 00 00 0x`, x = record<<1 \| half | `FUN_201195b0` | identity request: record 0 DSP program, 1 FPGA, 2 DSP data |
| `80 00 00 00` | `FUN_20118e68` state 3 with HSK0 low | poll; then wait for HSK0 (pin interrupt or time-out) |
| `FF FF FF FF` | `FUN_20118e38` (state 6) | read clock: the four received bytes are the reply word |
| anything else | queue `FUN_20118d80` (0x4A entries) | parameters; sent only while HSK0 is low |

Reply words carry their class in the top nibble (`FUN_20118fa4`); class F is the identity reply:
`FUN_2011955c` turns `0xF0333036` into "3.06" in the version slab 0x203e1b30 (+0x10 DSP program,
+0x1D FPGA, +0x2A DSP data). `FUN_201195b0` reads up to 18 times. **This is the first exchange with
the IF-DSP and the stock criterion for "DSP present with the right firmware".** [E]: with a model
that answers `F0333036 / F0333030 / F0333030` the stock code fills the slab with "3.06", "3.00",
"3.00".

## 4. Rails, and why the probes cannot transmit

Nothing of this subsystem works without **PWRS (P7_15)**: IC553, all FPGA rails and both DSP cores
are behind it [SM p80: Q21/Q22 5R3V, IC31 5VA, IC41 3R3V; p81: IC201 1R2V; p83: IC501 1R8V, IC502
FPGA1R0V, IC503 FPGA2R5V from 3R3V; p84: IC601 DV1R3V from 1R8V]. The same enable also switches
IC351 (3R3VA), IC353 (2R8VA) and IC417. PWRS also goes to the PA unit (its 5 V regulator IC151,
SM p94) and 3R3V/5R3V/5VA feed the RF unit. There is no smaller rail to switch; the alternative
would be not to probe at all.

**What PWRS does not switch:** the drain supply of the final transistors (Q945) is live whenever DC
or the battery is connected, with PWRS on or off. And the bias path - bias DAC IC131 into the bias
op-amps IC916 - has no TXS gate of its own. With PWRS on, what keeps the PA dark is therefore
exactly this: **RESL low** (the bias DAC is held in reset), **no strobe on DPSTB / DMSTB** (both
pins stay inputs: nothing can be latched into a DAC), and **SCTXS low** (no TX request to the
sub-CPU). All three are properties of the pin set below; none of them is ever changed by a probe.

What the probes switch, in this order, and why. It is ONE pin set for every probe step that raises
PWRS (`rails_pwrs_on()` in `main/probes/common/rails.c`, used by `panel` step 2 and by `df_rails_on()`
in `main/probes/dsp_common/dspfpga.h`): the levels the stock port set-up FUN_2011c458(0) writes, pin for
pin. Two tests execute the stock function and compare every pin with the table compiled into the
probes (`idle_set` in `emu/dspfpga`, `stockreplay` in `emu/uimodel`):

| Pin(s) | Level | Why |
|---|---|---|
| WI_PWS, WI_NHIB, WI_NRESET (P2_0/1/4), BTPWS, BTRST (P4_10/11) | low | WLAN and Bluetooth modules stay unpowered / in reset: no other RF source wakes up |
| RBT_CFG (P2_2) | low | FPGA held in reset: all its I/O high-impedance |
| DRESD (P7_5), DRESDD (P4_8), DSP_PD (P7_14) | low | both DSPs in reset |
| **SCTXS (P4_9)** | **low** | no TX request to the sub-CPU (R939 also pulls it down); read back **on the pin** (bidirectional mode, PPR) before PWRS rises: a line that does not read low = PWRS refused |
| RXS, VRXS, URXS (P3_13..15), TRAS (P5_0) | low | stock idle; TRAS is the SEND output of the accessory connector |
| MDAT, MCK, RFSTB, PASTB (P6_0/1/2/5) | low | the serial bus of the RF/PA shift registers and DACs is defined, not floating |
| RESL (P10_6) | low | RF/PA shift registers and bias DACs held in reset (stock releases it later; the probes never do) |
| DSP_CK/STB/SO, DSPCS, ESTA, PSVS | high | stock levels of these outputs (ESTA: function not determined, stock level used) |
| DCR_PLAY (P2_11), DSPCK, DSPR (P3_0/2) | low | stock levels |
| P1_2..P1_5 | high (= released: I2C lines; P1_2/3 RTC / charger bus) | stock level (P1 \|= 0x3C, PM1 = 0xFFC0). A static level; no RIIC access, no clocking. P1_0/1 (EEPROM bus) are not touched |
| PSC (P11_0) | high | stock level (P11 = 0x0001); function not traced |
| DMSTB (P6_3), DPSTB (P6_6) | **input** | as in stock at this point (PM6 = 0x0058): no DAC strobe can occur |
| **PWRS (P7_15)** | **high** | last, in the same register write as PSVS, as stock does |

Not touched although stock sets them: the touch-controller, LCD, codec-control and SSIF pins (other
probes own them), SCTXD / SCTRG (sub-CPU link: left as inputs, at the level the board's resistors give them during
every reset), GPS power / reset (P11_1/2: inputs here, stock drives them low), ports 8, 9 and the
service image's own pins (LED, SD, UPWS, [POWER]).

Why this cannot key the transmitter or drive the PA:
1. **TXS / VTXS / UTXS are outputs of the sub-CPU IC901** (PC6, PC7, PC8; SM p86), not of the main
   CPU, the FPGA or a DSP. The sub-CPU raises them on a command frame over SCIF3 and on SCTXS. The
   probes send nothing on SCIF3 (the module is never enabled, SCTXD/SCRXD/SCRES/SCTRG are not
   touched) and hold SCTXS low.
2. The PA bias DAC and the RF-unit shift registers stay in reset (RESL low) with their bus idle,
   and the DAC strobes DPSTB / DMSTB are never driven. This matters more than the rail: the final
   transistors' drain supply is always live (see above), so "no bias" is the protection, not "no
   supply".
3. It is the state the stock firmware itself is in on every power-on between `FUN_2011c458` and the
   loaders (tens of milliseconds), then between the loaders (more than a second). The probes hold
   these states longer (at most the time limit, 60 / 90 s by default), they do not create new ones.
   What stock adds in between (RF-unit bus, RESL high, sub-CPU link) the probes leave out, which is
   the more conservative side.
4. The IF-DSP gets only boot-select, poll, identity and read words (3.5). No mode, frequency, gain
   or TX parameter is ever sent; the test suite fails if any other word appears on RSPI3.
5. Exit: FPGA and both DSPs back to reset, PWRS low and the pins that were high released in the
   same instant, the low ones 100 ms later (`df_rails_off()` -> `rails_pwrs_off()`). If a probe
   hangs or faults, the common runtime's watchdog resets the CPU within about 0.13 s; reset makes
   every pin an input and PWRS drops (pull-down, see `main/probes/common/rails.h`). The watchdog is
   mandatory and never stopped while PWRS is on: a step that can switch PWRS refuses to run
   without it (options bit 0 -> `bad00002`); SD-log lines are kept in RAM and written after the
   rails are off; a console line is written only when it fits the service image's queue as a
   whole (no wait possible), otherwise it is skipped on the console and counted. Every wait in
   the boot code has its own bound: the SHARC boot loop ends after 10 s or 0x4000 uncounted
   (flow-control) words at the latest, polls q / [POWER] / the time limit every 256 words and
   once per millisecond while it waits for HSK0. The time limit is capped at 600 s.

Residual risk, stated plainly: a running, unparametrised IF-DSP is a state the stock firmware
passes through but does not stay in. Whether it emits anything on its DAC path is unknown; without
TXS there is no powered TX chain behind it. Use a dummy load for `dsp_boot`.

## 5. Probes

`main/probes/fpga_cfg` and `main/probes/dsp_boot`, usage and expected output in `docs/PROBES.md`. Never
written: IC553 (the only opcodes in the code are 0x03 and 0x9F, checked in `df_flash_begin()`), the
main flash, the boot stage, the EEPROMs. Differences from stock, all deliberate:

| Stock | Probe |
|---|---|
| interrupt + DMA driven | polled; SPCR 0x48 instead of 0xC8/0xE8 (no interrupt enables) |
| FPGA: 8 bytes, then DMA with TXDMY, up to 0x80000 bytes; the transfer runs on after CONF_DONE until the main loop stops it (3,452 bytes more in the model run) | 8-byte bursts with 0xFF, clocks 512 bytes (4096 DCLK cycles) on after CONF_DONE so that the device can finish its initialisation, as stock's overrun does; CRC-32 of what the flash sent |
| no check of nSTATUS during the transfer | stops when nSTATUS falls (bitstream rejected) |
| C5517: DMA frame assembler | request `03 00 00 FF`, then 48 read clocks, raw bytes printed (best effort, see 8) |
| SHARC: SPRI4 + pin interrupt, no bound of its own | same word count and flow control, HSK0/HSK1 polled once per word; bounded (10 s, 0x4000 uncounted words); "started" is reported only if at least one word was clocked and HSK1 came back high after boot select 2 |
| identity through the 0x4A-entry queue | the same words in the same order, 2 ms / 20 ms waits |
| - | IC553 JEDEC ID, region headers, CRC-32 (read-only, 32-bit frames like the SHARC boot) |
| - | FPGA configuration from a RAM image, bit-banged on P4_0 (DCLK) / P4_3 (DATA0), IC553 deselected |

## 6. Emulation

`emu/dspfpga/__init__.py` models ports (every pin edge in order), PWRS, RSPI0/3/4 (FIFOs, frame
size, SSL keep, pin-function check), IC553 from the image decoded from the user's .dat (or a dump:
`IC553_IMAGE=`), the FPGA in Passive Serial (accepts exactly the stored bitstream; a wrong byte pulls
nSTATUS low), the boot-select / identity port, the SHARC boot listener with HSK0 pauses and HSK1,
the C5517 version answer, and - for stock - DMAC channel 1.

- `emu/dspfpga/rig.py`: service image + USB console + a probe started with the monitor's own `go`.
  The model polices the run: port writes outside the probe's pins, a flash opcode other than
  READ/RDID, SCTXS not low while PWRS is on, PWRS switched on with a pin of the shared idle set not
  at its stock level, RSPI used without its pin function or clock, FIFO overruns, a watchdog gap,
  the watchdog stopped or the SD log called by the probe while PWRS is on, an unexpected word on
  RSPI3 - each is a violation and fails the test. SCTXS is modelled with its pull-down (R939).
- `emu/dspfpga/stock.py`: the stock main application (decoded from the .dat) in a bare Unicorn
  machine; `FUN_2011c458`, `FUN_20119304`, `FUN_20200668/368`, `FUN_2011d1d4`, `FUN_2011d328`,
  `FUN_2011d3e0` and the three identity functions are called unmodified against the same model
  (stubs only for the delay, the RTOS yield and the GIC helpers; their interrupt handlers are
  called when the model raises the source).
- Result: the stock code configures the model FPGA (result 1), boots the model SHARC with flow
  control, and reads "3.06 / 3.00 / 3.00". The normalised traces of stock and of `dsp_boot` are
  identical, 34 of 34 events (`docs/evidence/dspfpga_trace_compare.txt`). Byte counts differ as
  expected: FPGA 352,264 (stock, DMA overrun) vs 349,328 (probe: 512 bytes after CONF_DONE); SHARC 145,404 vs 144,348 (the
  model accepts after the used length of region 1; stock notices HSK1 a little later).
- `emu/dspfpga/test_dspfpga.py`, 20 tests, in `run_tests.sh`: image layout, step 0 touches nothing,
  refusals, IC553 check (CRCs equal the image), FPGA from IC553 with the watchdog, hold + quit,
  damaged / erased bitstream, FPGA from RAM in both bit orders + bad image, flash not answering,
  full DSP boot, SHARC that never signals, stock run, trace comparison, upload over the console;
  and from the review round: `idle_set` (the shared pin set = stock FUN_2011c458, SCTXS stuck high
  refuses PWRS), `boot_bounded` (a SHARC that stalls the boot loop: HSK0 low twice after every
  word / low for 0.4 s after every word; ends by its own bounds, q, [POWER], the 5 s limit),
  `rails_quiet` (no SD-log call and no watchdog stop while PWRS is on; a host that stops reading
  cannot stall the probe), `no_wdt_refused`, `wdt_pwrs` (hang and crash in the hold phase: reset
  within one watchdog period, all pins inputs), `entry_checks` (wrong load address, wrong FRQCR,
  600 s cap, SHARC skipped = no hold, HSK1 low before the first word is not a start).
- `python3 emu/dspfpga/run_probe.py dsp_boot 1` shows the console text and the model trace of a run
  (`docs/evidence/dspfpga_console.txt` holds the three steps of the planned hardware session).
- The existing suites are unaffected: core 29/29, integration 3/3, usbmon 9/9 in the same tree.

Model assumptions [A] (the probes print what they see, so hardware will show where they are wrong):
nSTATUS follows nCONFIG at once; SCEN reads high until the design runs; HSK0 and HSK1 are high
while the SHARC is in reset; the SHARC pulls HSK1 low after the used length of region 1 and raises
it after boot select 2; HSK0 low pauses every 0x3000 words; the C5517 answers the version request
in the next read; replies appear on the FFFFFFFF word.

## 7. What the hardware session should record

`fpga_cfg` step 1 and 2, then `dsp_boot` step 1 (commands in `docs/PROBES.md`). Compare with
`main/probes/dsp_common/dspprobe.py expect inputs/705E140.dat`:
JEDEC `9d6015`; region CRCs as in section 2 (regions 0-3 differ if the radio's DSP parts are from
another firmware version: then the tags tell which); `CONF_DONE=1 after 348816 bytes` (348,812
rounded up to the 8-byte burst) and the CRC printed by `expect ... --clocked 348816`.

## 8. Unknowns that only hardware can answer

| Question | What the probe shows | If it differs |
|---|---|---|
| Does IC553 answer with the FPGA in reset and only PWRS on? | step 1: JEDEC ID line | `000000`/`ffffff`: rail or bus; check 3R3V, nothing else is attempted |
| nSTATUS / CONF_DONE timing; does the FPGA need more clock after CONF_DONE? | step 2: `CONF_DONE=1 after N bytes`, then the hold report (SCEN, HSK0/1) | CONF_DONE=0 with correct CRC: timing or the FPGA needs a clock source not running |
| What is SCEN, really? | reports before / after configuration | informational |
| Do the DSPs get MCLK right after configuration (reference oscillator running without the RF-unit set-up that stock does first)? | `dsp_boot`: C5517 version frame, SHARC HSK lines | no answer from both: likely no clock -> the RF-unit bus set-up (`FUN_2011eb90`..`FUN_2011f2fc`, RESL) must be analysed and added |
| HSK0 / HSK1 idle levels and behaviour during the SHARC boot | `sharc:` lines: levels at release, pauses, bytes clocked, HSK1 | stock leaves its loop at once if HSK1 starts low; the numbers tell |
| How many bytes the SHARC takes | bytes clocked | - |
| C5517: does the version come in the read after the request, is DSP_REQ a "data ready" line? | raw `dv:` dumps + DSP_REQ level | adapt the read (stock assembles the frame over several DMA blocks) |
| Identity reply timing (2 ms / 20 ms waits are guesses for 0x3C0 / 0x14E0 MTU ticks) | `ifdsp:` lines, unsolicited words | lengthen the waits |
| Tick period of the stock time-outs (30 / 20 counts) | - | not needed by the probes (3 s / 2 s used) |
| Level of FPGA MSEL2, SHARC BOOT_CFG2 | - | not needed: stock uses PS and SPI-slave boot |
