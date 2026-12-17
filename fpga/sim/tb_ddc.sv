// DDC testbench: ADC samples from +in=<file> (one signed decimal per line), NCO increment
// +inc=<u32>, outputs "i q" per line to +out=<file>. One sample per clock (continuous ce).
`timescale 1ns/1ps
module tb_ddc;
    parameter R = 168, G = 37, NT = 256, D = 8, SH = 11, OW = 24;
    parameter COEF = "coef_rx.hex";
    reg clk = 0, rst = 1, ce = 0;
    reg signed [15:0] adc = 0;
    reg [31:0] inc = 0;
    wire dv;
    wire signed [OW-1:0] io, qo;
    ddc #(.R(R), .G(G), .NT(NT), .D(D), .SH(SH), .OW(OW), .COEF_FILE(COEF)) dut (
        .clk(clk), .rst(rst), .ce(ce), .adc(adc), .inc(inc), .dv(dv), .i_out(io), .q_out(qo));
    always #7.75 clk = ~clk;
    integer fi, fo, r, v, n;
    string fin, fout;
    initial begin
        if (!$value$plusargs("in=%s", fin)) fin = "ddc_in.txt";
        if (!$value$plusargs("out=%s", fout)) fout = "ddc_out.txt";
        if (!$value$plusargs("inc=%d", inc)) inc = 0;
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
        repeat (2 * NT + 64) @(posedge clk);
        $fclose(fo);
        $display("tb_ddc: %0d samples in", n);
        $finish;
    end
    always @(posedge clk) if (dv) $fwrite(fo, "%0d %0d\n", io, qo);
endmodule
