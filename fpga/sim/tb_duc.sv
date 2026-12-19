// DUC testbench: 48 kS/s IQ (24-bit, "i q" per line) from +in, phase increment +inc,
// one input per 1344 clocks, FIR ticks every 168 clocks; logs the DAC word of every clock
// for +ncyc clocks to +out. Clock 0 = the first clock after reset release.
`timescale 1ns/1ps
module tb_duc;
    reg clk = 0, rst = 1;
    reg in_v = 0, tick = 0;
    reg signed [23:0] i_in = 0, q_in = 0;
    reg [31:0] inc = 0;
    wire signed [11:0] dac;
    // +wide=1 (wide IQ transmit): the input file holds the two DFX_TXIF words "L R" of every frame, +wgain the gain byte
    reg w_on = 0, w_ld = 0, w_push = 0, w_tick = 0; reg [7:0] w_gain = 0; reg [31:0] w_l = 0, w_r = 0; integer wide, wg;
    duc dut (.clk(clk), .rst(rst), .in_v(in_v), .i_in(i_in), .q_in(q_in), .fir_tick(tick), .inc(inc),
             .w_on(w_on), .w_gain(w_gain), .w_ld(w_ld), .w_l(w_l), .w_r(w_r), .w_push(w_push), .w_tick(w_tick), .dac(dac));
    always #7.75 clk = ~clk;
    integer fi, fo, r, vi, vq, ncyc, cyc;
    string fin, fout;
    initial begin
        if (!$value$plusargs("in=%s", fin)) fin = "duc_in.txt";
        if (!$value$plusargs("out=%s", fout)) fout = "duc_out.txt";
        if (!$value$plusargs("inc=%d", inc)) inc = 0;
        if (!$value$plusargs("ncyc=%d", ncyc)) ncyc = 100000;
        if (!$value$plusargs("wide=%d", wide)) wide = 0;
        if (!$value$plusargs("wgain=%d", wg)) wg = 128;
        w_on = wide[0]; w_gain = wg[7:0];
        fi = $fopen(fin, "r"); fo = $fopen(fout, "w");
        repeat (3) @(posedge clk);
        #1 rst = 0;
        for (cyc = 0; cyc < ncyc; cyc = cyc + 1) begin
            // values set here are seen by the DUT at the next rising edge
            in_v = 0; tick = 0; w_ld = 0; w_push = 0; w_tick = 0;
            if (wide) begin
                if (cyc % 1344 == 0) begin
                    r = $fscanf(fi, "%d %d\n", vi, vq);
                    if (r != 2) begin vi = 0; vq = 0; end
                    w_l = vi; w_r = vq; w_ld = 1;
                end
                if (cyc % 336 == 8) w_push = 1;
                if (cyc % 84 == 16) w_tick = 1;
            end else begin
            if (cyc % 1344 == 0) begin
                r = $fscanf(fi, "%d %d\n", vi, vq);
                if (r != 2) begin vi = 0; vq = 0; end
                i_in = vi[23:0]; q_in = vq[23:0]; in_v = 1;
            end
            if (cyc % 168 == 8) tick = 1;
            end
            @(posedge clk); #1;
            $fwrite(fo, "%0d\n", dac);
        end
        $fclose(fo);
        $finish;
    end
endmodule
