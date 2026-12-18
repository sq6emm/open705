// 5-stage CIC interpolator x R (M = 1): combs at the low rate (one stage per clock after dv_in),
// zero-stuffing, integrators on every ce_hi. Output = acc >>> SH (floor), DW bits.
// Bit-exact with ic705model.cic_int() when dv_in arrives once per R ce_hi and the stuffed sample
// enters on the first ce_hi after the combs settle (the test bench and the core guarantee it).
`include "ic705_params.vh"
module cic_int #(
    parameter W  = 50,
    parameter SH = 30,
    parameter SH_ALT = 30,                   // output shift while alt = 1 (wide IQ transmit: x84, 26)
    parameter DW = `P_DW
) (
    input  wire                 clk,
    input  wire                 rst,
    input  wire                 clr,         // synchronous clear (the interpolation ratio changes: the integrators must restart)
    input  wire                 alt,         // 1: output shift SH_ALT
    input  wire                 dv_in,       // new low-rate sample
    input  wire signed [DW-1:0] din,
    input  wire                 ce_hi,       // high-rate sample clock enable
    output reg  signed [DW-1:0] dout
);
    reg signed [W-1:0] d0, d1, d2, d3, d4;   // comb delays
    reg signed [W-1:0] c1, c2, c3, c4, c5;
    reg [2:0] st;
    reg       pend;                          // c5 waits to be stuffed in
    always @(posedge clk) begin
        if (rst || clr) begin
            d0 <= 0; d1 <= 0; d2 <= 0; d3 <= 0; d4 <= 0; st <= 0;
            c1 <= 0; c2 <= 0; c3 <= 0; c4 <= 0; c5 <= 0;
        end else case (st)
            3'd0: if (dv_in) begin c1 <= {{(W-DW){din[DW-1]}}, din} - d0; d0 <= {{(W-DW){din[DW-1]}}, din}; st <= 1; end
            3'd1: begin c2 <= c1 - d1; d1 <= c1; st <= 2; end
            3'd2: begin c3 <= c2 - d2; d2 <= c2; st <= 3; end
            3'd3: begin c4 <= c3 - d3; d3 <= c3; st <= 4; end
            default: begin c5 <= c4 - d4; d4 <= c4; st <= 0; end
        endcase
    end
    wire comb_done = (st == 3'd4);
    reg signed [W-1:0] i1, i2, i3, i4, i5;
    always @(posedge clk) begin
        if (rst || clr) begin
            i1 <= 0; i2 <= 0; i3 <= 0; i4 <= 0; i5 <= 0; pend <= 0; dout <= 0;
        end else begin
            if (comb_done) pend <= 1'b1;
            if (ce_hi) begin
                // pipelined integrators: i5 lags the stuffed input by 4 ce_hi; exactness holds
                // because the model's output index n maps to i5 after ce n + 4
                i1 <= i1 + ((pend && !comb_done) ? c5 : {W{1'b0}});
                i2 <= i2 + i1;
                i3 <= i3 + i2;
                i4 <= i4 + i3;
                i5 <= i5 + i4;
                if (pend && !comb_done) pend <= 1'b0;
                dout <= alt ? (i5 >>> SH_ALT) : (i5 >>> SH);
            end
        end
    end
endmodule
