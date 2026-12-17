// Band-scope down-converter: NCO -> complex mixer -> CIC5 /21 (3.072 MS/s) -> CIC10 /d with the
// run-time decimation d = D of the CPU's opcode 0x31 -> fs = 3.072 MHz / D, 24-bit I/Q.
// d = 0 (2026-12-09, wide scope, docs/WIDE_SCOPE.md): a parallel CIC5 /10 gives fs = 6.4512 MS/s
// (span 2 MHz, +-1 MHz: droop -1.7 dB at the edges, alias rejection ~75 dB), out = y18 << 5.
// The CIC10's gain d^10 is normalised by a whole-bit shift sh = round(10 log2 d) (ROM
// sc_shift.hex), so the residual 2^(10 log2 d - sh) is the one Icom's DSP takes out with
// 0x31 bits 15..9 (docs/research/fpga_design_spec.md section 4.2a). Bit-exact with
// ic705model.scope_ddc() for a continuous ce, counted from rst / clr.
`include "ic705_params.vh"
module scope_ddc #(
    parameter LUT_FILE = "nco_lut.hex"
) (
    input  wire               clk,
    input  wire               rst,
    input  wire               clr,         // decimation changed: restart the CIC10
    input  wire               ce,          // ADC sample valid
    input  wire signed [15:0] adc,
    input  wire [31:0]        inc,
    input  wire [8:0]         d,           // 1..P_SC2_DMAX; 0 = wide (6.4512 MS/s)
    output wire               dv,
    output wire signed [23:0] i_out,
    output wire signed [23:0] q_out
);
    wire signed [17:0] c, s;
    nco #(.LUT_FILE(LUT_FILE)) u_nco (.clk(clk), .rst(rst), .ce(ce), .inc(inc), .cos_o(c), .sin_o(s));
    reg signed [15:0] x1, x2, x3, x4, x5;
    always @(posedge clk) if (ce) begin x1 <= adc; x2 <= x1; x3 <= x2; x4 <= x3; x5 <= x4; end
    reg signed [33:0] mi, mq;
    reg               mv1, dvm;
    reg signed [17:0] di, dq;
    reg [2:0]         prime;
    always @(posedge clk) begin
        if (rst) begin prime <= 0; mv1 <= 1'b0; dvm <= 1'b0; end
        else begin
            mv1 <= 1'b0;
            if (ce) begin
                mi <= x5 * c;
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
    cic_dec #(.R(`P_SC_R), .G(`P_SC_G)) u_ci (.clk(clk), .rst(rst), .ce(dvm), .din(di), .dv(cdv), .dout(ci));
    cic_dec #(.R(`P_SC_R), .G(`P_SC_G)) u_cq (.clk(clk), .rst(rst), .ce(dvm), .din(dq), .dv(),    .dout(cq));

    // shift ROM: sh = round(10 log2 d)
    reg [6:0] shrom [0:511];
    initial $readmemh("sc_shift.hex", shrom);
    reg [8:0] dd;
    reg [6:0] sh;
    always @(posedge clk) begin
        dd <= (d == 0) ? 9'd1 : (d > `P_SC2_DMAX) ? `P_SC2_DMAX : d;
        sh <= shrom[dd];
    end
    wire               nv; wire signed [23:0] ni, nq;
    cic_var u_cv (.clk(clk), .rst(rst), .clr(clr), .ce(cdv), .i_in(ci), .q_in(cq), .d(dd), .sh(sh),
                  .dv(nv), .i_out(ni), .q_out(nq));
    // wide path
    wire               wdv;
    wire signed [17:0] wi, wq;
    cic_dec #(.R(`P_SCW_R), .G(`P_SCW_G)) u_wi (.clk(clk), .rst(rst), .ce(dvm), .din(di), .dv(wdv), .dout(wi));
    cic_dec #(.R(`P_SCW_R), .G(`P_SCW_G)) u_wq (.clk(clk), .rst(rst), .ce(dvm), .din(dq), .dv(),    .dout(wq));
    reg wide;
    always @(posedge clk) wide <= (d == 9'd0);
    assign dv    = wide ? wdv : nv;
    assign i_out = wide ? {{1{wi[17]}}, wi, 5'd0} : ni;     // |y| <= 2^22: never a control value
    assign q_out = wide ? {{1{wq[17]}}, wq, 5'd0} : nq;
endmodule
