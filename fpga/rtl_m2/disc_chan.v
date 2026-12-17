// M2 discovery: one edge counter. Counts the rising edges of an asynchronous signal while the
// gate is open. The signal itself is the clock: nothing here needs another clock to run.
//
//   stage 0   clocked by the signal; the gate (from the SPI domain) passes two flip-flops clocked
//             by the signal (its rising, then its falling edge), so a rising edge counts if the
//             gate was open at the rising edge before it: the window is shifted by one edge, not
//             shortened. A continuous clock is counted exactly (+-1). Of a burst the first edge
//             is not counted, and a single isolated edge is missed (static lines: see the LEVEL
//             registers).
//   stage 1.. ripple chain (each bit toggles on the falling edge of the previous one): no carry
//             chain, no timing requirement beyond the toggle rate of one flip-flop.
//
// The value is read only while the gate is closed and the chain has settled (it is then static, so
// no clock-domain crossing is needed). clr is an asynchronous clear, applied while the gate is
// closed.
`timescale 1ns/1ps
module disc_chan #(parameter W = 32) (
    input  wire         sig,
    input  wire         gate,
    input  wire         clr,
    output wire [W-1:0] cnt
);
    (* preserve *) reg g1 = 1'b0;
    (* preserve *) reg g2 = 1'b0;
    always @(posedge sig) g1 <= gate;
    always @(negedge sig) g2 <= g1;       // half-cycle hops: no hold-time exposure to clock skew
    disc_rip #(.W(W)) u_rip (.clk(sig), .en(g2), .clr(clr), .cnt(cnt));
endmodule

// Ripple counter: bit 0 toggles on clk while en is high, every further bit on the falling edge of
// the bit below it. Read it only when en is low and the chain has settled.
module disc_rip #(parameter W = 32) (
    input  wire         clk,
    input  wire         en,
    input  wire         clr,
    output wire [W-1:0] cnt
);
    reg [W-1:0] q = {W{1'b0}};
    always @(posedge clk or posedge clr)
        if (clr) q[0] <= 1'b0;
        else if (en) q[0] <= ~q[0];
    genvar i;
    generate
        for (i = 1; i < W; i = i + 1) begin : r
            always @(negedge q[i-1] or posedge clr)
                if (clr) q[i] <= 1'b0;
                else q[i] <= ~q[i];
        end
    endgenerate
    assign cnt = q;
endmodule
