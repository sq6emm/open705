// Top-level test bench for ic705_core, with the board around it as the evidence describes it:
//  * AD9266 model: samples from +adc=<file> (signed decimal), offset binary (+adcfmt=1: two's
//    complement, as the radio delivers it while ICOM's DSP runs), interleaved on 8 pins,
//    DCO = clk delayed by 3 ns, odd bits around the rising DCO edge, even bits around the falling
//  * sub CPU: one FP-link frame (+fp=<hex32>), USART1 sync, 1 MHz, then FP_STB
//  * main CPU: RSPI3 words on DSPCS/DSPCK/DSPR; the IF-DSP boot as FUN_2011d3e0 does it: FPGA
//    control 02 00 00 10, then the CPU itself opens 03 04 00 08 on RSPI4 (RBT_CS/CK/DO) and clocks
//    the flash; then 02 00 00 a0 and the SHARC (SPI master on RBT_*_IF) reads region 2 itself
//  * IC553: SPI NOR on the resolved flash bus (FPGA when rbt_oe, else the CPU); byte at address
//    a = (a[7:0] ^ 5a) + a[19:16]. Bus contention (FPGA and CPU driving at once) is counted
//  * IF-DSP: decodes all three FPGA -> DSP I2S lines on BCLK/FRM into +frames (one line per frame:
//    RXIF L R, SCIF L R, WFM L R as hex) and drives DFX_TXIF from +txin ("i q" per frame, sent as
//    L = Q, R = I)
//  * counts MCLK / BCLK / FRM edges, logs the DAC word every clock while TX into +dacout
`timescale 1ns/1ps
module tb_top;
    parameter SC_NBURST = 512, SC_PERIOD = 400;
    parameter TX_TMAX = 32'd64512000, ADC_BOOT_K = 7;
    reg clk = 0, rst = 1;
    always #7.75 clk = ~clk;
    // ---------------- ADC model
    reg dco = 0;
    reg [7:0] pins = 0;
    reg [15:0] cur = 16'h8000;
    integer fa, ra, va, nadc = 0;
    string sadc;
    reg adc_on = 0;
    integer adcfmt;
    initial begin
        if (!$value$plusargs("adcfmt=%d", adcfmt)) adcfmt = 0;
        if (adcfmt) cur = 16'h0000;                  // mid-scale in two's complement
        if (!$value$plusargs("adc=%s", sadc)) sadc = "top_adc.txt";
        fa = $fopen(sadc, "r");
        #3.0;
        forever begin
            if (adc_on && !$feof(fa)) begin
                ra = $fscanf(fa, "%d\n", va);
                cur = adcfmt ? va[15:0] : {~va[15], va[14:0]};   // two's complement / offset binary
                nadc = nadc + 1;
            end
            pins = {cur[15], cur[13], cur[11], cur[9], cur[7], cur[5], cur[3], cur[1]};
            #3.875 dco = 1;
            #3.875 pins = {cur[14], cur[12], cur[10], cur[8], cur[6], cur[4], cur[2], cur[0]};
            #3.875 dco = 0;
            #3.875;
        end
    end
    // ---------------- buses
    reg fp_clk = 0, fp_txd = 1, fp_stb = 0;
    reg dspcs = 1, dspck = 0, dspr = 0;
    reg dfx = 0;
    wire mclk, bclk, frm, rxif, scif, wfm;
    wire [11:0] dac;
    wire rbt_cs_o, rbt_ck_o, rbt_do_o, rbt_oe, rbt_di_dv;
    wire cs_if, ck_if, do_if, if_oe, di_if;
    reg  flash_so = 0;
    reg  cpu_drv = 0, cpu_cs = 1, cpu_ck = 0, cpu_do = 0;       // CPU RSPI4
    reg  sh_drv = 0, sh_cs = 1, sh_ck = 0, sh_do = 0;           // SHARC SPI master (mode 2)
    reg  scs = 1;                                                // SCS_ADC (SHARC FLAG7)
    wire [4:0] b2o, b2oe;
    // AD9266 SPI monitor: decode CSB / SCLK / SDIO for candidate +mk on the bank-2 balls
    integer mk, ms_b = 0, ms_n = 0, n_txon = 0; reg [23:0] ms_w; reg [4:0] ms_q = 0;
    reg [2:0] m_cs, m_ck, m_d;
    initial begin
        if (!$value$plusargs("mk=%d", mk)) mk = 4;
        m_cs = (mk < 2) ? 4 : (mk < 4) ? 3 : 1; m_ck = mk[0] ? 0 : 2; m_d = mk[0] ? 2 : 0;
    end
    always @(posedge clk) begin
        ms_q <= b2o & b2oe;
        if (b2oe[m_cs] && !b2o[m_cs] && b2o[m_ck] && !ms_q[m_ck]) begin ms_w = {ms_w[22:0], b2o[m_d]}; ms_b = ms_b + 1; end
        if (b2oe[m_cs] && b2o[m_cs] && !ms_q[m_cs]) begin
            if (ms_b == 24) begin $display("adcspi word %06x at %0t", ms_w, $time); ms_n = ms_n + 1; end
            ms_b = 0;
        end
        if (dut.dbg_tx_on) n_txon = n_txon + 1;
    end
    wire f_cs = rbt_oe ? rbt_cs_o : (cpu_drv ? cpu_cs : 1'b1);  // resolved flash bus (pull-ups)
    wire f_ck = rbt_oe ? rbt_ck_o : (cpu_drv ? cpu_ck : 1'b0);
    wire f_si = rbt_oe ? rbt_do_o : (cpu_drv ? cpu_do : 1'b0);
    wire i_cs = if_oe ? cs_if : (sh_drv ? sh_cs : 1'b1);       // resolved IF-DSP SPI nets
    wire i_ck = if_oe ? ck_if : (sh_drv ? sh_ck : 1'b0);
    wire i_do = if_oe ? do_if : (sh_drv ? sh_do : 1'b0);
    wire [31:0] dbg_inc; wire dbg_rx_v, dbg_tx; wire [23:0] dbg_i, dbg_q; wire [1:0] dbg_mode;
    ic705_core #(.SC_NBURST(SC_NBURST), .SC_PERIOD(SC_PERIOD), .TX_EN(1), .TX_TMAX(TX_TMAX), .ADC_BOOT_K(ADC_BOOT_K)) dut (   // TX_EN: DUC tests only
        .clk(clk), .rst(rst),
        .adc_dco(dco), .adc_d(pins), .adc_or(1'b0), .adc_csb(), .adc_sclk(), .adc_sdio_o(), .adc_sdio_oe(), .adc_sdio_i(1'b0),
        .dac_d(dac), .fp_clk(fp_clk), .fp_txd(fp_txd), .fp_stb(fp_stb),
        .dspcs(dspcs), .dspck(dspck), .dspr(dspr), .psvs(1'b1), .hsk0(1'b0),
        .mclk(mclk), .bclk(bclk), .frm(frm), .dfr_rxif(rxif), .dfr_scif(scif), .dfr_wfm(wfm), .dfx_txif(dfx),
        .rbt_cs_o(rbt_cs_o), .rbt_ck_o(rbt_ck_o), .rbt_do_o(rbt_do_o), .rbt_oe(rbt_oe),
        .rbt_cs_i(f_cs), .rbt_ck_i(f_ck), .rbt_do_i(f_si), .rbt_di(flash_so),
        .rbt_cs_dv(1'b1), .rbt_ck_dv(1'b0), .rbt_do_dv(1'b0), .rbt_di_dv(rbt_di_dv), .rbt_di_dv_oe(),
        .rbt_cs_if_o(cs_if), .rbt_ck_if_o(ck_if), .rbt_do_if_o(do_if), .rbt_if_oe(if_oe),
        .rbt_cs_if_i(i_cs), .rbt_ck_if_i(i_ck), .rbt_do_if_i(i_do), .rbt_di_if(di_if), .scs_adc(scs),
        .bank2(5'b11010), .bank2_o(b2o), .bank2_oe(b2oe),
        .dcclk1_p(), .dcclk1_n(), .dcclk2_p(), .dcclk2_n(), .ams(), .hf_fils(), .nasbs(),
        .dbg_rx_inc(dbg_inc), .dbg_rx_v(dbg_rx_v), .dbg_rx_i(dbg_i), .dbg_rx_q(dbg_q), .dbg_tx(dbg_tx),
        .dbg_rt_mode(dbg_mode), .dbg_sc_periods(), .dbg_sc_sent());

    // ---------------- contention and drive monitors
    integer contention = 0, fpga_drove_flash = 0, fpga_drove_if = 0;
    always @(posedge clk) begin
        if (rbt_oe && cpu_drv) contention = contention + 1;
        if (rbt_oe) fpga_drove_flash = fpga_drove_flash + 1;
        if (if_oe && sh_drv) contention = contention + 1;
        if (if_oe) fpga_drove_if = fpga_drove_if + 1;
    end

    // ---------------- flash model (IC553), SPI mode 0, on the resolved bus
    function [7:0] fbyte_at(input [23:0] a);
        fbyte_at = (a[7:0] ^ 8'h5a) + a[19:16];
    endfunction
    reg [31:0] fsr; integer fbits = 0; reg [23:0] faddr; reg [7:0] fbyte; integer fbit;
    always @(negedge f_cs or posedge f_cs) fbits = 0;
    always @(posedge f_ck) if (!f_cs) begin
        if (fbits < 32) fsr = {fsr[30:0], f_si};
        fbits = fbits + 1;
        if (fbits == 32) begin faddr = fsr[23:0]; fbyte = fbyte_at(faddr); fbit = 7; end
    end
    always @(negedge f_ck) if (!f_cs && fbits >= 32) begin
        flash_so = fbyte[fbit];
        if (fbit == 0) begin fbit = 7; faddr = faddr + 1; fbyte = fbyte_at(faddr); end
        else fbit = fbit - 1;
    end

    // ---------------- IF-DSP SPI slave boot receiver: bits on the resolved IF nets
    integer fb; reg [7:0] bsr; integer bn = 0, nbytes = 0; string sboot;
    reg boot_rx_on = 0;
    always @(posedge i_ck) if (!i_cs && !sh_drv && nbytes < 64 && boot_rx_on) begin
        bsr = {bsr[6:0], i_do}; bn = bn + 1;
        if (bn == 8) begin $fwrite(fb, "B %02x\n", bsr); bn = 0; nbytes = nbytes + 1; end
    end

    // ---------------- IF-DSP I2S receivers (FRM low = L, MSB one BCLK after the FRM edge)
    integer ffr, fdac, ftx;
    string sfr, sdac, stx;
    integer bc = -1; reg [31:0] r0l, r0r, r1l, r1r, r2l, r2r; reg frm_q = 0; reg started = 0;
    reg rec_on = 1;                            // off during the debug read-out (it borrows FRM)
    always @(posedge bclk) begin
        frm_q <= frm;
        if (!started) begin
            if (frm_q && !frm) begin started = 1; bc = 0; end   // this edge = slot 63
        end else begin
            if (bc < 32) begin r0l = {r0l[30:0], rxif}; r1l = {r1l[30:0], scif}; r2l = {r2l[30:0], wfm}; end
            else begin r0r = {r0r[30:0], rxif}; r1r = {r1r[30:0], scif}; r2r = {r2r[30:0], wfm}; end
            bc = bc + 1;
            if (bc == 64) begin
                if (rec_on) $fwrite(ffr, "%08x %08x %08x %08x %08x %08x\n", r0l, r0r, r1l, r1r, r2l, r2r);
                bc = 0;
            end
        end
    end
    // DFX_TXIF driver: I2S slave of our own BCLK/FRM, data changes on BCLK falling, L = Q, R = I
    reg [31:0] txl = 0, txr = 0; integer txb = 0; integer txi, txq, rtx; integer txraw = 0;
    always @(negedge bclk) begin
        if (started) begin
            if (txb == 0) begin
                rtx = $fscanf(ftx, "%d %d\n", txi, txq);
                if (rtx != 2) begin txi = 0; txq = 0; end
                if (txraw) begin txl = txi; txr = txq; end          // +txraw=1: the file holds the L and R words themselves
                else begin txl = {txq[23:0], 8'd0}; txr = {txi[23:0], 8'd0}; end
            end
            dfx = (txb < 32) ? txl[31 - txb] : txr[63 - txb];
            txb = (txb + 1) % 64;
        end
    end
    // ---------------- SHARC SPORT4 A as the HWR describes an I2S slave receiver (not the ideal one
    // above): every FS edge sampled on a rising BCLK starts a 32-bit word one BCLK later; an edge in
    // the middle of a word is a frame-sync error and is ignored (the word goes on); words go to the
    // DMA buffer in arrival order and the program takes even = L, odd = R (L_FIRST: the first word
    // after the first falling FS edge). A borrowed FRM (debug read) can therefore swap L / R for good.
    integer fsh; string sfsh;
    integer sh_bits = 0, sh_err = 0, sh_words = 0, sh_err_mark = 0; reg sh_pend = 0, sh_fs = 0, sh_go = 0;
    reg [31:0] sh_w, sh_l;
    always @(posedge bclk) begin
        if (sh_bits != 0) begin
            sh_w = {sh_w[30:0], rxif}; sh_bits = sh_bits - 1;
            if (sh_bits == 0) begin
                if (sh_words % 2 == 0) sh_l = sh_w; else if (rec_on) $fwrite(fsh, "%08x %08x\n", sh_l, sh_w);
                sh_words = sh_words + 1;
            end
        end else if (sh_pend) begin
            sh_w = {31'd0, rxif}; sh_bits = 31; sh_pend = 0;
        end
        if (frm != sh_fs) begin
            if (!sh_go && !frm) sh_go = 1;                           // first falling edge: left first
            if (sh_go) begin
                if (sh_bits != 0 || sh_pend) sh_err = sh_err + 1;    // FS error: ignored
                else sh_pend = 1;
            end
        end
        sh_fs = frm;
    end
    always @(posedge clk) if (dbg_tx && rec_on) $fwrite(fdac, "%0d\n", dac);   // not while a read holds the frame
    // what the FPGA decoded from DFX_TXIF (I, Q), to compare with what was sent
    integer ftxd; string stxd;
    always @(posedge clk) if (started && dut.tx_v) $fwrite(ftxd, "%0d %0d\n", $signed(dut.tx_i), $signed(dut.tx_q));
    // clock counters over a window
    integer n_mclk = 0, n_bclk = 0, n_frm = 0; reg cnt_on = 0;
    always @(posedge mclk) if (cnt_on) n_mclk = n_mclk + 1;
    always @(posedge bclk) if (cnt_on) n_bclk = n_bclk + 1;
    always @(posedge frm)  if (cnt_on) n_frm = n_frm + 1;
    integer n_frm_tx = 0, n_bclk_tx = 0, n_txv_tx = 0;   // while keyed (word 00 bit 23 seen by the FPGA)
    always @(posedge frm)  if (dbg_tx && rec_on) n_frm_tx = n_frm_tx + 1;
    always @(posedge bclk) if (dbg_tx && rec_on) n_bclk_tx = n_bclk_tx + 1;
    always @(posedge clk)  if (dbg_tx && rec_on && dut.tx_v) n_txv_tx = n_txv_tx + 1;

    // ---------------- stimulus tasks
    task fp_send(input [31:0] w);
        integer i, j;
        for (i = 0; i < 4; i = i + 1)
            for (j = 0; j < 8; j = j + 1) begin
                fp_txd = w[31 - 8*i - 7 + j];      // byte i (big-endian), LSB first
                #500 fp_clk = 1; #500 fp_clk = 0;
            end
        #2000 fp_stb = 1; #2000 fp_stb = 0;
    endtask
    task cmd_send(input [31:0] w);
        integer i;
        dspcs = 0; #200;
        for (i = 31; i >= 0; i = i - 1) begin dspr = w[i]; #250 dspck = 1; #250 dspck = 0; end
        #200 dspcs = 1; #3000;                 // the snoop commits after 2.48 us of idle (the CPU leaves >= 5 us)
    endtask
    // CPU RSPI4 (mode 0, 10 MHz): command + address, then nbytes clocked with MOSI high
    task cpu_flash_read(input [23:0] a, input integer nb);
        integer i; reg [31:0] c;
        c = {8'h03, a};
        cpu_drv = 1; cpu_cs = 0; #100;
        for (i = 31; i >= 0; i = i - 1) begin cpu_do = c[i]; #50 cpu_ck = 1; #50 cpu_ck = 0; end
        cpu_do = 1;
        #500000;                                   // DRESD released, 500 us as stock / diag (SPI_DS_I after 420 us)
        boot_rx_on = 1;                            // the SHARC listens from here
        for (i = 0; i < 8 * nb; i = i + 1) begin #50 cpu_ck = 1; #50 cpu_ck = 0; end
        #100 cpu_cs = 1; #100 cpu_drv = 0; boot_rx_on = 0;
    endtask
    // SHARC SPI master (mode 0, 5 MHz) on RBT_*_IF: 03 + address, read nb bytes on RBT_DI_IF
    task sharc_flash_read(input [23:0] a, input integer nb);
        integer i; reg [31:0] c; reg [7:0] b;
        c = {8'h03, a};
        sh_drv = 1; sh_cs = 0; #200;
        for (i = 31; i >= 0; i = i - 1) begin sh_do = c[i]; #100 sh_ck = 1; #100 sh_ck = 0; end
        for (i = 0; i < 8 * nb; i = i + 1) begin
            #100 sh_ck = 1; b = {b[6:0], di_if}; #100 sh_ck = 0;
            if (i % 8 == 7) $fwrite(fb, "S %02x\n", b);
        end
        #200 sh_cs = 1; #200 sh_drv = 0;
    endtask

    reg [31:0] fpw, offw, w30, w31, aaw, w2, w3, w4, w22; integer ncyc, txat, nofp, r1opt, rdat, w3at;
    // A9 debug read (disc_frame() framing, 1 us per DSPCK period): n words from addr, printed as tag
    task dbg_read(input [6:0] a, input integer n, input integer tag);
        integer k, i; reg [15:0] h; reg [31:0] v;
        h = {8'hA9, 1'b0, a};
        dspcs = 0; #1000;
        for (i = 15; i >= 0; i = i - 1) begin dspr = h[i]; #500 dspck = 1; #500 dspck = 0; end
        // DSP-safe framing (2026-12-08): the IF-DSP's SPIB slave sees this frame as 4-byte command
        // records. DSPR carries A9 00 00 00 records after the header (A9 aa 00 00) and the frame is
        // padded with 16 clocks to a multiple of 32 bits; the FPGA ignores DSPR after the header.
        for (k = 0; k < n; k = k + 1) begin
            v = 0;
            for (i = 0; i < 32; i = i + 1) begin
                dspr = (((2 + 4 * k + i / 8) % 4) == 0) ? (8'hA9 >> (7 - i % 8)) & 1 : 1'b0;
                #400 v = {v[30:0], frm}; #100 dspck = 1; #500 dspck = 0;
            end
            if (tag) $display("dbgx %0d %08x", a + k, v); else $display("dbgrx %0d %08x", a + k, v);
        end
        dspr = 0;
        for (i = 0; i < 16; i = i + 1) begin #500 dspck = 1; #500 dspck = 0; end
        #500 dspcs = 1;
        #5000;                                     // DSPCS high between frames (the diag leaves more)
    endtask
    integer cont_mode1, drove_mode1, drove_if_mode1;
    initial begin
        if (!$value$plusargs("frames=%s", sfr)) sfr = "top_frames.txt";
        if (!$value$plusargs("dacout=%s", sdac)) sdac = "top_dac.txt";
        if (!$value$plusargs("txin=%s", stx)) stx = "top_txin.txt";
        if (!$value$plusargs("bootout=%s", sboot)) sboot = "top_boot.txt";
        if (!$value$plusargs("txdec=%s", stxd)) stxd = "top_txdec.txt";
        if (!$value$plusargs("sharc=%s", sfsh)) sfsh = "top_sharc.txt";
        if (!$value$plusargs("rdat=%d", rdat)) rdat = 0;
        if (!$value$plusargs("fp=%h", fpw)) fpw = 32'h006bf0d0;
        if (!$value$plusargs("off=%h", offw)) offw = 32'h12000000;
        if (!$value$plusargs("w30=%h", w30)) w30 = 32'h30003200;
        if (!$value$plusargs("w31=%h", w31)) w31 = 32'h3100861e;
        if (!$value$plusargs("ncyc=%d", ncyc)) ncyc = 1000000;
        if (!$value$plusargs("txat=%d", txat)) txat = 900000;
        ffr = $fopen(sfr, "w"); fdac = $fopen(sdac, "w"); ftx = $fopen(stx, "r"); fb = $fopen(sboot, "w");
        ftxd = $fopen(stxd, "w"); fsh = $fopen(sfsh, "w");
        repeat (8) @(posedge clk); #1 rst = 0;
        repeat (4000) @(posedge clk);              // the old design started its own boot at 3000
        if (!$value$plusargs("nofp=%d", nofp)) nofp = 0;
        if (!nofp) fp_send(fpw);                   // +nofp=1: no FP-link frame at all (dial fallback)
        // IF-DSP boot, FUN_2011d3e0: FPGA control (1,0), the CPU reads 0x040008 itself
        cmd_send(32'h02000010);
        cpu_flash_read(24'h040008, 32);
        cont_mode1 = contention; drove_mode1 = fpga_drove_flash; drove_if_mode1 = fpga_drove_if;
        $fwrite(fb, "M1 contention %0d fpga_drove_flash %0d fpga_drove_if %0d mode %0d\n",
                contention, fpga_drove_flash, fpga_drove_if, dbg_mode);
        // FPGA control (2,1): the SHARC reads region 2 itself
        cmd_send(32'h020000a0);
        sharc_flash_read(24'h080010, 8);
        $fwrite(fb, "M2 contention %0d fpga_drove_flash %0d mode %0d\n",
                contention - cont_mode1, fpga_drove_flash - drove_mode1, dbg_mode);
        // the receiver and the scope
        cmd_send(offw);
        if (nofp) cmd_send(32'h13000000 | (fpw / 100));   // word 13: dial / 100 Hz, as the CPU sends it
        if ($value$plusargs("r1opt=%d", r1opt)) cmd_send(32'hA8000000 | r1opt);   // our option word A8
        cmd_send(w30);
        cmd_send(w31);
        if ($value$plusargs("w22=%h", w22)) cmd_send(w22);   // 20261218: the demodulator word (22 0F 0F 13 = WFM: RDS on DFR_RXIF)
        if ($value$plusargs("w2=%h", w2)) cmd_send(w2);          // extra words (wide IQ: AB / AC), before the ADC starts
        if ($value$plusargs("w4=%h", w4)) cmd_send(w4);
        if (!$value$plusargs("w3at=%d", w3at)) w3at = 0;
        if (!$value$plusargs("w3=%h", w3)) w3at = 0;                // +w3 +w3at: one more word after w3at clocks of the run
        if (!$value$plusargs("txraw=%d", txraw)) txraw = 0;
        if ($value$plusargs("aa=%h", aaw)) begin
            cmd_send(aaw);
            repeat (60000) @(posedge clk);
            $display("adcspi: %0d words, oe now %b", ms_n, b2oe);
        end
        adc_on = 1;
        cnt_on = 1;
        if (rdat > 0 && rdat < txat) begin
            repeat (rdat) @(posedge clk);
            sh_err_mark = sh_err;
            rec_on = 0;                              // the ideal receiver skips the borrowed frames
            dbg_read(7'd32, 10, 1);                  // words 32..41 in the middle of the stream
            dbg_read(7'd64, 32, 1);                  // raw ADC snapshot while the input still runs
            $display("sharc: fs errors during the read %0d, words %0d", sh_err - sh_err_mark, sh_words);
            repeat (2000) @(posedge clk);
            rec_on = 1;
            repeat (txat - rdat - 2000 - 20000) @(posedge clk);  // (the read itself took ~20000 clk)
        end else
            if (w3at > 0 && w3at < txat) begin
                repeat (w3at) @(posedge clk);
                cmd_send(w3);
                repeat (txat - w3at - 600) @(posedge clk);          // (cmd_send took ~19.4 us = ~1250 clk; exactness is not needed)
            end else
            repeat (txat) @(posedge clk);
        cnt_on = 0;
        cmd_send(32'h00800000);                    // ctrl word 0x00, bit 23 = TX
        repeat (ncyc - txat) @(posedge clk);
        // receive-path words 16..31 of the debug read-out (A9 frame, disc_frame() framing)
        rec_on = 0;
        dbg_read(7'd16, 16, 0);
        dbg_read(7'd32, 10, 1);
        dbg_read(7'd64, 32, 1);                    // raw ADC snapshot
        $display("tb_top: adc samples %0d, rx inc %08x, boot bytes %0d, clocks mclk %0d bclk %0d frm %0d over %0d clk",
                 nadc, dbg_inc, nbytes, n_mclk, n_bclk, n_frm, txat);
        $display("sharc: words %0d, fs errors %0d", sh_words, sh_err);
        $display("txon: %0d clk with the transmit gate open", n_txon);
        $display("dacrev %0d", dut.dac_rev);
        $display("keyed: frm %0d bclk %0d dfx_txif words %0d", n_frm_tx, n_bclk_tx, n_txv_tx);
        $fclose(ffr); $fclose(fdac); $fclose(fb); $fclose(ftxd); $fclose(fsh);
        $finish;
    end
endmodule
