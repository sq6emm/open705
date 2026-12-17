// Unit test bench: (1) FP-link frames from +fp=<file> (one hex32 per line) sent bit-by-bit as the
// STM32 USART1 does, each decoded word and its hz2inc result logged to +fpout;
// (2) the NCO at +nco_inc for +nco_n samples, "cos sin" logged to +ncoout.
`timescale 1ns/1ps
module tb_units;
    reg clk = 0, rst = 1;
    always #7.75 clk = ~clk;
    reg fp_clk = 0, fp_txd = 1, fp_stb = 0;
    wire wv; wire [31:0] w, frames, bad;
    fplink_rx u_fp (.clk(clk), .rst(rst), .fp_clk(fp_clk), .fp_txd(fp_txd), .fp_stb(fp_stb),
                    .word_v(wv), .word(w), .frames(frames), .bad_frames(bad));
    wire hd; wire [31:0] inc;
    reg hs = 0;
    always @(posedge clk) hs <= wv;
    hz2inc u_h (.clk(clk), .rst(rst), .start(hs), .hz({2'b00, w[29:0]}), .done(hd), .inc(inc));
    reg [31:0] nco_inc = 0; reg nce = 0;
    wire signed [17:0] c, s;
    nco u_nco (.clk(clk), .rst(rst), .ce(nce), .inc(nco_inc), .cos_o(c), .sin_o(s));

    integer ff, fo, fn, r, n, i, j, nn;
    reg [31:0] word;
    string sfp, sfo, sno;
    always @(posedge clk) if (hd) $fwrite(fo, "%08x %08x\n", w, inc);
    initial begin
        if (!$value$plusargs("fp=%s", sfp)) sfp = "fp_in.txt";
        if (!$value$plusargs("fpout=%s", sfo)) sfo = "fp_out.txt";
        if (!$value$plusargs("ncoout=%s", sno)) sno = "nco_out.txt";
        if (!$value$plusargs("nco_inc=%d", nco_inc)) nco_inc = 0;
        if (!$value$plusargs("nco_n=%d", nn)) nn = 0;
        ff = $fopen(sfp, "r"); fo = $fopen(sfo, "w"); fn = $fopen(sno, "w");
        repeat (4) @(posedge clk); #1 rst = 0;
        while (!$feof(ff)) begin
            r = $fscanf(ff, "%h\n", word);
            if (r == 1) begin
                for (i = 0; i < 4; i = i + 1)
                    for (j = 0; j < 8; j = j + 1) begin
                        fp_txd = word[31 - 8*i - 7 + j];
                        #250 fp_clk = 1; #250 fp_clk = 0;   // 2 MHz
                    end
                #1500 fp_stb = 1; #1500 fp_stb = 0; #3000;
            end
        end
        // a broken frame (3 bytes) must be rejected
        for (j = 0; j < 24; j = j + 1) begin #250 fp_clk = 1; #250 fp_clk = 0; end
        #1500 fp_stb = 1; #1500 fp_stb = 0; #3000;
        $fwrite(fo, "frames %0d bad %0d\n", frames, bad);
        @(posedge clk); #1 nce = 1;
        for (n = 0; n < nn + 5; n = n + 1) begin
            @(posedge clk); #1;
            if (n >= 4) $fwrite(fn, "%0d %0d\n", c, s);
        end
        $fclose(fo); $fclose(fn);
        $finish;
    end
endmodule
