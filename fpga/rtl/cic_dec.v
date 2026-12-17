// 5-stage CIC decimator (M = 1), decimation R, register growth G bits (W = DW + G).
// Outputs correspond to inputs R-1, 2R-1, ... (counted from reset); combs run at the output
// rate, one stage per clock. Output = (acc + 2^(G-1)) >>> G (rounded: a floor here left a
// -0.5 LSB DC bias, review G7).
// Bit-exact with ic705model.cic_dec().
`include "ic705_params.vh"
module cic_dec #(
    parameter R  = 168,
    parameter G  = 37,
    parameter DW = `P_DW
) (
    input  wire                 clk,
    input  wire                 rst,
    input  wire                 ce,
    input  wire signed [DW-1:0] din,
    output reg                  dv,        // one-clock strobe
    output reg  signed [DW-1:0] dout
);
    localparam W = DW + G;
    localparam signed [W-1:0] HALF = {{(W-1){1'b0}}, 1'b1} <<< (G - 1);
    // Pipelined integrators: after the n-th ce, i5 holds the 5-fold running sum of inputs
    // 0..n-4. So the output for input index kR + R-1 is taken after ce number kR + R + 3;
    // cnt starts at R-4 and the very first take (n = 3, an all-zero sum) is skipped.
    reg signed [W-1:0] i1, i2, i3, i4, i5;
    reg [$clog2(R)-1:0] cnt;
    reg take, primed;
    always @(posedge clk) begin
        if (rst) begin
            i1 <= 0; i2 <= 0; i3 <= 0; i4 <= 0; i5 <= 0;
            cnt <= R - 4; take <= 1'b0; primed <= 1'b0;
        end else begin
            take <= 1'b0;
            if (ce) begin
                i1 <= i1 + {{G{din[DW-1]}}, din};
                i2 <= i2 + i1;
                i3 <= i3 + i2;
                i4 <= i4 + i3;
                i5 <= i5 + i4;
                if (cnt == R - 1) begin
                    cnt <= 0; take <= primed; primed <= 1'b1;
                end else cnt <= cnt + 1'b1;
            end
        end
    end
    // combs at the low rate
    reg signed [W-1:0] c0d, c1d, c2d, c3d, c4d;
    reg signed [W-1:0] c1, c2, c3, c4, c5;
    reg [2:0] st;
    always @(posedge clk) begin
        if (rst) begin
            c0d <= 0; c1d <= 0; c2d <= 0; c3d <= 0; c4d <= 0; dv <= 1'b0; st <= 0;
            c1 <= 0; c2 <= 0; c3 <= 0; c4 <= 0; c5 <= 0;
        end else begin
            dv <= 1'b0;
            // one comb stage per clock (R >= 6 leaves time)
            case (st)
            3'd0: if (take) begin c1 <= i5 - c0d; c0d <= i5; st <= 3'd1; end
            3'd1: begin c2 <= c1 - c1d; c1d <= c1; st <= 3'd2; end
            3'd2: begin c3 <= c2 - c2d; c2d <= c2; st <= 3'd3; end
            3'd3: begin c4 <= c3 - c3d; c3d <= c3; st <= 3'd4; end
            3'd4: begin c5 <= c4 - c4d; c4d <= c4; st <= 3'd5; end
            default: begin dout <= (c5 + HALF) >>> G; dv <= 1'b1; st <= 3'd0; end
            endcase
        end
    end
endmodule
