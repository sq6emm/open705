// Numerically controlled oscillator: 32-bit phase accumulator, 1024-entry quarter-wave ROM
// (half-LSB offset, so the four quadrants fold without a special case) and a first-order Taylor
// correction from the next 10 phase bits. Bit-exact with ic705model.nco_from_phase().
// Output for input sample n (n-th ce) is cos/sin of n*inc (phase starts at 0 after reset).
// Latency: LAT = 5 ce cycles from ce to out_valid... the pipeline advances only with ce.
`include "ic705_params.vh"
module nco #(
    parameter LUT_FILE = "nco_lut.hex"
) (
    input  wire               clk,
    input  wire               rst,
    input  wire               ce,          // advance one sample
    input  wire [31:0]        inc,
    output reg signed [17:0]  cos_o,
    output reg signed [17:0]  sin_o
);
    reg [31:0] ph;
    always @(posedge clk)
        if (rst) ph <= 32'd0;
        else if (ce) ph <= ph + inc;

    // ---- stage 1: addresses ----
    wire [11:0] ms = ph[31:20];
    wire [11:0] mc = ph[31:20] + 12'd1024;
    wire signed [10:0] d0 = $signed({1'b0, ph[19:10]}) - 11'sd512;

    function [9:0] fold(input [11:0] m);
        fold = m[10] ? ~m[9:0] : m[9:0];
    endfunction

    reg [9:0]  a_s, a_c;
    reg        neg_s, neg_c;
    reg signed [10:0] d1;
    always @(posedge clk) if (ce) begin
        a_s <= fold(ms); neg_s <= ms[11];
        a_c <= fold(mc); neg_c <= mc[11];
        d1  <= d0;
    end

    // ---- stage 2: ROM read (true dual port M9K) ----
    reg [17:0] rom [0:1023];
    initial $readmemh(LUT_FILE, rom);
    reg [17:0] r_s, r_c;
    reg        n2_s, n2_c;
    reg signed [10:0] d2;
    always @(posedge clk) if (ce) begin
        r_s <= rom[a_s]; r_c <= rom[a_c];
        n2_s <= neg_s;   n2_c <= neg_c;
        d2 <= d1;
    end
    wire signed [17:0] s0 = n2_s ? -$signed(r_s) : $signed(r_s);
    wire signed [17:0] c0 = n2_c ? -$signed(r_c) : $signed(r_c);

    // ---- stage 3: delta * neighbour ----
    reg signed [17:0] s3, c3;
    reg signed [28:0] ps, pc;
    always @(posedge clk) if (ce) begin
        s3 <= s0; c3 <= c0;
        ps <= c0 * d2;          // for sin: + delta*cos
        pc <= s0 * d2;          // for cos: - delta*sin
    end
    wire signed [18:0] ts = ps >>> 10;
    wire signed [18:0] tc = pc >>> 10;

    // ---- stage 4: scale by 2*pi ----
    reg signed [17:0] s4, c4;
    reg signed [36:0] qs, qc;
    always @(posedge clk) if (ce) begin
        s4 <= s3; c4 <= c3;
        qs <= ts * $signed({1'b0, 17'd`P_NCO_KPI});
        qc <= tc * $signed({1'b0, 17'd`P_NCO_KPI});
    end
    wire signed [36:0] rs = (qs + 37'sd16777216) >>> 25;
    wire signed [36:0] rc = (qc + 37'sd16777216) >>> 25;

    // ---- stage 5: sum ----
    always @(posedge clk) if (ce) begin
        sin_o <= s4 + rs[17:0];
        cos_o <= c4 - rc[17:0];
    end
endmodule
