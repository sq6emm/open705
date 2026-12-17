// adc_capture output format (2026-12-08): the radio's AD9266 sent two's complement while ICOM's DSP
// ran (+128..+191 LSB: D15 = D14 = 0) and offset binary with the DSP in reset (D15 != D14). The
// capture must give the same signed value for both, from the data alone, and obey the A8 override.
// AD9266 pins as tb_top: odd bits around the rising DCO edge, even bits around the falling edge.
`timescale 1ns/1ps
module tb_adcfmt;
    reg clk = 0, rst = 1;
    always #7.75 clk = ~clk;
    reg dco = 0;
    reg [7:0] pins = 0;
    reg [15:0] cur = 0;
    integer fmt = 0;                      // 0: two's complement, 1: offset binary on the pins
    integer val;
    integer seed = 7;
    integer ramp = 0, use_ramp = 0, late = 0;   // late: the odd half sits around the FALLING DCO edge
    initial begin
        #3.0;
        forever begin
            if (use_ramp) begin ramp = (ramp + 37) % 16384; val = ramp; end
            else val = 100 + ($random(seed) % 92);                 // +8 .. +191, as word 20 showed
            cur = fmt ? (val[15:0] ^ 16'h8000) : val[15:0];
            pins = {cur[15], cur[13], cur[11], cur[9], cur[7], cur[5], cur[3], cur[1]};
            if (late) #3.875 dco = 0; else #3.875 dco = 1;
            #3.875 pins = {cur[14], cur[12], cur[10], cur[8], cur[6], cur[4], cur[2], cur[0]};
            if (late) #3.875 dco = 1; else #3.875 dco = 0;
            #3.875;
        end
    end
    // ramp check: consecutive outputs must differ by exactly 37 (mod 16384) when the pairing is right
    reg signed [15:0] xprev = 0; integer n_ok = 0, n_all = 0;
    always @(posedge clk) if (v && use_ramp) begin
        if ((($signed(x) - xprev + 32768) % 16384) == 37) n_ok = n_ok + 1;
        n_all = n_all + 1; xprev = x;
    end
    task ramp_check(input integer l, input integer m);
        begin
            late = l; pm = m; repeat (2000) @(posedge clk);
            n_ok = 0; n_all = 0; repeat (5000) @(posedge clk);
            $display("adcpair late %0d mode %0d: %0d of %0d steps right", l, m, n_ok, n_all);
        end
    endtask
    reg [1:0] force_ = 2'b00;
    reg [1:0] pm = 2'd0;
    wire v; wire signed [15:0] x; wire ovf; wire [15:0] resyncs, raw; wire tog, fob, fdec; wire [12:0] fcnt;
    adc_capture u (.dco(dco), .d(pins), .orr(1'b0), .clk(clk), .rst(rst), .v(v), .x(x), .ovf(ovf),
                   .fmt_force(force_), .pair_mode(pm), .raw(raw), .fmt_ob(fob), .fmt_cnt(fcnt), .fmt_dec(fdec), .resyncs(resyncs), .dco_tog(tog));
    integer mn, mx;
    task measure(input integer n, input [8*24-1:0] name);
        integer k;
        begin
            mn = 32767; mx = -32768; k = 0;
            while (k < n) begin
                @(posedge clk);
                if (v) begin
                    if ($signed(x) < mn) mn = $signed(x);
                    if ($signed(x) > mx) mx = $signed(x);
                    k = k + 1;
                end
            end
            $display("adcfmt %0s: min %0d max %0d fmt_ob %0d cnt %0d raw %04x", name, mn, mx, fob, fcnt, raw);
        end
    endtask
    initial begin
        repeat (8) @(posedge clk); rst = 0;
        fmt = 0; repeat (140000) @(posedge clk);  measure(20000, "tc");
        fmt = 1; repeat (140000) @(posedge clk);  measure(20000, "ob");
        fmt = 0; repeat (140000) @(posedge clk);  measure(20000, "tc_again");
        force_ = 2'b11;  repeat (100) @(posedge clk); measure(20000, "tc_forced_ob");
        force_ = 2'b10;  repeat (100) @(posedge clk); measure(20000, "tc_forced_tc");
        use_ramp = 1;
        ramp_check(0, 0); ramp_check(0, 1); ramp_check(0, 2); ramp_check(0, 3);
        ramp_check(1, 0); ramp_check(1, 1); ramp_check(1, 3);
        $finish;
    end
endmodule
