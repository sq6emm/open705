// Signed Hz -> 32-bit NCO phase increment: inc = sign(f) * ((|f| * K + 2^23) >> 24),
// K = round(2^56 / fs). Bit-serial (one bit of |f| per clock, 33 clocks), no DSP block.
// Bit-exact with ic705model.hz2inc().
`include "ic705_params.vh"
module hz2inc (
    input  wire               clk,
    input  wire               rst,
    input  wire               start,
    input  wire signed [31:0] hz,
    output reg                done,
    output reg  [31:0]        inc
);
    localparam [30:0] K = 31'd`P_HZ2INC_K;
    reg [31:0] a;          // |f|, shifted right
    reg [62:0] acc;
    reg [62:0] k;          // K shifted left
    reg [5:0]  n;
    reg        neg, busy;
    wire [62:0] r = (acc + 63'd8388608) >> 24;
    always @(posedge clk) begin
        done <= 1'b0;
        if (rst) begin busy <= 1'b0; inc <= 32'd0; end
        else if (start) begin
            neg <= hz[31];
            a   <= hz[31] ? -hz : hz;
            acc <= 0; k <= {32'd0, K}; n <= 0; busy <= 1'b1;
        end else if (busy) begin
            if (n == 6'd32) begin
                inc  <= neg ? -r[31:0] : r[31:0];
                done <= 1'b1; busy <= 1'b0;
            end else begin
                if (a[0]) acc <= acc + k;
                a <= a >> 1; k <= k << 1; n <= n + 1'b1;
            end
        end
    end
endmodule
