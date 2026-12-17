// Wide-FM discriminator: serial CORDIC (vectoring, IT iterations, one per clock) on each 16-bit
// complex WFM sample -> phase (24-bit, 2^24 = one cycle) and magnitude; the phase difference of
// consecutive samples is the instantaneous frequency:
//   audio18 = sat18(rnd(dphase24 * DISC_K, 16))   (+-75 kHz at 384 kS/s = +-0.5 FS after the FIR)
//   mag18   = x_cordic >>> 2                       (|z| * 4 * 1.6468 / 4)
// Inputs must be >= IT + 3 clocks apart. Bit-exact with ic705model.fm_disc().
`include "ic705_params.vh"
module fm_disc #(
    parameter IT = `P_CORDIC_IT
) (
    input  wire               clk,
    input  wire               rst,
    input  wire               iv,
    input  wire signed [15:0] wi,
    input  wire signed [15:0] wq,
    output reg                ov,
    output reg  signed [17:0] audio,
    output reg  signed [17:0] mag
);
    function [23:0] atan_t(input [4:0] k);
        case (k)
        5'd0: atan_t = 24'd2097152;  5'd1: atan_t = 24'd1238021;  5'd2: atan_t = 24'd654136;
        5'd3: atan_t = 24'd332050;   5'd4: atan_t = 24'd166669;   5'd5: atan_t = 24'd83416;
        5'd6: atan_t = 24'd41718;    5'd7: atan_t = 24'd20860;    5'd8: atan_t = 24'd10430;
        5'd9: atan_t = 24'd5215;     5'd10: atan_t = 24'd2608;    5'd11: atan_t = 24'd1304;
        5'd12: atan_t = 24'd652;     5'd13: atan_t = 24'd326;     5'd14: atan_t = 24'd163;
        5'd15: atan_t = 24'd81;      5'd16: atan_t = 24'd41;      5'd17: atan_t = 24'd20;
        default: atan_t = 24'd0;
        endcase
    endfunction

    reg signed [19:0] x, y;
    reg [23:0]        ph, ph_prev;
    reg [4:0]         k;
    reg               busy, fin;
    wire signed [19:0] xi = {{2{wi[15]}}, wi, 2'b00};
    wire signed [19:0] yi = {{2{wq[15]}}, wq, 2'b00};
    wire signed [19:0] xs = x >>> k;
    wire signed [19:0] ys = y >>> k;
    always @(posedge clk) begin
        fin <= 1'b0;
        if (rst) begin
            busy <= 1'b0;
        end else if (iv && !busy) begin
            if (xi < 0) begin
                if (yi >= 0) begin x <= yi;  y <= -xi; ph <= 24'h400000; end   // -90 deg
                else         begin x <= -yi; y <= xi;  ph <= 24'hC00000; end   // +90 deg
            end else begin x <= xi; y <= yi; ph <= 24'd0; end
            k <= 0; busy <= 1'b1;
        end else if (busy) begin
            if (y >= 0) begin x <= x + ys; y <= y - xs; ph <= ph + atan_t(k); end
            else        begin x <= x - ys; y <= y + xs; ph <= ph - atan_t(k); end
            k <= k + 1'b1;
            if (k == IT - 1) begin busy <= 1'b0; fin <= 1'b1; end
        end
    end
    // phase difference -> audio, magnitude (two pipeline stages)
    reg signed [23:0] dph;
    reg signed [17:0] mg;
    reg               v1, v2;
    reg signed [39:0] pa;
    wire signed [23:0] a16 = pa >>> 16;
    always @(posedge clk) begin
        v1 <= 1'b0; v2 <= v1; ov <= 1'b0;
        if (rst) begin ph_prev <= 24'd0; v1 <= 1'b0; v2 <= 1'b0; end
        else begin
            if (fin) begin
                dph <= ph - ph_prev; ph_prev <= ph; mg <= x >>> 2; v1 <= 1'b1;
            end
            if (v1) pa <= dph * $signed({1'b0, 15'd`P_DISC_K}) + 40'sd32768;
            if (v2) begin
                audio <= (a16 > 24'sd131071) ? 18'sd131071 : (a16 < -24'sd131072) ? 18'sh20000 : a16[17:0];
                mag   <= mg;
                ov    <= 1'b1;
            end
        end
    end
endmodule
