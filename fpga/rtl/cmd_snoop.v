// Listens to the main CPU's RSPI3 command link (DSPCS active low, DSPCK, DSPR = CPU data out),
// big-endian 32-bit words, MSB first, sampled on DSPCK rising [G edge]. Keeps the words the FPGA
// needs (docs/research/fpga_design_spec.md sections 4.3, 4.4):
//   0x00  bit 23 = TX
//   0x02  FPGA control (FUN_20119520(mode, flag) sends 02 00 00 {flag, 0, mode[1:0], 4'b0}) [C]:
//         mode = bits 5..4 selects the SPI routing (boot_ctrl.v), flag = bit 7. The DSP's own 0x02
//         words seen in operation (020001a2..a6) decode to mode 2 / flag 1, the post-boot state
//   0x12  scope centre offset, signed 24-bit Hz
//   0x13  dial frequency in 100 Hz units
//   0x22  demodulator byte 1 (0x0a = AM)
//   0x30  scope: span kHz = bits 17..8, bit 1 = hidden, bit 2 = restart [C]
//   0x31  scope: D = bits 8..0 (= trunc(1536 / span_kHz)) [C]
//   0xA7  (`P_DC_OPCODE) our own word, not one of Icom's: DC-DC sync configuration, bits 23..0
//         -> dcsync.v (modes and dividers). Reset value 0 = all four sync outputs static low
//   0xAB  (`P_WB_OPCODE) our own word: wide IQ receive, AB mm gg oo (wide_rx.v); reset: off
//   0xAC  (`P_WT_OPCODE) our own word: wide IQ transmit samples on DFX_TXIF, AC mm gg 00 (duc.v); reset: off
//   0xAD / 0xAE (`P_DVB_OPCODE / `P_DVB_DATA) our own words: the DV-DSP boot buffer (dvboot.v; AB / AC in OWN21D / OWN21E)
`include "ic705_params.vh"
module cmd_snoop (
    input  wire        clk,
    input  wire        rst,
    input  wire        dspcs_n,
    input  wire        dspck,
    input  wire        dspr,
    output reg         word_v,
    output reg  [31:0] word,
    output reg         tx,              // 0x00 bit 23
    output reg  signed [23:0] scope_off,// 0x12, Hz
    output reg         scope_off_v,
    output reg  [23:0] dial_100hz,      // 0x13
    output reg  [7:0]  demod,           // 0x22 byte 1 (0x0a = AM)
    output reg  [1:0]  rt_mode,         // 0x02 bits 5..4
    output reg         rt_flag,         // 0x02 bit 7
    output reg  [9:0]  sc_span,         // 0x30 bits 17..8
    output reg         sc_hidden,       // 0x30 bit 1 (1 until the CPU configures the scope)
    output reg         sc_restart,      // pulse: 0x30 bit 2, hidden changed, or a new D
    output reg  [8:0]  sc_d,            // 0x31 bits 8..0
    output reg  [23:0] dc_cfg,          // 0xA7 bits 23..0: DC-DC sync modes / dividers (dcsync.v)
    output reg  [7:0]  r1_opt,          // 0xA8 bits 7..0: route-1 options (boot_ctrl.v), reset 0
    output reg  [7:0]  adc_opt,         // 0xA8 bits 15..8: ADC capture options (adc_capture.v), reset 0
    output reg  [7:0]  gain_opt,        // 0xA8 bits 23..16: DFR_RXIF fine gain (0 = default -5 dB), reset 0
    output reg  [15:0] spi_cmd,         // 0xAA bits 15..0 (adc_spi.v)
    output reg         spi_go,          // pulse: an AA word with bit 15 set
    output reg         tx_key,          // pulse: a word 00 with bit 23 set (re-arms the TX timer)
    output reg         dac_rev,         // 0xAA bit 13 = write, bit 14 = value: DAC ball order (TX image only)
    output reg  [1:0]  wb_mode,         // 0xAB: wide IQ receive mode 0..3 (wide_rx.v), reset 0
    output reg  [3:0]  wb_gain,
    output reg         wb_pat,
    output reg         wb_restart,      // pulse: the mode changed, or AB bit 7
    output reg         wt_mode,         // 0xAC: 1 = DFX_TXIF carries 192 kS/s 8 + 8 bit samples (duc.v), reset 0
    output reg  [7:0]  wt_gain,
    output reg  [31:0] words,
    // debug counters (dbg_port.v)
    output reg  [15:0] dropped,         // word frames ended (idle gap) that were not a clean 32-bit word
    output reg  [15:0] cs_falls,        // DSPCS falling edges
    output reg  [15:0] ck_rises         // DSPCK rising edges with DSPCS low
);
    // strict words: our own opcodes, accepted only as exactly 32 bits between two idle gaps
    function strict_op(input [7:0] op);
        strict_op = (op == `P_DC_OPCODE) || (op == `P_R1_OPCODE) || (op == `P_DBG_MAGIC) || (op == `P_ADC_SPI_OPCODE) ||
                    (op == `P_WB_OPCODE) || (op == `P_WT_OPCODE) ||
                    (op == `P_DVB_OPCODE) || (op == `P_DVB_DATA);       // OWN21D: the DV-DSP boot buffer (dvboot.v)
    endfunction
    // Framing (fixed 2026-12-08 after the radio run out/radio2/fpga_own.txt): the CPU's RSPI3 runs
    // with SPCMD0 = 0xE70C, i.e. 8-bit frames and SSLKP = 0: DSPCS is NEGATED BETWEEN THE FOUR BYTES
    // of a word (about 0.53 us high at 2 Mbit/s) [C: stock FUN_20119304, docs/DSP_FPGA_BOOT.md 3.5;
    // ICOM's SHARC SPIB takes the link the same way, 8-bit words with CPHASE 0]. The bit counter
    // therefore runs ACROSS the byte frames. It restarts (word alignment) only when DSPCS has been
    // high for P_SNOOP_IDLE clocks (the CPU leaves at least 5 us between words) or when a frame
    // ends inside a byte. One 32-bit frame per word still decodes the same way.
    // Commit rules: a word must start after an idle gap and every frame of it must end on a byte
    // boundary. Stock opcodes then act at their 32nd bit (the routing word 02 must switch before
    // ICOM's program can start its flash READ: it may do so a few us after the word). Our own DC-DC
    // word A7 acts only if exactly 32 bits came between two idle gaps (2.48 us later), so a word whose
    // bytes were split by a CPU stall can never load dc_cfg. A garbled stock word is bounded
    // elsewhere: TX_EN = 0, and boot_ctrl drives the IF side in route 1 only during a real boot
    // stream (RBT_CS low).
    reg [2:0] scs, sck, sd;
    always @(posedge clk) begin scs <= {scs[1:0], dspcs_n}; sck <= {sck[1:0], dspck}; sd <= {sd[1:0], dspr}; end
    wire rise = sck[1] & ~sck[2];
    reg [31:0] sr;
    reg [5:0]  n;                       // bits since the last idle gap, saturating at 33
    reg        bad;                     // a frame of this word ended inside a byte
    reg [7:0]  idle;                    // clocks with DSPCS high, saturating at P_SNOOP_IDLE
    always @(posedge clk) begin
        word_v <= 1'b0; scope_off_v <= 1'b0; sc_restart <= 1'b0; spi_go <= 1'b0; tx_key <= 1'b0; wb_restart <= 1'b0;
        if (rst) begin
            n <= 0; bad <= 1'b0; idle <= 0; tx <= 1'b0; scope_off <= 0; dial_100hz <= 0; demod <= 8'h00; words <= 0;
            rt_mode <= 2'd0; rt_flag <= 1'b0; sc_span <= 10'd0; sc_hidden <= 1'b1; sc_d <= 9'd1;
            dc_cfg <= `P_DC_DEFAULT; r1_opt <= 8'd0; adc_opt <= 8'd0; gain_opt <= 8'd0; spi_cmd <= 16'd0; dac_rev <= `P_DAC_REV_DEFAULT; dropped <= 0; cs_falls <= 0; ck_rises <= 0;
            wb_mode <= 2'd0; wb_gain <= 4'd0; wb_pat <= 1'b0; wt_mode <= 1'b0; wt_gain <= 8'd0;
        end else begin
            if (scs[2] && !scs[1]) cs_falls <= cs_falls + 1'b1;
            if (!scs[1] && rise) ck_rises <= ck_rises + 1'b1;
            if (scs[1]) begin
                if (n[2:0] != 3'd0) bad <= 1'b1;                // frame ended inside a byte
                if (idle != `P_SNOOP_IDLE) idle <= idle + 1'b1;
                else begin                                      // idle gap: end of a word
                    if (n == 6'd32 && !bad && strict_op(sr[31:24])) begin
                        word <= sr; word_v <= 1'b1; words <= words + 1'b1;
                    end else if (n != 0 && !(n == 6'd32 && !bad)) dropped <= dropped + 1'b1;
                    n <= 0; bad <= 1'b0;
                end
            end else begin
                idle <= 0;
                if (rise) begin
                    sr <= {sr[30:0], sd[1]};
                    if (n != 6'd33) n <= n + 1'b1;
                    if (n == 6'd31 && !bad && !strict_op(sr[30:23])) begin   // 32nd bit: stock word
                        word <= {sr[30:0], sd[1]}; word_v <= 1'b1; words <= words + 1'b1;
                    end
                end
            end
            if (word_v) case (word[31:24])
                8'h00: begin tx <= word[23]; tx_key <= word[23]; end
                `P_ADC_SPI_OPCODE: begin
                    spi_cmd <= word[15:0]; spi_go <= word[15];
                    if (word[13]) dac_rev <= word[14];
                end
                8'h02: begin rt_mode <= word[5:4]; rt_flag <= word[7]; end
                8'h12: begin scope_off <= word[23:0]; scope_off_v <= 1'b1; end
                8'h13: dial_100hz <= word[23:0];
                8'h22: demod <= word[23:16];
                8'h30: begin
                    sc_span <= word[17:8]; sc_hidden <= word[1];
                    sc_restart <= word[2] | (word[1] != sc_hidden);
                end
                8'h31: begin sc_d <= word[8:0]; sc_restart <= (word[8:0] != sc_d); end
                // our IF-DSP's scope word 6C rr ss aa (docs/UI_DESIGN.md 4, docs/WIDE_SCOPE.md):
                // span codes 4..8 = 100 / 250 / 500 / 1000 / 2000 kHz use the FPGA scope path
                // (D = trunc(1536 / span) = 15 / 6 / 3 / 1, and 0 = the wide mode 6.4512 MS/s);
                // rr = 0 or a narrow span code 0..3: the scope path is hidden (filler only)
                8'h6C: begin
                    sc_hidden <= (word[23:16] == 8'd0) || (word[15:8] < 8'd4) || (word[15:8] > 8'd8);
                    if (word[15:8] >= 8'd4 && word[15:8] <= 8'd8) begin
                        sc_d <= (word[15:8] == 8'd4) ? 9'd15 : (word[15:8] == 8'd5) ? 9'd6 :
                                (word[15:8] == 8'd6) ? 9'd3  : (word[15:8] == 8'd7) ? 9'd1 : 9'd0;
                    end
                    sc_restart <= 1'b1;
                end
                `P_DC_OPCODE: dc_cfg <= word[23:0];
                // wide IQ (OWN20W): AB mm gg oo receive, AC 01 gg 3C transmit (ic705_params.vh)
                `P_WB_OPCODE: begin
                    wb_mode <= word[17:16]; wb_gain <= word[11:8]; wb_pat <= word[0];
                    wb_restart <= (word[17:16] != wb_mode) | word[7];
                end
                `P_WT_OPCODE: begin wt_mode <= (word[23:16] == 8'd1) && (word[7:0] == `P_WT_KEY); wt_gain <= word[15:8]; end   // any other AC word: off
                // A8 bits 23..16 (OWN16): the ADC SPI write as diag's `fpga adcreplay` sends it (a88k0000 =
                // the full list on candidate k, a8ck0000 = only the probe 14 = 80 + FF = 01). The fine-gain
                // override that r13..OWN15 kept here is gone (the -5 dB default is fixed).
                `P_R1_OPCODE: begin
                    r1_opt <= word[7:0]; adc_opt <= word[15:8];
                    if (word[23]) begin spi_cmd <= {6'd0, 1'b0, word[22], 5'd0, word[18:16]}; spi_go <= 1'b1; end
                end
                default: ;
            endcase
        end
    end
endmodule
