// Digital up-converter: 48 kS/s IQ (24-bit, x4: sat18(in >>> 4), Icom's full drive |z| = 0.25)
// -> FIR x8 -> CIC5 x168 -> NCO mixer -> 12-bit DAC.
// DAC word (two's complement) = sat12(rnd(I*cos - Q*sin, P_DAC_SH)); bit-exact with ic705model.duc()
// up to a fixed latency. Timing: in_v once per 1344 clk, fir ticks every 168 clk (from the
// frame counter in timing.v), ce_hi = every clock.
// Wide IQ transmit (OWN20W, w_on = 1, docs/BANDWIDTH.md): the two DFX_TXIF words of a frame hold four
// 8 + 8 bit samples of a 192 kS/s stream (w_l = {Q1, I1, Q0, I0}, w_r = {Q3, I3, Q2, I2}), taken with
// w_ld; w_push (4 per frame) moves the next one into the wide FIR as x18 = sat18(s8 * w_gain <<
// P_WT_IN_SH); w_tick (16 per frame, 4 after every push) produces the 768 kS/s samples of the FIR x4
// (coef_wt.hex) for the same CIC5, now x84 with the shift P_WT_CIC_SH. The CIC is cleared when w_on
// changes. Bit-exact with ic705model.duc_wide() up to a fixed latency.
`include "ic705_params.vh"
module duc (
    input  wire               clk,
    input  wire               rst,
    input  wire               in_v,
    input  wire signed [23:0] i_in,
    input  wire signed [23:0] q_in,
    input  wire               fir_tick,
    input  wire [31:0]        inc,
    input  wire               w_on,
    input  wire [7:0]         w_gain,
    input  wire               w_ld,
    input  wire [31:0]        w_l,
    input  wire [31:0]        w_r,
    input  wire               w_push,
    input  wire               w_tick,
    output reg  signed [11:0] dac
);
    // input scaling: |z| = 0.25 FS of the 24-bit link = 18-bit full scale
    localparam signed [23:0] LIM = 24'sd131071;
    wire signed [23:0] ii = i_in >>> `P_TX_IN_SH, qq = q_in >>> `P_TX_IN_SH;
    wire signed [17:0] ix = (ii > LIM) ? 18'sd131071 : (ii < -LIM - 1) ? 18'sh20000 : ii[17:0];
    wire signed [17:0] qx = (qq > LIM) ? 18'sd131071 : (qq < -LIM - 1) ? 18'sh20000 : qq[17:0];
    wire               fv;
    wire signed [17:0] fi, fq;
    fir_int #(.NT(`P_TX_NT), .L(`P_TX_L), .SH(`P_TX_FIR_SH), .COEF_FILE("coef_tx.hex")) u_fir (
        .clk(clk), .rst(rst), .in_v(in_v), .i_in(ix), .q_in(qx),
        .out_tick(fir_tick), .dv_out(fv), .i_out(fi), .q_out(fq));

    // ---------------- wide IQ: sample queue, gain, FIR x4
    reg [63:0] wq;
    reg        wpv;
    reg signed [17:0] wxi, wxq;
    function signed [17:0] g18(input signed [7:0] s, input [7:0] g);
        reg signed [20:0] p;
        begin
            p = ($signed({{13{s[7]}}, s}) * $signed({13'd0, g})) <<< `P_WT_IN_SH;
            g18 = (p > 21'sd131071) ? 18'sd131071 : (p < -21'sd131072) ? 18'sh20000 : p[17:0];
        end
    endfunction
    always @(posedge clk) begin
        wpv <= 1'b0;
        if (rst) wq <= 64'd0;
        else if (w_ld) wq <= {w_r, w_l};
        else if (w_push) begin
            wxi <= g18(wq[7:0], w_gain); wxq <= g18(wq[15:8], w_gain);
            wq <= {16'd0, wq[63:16]};
            wpv <= w_on;
        end
    end
    wire               wv;
    wire signed [17:0] wi, wqo;
    fir_int #(.NT(`P_WT_NT), .L(`P_WT_L), .SH(`P_WT_FIR_SH), .COEF_FILE("coef_wt.hex")) u_wfir (
        .clk(clk), .rst(rst), .in_v(wpv), .i_in(wxi), .q_in(wxq),
        .out_tick(w_tick & w_on), .dv_out(wv), .i_out(wi), .q_out(wqo));

    reg w_on_d;
    always @(posedge clk) w_on_d <= rst ? 1'b0 : w_on;
    wire cclr = (w_on != w_on_d);
    wire               cv  = w_on ? wv : fv;
    wire signed [17:0] cii = w_on ? wi : fi;
    wire signed [17:0] cqi = w_on ? wqo : fq;
    wire signed [17:0] ci, cq;
    cic_int #(.W(`P_TX_CIC_W), .SH(`P_TX_CIC_SH), .SH_ALT(`P_WT_CIC_SH)) u_ci (.clk(clk), .rst(rst), .clr(cclr), .alt(w_on), .dv_in(cv), .din(cii), .ce_hi(1'b1), .dout(ci));
    cic_int #(.W(`P_TX_CIC_W), .SH(`P_TX_CIC_SH), .SH_ALT(`P_WT_CIC_SH)) u_cq (.clk(clk), .rst(rst), .clr(cclr), .alt(w_on), .dv_in(cv), .din(cqi), .ce_hi(1'b1), .dout(cq));

    wire signed [17:0] c, s;
    nco u_nco (.clk(clk), .rst(rst), .ce(1'b1), .inc(inc), .cos_o(c), .sin_o(s));

    reg signed [35:0] pi, pq;
    reg signed [36:0] sum;
    wire signed [36:0] r = (sum + (37'sd1 <<< (`P_DAC_SH - 1))) >>> `P_DAC_SH;
    always @(posedge clk) begin
        pi <= ci * c;
        pq <= cq * s;
        sum <= pi - pq;
        dac <= (r > 37'sd2047) ? 12'sd2047 : (r < -37'sd2048) ? 12'sh800 : r[11:0];
    end
endmodule
