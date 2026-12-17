// Test bench of the M2 discovery top (ic705_disc_top) with a board model around it. Icarus Verilog
// (4-state: contention and X are visible). Driven by sim/test_disc.py.
//
// Board model:
//   - AD9266: 64.516 MHz sample clock (15.5 ns), 16-bit offset binary, interleaved on 8 pins (odd
//     bit in the first half of the sample period, even bit in the second), DCO; tone + DC offset +
//     Gaussian noise. Data delay +dat_ps, DCO delay +dco_ps, FPGA clock copy delay +clk_ps.
//   - The 27 hidden balls get their signal from a role table (+map=<file>, one hex byte per ball,
//     in the order of m2_map.HIDDEN: channels 0..25, then N1 = channel 60):
//       0 undriven, board pull-down   1 undriven, board pull-up   2 clock copy   3 DCO
//       4..11 ADC pin D1_D0 .. D15_D14   12 static 0 (ADC OR)   13 static 1
//     Every hidden ball is driven with pull strength only and compared with what the board put on
//     it: anything the FPGA drove would show as a difference (hb_viol).
//   - FRM carries a pull-strength level that flips every frame; outside a read frame it must
//     follow it (frm_viol).
//   - main CPU: bit-banged SPI master on DSPCS / DSPCK / DSPR, 5 MHz, script from +cmds=<file>
//     ("op a b" in hex per line), results to +out=<file>.
`timescale 1ns/1ps
module tb_disc;
    reg [1023:0] mapf, cmdf, outf;
    reg [7:0]    role_m [0:26];
    reg [27*8-1:0] role = 0;
    integer fo, fc, r, k;
    integer dat_ps = 3000, dco_ps = 3300, clk_ps = 2100, seed = 1;
    real    dat_d, dco_d, clk_d;

    // ---------------------------------------------------------------- AD9266 and the clock copy
    reg  aclk = 1'b0;
    always #7.75 aclk = ~aclk;
    real amp = 0.0, freq = 0.0, offs = 137.0, sigma = 4.6, x;
    integer xi;
    reg [15:0] cur = 16'h8000;
    reg [7:0]  dpin = 8'h00;
    reg        dco = 1'b0, clkf = 1'b0, clk_en = 1'b1;
    always @(posedge aclk) begin
        x = amp * $sin(6.283185307179586 * freq * $realtime * 1e-9) + offs
            + sigma * $dist_normal(seed, 0, 1000) / 1000.0;
        xi = $rtoi(x + 32768.5 + 65536.0) - 65536;
        if (xi < 0) xi = 0;
        if (xi > 65535) xi = 65535;
        cur = xi[15:0];
        dpin <= #(dat_d) {cur[15], cur[13], cur[11], cur[9], cur[7], cur[5], cur[3], cur[1]};
    end
    always @(negedge aclk)
        dpin <= #(dat_d) {cur[14], cur[12], cur[10], cur[8], cur[6], cur[4], cur[2], cur[0]};
    always @(aclk) begin
        dco  <= #(dco_d) aclk;
        clkf <= #(clk_d) (aclk & clk_en);
    end

    // ---------------------------------------------------------------- hidden balls
    wire [26:0] brd, hb;
    genvar gi;
    generate
        for (gi = 0; gi < 27; gi = gi + 1) begin : g
            wire [7:0] ro = role[gi*8 +: 8];
            assign brd[gi] = (ro == 8'd2) ? clkf : (ro == 8'd3) ? dco :
                             (ro >= 8'd4 && ro <= 8'd11) ? dpin[ro[3:0] - 4'd4] :
                             (ro == 8'd1 || ro == 8'd13);
            assign (pull1, pull0) hb[gi] = brd[gi];
        end
    endgenerate
    reg inj = 1'b0;                                   // self-test of the checker: a driver on T5
    assign (strong1, strong0) hb[7] = inj ? ~brd[7] : 1'bz;
    integer hb_viol = 0;
    wire [26:0] diff = hb ^ brd;
    always @(diff) begin
        #0.002;                                       // let the pull-strength nets settle (zero-delay glitches)
        if (diff !== 27'd0) hb_viol = hb_viol + 1;
    end

    // ---------------------------------------------------------------- named nets
    reg dspck = 1'b0, dspcs = 1'b1, dspr = 1'b0;
    reg fp_clk = 1'b0;
    always #500 fp_clk = ~fp_clk;                     // 1 MHz on a named input (channel 31)
    wire FRM;
    reg  frm_w = 1'b0, exp_drive = 1'b0;
    assign (pull1, pull0) FRM = frm_w;
    integer frm_viol = 0;
    always @(FRM or frm_w or exp_drive) if (!exp_drive && FRM !== frm_w) frm_viol = frm_viol + 1;

    ic705_disc_top dut (
        .HB_J2(hb[0]), .HB_J1(hb[1]), .HB_P2(hb[2]), .HB_P1(hb[3]),
        .HB_R3(hb[4]), .HB_T3(hb[5]), .HB_R5(hb[6]), .HB_T5(hb[7]), .HB_R6(hb[8]), .HB_T6(hb[9]),
        .HB_R7(hb[10]), .HB_T7(hb[11]), .HB_T8(hb[12]),
        .HB_R11(hb[13]), .HB_T11(hb[14]), .HB_R12(hb[15]), .HB_T12(hb[16]), .HB_R13(hb[17]),
        .HB_T13(hb[18]), .HB_T14(hb[19]), .HB_T15(hb[20]), .HB_T9(hb[21]),
        .HB_N15(hb[22]), .HB_N16(hb[23]), .HB_R16(hb[24]), .HB_P16(hb[25]), .HB_N1(hb[26]),
        .DFR_WFM(1'b1), .DFR_RXIF(1'b1), .DFR_SCIF(1'b1), .DFX_TXIF(1'b0),
        .FP_STB(1'b0), .FP_CLK(fp_clk), .FP_TXD(1'b0),
        // board levels of the stock-output nets (M2_DISCOVERY 2.3): NASBS and the four DCCLK nets sit
        // on 100k pull-downs, AMS on the 20k inside Q1056 (plain FPGA inputs: low); the others are
        // held high by the FPGA's weak pull-up
        .AMS(1'b0), .HF_FILS(1'b1), .NASBS(1'b0),
        .RBT_DO_IF(1'b0), .RBT_DI_IF(1'b1), .RBT_CS(1'b1), .RBT_CK(1'b1), .RBT_DO(1'b1), .RBT_DI(1'b1),
        .RBT_CS_DV(1'b0), .RBT_CK_DV(1'b0), .RBT_DO_DV(1'b0), .RBT_DI_DV(1'b1),
        .HSK0(1'b1), .SCS_ADC(1'b0),
        .MCLK(1'b1), .BCLK(1'b1), .RBT_CK_IF(1'b0), .RBT_CS_IF(1'b0),
        .DSPCS(dspcs), .DSPR(dspr), .DSPCK(dspck), .PSVS(1'b1),
        .DCCLK1_P(1'b0), .DCCLK1_N(1'b0), .DCCLK2_P(1'b0), .DCCLK2_N(1'b0),
        .FRM(FRM));

    // ---------------------------------------------------------------- SPI master (bit-bang)
    localparam real SHP = 100.0;
    task frame(input [7:0] magic, input rd, input [6:0] addr, input integer nwords,
               input [31:0] wdata, input [7:0] tag);
        reg [15:0] h;
        reg [31:0] d;
        reg m, xf;
        integer i, w;
        real tw;
        begin
            frm_w = ~frm_w;
            h = {magic, ~rd, addr};
            dspcs = 1'b0; #SHP;
            for (i = 15; i >= 0; i = i - 1) begin
                dspr = h[i]; #SHP; dspck = 1'b1; #SHP;
                if (i == 0 && rd && magic == 8'hA7) exp_drive = 1'b1;
                dspck = 1'b0;
            end
            for (w = 0; w < nwords; w = w + 1) begin
                xf = 1'b0;
                for (i = 31; i >= 0; i = i - 1) begin
                    dspr = rd ? 1'b0 : wdata[i]; #SHP;
                    m = FRM; d[i] = m;
                    if (m !== 1'b0 && m !== 1'b1) begin xf = 1'b1; d[i] = 1'b0; end
                    dspck = 1'b1; tw = $realtime; #SHP; dspck = 1'b0;
                end
                if (rd) $fdisplay(fo, "%c %02x %08x %0d", tag, (addr + w) & 127, d, xf);
                else    $fdisplay(fo, "%c %02x %08x %0.3f", tag, addr, wdata, tw);
            end
            #SHP; dspcs = 1'b1; #1; exp_drive = 1'b0; #SHP;
        end
    endtask

    reg [31:0] op, a, b;
    initial begin
        if (!$value$plusargs("map=%s", mapf)) begin $display("no +map"); $finish; end
        if (!$value$plusargs("cmds=%s", cmdf)) begin $display("no +cmds"); $finish; end
        if (!$value$plusargs("out=%s", outf)) begin $display("no +out"); $finish; end
        if ($value$plusargs("dat_ps=%d", dat_ps)) begin end
        if ($value$plusargs("dco_ps=%d", dco_ps)) begin end
        if ($value$plusargs("clk_ps=%d", clk_ps)) begin end
        if ($value$plusargs("seed=%d", seed)) begin end
        dat_d = dat_ps / 1000.0; dco_d = dco_ps / 1000.0; clk_d = clk_ps / 1000.0;
        $readmemh(mapf, role_m);
        for (k = 0; k < 27; k = k + 1) role[k*8 +: 8] = role_m[k];
        fo = $fopen(outf, "w");
        fc = $fopen(cmdf, "r");
        #2000;
        while (!$feof(fc)) begin
            r = $fscanf(fc, "%h %h %h\n", op, a, b);
            if (r == 3) case (op)
                32'd1: frame(8'hA7, 1'b0, a[6:0], 1, b, "W");           // write register
                32'd2: frame(8'hA7, 1'b1, a[6:0], b, 32'd0, "R");       // read b words from a
                32'd3: #(b);                                            // wait b ns
                32'd4: begin amp = a; freq = b; end                     // tone: amplitude LSB, Hz
                32'd5: frame(a[7:0], 1'b1, 7'd0, 1, 32'd0, "B");        // read with a wrong magic
                32'd6: inj = a[0];                                      // checker self-test
                32'd7: frame(a[7:0], 1'b0, 7'h04, 1, b, "X");           // write with a wrong magic
                32'd8: clk_en = a[0];
                32'd9: $fdisplay(fo, "V %0d %0d", hb_viol, frm_viol);
                32'd10: begin                                           // read frame cut after a bits
                    frm_w = ~frm_w; dspcs = 1'b0; #SHP;
                    for (k = 0; k < a; k = k + 1) begin
                        dspr = (k < 8) ? ((8'hA7 >> (7 - k)) & 1'b1) : 1'b0;
                        #SHP; dspck = 1'b1; #SHP; dspck = 1'b0;
                    end
                    #SHP; dspcs = 1'b1; #SHP;
                end
                32'd11: begin                                           // a clocks with DSPCS high, then
                    for (k = 0; k < a; k = k + 1) begin                 // DSPCS falling while DSPCK is high
                        dspr = (8'hA7 >> (7 - (k % 8))) & 1'b1;
                        #SHP; dspck = 1'b1; #SHP; dspck = 1'b0;
                    end
                    #SHP; dspck = 1'b1; #SHP; dspcs = 1'b0; #SHP; dspcs = 1'b1; #SHP; dspck = 1'b0; #SHP;
                end
                default: begin end
            endcase
        end
        $fclose(fo);
        $finish;
    end
endmodule
