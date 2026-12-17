// Bench for the DC-DC sync outputs: cmd_snoop (the CPU's RSPI3 words) -> dcsync.
// +script=<file>: lines "<hex32 word> <half SPI period in ns> <clocks to wait after it>"; a word
// of 0xFFFFFFFF with half period 0 only waits. +out=<file>: one line per clk_sys cycle with the
// four outputs as a hex digit: bit 0 DCCLK1_P, 1 DCCLK1_N, 2 DCCLK2_P, 3 DCCLK2_N; a line "#k"
// marks the clock at which script line k has been sent.
`timescale 1ns/1ps
`include "ic705_params.vh"
module tb_dcsync;
    reg clk = 0, rst = 1;
    always #7.75 clk = ~clk;
    reg dspcs = 1, dspck = 0, dspr = 0;
    wire [23:0] cfg;
    wire p1, n1, p2, n2;
    cmd_snoop u_cmd (.clk(clk), .rst(rst), .dspcs_n(dspcs), .dspck(dspck), .dspr(dspr),
                     .word_v(), .word(), .tx(), .scope_off(), .scope_off_v(), .dial_100hz(), .demod(),
                     .rt_mode(), .rt_flag(), .sc_span(), .sc_hidden(), .sc_restart(), .sc_d(),
                     .dc_cfg(cfg), .words());
    dcsync u_dc (.clk(clk), .rst(rst), .cfg(cfg),
                 .dcclk1_p(p1), .dcclk1_n(n1), .dcclk2_p(p2), .dcclk2_n(n2));
    integer fs, fo, r, i, k, half, waitc;
    reg [31:0] word;
    string ssc, sout;
    always @(negedge clk) $fwrite(fo, "%h\n", {n2, p2, n1, p1});
    initial begin
        if (!$value$plusargs("script=%s", ssc)) ssc = "dc_in.txt";
        if (!$value$plusargs("out=%s", sout)) sout = "dc_out.txt";
        fs = $fopen(ssc, "r"); fo = $fopen(sout, "w");
        repeat (300) @(posedge clk);          // in reset: outputs must be low
        #1 rst = 0;
        repeat (300) @(posedge clk);          // out of reset, no word yet: still low
        k = 0;
        while (!$feof(fs)) begin
            r = $fscanf(fs, "%h %d %d\n", word, half, waitc);
            if (r == 3) begin
                if (half > 0) begin
                    #3 dspcs = 0; #(half);
                    for (i = 31; i >= 0; i = i - 1) begin
                        dspr = word[i]; #(half) dspck = 1; #(half) dspck = 0;
                    end
                    #(half) dspcs = 1;
                    // cmd_snoop commits a word after DSPCS has been idle P_SNOOP_IDLE clocks (2026-12-08)
                    repeat (`P_SNOOP_IDLE + 8) @(posedge clk);
                end
                @(negedge clk); $fwrite(fo, "#%0d\n", k);
                repeat (waitc) @(posedge clk);
                k = k + 1;
            end
        end
        @(negedge clk);
        $fclose(fo);
        $finish;
    end
endmodule
