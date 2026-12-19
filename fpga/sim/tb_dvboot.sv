// DV-DSP boot buffer (dvboot.v, OWN21D) with the command snoop and the SPI router as ic705_core wires them:
// the CPU fills the buffer over RSPI3 (byte frames, SSL negated between bytes, as the RZ/A1 sends), then a C5517-like
// SPI master reads it as its boot ROM reads a serial flash. +img=<hex file> +n=<bytes>.
`timescale 1ns/1ps
`include "ic705_params.vh"
module tb_dvboot;
    reg clk = 0;
    always #7.75 clk = ~clk;                 // clk_sys 64.5 MHz
    reg rst = 1;
    reg dspcs = 1, dspck = 0, dspr = 0;
    reg cs_dv = 1, ck_dv = 0, do_dv = 0;
    wire cw_v; wire [31:0] cw; wire [1:0] rt_mode; wire rt_flag;
    cmd_snoop u_cmd (.clk(clk), .rst(rst), .dspcs_n(dspcs), .dspck(dspck), .dspr(dspr),
        .word_v(cw_v), .word(cw), .tx(), .scope_off(), .scope_off_v(), .dial_100hz(), .demod(), .rt_mode(rt_mode),
        .rt_flag(rt_flag), .sc_span(), .sc_hidden(), .sc_restart(), .sc_d(), .dc_cfg(), .r1_opt(), .adc_opt(),
        .gain_opt(), .spi_cmd(), .spi_go(), .tx_key(), .dac_rev(), .words(), .dropped(), .cs_falls(), .ck_rises());
    wire miso, miso_oe; wire [32*10-1:0] dbgw;
    wire [31:0] d0 = dbgw[6*32 +: 32], d1 = dbgw[7*32 +: 32], d2 = dbgw[8*32 +: 32];   // words 56, 57, 58
    wire [31:0] d_fetched = dbgw[0 +: 32], d_asum = dbgw[32 +: 32], d_last = dbgw[2*32 +: 32], d_second = dbgw[3*32 +: 32],
                d_first = dbgw[4*32 +: 32], d_cs = dbgw[5*32 +: 32], d_sck = dbgw[9*32 +: 32];
    dvboot u_dvb (.clk(clk), .rst(rst), .word_v(cw_v), .word(cw), .route3(rt_mode == 2'd3),
        .cs_n(cs_dv), .sck(ck_dv), .mosi(do_dv), .miso(miso), .miso_oe(miso_oe), .dbg(dbgw));
    wire rbt_oe, rbt_dv_oe_old, rbt_di_dv_old, rbt_cs_o, rbt_ck_o, rbt_do_o;
    boot_ctrl u_boot (.clk(clk), .rst(rst), .mode(rt_mode),
        .rbt_cs_o(rbt_cs_o), .rbt_ck_o(rbt_ck_o), .rbt_do_o(rbt_do_o), .rbt_oe(rbt_oe),
        .rbt_cs_i(1'b1), .rbt_ck_i(1'b0), .rbt_do_i(1'b0), .rbt_di(1'b1),
        .rbt_cs_dv(cs_dv), .rbt_ck_dv(ck_dv), .rbt_do_dv(do_dv), .rbt_di_dv(rbt_di_dv_old), .rbt_di_dv_oe(rbt_dv_oe_old),
        .rbt_cs_if_o(), .rbt_ck_if_o(), .rbt_do_if_o(), .rbt_if_oe(),
        .rbt_cs_if_i(1'b1), .rbt_ck_if_i(1'b0), .rbt_do_if_i(1'b0), .rbt_di_if(),
        .scs_adc(1'b1), .adc_csb(), .adc_sclk(), .adc_sdio_o(), .adc_sdio_oe(), .adc_sdio_i(1'b0),
        .r1_opt(8'd0), .dbg_state(), .dbg_bits(), .dbg_csedges(), .dbg_cmd(), .dbg_w0(), .dbg_tag(), .dbg_cnt());
    // the flash nets must never be driven while the C5517 boots (route 3) and RBT_DI_DV comes from dvboot only
    integer flash_drv = 0, old_dv = 0;
    always @(posedge clk) begin
        if (rt_mode == 2'd3 && rbt_oe) flash_drv = flash_drv + 1;
        if (rbt_dv_oe_old) old_dv = old_dv + 1;
    end

    // ---------------- CPU RSPI3 (SPCMD0 0xE70C: 8-bit frames, SSL negated between the bytes), 2 Mbit/s
    task rspi_bits(input [7:0] b);
        integer i;
        for (i = 7; i >= 0; i = i - 1) begin dspr = b[i]; #250 dspck = 1; #250 dspck = 0; end
    endtask
    task rz_word(input [31:0] tw);
        integer k;
        for (k = 3; k >= 0; k = k - 1) begin dspcs = 0; #500; rspi_bits(tw[8*k +: 8]); #500 dspcs = 1; #531; end
        #5000;
    endtask

    // ---------------- C5517 boot SPI master; mode 0 or 3, half period hp ns
    integer hp = 54;                          // 9.216 MHz (SYSCLK 36.864 MHz / 4)
    integer mode3 = 0;
    reg [7:0] got [0:8191];
    task spi_byte_out(input [7:0] b);         // a command / address byte (MISO ignored)
        integer i;
        for (i = 7; i >= 0; i = i - 1) begin
            do_dv = b[i]; #(hp) ck_dv = 1; #(hp) ck_dv = 0;
        end
    endtask
    task spi_byte_in(output [7:0] b);         // sample on the rising edge, as a flash master does
        integer i;
        for (i = 7; i >= 0; i = i - 1) begin
            do_dv = 0; #(hp) ck_dv = 1; b[i] = miso; #(hp) ck_dv = 0;
        end
    endtask
    task flash_read(input [7:0] op, input [23:0] a, input integer n);
        integer j;
        reg [7:0] v;
        ck_dv = mode3 ? 1 : 0; #100;
        cs_dv = 0; #(hp);
        if (mode3) begin #(hp) ck_dv = 0; end           // mode 3: the clock idles high, first edge falling
        spi_byte_out(op);
        if (op != 8'h05) begin spi_byte_out(a[23:16]); spi_byte_out(a[15:8]); spi_byte_out(a[7:0]); end
        if (op == 8'h0B) spi_byte_out(8'h00);
        for (j = 0; j < n; j = j + 1) begin spi_byte_in(v); got[j] = v; end
        if (mode3) ck_dv = 1;
        #(hp) cs_dv = 1; #500;
    endtask
    task dump(input [127:0] tag, input integer n);
        integer j;
        $write("read %0s %0d:", tag, n);
        for (j = 0; j < n; j = j + 1) $write(" %02x", got[j]);
        $write("\n");
    endtask

    // ---------------- the sequence
    reg [7:0] img [0:8191];
    string simg;
    integer n_img, i, oe_idle;
    initial begin
        if (!$value$plusargs("n=%d", n_img)) n_img = 0;
        if ($value$plusargs("img=%s", simg)) $readmemh(simg, img);
        repeat (20) @(posedge clk); rst = 0; repeat (20) @(posedge clk);
        $display("oe after reset %0d", miso_oe);
        // CPU: address 0, clear counters, serving off; the image in AC words (zero padded to whole words)
        rz_word(32'hAB020000);
        for (i = 0; i < n_img; i = i + 1) begin
            rz_word({8'hAC, 4'h0, i[11:0], img[i]});
            if (i == 5) rz_word({8'hAC, 4'h0, i[11:0], img[i]});          // a word sent twice (ifd_put resend): harmless
        end
        repeat (10) @(posedge clk);
        $display("dbg0 %08x oe %0d", d0, miso_oe);
        // serve, then the ROM's read of the whole image (+ 8 bytes past it) in mode 0
        rz_word(32'hAB010000);
        $display("serve oe %0d", miso_oe);
        mode3 = 0; flash_read(8'h03, 24'h000000, n_img + 8); dump("m0", n_img + 8);
        mode3 = 1; flash_read(8'h03, 24'h000000, n_img + 8); dump("m3", n_img + 8);
        mode3 = 0; hp = 25; flash_read(8'h0B, 24'h000010, 16); dump("fast", 16); hp = 54;
        flash_read(8'h03, 24'h000FFE, 4); dump("edge", 4);           // last two bytes of the buffer, then beyond
        flash_read(8'h03, 24'h010000, 4); dump("beyond", 4);
        flash_read(8'h05, 24'h0, 2); dump("rdsr", 2);
        flash_read(8'h9F, 24'h0, 2); dump("other", 2);
        // a write while serving is ignored
        rz_word(32'hAC00005A);
        flash_read(8'h03, 24'h000000, 4); dump("locked", 4);
        $display("dbg %08x %08x %08x", d0, d1, d2);
        $display("diag fetched %08x asum %08x first %08x second %08x last %08x cs %08x sck %08x", d_fetched, d_asum, d_first, d_second, d_last, d_cs, d_sck);
        // serving off: RBT_DI_DV released
        rz_word(32'hAB000000);
        repeat (5) @(posedge clk); oe_idle = miso_oe;
        $display("off oe %0d", oe_idle);
        // the stock sequence: boot select 3 (02 00 00 30) serves as well, and never drives the flash nets
        rz_word(32'h02000030);
        $display("route %0d oe %0d", rt_mode, miso_oe);
        flash_read(8'h03, 24'h000000, 8); dump("route3", 8);
        rz_word(32'h020000a0);
        repeat (5) @(posedge clk);
        $display("route %0d oe %0d", rt_mode, miso_oe);
        // a word split by a CPU stall (3 bytes, pause, 1 byte) must not write
        rz_word(32'hAB020000);
        dspcs = 0; #500; rspi_bits(8'hAC); #500 dspcs = 1; #531;
        dspcs = 0; #500; rspi_bits(8'h11); #500 dspcs = 1; #531;
        #8000;
        dspcs = 0; #500; rspi_bits(8'h22); #500 dspcs = 1; #531;
        dspcs = 0; #500; rspi_bits(8'h33); #500 dspcs = 1; #531;
        #6000;
        repeat (5) @(posedge clk);
        $display("split dbg0 %08x", d0);
        $display("flash driven in route 3: %0d clk; old route-3 RBT_DI_DV driver: %0d clk", flash_drv, old_dv);
        $finish;
    end
endmodule
