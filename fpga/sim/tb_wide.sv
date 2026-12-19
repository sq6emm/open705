// Unit bench of wide_rx.v (wide IQ receive: FIR /2, gain, packing, preamble): scope-DDC samples
// ("i q" per line, 24-bit signed) from +in, one every +per clocks; ld once per 1344 clocks; the four
// words of every frame go to +out as hex "AL AR BL BR", then one line "slips <n>".
// +mode (1..3), +gain (0..15), +pat (1 = counter test pattern), +nfr frames.
`timescale 1ns/1ps
module tb_wide;
    reg clk = 0, rst = 1;
    always #7.75 clk = ~clk;
    reg [1:0] mode = 0; reg [3:0] gain = 0; reg pat = 0, restart = 0;
    reg sv = 0, ld = 0;
    reg signed [23:0] si = 0, sq = 0;
    wire [31:0] wal, war, wbl, wbr; wire [15:0] slips;
    wide_rx dut (.clk(clk), .rst(rst), .mode(mode), .gain(gain), .pat(pat), .restart(restart),
                 .sv(sv), .si(si), .sq(sq), .ld(ld), .wal(wal), .war(war), .wbl(wbl), .wbr(wbr), .slips(slips));
    integer fi, fo, r, vi, vq, per, nfr, cyc, m, g, p, ph;
    string fin, fout;
    initial begin
        if (!$value$plusargs("in=%s", fin)) fin = "wide_in.txt";
        if (!$value$plusargs("out=%s", fout)) fout = "wide_out.txt";
        if (!$value$plusargs("per=%d", per)) per = 84;
        if (!$value$plusargs("nfr=%d", nfr)) nfr = 100;
        if (!$value$plusargs("mode=%d", m)) m = 3;
        if (!$value$plusargs("gain=%d", g)) g = 0;
        if (!$value$plusargs("pat=%d", p)) p = 0;
        if (!$value$plusargs("ph=%d", ph)) ph = 5;           // phase of the sample strobes against the frame
        mode = m[1:0]; gain = g[3:0]; pat = p[0];
        fi = $fopen(fin, "r"); fo = $fopen(fout, "w");
        repeat (3) @(posedge clk);
        #1 rst = 0;
        @(posedge clk); #1 restart = 1; @(posedge clk); #1 restart = 0;
        for (cyc = 0; cyc < nfr * 1344; cyc = cyc + 1) begin
            sv = 0; ld = 0;
            if (cyc % per == ph) begin
                r = $fscanf(fi, "%d %d\n", vi, vq);
                if (r != 2) begin vi = 0; vq = 0; end
                si = vi[23:0]; sq = vq[23:0]; sv = 1;
            end
            if (cyc % 1344 == 1300) begin ld = 1; #0.1 $fwrite(fo, "%08x %08x %08x %08x\n", wal, war, wbl, wbr); end   // the words as taken at this clock edge
            @(posedge clk); #1;
        end
        $fwrite(fo, "slips %0d\n", slips);
        $fclose(fo);
        $finish;
    end
endmodule
