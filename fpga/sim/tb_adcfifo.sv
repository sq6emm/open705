// adc_capture's DCO -> clk_sys FIFO under a rate mismatch (2026-12-08): the DCO runs 0.6 % faster than
// clk_sys for +slip= ns, so the FIFO fills up; then both run at the same rate again. The DDC must keep
// getting samples afterwards (the first version stopped reading for good once it saw the FIFO full).
`timescale 1ns/1ps
module tb_adcfifo;
    reg clk = 0, rst = 1;
    always #7.75 clk = ~clk;
    reg dco = 0; real hp = 7.75;
    integer slip;
    initial forever #(hp) dco = ~dco;
    reg [7:0] d = 0;
    always @(posedge dco) d <= d + 1'b1;
    wire v; wire signed [15:0] x; wire ovf; wire [15:0] resyncs; wire tog;
    adc_capture u (.dco(dco), .d(d), .orr(1'b0), .clk(clk), .rst(rst), .v(v), .x(x), .ovf(ovf),
                   .resyncs(resyncs), .dco_tog(tog));
    integer n_before = 0, n_after = 0; reg after = 0;
    always @(posedge clk) if (v) begin if (after) n_after = n_after + 1; else n_before = n_before + 1; end
    initial begin
        if (!$value$plusargs("slip=%d", slip)) slip = 20000;
        repeat (8) @(posedge clk); rst = 0;
        repeat (2000) @(posedge clk);
        hp = 7.70;                      // DCO 0.65 % fast: the writer gains on the reader
        #(slip);
        hp = 7.75;                      // equal rates again
        repeat (200) @(posedge clk);
        after = 1;
        repeat (10000) @(posedge clk);
        $display("adcfifo: samples before %0d, in the last 10000 clk %0d, re-syncs %0d", n_before, n_after, resyncs);
        $finish;
    end
endmodule
