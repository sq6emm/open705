// Wide-FM receiver for DFR_WFM L: WFM DDC (384 kS/s complex) -> FM discriminator -> FIR 256 taps
// /8 (15 kHz audio low-pass) -> 48 kS/s. The FIR's second rail smooths the magnitude, which
// gives the level byte and the 24-bit level word (status nibbles on DFR_RXIF):
//   level8 = clamp(16 * msb(m24) + (the 4 bits below the msb) - 112, 0, 255)  (0.376 dB/step) [G]
// Icom's DSP takes DFR_WFM L bits 31..8 as the audio and bits 7..0 / 255 as a level [C usage].
// 20261218 (OWN19): the RDS baseband. The discriminator output is the MPX (mono, 19 kHz pilot,
// L-R at 38 kHz, RDS at 57 kHz); it is mixed with exp(-j 2 pi 57/384 n) (57 / 384 = 19 / 128: a
// 128-entry cosine table rds_lut.hex stepped by 19, sin = the table 32 entries back), rounded
// >>> 17, and decimated by FIR 256 taps /8 (coef_rd.hex: 2.5 kHz pass, 8 kHz stop) x 2^(17 - 9)
// to 48 kS/s complex 24 bit: rd_v / rd_i / rd_q (ic705_core.v sends it on DFR_RXIF in WFM).
// Bit-exact with ic705model.wfm_rx() and ic705model.wfm_rds().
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
    output reg  [7:0]         lvl8,
    output wire               rd_v,
    output wire signed [23:0] rd_i,
    output wire signed [23:0] rd_q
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

    // ---------------- RDS: MPX x exp(-j 2 pi 19 n / 128), three pipeline stages per discriminator sample
    reg [17:0] rd_lut [0:127];
    initial $readmemh("rds_lut.hex", rd_lut);
    reg [6:0]          rph;
    reg                s1, s2, s3;
    reg signed [17:0]  fa1, lc, ls, mi, mq;
    reg signed [35:0]  pc, ps;
    always @(posedge clk) begin
        if (rst) begin
            rph <= 7'd0; s1 <= 1'b0; s2 <= 1'b0; s3 <= 1'b0;
        end else begin
            s1 <= fv; s2 <= s1; s3 <= s2;
            if (fv) begin
                fa1 <= fa; lc <= rd_lut[rph]; ls <= rd_lut[rph - 7'd32];
                rph <= rph + `P_RD_STEP;
            end
            if (s1) begin pc <= fa1 * lc; ps <= fa1 * ls; end          // (OWN22A: the negation moved to the rounding below - LUT -> multiply -> negate was a clk64 critical path)
            if (s2) begin mi <= (pc + 36'sd65536) >>> 17; mq <= (36'sd65536 - ps) >>> 17; end   // = (-ps_old + 65536) >>> 17, bit for bit
        end
    end
    fir_dec #(.NT(`P_RD_NT), .D(`P_RD_D), .SH(`P_RD_SH), .OW(`P_RD_OW), .COEF_FILE("coef_rd.hex")) u_rd (
        .clk(clk), .rst(rst), .dv_in(s3), .i_in(mi), .q_in(mq), .dv_out(rd_v), .i_out(rd_i), .q_out(rd_q));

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
