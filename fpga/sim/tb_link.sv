// CPU <-> IF-DSP control path through ic705_core, as the radio run of 2026-12-08 exercised it
// (out/radio2/fpga_own.txt: `run ifdsp` with our full design + ICOM's IF-DSP program 3.06 ->
// "IF-DSP started (HSK1 high) but identity word 1 of 6: HSK0 stays high").
//
//  * main CPU RSPI3 exactly as stock FUN_20119304 / diag df_rspi3_setup() program it: SPBR 1,
//    SPCMD0 0xE70C = 8-bit frames, BRDV /8 (2 Mbit/s, 500 ns per bit), CPOL 0 / CPHA 0, delays
//    SPCKD / SSLND / SPND enabled with value 0 (1 RSPCK each, SPND + 2 P1 cycles), and
//    SSLKP = 0: DSPCS (SSL30) is NEGATED BETWEEN THE FOUR BYTES of a word
//    (docs/DSP_FPGA_BOOT.md 3.5, main/probes/dsp_common/dspfpga.h "32-bit words as four 8-bit frames").
//    +framing=1 sends the word in one 32-bit CS frame instead (what tb_top / the M2 read-out do).
//  * IC553 SPI NOR on the resolved flash bus; the CPU's RSPI4 boot stream of t_dsp.c
//    ifdsp_stream() (03 04 00 08, words while HSK0 high, ends on HSK1 low or a byte limit).
//  * IF-DSP (behavioural, from dsp/ICOM_FINDINGS.md 0b / 10 / 12.3 and CONVERTERS.md 2.3):
//    HSK0 / HSK1 are FLAG outputs only once the program runs, else R331 / R332 pull them high;
//    SPI-slave boot on RBT_*_IF (the first NKERN bytes must be flash 0x040008..); program init
//    drives HSK1 / HSK0 high, then HSK0 low, then HSK1 low; SPIB receives the CPU's bytes on
//    DSPCS / DSPCK / DSPR directly (8-bit words, 4 per record); the command work runs once per
//    block of 4 frames of the FPGA's FRM (no FRM -> no command work); word 02 with bits 5..4 = 2
//    (first time) reads the three flash tags through the FPGA (SHARC = SPI master on RBT_*_IF) and
//    raises HSK1; E0 sets the identity reply, 80 a poll: reply on DSPX, HSK0 high, HSK0 low once
//    the CPU has clocked it out. Identity replies are built from the flash tags (as ICOM's are).
//  * the CPU side of t_ifdsp (main/diag/t_dsp.c): boot select 1 (02000090), stream, boot select 2
//    (020000a0), HSK1 high, then six identity words with dl_settle / dl_send / dl_poll
//    (main/probes/audio_common/dsplink.c). Prints the same result line as the radio.
//  * afterwards: the receive word set's 22 word with AM and word 00 with bit 23 (TX): the
//    synthesised design must keep the DAC at mid-scale and AMS low (transmit ban).
`timescale 1ns/1ps
module tb_link;
    reg clk = 0, rst = 1;
    always #7.75 clk = ~clk;                 // 64.516 MHz (15.5 ns): clk_sys

    // ---------------- nets
    reg dspcs = 1, dspck = 0, dspr = 0;      // CPU RSPI3 -> FPGA taps + SHARC SPIB
    wire dspx;                               // SHARC SPIB MISO -> CPU (R328 220k pull-up)
    wire hsk0, hsk1;                         // SHARC FLAG2 / FLAG1 (R331 / R332 220k pull-ups)
    reg  f_oe = 0, f_h0 = 1, f_h1 = 1;       // SHARC flags driven?
    assign hsk0 = f_oe ? f_h0 : 1'b1;
    assign hsk1 = f_oe ? f_h1 : 1'b1;
    wire mclk, bclk, frm;
    wire [11:0] dac; wire ams;
    wire rbt_cs_o, rbt_ck_o, rbt_do_o, rbt_oe, rbt_di_dv;
    wire dv_oe;          // (the RED run of 2026-12-08 used 1: the old boot_ctrl drove RBT_DI_DV always)
    wire cs_if, ck_if, do_if, if_oe, di_if;
    reg  flash_so = 0;
    reg  cpu_drv = 0, cpu_cs = 1, cpu_ck = 0, cpu_do = 0;          // CPU RSPI4
    reg  sh_drv = 0, sh_cs = 1, sh_ck = 0, sh_do = 0;              // SHARC SPI master
    wire f_cs = rbt_oe ? rbt_cs_o : (cpu_drv ? cpu_cs : 1'b1);     // R586 pull-up
    wire f_ck = rbt_oe ? rbt_ck_o : (cpu_drv ? cpu_ck : 1'b0);
    wire f_si = rbt_oe ? rbt_do_o : (cpu_drv ? cpu_do : 1'b0);
    wire i_cs = if_oe ? cs_if : (sh_drv ? sh_cs : 1'b1);           // R239-style idle high
    wire i_ck = if_oe ? ck_if : (sh_drv ? sh_ck : 1'b0);
    wire i_do = if_oe ? do_if : (sh_drv ? sh_do : 1'b0);
    wire [1:0] dbg_mode; wire dbg_tx;

    ic705_core dut (                         // default parameters = the synthesised design
        .clk(clk), .rst(rst),
        .adc_dco(clk), .adc_d(8'h00), .adc_or(1'b0), .adc_csb(), .adc_sclk(), .adc_sdio_o(), .adc_sdio_oe(), .adc_sdio_i(1'b0),
        .dac_d(dac), .fp_clk(1'b0), .fp_txd(1'b1), .fp_stb(1'b0),
        .dspcs(dspcs), .dspck(dspck), .dspr(dspr), .psvs(1'b1), .hsk0(hsk0),
        .mclk(mclk), .bclk(bclk), .frm(frm), .dfr_rxif(), .dfr_scif(), .dfr_wfm(), .dfx_txif(1'b0),
        .rbt_cs_o(rbt_cs_o), .rbt_ck_o(rbt_ck_o), .rbt_do_o(rbt_do_o), .rbt_oe(rbt_oe),
        .rbt_cs_i(f_cs), .rbt_ck_i(f_ck), .rbt_do_i(f_si), .rbt_di(flash_so),
        .rbt_cs_dv(1'b1), .rbt_ck_dv(1'b0), .rbt_do_dv(1'b0), .rbt_di_dv(rbt_di_dv), .rbt_di_dv_oe(dv_oe),
        .rbt_cs_if_o(cs_if), .rbt_ck_if_o(ck_if), .rbt_do_if_o(do_if), .rbt_if_oe(if_oe),
        .rbt_cs_if_i(i_cs), .rbt_ck_if_i(i_ck), .rbt_do_if_i(i_do), .rbt_di_if(di_if), .scs_adc(1'b1),
        .dcclk1_p(), .dcclk1_n(), .dcclk2_p(), .dcclk2_n(), .ams(ams), .hf_fils(), .nasbs(),
        .dbg_rx_inc(), .dbg_rx_v(), .dbg_rx_i(), .dbg_rx_q(), .dbg_tx(dbg_tx),
        .dbg_rt_mode(dbg_mode), .dbg_sc_periods(), .dbg_sc_sent());

    // ---------------- drive-overlap monitors (sampled every clk_sys cycle)
    //  flash side: FPGA (rbt_oe) against the CPU's RSPI4 / port pins
    //  IF side:    FPGA (if_oe) against the SHARC's SPI-master pins (ICOM 12cde1, driven from its init on)
    //  DV side:    FPGA driving RBT_DI_DV outside route 3
    integer contention = 0, c_if = 0, c_flash = 0, c_dv = 0;
    always @(posedge clk) begin
        if (rbt_oe && cpu_drv) begin contention = contention + 1; c_flash = c_flash + 1; end
        if (if_oe && sh_drv) begin contention = contention + 1; c_if = c_if + 1; end
        if (dv_oe && dbg_mode != 2'd3) c_dv = c_dv + 1;
    end

    // ---------------- IC553 (SPI mode 0) on the resolved flash bus
    // region 1 (0x040000 ..) from +img=<hex bytes>: 8 tag bytes, then an ADI loader stream stored as
    // big-endian bit-reversed u32 (dsp/tools/sharc/r1ldr.py); erased (ff) behind it; elsewhere a pattern
    localparam IMGMAX = 262144;              // room for ICOM's whole region 1 (0x233f0 + 8 bytes)
    reg [7:0] img [0:IMGMAX-1];
    integer nimg = 0, nstream = 0;
    function [7:0] fbyte_at(input [23:0] a);
        if (a >= 24'h040000 && a < 24'h040000 + IMGMAX) fbyte_at = img[a - 24'h040000];
        else fbyte_at = (a[7:0] ^ 8'h5a) + a[19:16];
    endfunction
    reg [31:0] fsr; integer fbits = 0; reg [23:0] faddr; reg [7:0] fbyte; integer fbit;
    always @(negedge f_cs or posedge f_cs) fbits = 0;
    always @(posedge f_ck) if (!f_cs) begin
        if (fbits < 32) fsr = {fsr[30:0], f_si};
        fbits = fbits + 1;
        if (fbits == 32) begin
            faddr = fsr[23:0]; fbyte = fbyte_at(faddr); fbit = 7;
            if (dbg) $display("%t flash: READ cmd %02x addr %06x first byte %02x", $time, fsr[31:24], faddr, fbyte);
        end
    end
    always @(negedge f_ck) if (!f_cs && fbits >= 32) begin
        flash_so = fbyte[fbit];
        if (fbit == 0) begin fbit = 7; faddr = faddr + 1; fbyte = fbyte_at(faddr); end
        else fbit = fbit - 1;
    end

    // ---------------- SHARC: SPI-slave boot (boot ROM + kernel) while released from reset
    // The kernel runs the program only once the WHOLE stream (+nstream bytes, up to the end of the
    // FINAL_INIT block) has arrived unchanged.
    integer kb = 0, kbit = 0, kbad = 0; reg [7:0] ksr; reg booting = 0, booted = 0;
    // reset release (DRESD) and RESETOUT = 4096 CLKIN = 333 us later (ADSP-21478 DS tCORERST); the boot
    // ROM listens from RESETOUT on. +hwr=1: HWR 24-14 enforced - SPI_DS_I (RBT_CS_IF) already asserted
    // at RESETOUT = the slave never starts (the radio result of 2026-12-08 with pass-through SPIDS)
    reg dresd = 0, ds_violation = 0; integer hwr = 0;
    initial begin
        wait (dresd);
        #333000;
        if (hwr && !i_cs) ds_violation = 1; else booting = 1;
    end
    always @(posedge i_ck) if (booting && !i_cs && !sh_drv) begin
        ksr = {ksr[6:0], i_do}; kbit = kbit + 1;
        if (kbit == 8) begin
            kbit = 0;
            if (ksr != fbyte_at(24'h040008 + kb)) kbad = kbad + 1;
            kb = kb + 1;
            if (kb == nstream && kbad == 0) begin booting = 0; booted = 1; end
        end
    end
    // program init (ICOM 128b50 .. 128bbe): PLL, flags out with HSK1 / HSK0 high (127603), the SPI
    // master pins enabled = RBT_CS_IF high, RBT_CK_IF low, RBT_DO_IF driven (12cde1), codecs and the
    // rest, HSK0 low (125ebd), HSK1 low (128bbe). The CPU clocks on through all of it.
    integer t_init = 300000;
    initial begin
        wait (booted);
        #1000 f_oe = 1; f_h1 = 1; f_h0 = 1;
        #1000 sh_drv = 1; sh_cs = 1; sh_ck = 0; sh_do = 0;   // from here on, for good
        #(t_init) f_h0 = 0;                  // 125ebd: defaults pushed, BIT CLR FLAGS 0x10
        #3000 f_h1 = 0;                      // 128bbe: BIT CLR FLAGS 0x4
    end

    // ---------------- SHARC SPIB slave: 8-bit words, 4 per record, MISO from the reply
    reg [7:0] sb; integer sbit = 0, sbyte = 0; reg [31:0] sw;
    reg [31:0] q [0:63]; integer qh = 0, qt = 0;
    reg [31:0] miso_w = 32'hFFFFFFFF; integer miso_k = 32; reg miso_done = 0;
    always @(posedge dspck) if (!dspcs && booted) begin
        sb = {sb[6:0], dspr}; sbit = sbit + 1;
        if (sbit == 8) begin
            sbit = 0; sw = {sw[23:0], sb}; sbyte = sbyte + 1;
            if (sbyte == 4) begin sbyte = 0; q[qt % 64] = sw; qt = qt + 1; end
        end
    end
    // a reply loaded inside a DSPCS frame starts with the next frame (miso_k 33 = pending), as the
    // SPIB TX DMA does (dsp/docs/ref/sharc_core.md 2)
    always @(negedge dspcs) if (miso_k == 33) miso_k = 0;
    always @(negedge dspck) if (!dspcs && miso_k < 32) begin
        miso_k = miso_k + 1;
        if (miso_k == 32) miso_done = 1;
    end
    assign dspx = (f_oe && miso_k < 32) ? miso_w[31 - miso_k] : 1'b1;

    // flash tags read through the FPGA by the SHARC's SPI master (CONVERTERS.md 2.2 #6)
    reg [7:0] tag [0:2][0:7];
    task sharc_tag(input integer r, input [23:0] a);
        integer i; reg [31:0] c; reg [7:0] b;
        c = {8'h03, a};
        sh_cs = 0; #200;                     // (the master pins are driven since init: sh_drv)
        for (i = 31; i >= 0; i = i - 1) begin sh_do = c[i]; #100 sh_ck = 1; #100 sh_ck = 0; end
        for (i = 0; i < 64; i = i + 1) begin
            #100 sh_ck = 1; b = {b[6:0], di_if}; #100 sh_ck = 0;
            if (i % 8 == 7) tag[r][i / 8] = b;
        end
        #200 sh_cs = 1; sh_do = 0; #200;
    endtask
    // the command work: once per block of 4 FRM periods (ICOM 1256f9 -> 126f28)
    integer dbg = 0;
    initial if (!$value$plusargs("dbg=%d", dbg)) dbg = 0;
    reg first02 = 1, poll = 0; reg [31:0] ident = 0; reg ident_v = 0; integer nfrm = 0, nblk = 0;
    reg [31:0] w;
    always @(posedge frm) begin
        if (booted) nfrm = nfrm + 1;
        if (booted && f_oe && (nfrm % 4) == 0) begin
            nblk = nblk + 1;
            while (qh != qt) begin
                w = q[qh % 64]; qh = qh + 1;
                if (dbg) $display("%t sharc: block %0d word %08x (HSK0 %0d, miso_k %0d)", $time, nblk, w, f_h0, miso_k);
                case (w[31:24])
                    8'h02: if (first02 && w[5:4] == 2'd2) begin
                        first02 = 0;
                        sharc_tag(0, 24'h040000); sharc_tag(1, 24'h180000); sharc_tag(2, 24'h080000);
                        f_h1 = 1;                                    // 126453 BIT SET FLAGS 0x4
                    end
                    8'hE0: begin
                        ident = w[0] ? {8'hF1, tag[w[2:1]][3], tag[w[2:1]][4], tag[w[2:1]][5]}
                                     : {8'hF0, tag[w[2:1]][0], tag[w[2:1]][1], tag[w[2:1]][2]};
                        ident_v = 1;
                    end
                    8'h80: poll = 1;
                    default: ;
                endcase
            end
            if (miso_done && f_h0) begin f_h0 = 0; miso_done = 0; end           // 125c5b: TX done
            else if (poll && miso_k == 32 && !f_h0) begin                         // 125c85, 126f72
                miso_w = ident_v ? ident : 32'h10000000; ident_v = 0; poll = 0;
                miso_k = dspcs ? 0 : 33; miso_done = 0; f_h0 = 1;
            end
        end
    end

    // ---------------- CPU RSPI3 (RZ/A1H RSPI, SPCMD0 0xE70C), MSB first, mode 0
    integer framing = 0, gap_ns = 5000;
    reg [31:0] rxw;
    task rspi_bits(input [7:0] b);           // 8 bits: MOSI set while RSPCK low, MISO sampled on the rise
        integer i;
        for (i = 7; i >= 0; i = i - 1) begin
            dspr = b[i]; #250 dspck = 1; rxw = {rxw[30:0], dspx}; #250 dspck = 0;
        end
    endtask
    task rz_word(input [31:0] tw);
        integer k;
        if (framing == 0) begin
            for (k = 3; k >= 0; k = k - 1) begin
                dspcs = 0; #500;                 // SPCKD: 1 RSPCK
                rspi_bits(tw[8*k +: 8]);
                #500 dspcs = 1;                  // SSLND: 1 RSPCK, then SSL negated
                #531;                            // SPND: 1 RSPCK + 2 P1 cycles
            end
        end else begin
            dspcs = 0; #500;
            for (k = 3; k >= 0; k = k - 1) rspi_bits(tw[8*k +: 8]);
            #500 dspcs = 1; #531;
        end
        #(gap_ns);
    endtask

    // ---------------- t_ifdsp (main/diag/t_dsp.c, main/probes/audio_common/dsplink.c), times scaled
    integer SHARC_BYTES = 32'h8000, ckh = 31;   // +limit= (stock 0x40000), +ckh= RSPI4 half period ns (16 MHz)
    integer count, paused, ms0, n, r, i, tries;
    reg hsk1_low, done, ok, rok;
    reg [31:0] idv [0:5];
    reg [31:0] v;
    string res;
    task wait_cond_h0(input integer level, input integer us, output reg met);
        integer t;
        met = 0;
        for (t = 0; t < us * 10 && !met; t = t + 1) begin if (hsk0 == level) met = 1; else #100; end
    endtask
    task dl_poll(output reg [31:0] reply, output integer rc);   // rc 0 ok, 3 no reply
        reg met;
        rc = 0;
        if (!hsk0) begin
            #5000 rz_word(32'h80000000);
            wait_cond_h0(1, 500, met);
            if (!met) begin rc = 3; return; end
        end
        #5000 rz_word(32'hFFFFFFFF); reply = rxw;
        if (dbg) $display("%t cpu: read %08x", $time, rxw);
        #((hsk0 ? 160 : 5) * 1000);
    endtask
    task dl_drain;
        integer k, rc2; reg [31:0] d;
        for (k = 0; k < 16 && hsk0; k = k + 1) begin dl_poll(d, rc2); if (rc2) k = 16; else $display("ifdsp: reply word %08x", d); end
    endtask
    task dl_send(input [31:0] tw, output integer rc);           // rc 0 ok, 1 busy
        reg met;
        wait_cond_h0(0, 2000, met);
        if (!met) begin rc = 1; return; end
        #5000 rz_word(tw); #30000; rc = 0;
    endtask
    task dl_ident(input integer rec, input integer half, output reg [31:0] val, output integer rc);
        integer k, j, rc2; reg [31:0] d;
        dl_drain; #300000; dl_drain;
        rc = 1;
        for (k = 0; k < 3 && rc == 1; k = k + 1) begin
            dl_drain;
            dl_send(32'hE0000000 | (rec << 1) | half, rc);
            if (rc == 0) begin
                rc = 3;
                for (j = 0; j < 18 && rc == 3; j = j + 1) begin
                    dl_poll(d, rc2);
                    if (rc2 == 0 && d[31:28] == 4'hF) begin val = d; rc = 0; end
                end
            end
        end
    endtask

    integer m1_mode, m2_mode, junk, t_rst = 500000, r1opt = -1;
    // ---------------- debug read-out (dbg_port.v): the disc_frame() framing of main/diag/m_boot_glue.h,
    // bit-banged slowly (1 us per bit), answer on FRM sampled while DSPCK is low before each rise
    reg [31:0] dbgw [0:15];
    task dbg_read(input [6:0] a, input integer n);
        integer k, i; reg [15:0] h; reg [31:0] v;
        h = {8'hA9, 1'b0, a};
        dspcs = 0; #1000;
        for (i = 15; i >= 0; i = i - 1) begin dspr = h[i]; #500 dspck = 1; #500 dspck = 0; end
        dspr = 0;
        for (k = 0; k < n; k = k + 1) begin
            v = 0;
            for (i = 0; i < 32; i = i + 1) begin #400 v = {v[30:0], frm}; #100 dspck = 1; #500 dspck = 0; end
            dbgw[a + k] = v;
        end
        #500 dspcs = 1; #20000;
    endtask
    task dbg_dump;
        integer k;
        dbg_read(7'd0, 16);
        $display("dbg: id %08x version %08x dc %08x last %08x snoop %08x opt %08x dspc %08x",
                 dbgw[0], dbgw[1], dbgw[2], dbgw[3], dbgw[4], dbgw[5], dbgw[6]);
        $display("dbg: state %08x bits %08x cs %08x cmd %08x w0 %08x tag %08x cnt %08x mclk %08x live %08x",
                 dbgw[7], dbgw[8], dbgw[9], dbgw[10], dbgw[11], dbgw[12], dbgw[13], dbgw[14], dbgw[15]);
    endtask
    initial begin
        if (!$value$plusargs("framing=%d", framing)) framing = 0;
        if (!$value$plusargs("gap=%d", gap_ns)) gap_ns = 5000;
        if (!$value$plusargs("junk=%d", junk)) junk = 0;
        if (!$value$plusargs("limit=%d", SHARC_BYTES)) SHARC_BYTES = 32'h8000;
        if (!$value$plusargs("ckh=%d", ckh)) ckh = 31;
        if (!$value$plusargs("tinit=%d", t_init)) t_init = 300000;
        if (!$value$plusargs("nstream=%d", nstream)) nstream = 0;
        if (!$value$plusargs("hwr=%d", hwr)) hwr = 0;
        if (!$value$plusargs("trst=%d", t_rst)) t_rst = 500000;
        if (!$value$plusargs("r1opt=%d", r1opt)) r1opt = -1;
        begin : li
            string simg; integer k;
            for (k = 0; k < IMGMAX; k = k + 1) img[k] = 8'hFF;
            if ($value$plusargs("img=%s", simg)) $readmemh(simg, img);
        end
        repeat (8) @(posedge clk); #1 rst = 0;
        repeat (2000) @(posedge clk);
        if (junk == 1) begin                     // a stray partial byte (3 bits) on the bus, then idle
            dspcs = 0; #500; dspr = 1; #250 dspck = 1; #250 dspck = 0; #250 dspck = 1; #250 dspck = 0;
            #250 dspck = 1; #250 dspck = 0; #500 dspcs = 1; #20000;
        end
        if (junk == 2) begin                     // a stray whole byte, then idle
            dspcs = 0; #500; rspi_bits(8'h02); #500 dspcs = 1; #20000;
        end
        if (junk == 3) begin                     // our DC-DC word split by a 4 us stall: must be dropped
            dspcs = 0; #500; rspi_bits(8'hA7); #500 dspcs = 1; #531;
            dspcs = 0; #500; rspi_bits(8'h55); #500 dspcs = 1; #4000;
            dspcs = 0; #500; rspi_bits(8'h40); #500 dspcs = 1; #531;
            dspcs = 0; #500; rspi_bits(8'h15); #500 dspcs = 1; #20000;
        end
        // ifdsp_stream(): boot select 1, RSPI4 READ 03 04 00 08, DRESD released, words while HSK0 high
        if (r1opt >= 0) rz_word(32'hA8000000 | r1opt);   // route-1 options (A8 00 00 oo)
        rz_word(32'h02000090);
        m1_mode = dbg_mode;
        cpu_drv = 1; cpu_cs = 0; #100;
        begin : rd
            reg [31:0] c; c = 32'h03040008;
            for (i = 31; i >= 0; i = i - 1) begin cpu_do = c[i]; #(ckh) cpu_ck = 1; #(ckh) cpu_ck = 0; end
        end
        cpu_do = 1; dresd = 1;                   // DRESD released (ifdsp_stream: psr DRESD), then 500 us
        #(t_rst);
        count = 0; paused = 0; hsk1_low = 0; done = 0;
        forever begin
            for (i = 0; i < 32; i = i + 1) begin #(ckh) cpu_ck = 1; #(ckh) cpu_ck = 0; end
            #100;
            if (!hsk1) begin hsk1_low = 1; break; end
            if (!hsk0) begin
                paused = paused + 1;
                begin : pw integer t; for (t = 0; t < 20000 && !hsk0 && hsk1; t = t + 1) #100; end
                if (!hsk1) begin hsk1_low = 1; break; end
                continue;
            end
            if (count >= SHARC_BYTES) begin done = 1; break; end
            count = count + 4;
        end
        if (done && !hsk1_low) begin : w5 integer t; for (t = 0; t < 500 && hsk1; t = t + 1) #100; hsk1_low = !hsk1; end
        cpu_cs = 1; #100 cpu_drv = 0; booting = 0;
        $display("sharc: %0x bytes clocked, %0d HSK0 pauses, %s, HSK1 %s", count, paused,
                 done ? "stream complete" : "stream NOT complete", hsk1_low ? "went low (boot accepted)" : "stayed high");
        rz_word(32'h020000A0);
        m2_mode = dbg_mode;
        begin : w2 integer t; ok = 0; for (t = 0; t < 40000 && !ok; t = t + 1) begin if (hsk1) ok = 1; else #100; end end
        $display("rt_mode after 02000090: %0d, after 020000a0: %0d; contention %0d", m1_mode, m2_mode, contention);
        if (!ok) res = "FAIL IF-DSP boot: HSK1 not high within 4 ms of boot select 2";
        else begin
            #50000;
            r = 0;
            for (n = 0; n < 6; n = n + 1) begin
                dl_ident(n >> 1, n & 1, idv[n], r);
                if (r != 0) break;
            end
            if (n < 6) $sformat(res, "FAIL IF-DSP started (HSK1 high) but identity word %0d of 6: %s", n + 1,
                                r == 1 ? "HSK0 stays high" : "no reply");
            else $sformat(res, "PASS IF-DSP runs: identity %08x %08x %08x %08x %08x %08x", idv[0], idv[1], idv[2], idv[3], idv[4], idv[5]);
        end
        $display("ifdsp_result: %s", res);
        if (n == 6) begin
            // expected identity: built from the flash tags at 0x040000 / 0x180000 / 0x080000
            rok = 1;
            for (i = 0; i < 6; i = i + 1) begin : expv
                reg [23:0] base; reg [31:0] e;
                base = (i >> 1) == 0 ? 24'h040000 : (i >> 1) == 1 ? 24'h180000 : 24'h080000;
                e = (i & 1) ? {8'hF1, fbyte_at(base + 3), fbyte_at(base + 4), fbyte_at(base + 5)}
                            : {8'hF0, fbyte_at(base + 0), fbyte_at(base + 1), fbyte_at(base + 2)};
                if (idv[i] !== e) rok = 0;
            end
            $display("ident_values: %s", rok ? "match the flash tags" : "WRONG");
        end
        $display("hwr: ds_violation %0d", ds_violation);
        dbg_dump;                                 // what the design reports about this boot
        // route 1 selected again with no boot stream (the SHARC master pins are driven): nothing may
        // be driven against them; then back to route 2
        begin : spur
            integer c0; c0 = c_if;
            rz_word(32'h02000090); #100000;
            $display("spurious route 1: mode %0d, IF-side overlap %0d clk", dbg_mode, c_if - c0);
            rz_word(32'h020000A0);
        end
        // transmit ban: an AM mode word and word 00 with bit 23 (TX) as ICOM's firmware would send them
        rz_word(32'h220A0A13);
        rz_word(32'h00800000);
        begin : txw
            integer t, bad;
            bad = 0;
            for (t = 0; t < 4000; t = t + 1) begin @(posedge clk); if (dac !== 12'h800 || ams !== 1'b0) bad = bad + 1; end
            // positive control: TX and AM really decoded (with TX_EN = 1 AMS would now be high)
            $display("txban: decoded tx %0d demod %02x, cycles with DAC != 800 or AMS high: %0d", dbg_tx, dut.u_cmd.demod, bad);
        end
        $display("overlap: IF side %0d, flash side %0d, RBT_DI_DV outside route 3 %0d clk; boot %s (%0d of %0d stream bytes, %0d bad)",
                 c_if, c_flash, c_dv, booted ? "complete" : "NOT complete", kb, nstream, kbad);
        $display("dcsync: dc_cfg %06x, DCCLK outputs %b%b%b%b", dut.u_cmd.dc_cfg, dut.dcclk1_p, dut.dcclk1_n, dut.dcclk2_p, dut.dcclk2_n);
        $display("tb_link: blocks %0d, words seen by the SPIB %0d", nblk, qt);
        $finish;
    end
endmodule
