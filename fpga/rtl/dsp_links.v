// Serial links to the IF-DSP, as Icom's DSP program 3.06 reads them (docs/research/sharc_core.md
// sections 6-7; fpga_design_spec.md 4.2a). Every link is one I2S frame per FRM (48 kHz) with two
// 32-bit slots on BCLK (64 fs): FRM low = L, MSB one BCLK after the FRM edge, data changes on the
// falling BCLK edge; no TDM, no fast link [C: SPCTLx OPMODE = 1, LAFS = 0 (I2S), L_FIRST = 1,
// SLEN = 32 on all SPORTs, all clocked by DAI_P04/P14].
//   DFR_RXIF (SPORT4 A) L = {Q[23:0], status byte}, R = {I[23:0], 8'h00}
//            status byte = {index, nibble}: index 0..5 carries bits 23-4i..20-4i of a 24-bit word
//            (MSB nibble first), index >= 6 makes the DSP publish the word / 2^24 (DM 0xB2954,
//            loop 0x12581b) [C]. Our word = the WFM level lvl24 [G: the word is read only by the
//            program's WFM branch]; cycle 0..5 then 0xF0 (7 frames)
//   DFR_SCIF (SPORT3 A) L/R, DFR_WFM (SPORT4 B) R: the scope pairs (scope_link.v) [C]
//   DFR_WFM  (SPORT4 B) L = {FM discriminator audio[23:0], level byte} [C usage, G scale]
//   DFX_TXIF (SPORT2 A) in: L/R = the two components of the 48 kHz complex TX baseband,
//            24-bit in 31..8 [C]; L = Q, R = I by symmetry with DFR_RXIF [G]
`include "ic705_params.vh"
module dsp_links (
    input  wire        clk,
    input  wire        rst,
    input  wire        en,           // 0 while the frame counters are held (timing.v hold)
    input  wire [10:0] fcnt,
    input  wire [5:0]  bit_i2s,
    input  wire [4:0]  bph,
    // RX
    input  wire        rx_v,
    input  wire [23:0] rx_i, rx_q,
    input  wire [23:0] status,       // 24-bit status word for the nibble side channel
    input  wire [1:0]  stmode,       // 0 nibble cycle, 1 nibble cycle of a zero word, 2 byte 00, 3 byte F0
    output reg         dfr_rxif,
    // scope words for the coming frame (scope_link.v, ready at fcnt >= LD + 8)
    output wire        sc_ld,
    input  wire [31:0] sc_w3l, sc_w3r, sc_w4r,
    output reg         dfr_scif,
    // WFM
    input  wire        wa_v,
    input  wire [23:0] wa_audio,
    input  wire [7:0]  wa_lvl,
    input  wire        wfl_ov,       // wide IQ on two lines: the DFR_WFM L slot carries wfl_w instead of the WFM audio
    input  wire [31:0] wfl_w,
    output reg         dfr_wfm,
    // TX
    input  wire        dfx_txif,
    output reg         tx_v,
    output reg  [23:0] tx_i, tx_q,
    output wire [31:0] tx_wl, tx_wr, // the two DFX_TXIF words as received (wide IQ transmit): the shift registers, complete and stable while tx_v
    // debug: what the RXIF serialiser was loaded with (the words now on the pin)
    output wire [31:0] rxif_l, rxif_r,
    output wire        rxif_ld
);
    wire fload = en && (bph == 0 && bit_i2s == 6'd63);  // all frame words are loaded here (fcnt 1323)
    assign sc_ld = en && (fcnt == 11'd1300);

    // ---------------- RX sample and status nibble cycle
    reg [23:0] li, lq, wa, sw;
    reg [7:0]  wl8;
    reg [2:0]  sn;                    // 0..6
    always @(posedge clk) begin
        if (rx_v) begin li <= rx_i; lq <= rx_q; end
        if (wa_v) begin wa <= wa_audio; wl8 <= wa_lvl; end
        if (rst) begin sn <= 0; sw <= 0; li <= 0; lq <= 0; wa <= 0; wl8 <= 0; end
        else if (fload) begin
            sn <= (sn == 3'd6) ? 3'd0 : sn + 1'b1;
            if (sn == 3'd6) sw <= (stmode == 2'd1) ? 24'd0 : status;   // the next cycle carries a fresh word
        end
    end
    wire [3:0] nib = sw[23 - 4 * sn -: 4];
    wire [7:0] stb = (stmode == 2'd2) ? 8'h00 : (stmode == 2'd3) ? 8'hF0 :
                     (sn == 3'd6) ? 8'hF0 : {1'b0, sn, nib};

    // ---------------- serialisers
    reg [31:0] rl, rr, cl, cr, fl, fr;
    assign rxif_l = rl; assign rxif_r = rr; assign rxif_ld = fload;
    wire [4:0] b = 5'd31 - bit_i2s[4:0];
    always @(posedge clk) begin
        if (fload) begin
            rl <= {lq, stb};        rr <= {li, 8'h00};
            cl <= sc_w3l;           cr <= sc_w3r;
            fl <= wfl_ov ? wfl_w : {wa, wl8}; fr <= sc_w4r;
        end
        if (en && bph == 0) begin
            dfr_rxif <= (bit_i2s < 6'd32) ? rl[b] : rr[b];
            dfr_scif <= (bit_i2s < 6'd32) ? cl[b] : cr[b];
            dfr_wfm  <= (bit_i2s < 6'd32) ? fl[b] : fr[b];
        end
    end

    // ---------------- DFX_TXIF
    reg [2:0]  sx;
    reg [31:0] sl, srr;
    assign tx_wl = sl; assign tx_wr = srr;
    always @(posedge clk) begin
        sx <= {sx[1:0], dfx_txif};
        tx_v <= 1'b0;
        if (en && bph == 5'd15) begin              // middle of BCLK high (2 clk sync delay included)
            if (bit_i2s < 6'd32) sl <= {sl[30:0], sx[1]};
            else srr <= {srr[30:0], sx[1]};
            if (bit_i2s == 6'd63) begin
                tx_q <= sl[31:8]; tx_i <= {srr[30:0], sx[1]} >> 8; tx_v <= 1'b1;
            end
        end
    end
endmodule
