// Digital down-converter: NCO -> complex mixer -> CIC5 decimator -> compensating FIR decimator.
// Bit-exact with ic705model.ddc() for a continuous ce (one ADC sample per ce).
`include "ic705_params.vh"
module ddc #(
    parameter R = 168, parameter G = 37,
    parameter NT = 256, parameter D = 8, parameter SH = 11, parameter OW = 24,
    parameter COEF_FILE = "coef_rx.hex",
    parameter LUT_FILE  = "nco_lut.hex"
) (
    input  wire                 clk,
    input  wire                 rst,
    input  wire                 ce,          // ADC sample valid
    input  wire signed [15:0]   adc,
    input  wire [31:0]          inc,
    output wire                 dv,
    output wire signed [OW-1:0] i_out,
    output wire signed [OW-1:0] q_out
);
    wire signed [17:0] c, s;
    nco #(.LUT_FILE(LUT_FILE)) u_nco (.clk(clk), .rst(rst), .ce(ce), .inc(inc), .cos_o(c), .sin_o(s));

    // align the sample with the NCO's 4-ce pipeline (sample n meets nco(n) on ce n+5)
    reg signed [15:0] x1, x2, x3, x4, x5;
    always @(posedge clk) if (ce) begin x1 <= adc; x2 <= x1; x3 <= x2; x4 <= x3; x5 <= x4; end

    reg signed [33:0] mi, mq;
    reg               mv1;
    reg signed [17:0] di, dq;
    reg               dvm;
    reg [2:0]         prime;   // first valid product after 5 ce
    always @(posedge clk) begin
        if (rst) begin prime <= 0; mv1 <= 1'b0; dvm <= 1'b0; end
        else begin
            mv1 <= 1'b0;
            if (ce) begin
                mi <= x5 * c;              // x5 holds sample n when c holds nco(n)
                mq <= -(x5 * s);
                if (prime != 3'd5) prime <= prime + 1'b1;
                mv1 <= (prime == 3'd5);
            end
            dvm <= mv1;
            di <= (mi + 34'sd16384) >>> `P_MIX_SH;
            dq <= (mq + 34'sd16384) >>> `P_MIX_SH;
        end
    end

    wire               cdv;
    wire signed [17:0] ci, cq;
    cic_dec #(.R(R), .G(G)) u_ci (.clk(clk), .rst(rst), .ce(dvm), .din(di), .dv(cdv), .dout(ci));
    cic_dec #(.R(R), .G(G)) u_cq (.clk(clk), .rst(rst), .ce(dvm), .din(dq), .dv(),    .dout(cq));

    fir_dec #(.NT(NT), .D(D), .SH(SH), .OW(OW), .COEF_FILE(COEF_FILE)) u_fir (
        .clk(clk), .rst(rst), .dv_in(cdv), .i_in(ci), .q_in(cq),
        .dv_out(dv), .i_out(i_out), .q_out(q_out));
endmodule
