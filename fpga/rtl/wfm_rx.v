// Wide-FM receiver for DFR_WFM L: WFM DDC (384 kS/s complex) -> FM discriminator -> FIR 256 taps
// /8 (15 kHz audio low-pass) -> 48 kS/s. The FIR's second rail smooths the magnitude, which
// gives the level byte and the 24-bit level word (status nibbles on DFR_RXIF):
//   level8 = clamp(16 * msb(m24) + (the 4 bits below the msb) - 112, 0, 255)  (0.376 dB/step) [G]
// Icom's DSP takes DFR_WFM L bits 31..8 as the audio and bits 7..0 / 255 as a level [C usage].
// Bit-exact with ic705model.wfm_rx().
`include "ic705_params.vh"
module wfm_rx (
    input  wire               clk,
    input  wire               rst,
    input  wire               ce,
    input  wire signed [15:0] adc,
    input  wire [31:0]        inc,
    output reg                dv,
    output reg  signed [23:0] audio,
    output reg  [23:0]        lvl24,
    output reg  [7:0]         lvl8
);
    wire wv; wire signed [15:0] wi, wq;
    ddc #(.R(`P_WF_R), .G(`P_WF_G), .NT(`P_WF_NT), .D(`P_WF_D), .SH(`P_WF_SH), .OW(`P_WF_OW),
          .COEF_FILE("coef_wf.hex")) u_wf (
        .clk(clk), .rst(rst), .ce(ce), .adc(adc), .inc(inc), .dv(wv), .i_out(wi), .q_out(wq));
    wire fv; wire signed [17:0] fa, fm;
    fm_disc u_disc (.clk(clk), .rst(rst), .iv(wv), .wi(wi), .wq(wq), .ov(fv), .audio(fa), .mag(fm));
    wire av; wire signed [23:0] a24, m24;
    fir_dec #(.NT(`P_WA_NT), .D(`P_WA_D), .SH(`P_WA_SH), .OW(`P_WA_OW), .COEF_FILE("coef_wa.hex")) u_fir (
        .clk(clk), .rst(rst), .dv_in(fv), .i_in(fa), .q_in(fm), .dv_out(av), .i_out(a24), .q_out(m24));

    // level: position of the leading one and the next 4 bits
    function [8:0] lg(input [23:0] m);
        integer b;
        reg [4:0] p;
        reg [3:0] f;
        begin
            p = 0; f = 0;
            for (b = 0; b < 24; b = b + 1) if (m[b]) p = b;
            if (p >= 4) f = m >> (p - 4);
            else f = m << (4 - p);
            lg = {p, 4'b0} + f;
        end
    endfunction
    wire [23:0] mu = m24[23] ? 24'd0 : m24;
    wire [8:0]  l9 = lg(mu);
    always @(posedge clk) begin
        dv <= av;
        if (av) begin
            audio <= a24;
            lvl24 <= mu;
            lvl8  <= (mu == 0 || l9 < 9'd112) ? 8'd0 : (l9 - 9'd112 > 9'd255) ? 8'd255 : l9 - 9'd112;
        end
    end
endmodule
