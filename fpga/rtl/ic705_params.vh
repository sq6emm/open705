// IC521 open FPGA design: every rate, width and constant in one place.
// fpga/model/ic705model.py mirrors these; `make check` (gen_tables.py --check) compares them.
// Tags as in docs/research/fpga_design_spec.md: [C] confirmed, [G] chosen/guessed.
`ifndef IC705_PARAMS_VH
`define IC705_PARAMS_VH

// ---- clocking -------------------------------------------------------------------------------
// Every DAI link runs in one 48 kHz frame of 2 x 32-bit slots (Icom's SPCTLx: I2S, SLEN 32, left
// first, all SPORTs slaves of BCLK/FRM) [C]. MCLK = 256 fs = 12.288 MHz: the AK4951 codecs run in
// EXT slave mode with CM1-0 = 00 (MCKI = 256 fs) at fs = 48 kHz (TWI writes 01h/06h of Icom's DSP
// program) [C], and the SHARC's PLL setup (PMCTL PLLM = 20, PLLD = /2, INDIV = 0) gives
// CCLK = 20 x CLKIN = 245.76 MHz [C decode]. 64.512 MHz / 12.288 MHz = 21/4: MCLK comes from the
// FPGA's PLL (mclk_gen.v). BCLK and FRM are integer divisions of clk_sys.
`define P_FS_HZ        64512000   // X411 TCXO = ADC clock = clk_sys [C]
`define P_FRAME        1344       // clk_sys per FRM period: 48 kHz [C rate]
`define P_BCLK_DIV     21         // BCLK = 3.072 MHz = 64 fs (2 x 32-bit slots) [C]
`define P_BCLK_LOW     10         // BCLK low for 10, high for 11 clk_sys
`define P_MCLK_MUL     4          // MCLK = clk_sys * 4 / 21 = 12.288 MHz (PLL)
`define P_MCLK_DIV     21

// ---- DC-DC converter sync outputs (dcsync.v) -----------------------------------------------
// Dividers of clk_sys that EVERY converter on the net accepts, 5 % clear of each data-sheet limit
// [D: tps62110.pdf p.7, 9.3.6; tps62300.pdf p.5; adp2370_2371_archive.pdf Table 1]:
//   DCCLK1 (IC1 TPS62110 0.8 .. 1.4 MHz, IC2 / IC3 ADP2370 0.8 .. 1.6 MHz with FSEL = VIN):
//     common window 0.84 .. 1.33 MHz -> N = 49 (1.3166 MHz) .. 76 (0.8488 MHz); 64 = 1.008 MHz
//   DCCLK2 (IC41, IC201, IC501, IC502 TPS62300, 2.65 .. 3.35 MHz):
//     window 2.7825 .. 3.1825 MHz -> N = 21 (3.072 MHz) .. 23 (2.8049 MHz)
// quartus/check_pins.py --full recomputes these from the data-sheet numbers and fails the build
// if a divider in the window would leave a range. Which frequency Icom uses is not known [G]:
// the power-on state is static low (cmd_snoop.v dc_cfg = 0), the frequency is set at run time.
`define P_DC1_NMIN     8'd49
`define P_DC1_NMAX     8'd76
`define P_DC2_NMIN     8'd21
`define P_DC2_NMAX     8'd23
`define P_DC_OPCODE    8'hA7      // our own command word (not a stock RSPI3 opcode): A7 mm n1 n2

// ---- CPU command-bus snoop (cmd_snoop.v) ---------------------------------------------------
// The RSPI3 word is four 8-bit frames with DSPCS negated ~0.53 us between them (SPCMD0 0xE70C,
// SSLKP = 0, 2 Mbit/s); the CPU leaves >= 5 us between words (dsplink.c gap(5); stock ~20 us).
// DSPCS high for this many clk_sys cycles restarts the word alignment: 160 = 2.48 us.
`define P_SNOOP_IDLE   8'd160

// ---- route 1 (SHARC SPI-slave boot) options and the debug read-out (2026-12-08) ------------
// A8 00 00 oo (our own word, strict commit like A7): oo bit 0 = 1 -> RBT_CS_IF (the SHARC's SPI_DS_I)
// is PASSED straight from RBT_CS as before; 0 (reset) -> held deasserted through the CPU's READ
// command and asserted only after RBT_CK has been quiet for P_DS_QUIET clocks after it. ADSP-214xx
// HWR 24-14: "for SPI slave boot SPI_DS_I should only be asserted after RESETOUT has deasserted";
// RESETOUT = 4096 CLKIN = 333 us after DRESD (DS tCORERST), the CPU clocks the stream 500 us
// after DRESD (stock FUN_2011d3e0, diag ifdsp_stream / mb_sharc_ram): 420 us is between the two.
`define P_R1_OPCODE    8'hA8
`define P_DS_QUIET     15'd27095  // 420 us of clk_sys
`define P_DBG_MAGIC    8'hA9      // debug read-out frame (dbg_port.v)
`define P_DBG_ID       32'h705DF0D1
`define P_DBG_VERSION  32'h46441708  // "FD" design revision 23 (OWN22A: OWN20W (OWN19 RDS + wide IQ words AB / AC, 46441308) + the DV-DSP boot buffer of OWN21E (46441608) on words AD / AE; OWN18 was 46441108)
`define P_ADC_SPI_OPCODE 8'hAA  // AA 00 cc kk: write the AD9266 list on candidate kk (adc_spi.v), cc bit 7 = go,
                                // bit 0 = only the format probe 14 = 80 / 81 + FF = 01, bit 1 = probe value 81
// ---- DV-DSP boot buffer (dvboot.v, OWN21D, docs/DVDSP.md 3): our own words, strict commit like A7 / A8 / AA
`define P_DVB_OPCODE   8'hAD      // AD 0f 00 00: f bit 0 serve, bit 1 clear the counters
`define P_DVB_DATA     8'hAE      // AE 0a aa dd: one byte at address aaa (OWN21E; ignored while serving)
`define P_DVB_AW       12         // 4 KiB buffer (4 M9K)
`define P_DAC_REV_DEFAULT 1'b0  // DAC ball order after reset: 0 forward (R11 = DB0), 1 reversed (R11 = DB11)
`define P_ADC_SPI_BOOT_K 5      // candidate written at start-up: k = 5 = CSB P2, SCLK P1, SDIO N1 (radio probe
                                // 2026-12-09, out/radio2/adcprobe_run.txt: format flipped at once, twice)
`define P_TX_TMAX      32'd64512000    // 1.0 s of clk_sys: key word 00 bit 23 must be re-sent within it
                                       // (the IF-DSP's own refresh rule, 2026-12-09; 200 ms recommended), 2026-12-08
// DC-DC sync after reset (2026-12-08, radio run fpga_own8_dcdc.txt): with DCCLK static low the
// converters run in power-save and their bursts put +-300..520 Hz sidebands on the audio (SINAD
// 31.8 dB); forced PWM (A7 AA 00 00) and sync (A7 55 36 15) both gave 57.5 dB. Power-on default:
// sync, DCCLK1 = clk / 54 = 1.1947 MHz, DCCLK2 = clk / 21 = 3.072 MHz, N = complement of P
// (ICOM's nets are named as clock pairs DCCLKx_P / _N; its real frequency is not measured).
`define P_DC_DEFAULT   24'h553815  // OWN18: DCCLK1 = clk / 56 = 1.152 MHz (no harmonic in 160..12 m or CB; only 28.8 MHz), docs/BIRDIES.md 3

// ---- transmit ban ---------------------------------------------------------------------------
// The synthesised design never transmits: ic705_core's TX_EN parameter defaults to 0, which ties
// the DAC to mid-scale and AMS low whatever word 00 bit 23 says (the DUC is then removed by
// synthesis). Only the DUC test bench (tb_top) sets TX_EN = 1.

// ---- converters -----------------------------------------------------------------------------
`define P_ADC_W        16         // AD9266 [C]
`define P_ADC_PINS     8          // interleaved D1_D0..D15_D14 [C]
`define P_ADC_OFFSET_BINARY 0     // format assumed until adc_capture's detector decides: two's
                                  // complement, as measured with ICOM's DSP 3.06 running [M 2026-12-08]
`define P_DAC_W        12         // 12 balls on banks 4/5 [G]
`define P_DAC_OFFSET_BINARY 1     // [G]

// ---- NCO --------------------------------------------------------------------------------------
`define P_NCO_AMP      130900     // peak of the 18-bit sin/cos table
`define P_NCO_KPI      51472      // round(2*pi*2^13): Taylor correction scale
`define P_HZ2INC_K     1116964193 // round(2^56 / fs): inc = (Hz*K + 2^23) >> 24

// ---- datapath ---------------------------------------------------------------------------------
`define P_DW           18         // width between blocks
`define P_MIX_SH       15         // mixer: (x16 * c18 + 2^14) >> 15

// RX DDC -> DFR_RXIF: CIC5 /168 -> 384 kS/s, FIR 256 taps /8 -> 48 kS/s, 24-bit out
`define P_RX_R         168
`define P_RX_G         37         // ceil(5*log2(168)); CIC out = rnd(acc, 37)
`define P_RX_NT        256
`define P_RX_D         8
`define P_RX_SH        11         // FIR out = rnd(acc, 11), saturate to 24 bits
`define P_RX_OW        24

// Scope DDC -> DFR_SCIF + DFR_WFM R: CIC5 /21 -> 3.072 MS/s, then a CIC10 decimating by
// D = trunc(1536 / span_kHz) (the D of opcode 0x31 bits 8..0) -> fs = 3.072 MHz / D, the rate
// Icom's DSP assumes [C]. Gain D^10 / 2^round(10 log2 D): the residual the DSP corrects from
// 0x31 bits 15..9 x 6.02 dB (0x126cec, 0x12c5ad) [C for the DSP side, G for our filter].
`define P_SC_R         21
`define P_SC_G         22         // 21^5 / 2^22 = 0.974
`define P_SCW_R        10         // wide scope (D = 0): CIC5 /10 -> 6.4512 MS/s, +-1 MHz usable
`define P_SCW_G        17         // 10^5 / 2^17 = 0.763 (-2.35 dB against the CIC5 /21 path)
`define P_SC2_N        10
`define P_SC2_DMAX     320        // D clamped to 1..320 (span >= 5 kHz gives D <= 307)
`define P_SC2_W        102        // 18 + ceil(10 log2 320)
`define P_SC2_PRE      5          // out24 = sat(rnd(y * 2^5, S)), S = round(10 log2 D)
`define P_SC_OW        24
`define P_SC_NBURST    2048       // samples per sweep (the DSP's FFT length) [C]
`define P_SC_PERIOD    1600       // frames per trigger period (1/30 s) [G, as the emulator]

// WFM DDC -> FM discriminator -> DFR_WFM L: CIC5 /42 -> 1.536 MS/s, FIR 128 taps /4 -> 384 kS/s,
// CORDIC phase difference (+-75 kHz = +-0.5 FS [G]), FIR 256 taps /8 -> 48 kS/s audio + level
`define P_WF_R         42
`define P_WF_G         27
`define P_WF_NT        128
`define P_WF_D         4
`define P_WF_SH        19
`define P_WF_OW        16
`define P_WA_NT        256
`define P_WA_D         8
`define P_WA_SH        11
`define P_WA_OW        24
`define P_DISC_K       1311       // audio18 = sat18(rnd(dphase24 * 1311, 16)): 0.02 = 1.28 / 64
`define P_CORDIC_IT    18
// 20261218 (OWN19): RDS baseband. MPX (discriminator, 384 kS/s) x exp(-j 2 pi 19 n / 128) (57 kHz; 128-entry table, amplitude
// 131071, product >>> 17), FIR 256 taps /8 (2.5 kHz pass, 8 kHz stop, coef_rd.hex) x 2^(17 - 9) -> 48 kS/s complex 24 bit,
// on DFR_RXIF instead of the receiver IQ while opcode 22 byte 2 (demodulator) = 0x0F (WFM)
`define P_RD_NT        256
`define P_RD_D         8
`define P_RD_SH        9
`define P_RD_OW        24
`define P_RD_STEP      19
`define P_RD_MODE      8'd15      // WFM

// TX DUC <- DFX_TXIF: 48 kS/s, 24-bit, L = Q, R = I [G order, as DFR_RXIF]. |z| = 0.25 FS is
// Icom's full drive (FM key-down carrier: L and R at -15 dBFS [C by run]), so the input is x4:
// sat18(in24 >>> 4) -> FIR 256 taps x8 -> CIC5 x168 -> mixer
`define P_TX_IN_SH     6          // 2026-12-09: link 1.0 FS = 18-bit FS (AM peaks to 0.70 FS fit; carrier 0.2645 FS)
`define P_TX_NT        256
`define P_TX_L         8
`define P_TX_FIR_SH    16         // h sums to 8 * 2^16
`define P_TX_R         168
`define P_TX_CIC_W     50
`define P_TX_CIC_SH    30         // gain 168^4 / 2^30 = 0.742
`define P_DAC_SH       21         // DAC = sat12(rnd(I*cos - Q*sin, 21)); 2026-12-15: was 23, +12.04 dB DAC level (630 m drive = ICOM level; the clip moves to the 12-bit DAC, the 18-bit path keeps 1.0 FS)

// ---- wide IQ (OWN20W, docs/BANDWIDTH.md) -------------------------------------------------------
// Receive, our own word AB mm gg oo (strict, like A7): mm = 0 off (reset: the scope / WFM links as
// before), 1 = 96 kS/s 16 + 16 bit on DFR_SCIF, 2 = 192 kS/s 16 + 16 bit on DFR_SCIF + DFR_WFM,
// 3 = 384 kS/s 8 + 8 bit on both; gg bits 3..0 = gain 2^g; oo bit 0 = counter test pattern,
// bit 7 = restart (zero frames, marker frame, then data). Chain: the scope DDC (NCO = FP + word 12
// offset, CIC5 /21, CIC10 /d with d = P_WB_Dm) -> rnd(>> P_WB_IN_SH) -> FIR 96 taps /2 (coef_wb.hex,
// inverse-CIC pass band to 0.443 fs, stop band from 0.557 fs) -> 24 bit -> gain -> 16 / 8 bit.
`define P_WB_OPCODE    8'hAB
`define P_WB_NT        96
`define P_WB_D         2
`define P_WB_SH        11
`define P_WB_OW        24
`define P_WB_IN_SH     5          // the CIC10 output is y18 << 5 (d = 4, 8, 16: gain exactly 1)
`define P_WB_PRE       32         // zero frames before the marker frame
`define P_WB_D1        16
`define P_WB_D2        8
`define P_WB_D3        4
`define P_WB_MARK      32'h705AA500   // marker: L = MARK | mode << 4 | line, R = ~L
// Transmit, our own word AC 01 gg 3C (strict; 3C = P_WT_KEY, any other AC word = off = the 48 kS/s 24-bit link, reset state):
// 192 kS/s 8 + 8 bit: 4 samples per frame on DFX_TXIF (L = {Q1, I1, Q0, I0}, R = {Q3, I3, Q2, I2}),
// x18 = sat18(s8 * gg << P_WT_IN_SH) (gg = 128: 8-bit full scale = 18-bit full scale) -> FIR 192 taps x4
// (coef_wt.hex) -> 768 kS/s -> CIC5 x84 (shift P_WT_CIC_SH: 84^4 / 2^26 = 0.742, as the x168 path) -> mixer.
`define P_WT_OPCODE    8'hAC
`define P_WT_KEY       8'h3C      // low byte of the word that switches the wide transmit path ON; any other AC word switches it off
`define P_WT_NT        192
`define P_WT_L         4
`define P_WT_FIR_SH    16
`define P_WT_R         84
`define P_WT_CIC_SH    26
`define P_WT_IN_SH     3

// ---- DSP boot / flash routing (IC553 IS25LP016D) ----------------------------------------------
// The CPU drives every boot itself (docs/research/sharc.md section 3); the FPGA only routes the
// SPI nets, selected by the CPU's FPGA control word 02 00 00 xx on RSPI3 (FUN_20119520(mode,
// flag): xx = flag << 7 | mode << 4) [C word, G meaning of the modes].
`define P_RT_IDLE      2'd0       // nothing routed, flash side released (reset state)
`define P_RT_IFBOOT    2'd1       // (1,0): CPU RSPI4 CS/clock + flash SO -> SHARC SPI slave
`define P_RT_IFRUN     2'd2       // (2,1): SHARC SPI master <-> flash (region 2), AD9266 bridge
`define P_RT_DVBOOT    2'd3       // (3,0): DV-DSP SPI master <-> flash

`endif
