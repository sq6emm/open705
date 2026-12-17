// Digital up-converter: 48 kS/s IQ (24-bit, x4: sat18(in >>> 4), Icom's full drive |z| = 0.25)
// -> FIR x8 -> CIC5 x168 -> NCO mixer -> 12-bit DAC.
// DAC word (two's complement) = sat12(rnd(I*cos - Q*sin, P_DAC_SH)); bit-exact with ic705model.duc()
// up to a fixed latency. Timing: in_v once per 1344 clk, fir ticks every 168 clk (from the
// frame counter in timing.v), ce_hi = every clock.
`include "ic705_params.vh"
module duc (
    input  wire               clk,
    input  wire               rst,
    input  wire               in_v,
    input  wire signed [23:0] i_in,
    input  wire signed [23:0] q_in,
    input  wire               fir_tick,
    input  wire [31:0]        inc,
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

    wire signed [17:0] ci, cq;
    cic_int #(.W(`P_TX_CIC_W), .SH(`P_TX_CIC_SH)) u_ci (.clk(clk), .rst(rst), .dv_in(fv), .din(fi), .ce_hi(1'b1), .dout(ci));
    cic_int #(.W(`P_TX_CIC_W), .SH(`P_TX_CIC_SH)) u_cq (.clk(clk), .rst(rst), .dv_in(fv), .din(fq), .ce_hi(1'b1), .dout(cq));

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
