// Unit testbench for the scope and WFM chains: ADC samples from +in=<file> (signed decimal per
// line), one per clock (continuous ce), NCO increment +inc=<u32>.
//   KIND = 0: scope_ddc with decimation +d=<n>, output "i q" per sample
//   KIND = 1: wfm_rx, output "audio lvl24 lvl8" per 48 kHz sample
//   KIND = 2: wfm_rx, output "i q" of the RDS baseband per 48 kHz sample (20261218, OWN19)
`timescale 1ns/1ps
module tb_chain;
    parameter KIND = 0;
    reg clk = 0, rst = 1, ce = 0;
    reg signed [15:0] adc = 0;
    reg [31:0] inc = 0;
    reg [8:0]  d = 1;
    always #7.75 clk = ~clk;
    wire sv; wire signed [23:0] si, sq;
    wire wv; wire signed [23:0] wa; wire [23:0] wl; wire [7:0] w8;
    wire rv; wire signed [23:0] ri, rq;
    generate if (KIND == 0) begin : g_sc
        scope_ddc dut (.clk(clk), .rst(rst), .clr(1'b0), .ce(ce), .adc(adc), .inc(inc), .d(d),
                       .dv(sv), .i_out(si), .q_out(sq));
    end else begin : g_wf
        wfm_rx dut (.clk(clk), .rst(rst), .ce(ce), .adc(adc), .inc(inc), .dv(wv), .audio(wa),
                    .lvl24(wl), .lvl8(w8), .rd_v(rv), .rd_i(ri), .rd_q(rq));
    end endgenerate
    integer fi, fo, r, v, n, dd;
    string fin, fout;
    initial begin
        if (!$value$plusargs("in=%s", fin)) fin = "chain_in.txt";
        if (!$value$plusargs("out=%s", fout)) fout = "chain_out.txt";
        if (!$value$plusargs("inc=%d", inc)) inc = 0;
        if (!$value$plusargs("d=%d", dd)) dd = 1;
        d = dd[8:0];
        fi = $fopen(fin, "r"); fo = $fopen(fout, "w");
        n = 0;
        repeat (4) @(posedge clk);
        rst = 0;
        while (!$feof(fi)) begin
            r = $fscanf(fi, "%d\n", v);
            if (r == 1) begin
                @(posedge clk); #1 adc = v[15:0]; ce = 1; n = n + 1;
            end
        end
        @(posedge clk); #1 ce = 0;
        repeat (3000) @(posedge clk);
        $fclose(fo);
        $display("tb_chain: %0d samples in", n);
        $finish;
    end
    always @(posedge clk) begin
        if (KIND == 0 && sv) $fwrite(fo, "%0d %0d\n", si, sq);
        if (KIND == 1 && wv) $fwrite(fo, "%0d %0d %0d\n", wa, wl, w8);
        if (KIND == 2 && rv) $fwrite(fo, "%0d %0d\n", ri, rq);
    end
endmodule
