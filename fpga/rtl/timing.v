// Frame timing and the serial clocks, all from one counter of clk_sys (64.512 MHz):
//   fcnt 0..1343 (one FRM period, 48 kHz)
//   BCLK  = 3.072 MHz: bit b = fcnt / 21, low for phases 0..9, high 10..20 (data changes at the
//           falling edge, the receiver samples at the rising edge)
//   FRM   = I2S word select: low for bits 63(prev),0..30 (left = I), high for 31..62 (right = Q)
//   MCLK  = 12.288 MHz is not a divider of clk_sys (ratio 21/4): mclk_gen.v (PLL)
//   The DC-DC sync outputs are NOT made here any more (2026-12-07): dcsync.v. They used to be
//   BCLK and its inverse on all four nets, which is outside the TPS62110 / ADP2370 sync range.
// All outputs are registered (glitch-free clocks to the pins).
// hold (2026-12-08): while 1 the counters stop, so BCLK and FRM stand still at their present level.
// The debug read-out borrows FRM (dbg_port.v); with BCLK stopped no SPORT / codec samples the
// borrowed FRM, so no slave sees an extra frame-sync edge (the SHARC's I2S receivers start a word on
// every FS edge and would otherwise slip L / R for good). Every user of fcnt / bph / bit_i2s that
// fires on an equality must AND it with ~hold (ic705_core.v run, dsp_links.v en).
`include "ic705_params.vh"
module timing (
    input  wire        clk,
    input  wire        rst,
    input  wire        hold,
    output reg  [10:0] fcnt,
    output reg  [5:0]  bit_i2s,     // current I2S bit slot 0..63
    output reg  [4:0]  bph,         // phase inside the BCLK period 0..20
    output reg         bclk,
    output reg         frm
);
    always @(posedge clk) begin
        if (rst) begin
            fcnt <= 0; bph <= 0; bit_i2s <= 0;
        end else if (!hold) begin
            fcnt <= (fcnt == `P_FRAME - 1) ? 11'd0 : fcnt + 1'b1;
            if (bph == `P_BCLK_DIV - 1) begin
                bph <= 0;
                bit_i2s <= bit_i2s + 1'b1;   // wraps 63 -> 0 with fcnt (1344 = 64 * 21)
            end else bph <= bph + 1'b1;
        end
    end
    // registered outputs, one clock after the counters (the serialisers use the same delay)
    always @(posedge clk) begin
        bclk    <= (bph >= `P_BCLK_LOW);
        frm     <= (bit_i2s >= 6'd31) && (bit_i2s != 6'd63);
    end
endmodule
