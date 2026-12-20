// IC521 core: everything except the pads. Separate in/out/oe ports so Verilator can simulate it
// and a co-simulation host (fpga/cosim) can drive it; ic705_fpga_top.v adds the bidirectional pads.
`include "ic705_params.vh"
module ic705_core #(
    parameter SC_NBURST = `P_SC_NBURST,  // simulation may shorten the scope period (same ratio)
    parameter SC_PERIOD = `P_SC_PERIOD,
    parameter TX_EN     = 0,             // transmit ban: 0 = DAC mid-scale and AMS low always
    parameter TX_TMAX   = `P_TX_TMAX,    // key-down limit (clk) without a new key word
    parameter ADC_BOOT_K = `P_ADC_SPI_BOOT_K
) (
    input  wire        clk,          // T9: 64.512 MHz from the TCXO (IC412)
    input  wire        rst,          // synchronous, from the power-on counter in the top
    // AD9266
    input  wire        adc_dco,
    input  wire [7:0]  adc_d,
    input  wire        adc_or,
    output wire        adc_csb, output wire adc_sclk,
    output wire        adc_sdio_o, output wire adc_sdio_oe, input wire adc_sdio_i,
    // AD9706
    output reg  [11:0] dac_d,
    // FP link
    input  wire        fp_clk, input wire fp_txd, input wire fp_stb,
    // CPU command bus taps and misc inputs
    input  wire        dspcs, input wire dspck, input wire dspr, input wire psvs, input wire hsk0,
    // IF-DSP links
    output wire        mclk, output wire bclk, output wire frm,
    output wire        dfr_rxif, output wire dfr_scif, output wire dfr_wfm,
    input  wire        dfx_txif,
    // boot / flash
    output wire        rbt_cs_o, output wire rbt_ck_o, output wire rbt_do_o, output wire rbt_oe,
    input  wire        rbt_cs_i, input wire rbt_ck_i,
    input  wire        rbt_do_i,         // RBT_DO pad (CPU MOSI to IC553): debug capture of the READ command
    input  wire        rbt_di,
    input  wire        rbt_cs_dv, input wire rbt_ck_dv, input wire rbt_do_dv, output wire rbt_di_dv,
    output wire        rbt_di_dv_oe,     // RBT_DI_DV driven only while the DV boot buffer serves (dvboot.v, OWN21D)
    output wire        rbt_cs_if_o, output wire rbt_ck_if_o, output wire rbt_do_if_o, output wire rbt_if_oe,
    input  wire        rbt_cs_if_i, input wire rbt_ck_if_i, input wire rbt_do_if_i,
    output wire        rbt_di_if,
    input  wire        scs_adc,
    input  wire [4:0]  bank2,        // J2 J1 N1 P2 P1 levels [4..0] (debug word 42)
    output wire [4:0]  bank2_o,      // driven only while adc_spi.v writes the AD9266 (AA word / boot k)
    output wire [4:0]  bank2_oe,
    // misc outputs
    output wire        dcclk1_p, output wire dcclk1_n, output wire dcclk2_p, output wire dcclk2_n,
    output reg         ams, output reg hf_fils, output reg nasbs,
    // observation (simulation / co-simulation only; left open on the board)
    output wire [31:0] dbg_rx_inc,
    output wire        dbg_rx_v, output wire [23:0] dbg_rx_i, output wire [23:0] dbg_rx_q,
    output wire        dbg_tx, output wire dbg_tx_on, output wire dac_rev,
    output wire [1:0]  dbg_rt_mode,
    output wire [31:0] dbg_sc_periods, output wire [31:0] dbg_sc_sent
);
    // debug / option nets (declared first: used across the instances below)
    wire frm_t, dbg_miso, dbg_oe;
    wire rt_flag; wire [7:0] r1_opt, adc_opt, gain_opt; wire [15:0] spi_cmd; wire spi_go, tx_key; wire dac_rev_w; wire [31:0] sn_words; wire [15:0] sn_dropped, sn_csf, sn_ckr;
    wire [31:0] b_state, b_bits, b_cse, b_cmd, b_w0, b_tag, b_cnt;

    // ---------------- timing
    wire [10:0] fcnt; wire [5:0] bit_i2s; wire [4:0] bph;
    wire bclk_i;
    // Frame-clock hold while a debug read borrows FRM (dbg_port.v frz, timing.v): 2-FF synchroniser;
    // frz rises 8 DSPCK periods before FRM is borrowed and falls with DSPCS, when FRM is already back.
    wire dbg_frz; wire [15:0] dbg_nreads;
    reg [1:0] frz_s;
    always @(posedge clk) frz_s <= rst ? 2'b00 : {frz_s[0], dbg_frz};
    wire hold = frz_s[1];
    wire run  = ~hold;                  // gate for every event decoded from fcnt / bph / bit_i2s
    reg [15:0] n_holds; reg hold_d;
    always @(posedge clk) begin
        hold_d <= hold;
        if (rst) n_holds <= 0; else if (hold & ~hold_d) n_holds <= n_holds + 1'b1;
    end
    timing u_tim (.clk(clk), .rst(rst), .hold(hold), .fcnt(fcnt), .bit_i2s(bit_i2s), .bph(bph),
                  .bclk(bclk_i), .frm(frm_t));
    // FRM carries the debug read-out (dbg_port.v) only inside an A9 read frame, else the frame clock
    assign frm = dbg_oe ? dbg_miso : frm_t;
    assign bclk = bclk_i;
    // DC-DC sync outputs: static low after reset, frequency / mode by the command word 0xA7
    wire [23:0] dc_cfg;
    dcsync u_dc (.clk(clk), .rst(rst), .cfg(dc_cfg),
                 .dcclk1_p(dcclk1_p), .dcclk1_n(dcclk1_n), .dcclk2_p(dcclk2_p), .dcclk2_n(dcclk2_n));
    wire pll_locked;
    mclk_gen u_mclk (.clk(clk), .rst(rst), .mclk(mclk), .locked(pll_locked));
    // MCLK as it leaves the PLL, counted in clk_sys (debug: is the SHARC's CLKIN there?)
    reg [2:0]  mck_s;
    reg [31:0] mck_n;
    always @(posedge clk) begin
        mck_s <= {mck_s[1:0], mclk};
        if (rst) mck_n <= 0; else if (mck_s[1] & ~mck_s[2]) mck_n <= mck_n + 1'b1;
    end

    // ---------------- ADC
    wire adc_v, adc_ovf;
    wire signed [15:0] adc_x;
    wire [15:0] adc_resyncs; wire dco_tog;
    wire [15:0] adc_raw; wire adc_fmt_ob, adc_fmt_dec; wire [12:0] adc_fmt_cnt;
    // A8 bit 5 = ADC format manual, bit 6 = offset binary (else two's complement); default automatic
    adc_capture u_adc (.dco(adc_dco), .d(adc_d), .orr(adc_or), .clk(clk), .rst(rst),
                       .v(adc_v), .x(adc_x), .ovf(adc_ovf), .fmt_force({r1_opt[5], r1_opt[6]}), .pair_mode(adc_opt[1:0]),
                       .raw(adc_raw), .fmt_ob(adc_fmt_ob), .fmt_cnt(adc_fmt_cnt), .fmt_dec(adc_fmt_dec),
                       .resyncs(adc_resyncs), .dco_tog(dco_tog));

    // ---------------- tuning: FP link + command snoop
    wire fp_v; wire [31:0] fp_word; wire [31:0] fp_frames, fp_bad;
    fplink_rx u_fp (.clk(clk), .rst(rst), .fp_clk(fp_clk), .fp_txd(fp_txd), .fp_stb(fp_stb),
                    .word_v(fp_v), .word(fp_word), .frames(fp_frames), .bad_frames(fp_bad));
    wire cw_v, tx; wire [31:0] cw; wire signed [23:0] sc_off; wire sc_off_v;
    wire [23:0] dial; wire [7:0] demod;
    wire [1:0] rt_mode; wire sc_hidden, sc_restart; wire [8:0] sc_d;
    // wide IQ (OWN20W, words AB / AC): receive mode 0..3, gain, test pattern; transmit sample mode, gain
    wire [1:0] wb_mode; wire [3:0] wb_gain; wire wb_pat, wb_restart, wt_mode; wire [7:0] wt_gain;
    wire wb_on = (wb_mode != 2'd0);
    cmd_snoop u_cmd (.clk(clk), .rst(rst), .dspcs_n(dspcs), .dspck(dspck), .dspr(dspr),
                     .word_v(cw_v), .word(cw), .tx(tx), .scope_off(sc_off), .scope_off_v(sc_off_v),
                     .dial_100hz(dial), .demod(demod), .rt_mode(rt_mode), .rt_flag(rt_flag),
                     .sc_span(), .sc_hidden(sc_hidden), .sc_restart(sc_restart), .sc_d(sc_d),
                     .dc_cfg(dc_cfg), .r1_opt(r1_opt), .adc_opt(adc_opt), .gain_opt(gain_opt), .spi_cmd(spi_cmd), .spi_go(spi_go), .tx_key(tx_key), .dac_rev(dac_rev_w), .words(sn_words),
                     .wb_mode(wb_mode), .wb_gain(wb_gain), .wb_pat(wb_pat), .wb_restart(wb_restart), .wt_mode(wt_mode), .wt_gain(wt_gain),
                     .dropped(sn_dropped), .cs_falls(sn_csf), .ck_rises(sn_ckr));
    // Tuning source (2026-12-08): the sub-CPU's FP-link word (bits 29..0 Hz, the DDC frequency).
    // Fallback while NO FP frame has arrived since configuration: the CPU's word 13 (dial frequency /
    // 100 Hz, snooped), only on HF direct sampling (30 kHz .. 30 MHz), where the DDC frequency is the
    // dial frequency [C fpga_scope.md 3: the FP word is the RF there]. The first FP frame takes over
    // for good. Read-out word 31 bit 31 = tuned from the dial.
    reg [29:0] fhz;
    reg        fp_seen, d13, from_dial;
    wire [29:0] dial_hz = ({6'd0, dial} << 6) + ({6'd0, dial} << 5) + ({6'd0, dial} << 2);   // x 100
    wire dial_load = d13 && !fp_seen && dial >= 24'd300 && dial <= 24'd300000;
    always @(posedge clk) begin
        d13 <= cw_v && (cw[31:24] == 8'h13);          // dial_100hz is valid the cycle after word_v
        if (rst) begin fhz <= 0; fp_seen <= 1'b0; from_dial <= 1'b0; end
        else if (fp_v) begin fhz <= fp_word[29:0]; fp_seen <= 1'b1; from_dial <= 1'b0; end
        else if (dial_load) begin fhz <= dial_hz; from_dial <= 1'b1; end
    end
    reg upd1, upd2;
    always @(posedge clk) begin upd1 <= fp_v | dial_load; upd2 <= fp_v | dial_load | sc_off_v; end
    wire [31:0] inc_rx, inc_sc;
    hz2inc u_h1 (.clk(clk), .rst(rst), .start(upd1), .hz({2'b00, fhz}), .done(), .inc(inc_rx));
    hz2inc u_h2 (.clk(clk), .rst(rst), .start(upd2), .hz($signed({2'b00, fhz}) + sc_off), .done(), .inc(inc_sc));

    // ---------------- main receiver -> DFR_RXIF
    wire rx_v; wire signed [23:0] rx_i, rx_q;
    ddc #(.R(`P_RX_R), .G(`P_RX_G), .NT(`P_RX_NT), .D(`P_RX_D), .SH(`P_RX_SH), .OW(`P_RX_OW),
          .COEF_FILE("coef_rx.hex")) u_rx (
        .clk(clk), .rst(rst), .ce(adc_v), .adc(adc_x), .inc(inc_rx), .dv(rx_v), .i_out(rx_i), .q_out(rx_q));

    // ---------------- band scope -> DFR_SCIF + DFR_WFM R
    reg [3:0] scr;                               // restart the CIC10 after d / sh have settled
    // while the wide IQ stream runs the scope words (30 / 31 / 6C) must not restart the shared DDC
    always @(posedge clk) scr <= rst ? 4'd0 : {scr[2:0], wb_restart | (sc_restart & ~wb_on)};
    wire [8:0] sc_d_eff = (wb_mode == 2'd1) ? `P_WB_D1 : (wb_mode == 2'd2) ? `P_WB_D2 : (wb_mode == 2'd3) ? `P_WB_D3 : sc_d;
    wire sc_v; wire signed [23:0] sc_i, sc_q;
    scope_ddc u_sc (.clk(clk), .rst(rst), .clr(scr[3]), .ce(adc_v), .adc(adc_x), .inc(inc_sc),
                    .d(sc_d_eff), .dv(sc_v), .i_out(sc_i), .q_out(sc_q));
    wire sc_ld; wire [31:0] w3l, w3r, w4r;
    wire [8:0] sc_dd = (sc_d == 0) ? 9'd1 : sc_d;
    scope_link #(.NBURST(SC_NBURST), .PERIOD(SC_PERIOD)) u_scl (
        .clk(clk), .rst(rst), .d(sc_dd), .hidden(sc_hidden | wb_on), .restart(scr[3]),
        .sv(sc_v), .si(sc_i), .sq(sc_q), .ld(sc_ld), .w3l(w3l), .w3r(w3r), .w4r(w4r),
        .periods(dbg_sc_periods), .sent(dbg_sc_sent));
    // wide IQ receive: the same DDC output, continuous, on the scope words (and the WFM L slot for two lines)
    wire [31:0] wal, war, wbl, wbr; wire [15:0] wb_slips;
    wide_rx u_wb (.clk(clk), .rst(rst), .mode(wb_mode), .gain(wb_gain), .pat(wb_pat), .restart(scr[3]),
                  .sv(sc_v), .si(sc_i), .sq(sc_q), .ld(rxl_ld), .wal(wal), .war(war), .wbl(wbl), .wbr(wbr), .slips(wb_slips));
    wire wb_two = wb_mode[1];                 // modes 2 / 3: DFR_WFM too
    wire [31:0] lw3l = wb_on ? wal : w3l, lw3r = wb_on ? war : w3r, lw4r = wb_two ? wbr : w4r;

    // ---------------- wide FM -> DFR_WFM L (+ the level word on the RXIF status nibbles)
    wire wa_v; wire signed [23:0] wa; wire [23:0] wl24; wire [7:0] wl8;
    wire rd_v; wire signed [23:0] rd_i, rd_q;      // 20261218 (OWN19): the RDS baseband (wfm_rx.v), on DFR_RXIF in WFM
    wfm_rx u_wfm (.clk(clk), .rst(rst), .ce(adc_v), .adc(adc_x), .inc(inc_rx),
                  .dv(wa_v), .audio(wa), .lvl24(wl24), .lvl8(wl8), .rd_v(rd_v), .rd_i(rd_i), .rd_q(rd_q));

    // ---------------- receive-path monitor (debug read-out words 16..31, SPEC 4.5)
    // counters since reset; min / max / peaks over windows of 2^20 clk_sys (16.3 ms), latched
    reg [19:0] mwin;
    reg [31:0] m_adc_n, m_rx_n, m_dco_n, m_ovf_n;
    reg signed [15:0] a_min, a_max, l_min, l_max;
    reg [23:0] p_i, p_q, lp_i, lp_q;
    reg [2:0]  dco_s;
    // raw ADC bus monitor (words 32 / 33): over the same window, bits that toggled between consecutive
    // samples, bits seen 1 (OR) and bits always 1 (AND), all before the format conversion
    reg [15:0] r_prev, r_tog, r_or, r_and, lr_tog, lr_or, lr_and;
    // raw ADC snapshot (words 64..95): the last 64 raw samples before a debug read froze the frame
    // (hold), oldest first, two per word: word 64 + j = {sample 2j, sample 2j + 1}. 64 consecutive
    // samples at 64.512 MS/s, before the format conversion, as assembled by pair mode 0..3.
    reg [15:0] snap [0:63];
    reg [5:0]  snap_wp;
    always @(posedge clk) begin
        if (rst) snap_wp <= 6'd0;
        else if (adc_v && !hold) begin snap[snap_wp] <= adc_raw; snap_wp <= snap_wp + 1'b1; end
    end
    wire [6:0]  dbg_saddr;
    wire [5:0]  snap_ia = snap_wp + {dbg_saddr[4:0], 1'b0};
    wire [5:0]  snap_ib = snap_wp + {dbg_saddr[4:0], 1'b1};
    wire [31:0] snap_word = (dbg_saddr[6:5] == 2'b10) ? {snap[snap_ia], snap[snap_ib]} : 32'd0;
    // what went out on DFR_RXIF (words 35..39)
    wire [31:0] rxl_w, rxr_w; wire rxl_ld;
    reg [31:0] n_rxif;
    reg        rxl_ld_d;                // rl / rr hold the new words one clock after the load
    // sample-slip counters (word 41): new link samples (lk_v) between two frame loads must be 1
    reg [1:0]  lk_n; reg [15:0] slip0, slip2; reg hseen;
    wire lk_v;                          // (assigned with the test pattern below)
    always @(posedge clk) rxl_ld_d <= rxl_ld;
    reg [23:0] sp_i, sp_q, lsp_i, lsp_q;
    wire [23:0] rxl_q = rxl_w[31:8], rxr_i = rxr_w[31:8];
    wire [23:0] abs_sq = rxl_q[23] ? -rxl_q : rxl_q;
    wire [23:0] abs_si = rxr_i[23] ? -rxr_i : rxr_i;
    wire [23:0] abs_i = rx_i[23] ? -rx_i : rx_i;
    wire [23:0] abs_q = rx_q[23] ? -rx_q : rx_q;
    always @(posedge clk) begin
        dco_s <= {dco_s[1:0], dco_tog};
        if (rst) begin
            mwin <= 0; m_adc_n <= 0; m_rx_n <= 0; m_dco_n <= 0; m_ovf_n <= 0;
            a_min <= 16'sh7FFF; a_max <= -16'sh8000; l_min <= 0; l_max <= 0;
            p_i <= 0; p_q <= 0; lp_i <= 0; lp_q <= 0;
            r_prev <= 0; r_tog <= 0; r_or <= 0; r_and <= 16'hFFFF; lr_tog <= 0; lr_or <= 0; lr_and <= 0;
            lk_n <= 0; slip0 <= 0; slip2 <= 0; hseen <= 1'b0;
            n_rxif <= 0; sp_i <= 0; sp_q <= 0; lsp_i <= 0; lsp_q <= 0;
        end else begin
            if (adc_v) r_prev <= adc_raw;
            if (rxl_ld) begin
                n_rxif <= n_rxif + 1'b1;
                if (n_rxif > 32'd100 && !hseen && lk_n == 2'd0) slip0 <= slip0 + 1'b1;
                if (n_rxif > 32'd100 && !hseen && lk_n >= 2'd2) slip2 <= slip2 + 1'b1;
                hseen <= hold;
                lk_n <= lk_v ? 2'd1 : 2'd0;
            end else begin
                if (lk_v && lk_n != 2'd3) lk_n <= lk_n + 1'b1;
                if (hold) hseen <= 1'b1;
            end
            mwin <= mwin + 1'b1;
            if (dco_s[2] != dco_s[1]) m_dco_n <= m_dco_n + 1'b1;      // = DCO / 2 per second
            if (adc_v) begin
                m_adc_n <= m_adc_n + 1'b1;
                if (adc_ovf) m_ovf_n <= m_ovf_n + 1'b1;
            end
            if (rx_v) m_rx_n <= m_rx_n + 1'b1;
            if (&mwin) begin
                l_min <= a_min; l_max <= a_max; lp_i <= p_i; lp_q <= p_q;
                a_min <= 16'sh7FFF; a_max <= -16'sh8000; p_i <= 0; p_q <= 0;
                lr_tog <= r_tog; lr_or <= r_or; lr_and <= r_and; r_tog <= 0; r_or <= 0; r_and <= 16'hFFFF;
                lsp_i <= sp_i; lsp_q <= sp_q; sp_i <= 0; sp_q <= 0;
            end else begin
                if (adc_v) begin            // adc_raw is registered together with adc_v / adc_x
                    r_tog <= r_tog | (adc_raw ^ r_prev); r_or <= r_or | adc_raw; r_and <= r_and & adc_raw;
                end
                if (rxl_ld_d && abs_si > sp_i) sp_i <= abs_si;
                if (rxl_ld_d && abs_sq > sp_q) sp_q <= abs_sq;
                if (adc_v && adc_x < a_min) a_min <= adc_x;
                if (adc_v && adc_x > a_max) a_max <= adc_x;
                if (rx_v && abs_i > p_i) p_i <= abs_i;
                if (rx_v && abs_q > p_q) p_q <= abs_q;
            end
        end
    end

    // ---------------- DFR_RXIF test pattern (word A8 bit 1; our bitstream only, 2026-12-08)
    // Replaces the DDC output at the SHARC interface by an internal complex tone of exactly 1 kHz
    // (48 samples per period at 48 kS/s, I = cos, Q = sin: I + jQ rotates at +1000 Hz, a 1000 Hz tone
    // in USB), one sample per FRM period from the frame counter: independent of ADC, DDC and tuning.
    // bit 2: conjugate (-1000 Hz, the LSB side); bit 3: -62.1 dBFS (>>> 7) instead of -20 dBFS per component.
    // A8 bits 15..14 (2026-12-08, SINAD discriminator): pattern frequency 0 = 1 kHz, 1 = 2 kHz,
    // 2 = 3 kHz (ROM step 1 / 2 / 3), 3 = DC (I = Q = the ROM's first entry, constant).
    // bit 4: a REAL tone (I = cos, Q = 0): +1000 and -1000 Hz at -6 dB each, so it is heard in USB and
    // LSB alike and survives an L / R swap at the DSP (Q <-> I is a conjugation, which a real tone
    // does not see). The test for "does the DSP read DFR_RXIF at all", whatever the slot order.
    reg [47:0] tone_rom [0:47];
    initial $readmemh("tone1k.hex", tone_rom);
    reg [5:0]  tp_n;
    reg        tp_v;
    reg signed [23:0] tp_i, tp_q;
    wire tp_on = r1_opt[1];
    wire signed [23:0] tp_i_s = r1_opt[3] ? ($signed(tone_rom[tp_n][47:24]) >>> 7) : $signed(tone_rom[tp_n][47:24]);
    wire signed [23:0] tq_s = r1_opt[3] ? ($signed(tone_rom[tp_n][23:0]) >>> 7) : $signed(tone_rom[tp_n][23:0]);
    always @(posedge clk) begin
        tp_v <= 1'b0;
        if (rst) tp_n <= 0;
        else if (run && fcnt == 11'd100) begin
            tp_i <= r1_opt[3] ? ($signed(tone_rom[tp_n][47:24]) >>> 7) : $signed(tone_rom[tp_n][47:24]);
            tp_q <= r1_opt[4] ? 24'sd0 : (adc_opt[7:6] == 2'd3) ? tp_i_s : r1_opt[2] ? -tq_s : tq_s;
            tp_v <= 1'b1;
            tp_n <= (adc_opt[7:6] == 2'd3) ? 6'd0 :
                    (tp_n + {4'd0, adc_opt[7:6]} + 6'd1 >= 6'd48) ? tp_n + {4'd0, adc_opt[7:6]} + 6'd1 - 6'd48 :
                    tp_n + {4'd0, adc_opt[7:6]} + 6'd1;
        end
    end
    // RX level on DFR_RXIF (2026-12-08, radio run of 81897710): with the same -50 dBm carrier the
    // S-meter read 12 dB below ICOM's bitstream (S9+11 against S9+23; the -20 dBFS pattern read
    // S9+52, so the DSP's scale is known). The DDC output is shifted left by A8 bits 11..10
    // (0..3 = 0 / +6 / +12 / +18 dB, A8 bits 11..10 hold g XOR 1), saturated to 24 bits. Default
    // g = 1 (x2, +6.02 dB): with DC-DC sync on, the radio's S-meter matches ICOM's within 1 dB
    // from 7 to 144 MHz (out/radio2/fpga_own9_gain_x2.txt). The DDC stays bit-exact with the model.
    wire [1:0] rx_g = adc_opt[3:2] ^ 2'd1;
    function signed [23:0] shl_sat(input signed [23:0] v, input [1:0] g);
        reg signed [26:0] w;
        begin
            w = $signed({{3{v[23]}}, v}) <<< g;
            shl_sat = (w > 27'sd8388607) ? 24'sh7FFFFF : (w < -27'sd8388608) ? 24'sh800000 : w[23:0];
        end
    endfunction
    // Fine gain after the x2 stage (2026-12-09, r13): the own chain (08fdcffd + DSP 19B) read the
    // S-meter ~5 dB above ICOM on HF / 50 / 144 MHz. Q1.15 multiplier, default 18426 / 32768 =
    // 0.5623 = -5.00 dB; A8 bits 23..16 = g8 != 0 override it with g8 / 128 (0x48 = -4.99 dB,
    // 0x80 = 0 dB). Rounded, saturated to 24 bits, registered (one clk after rx_v); the DDC and
    // the test pattern are not scaled.
    wire [15:0] fg = 16'd18426;          // (the A8 bits 23..16 override of r13 is gone: those bits are the ADC SPI write now)
    function signed [23:0] mul_fg(input signed [23:0] v, input [15:0] g);
        reg signed [41:0] p;
        begin
            p = ($signed({{18{v[23]}}, v}) * $signed({26'd0, g}) + 42'sd16384) >>> 15;
            mul_fg = (p > 42'sd8388607) ? 24'sh7FFFFF : (p < -42'sd8388608) ? 24'sh800000 : p[23:0];
        end
    endfunction
    // (OWN20W) two clocks: the shift, then the multiplier - as one path it was the design's critical one and missed timing by
    // 0.2..1.2 ns once the RDS and wide IQ logic filled the device to 98 %. Same values, one clock later (a frame is 1344).
    reg rxg_v, rxs_v; reg signed [23:0] rxg_i, rxg_q, rxs_i, rxs_q;
    always @(posedge clk) begin
        rxs_v <= rx_v; rxg_v <= rxs_v;
        if (rx_v) begin rxs_i <= shl_sat(rx_i, rx_g); rxs_q <= shl_sat(rx_q, rx_g); end
        if (rxs_v) begin rxg_i <= mul_fg(rxs_i, fg); rxg_q <= mul_fg(rxs_q, fg); end
    end
    // 20261218 (OWN19): while the demodulator byte (opcode 22) is WFM the receiver IQ is of no use (the WFM audio comes on
    // DFR_WFM L): DFR_RXIF carries the RDS baseband instead (57 kHz at 0 Hz, 48 kS/s), the status nibbles stay. The IF-DSP's
    // IQ stream to the CPU (mode 2, 12 kS/s) then carries it to the RDS decoder (main/digi/src/modes/digi_rds.c).
    wire rd_on = (demod == `P_RD_MODE);
    assign lk_v = tp_on ? tp_v : rd_on ? rd_v : rxg_v;
    wire signed [23:0] lk_i = tp_on ? tp_i : rd_on ? rd_i : rxg_i;
    wire signed [23:0] lk_q = tp_on ? tp_q : rd_on ? rd_q : rxg_q;

    // ---------------- links
    wire tx_v; wire [23:0] tx_i, tx_q; wire [31:0] tx_wl, tx_wr;
    // A8 bits 13..12: DFR_RXIF status byte mode (dsp_links.v stmode), SINAD discriminator
    dsp_links u_lnk (.clk(clk), .rst(rst), .en(run), .stmode(adc_opt[5:4]), .fcnt(fcnt), .bit_i2s(bit_i2s), .bph(bph),
        .rx_v(lk_v), .rx_i(lk_i), .rx_q(lk_q), .status(wl24), .dfr_rxif(dfr_rxif),
        .sc_ld(sc_ld), .sc_w3l(lw3l), .sc_w3r(lw3r), .sc_w4r(lw4r), .dfr_scif(dfr_scif),
        .wa_v(wa_v), .wa_audio(wa), .wa_lvl(wl8), .wfl_ov(wb_two), .wfl_w(wbl), .dfr_wfm(dfr_wfm),
        .dfx_txif(dfx_txif), .tx_v(tx_v), .tx_i(tx_i), .tx_q(tx_q), .tx_wl(tx_wl), .tx_wr(tx_wr),
        .rxif_l(rxl_w), .rxif_r(rxr_w), .rxif_ld(rxl_ld));

    // ---------------- transmitter
    wire signed [11:0] dac_s;
    reg [6:0] wtc; reg w_tick_c;             // fcnt mod 84 (1344 = 16 x 84): a tick at fcnt = 16 + 84 k
    always @(posedge clk) begin
        if (rst) wtc <= 0; else if (run) wtc <= (fcnt == 11'd1343 || wtc == 7'd83) ? 7'd0 : wtc + 1'b1;
    end
    always @(*) w_tick_c = (wtc == 7'd16);
    duc u_duc (.clk(clk), .rst(rst), .in_v(tx_v), .i_in(tx_i), .q_in(tx_q),
               .fir_tick(run && (fcnt == 11'd16 || fcnt == 11'd184 || fcnt == 11'd352 || fcnt == 11'd520 ||
                         fcnt == 11'd688 || fcnt == 11'd856 || fcnt == 11'd1024 || fcnt == 11'd1192)),
               .inc(inc_rx),
               // wide IQ transmit: 4 samples per frame (pushes at fcnt 8 + 336 k), 16 FIR ticks (fcnt 16 + 84 k)
               .w_on(wt_mode), .w_gain(wt_gain), .w_ld(tx_v), .w_l(tx_wl), .w_r(tx_wr),
               .w_push(run && (fcnt == 11'd8 || fcnt == 11'd344 || fcnt == 11'd680 || fcnt == 11'd1016)), .w_tick(run && w_tick_c),
               .dac(dac_s));
    // two's complement -> offset binary; mid-scale while receiving. With TX_EN = 0 (the synthesised
    // design) the snooped TX bit never reaches the DAC or AMS: constant mid-scale, AMS low.
    // Transmit gate (OWN16, docs/TX_OWN.md). The FPGA sees no TXS / SCTXS (SM p.83 carries neither;
    // TXS is on sheet 3/8, p.82, driven by the sub-CPU): the sub-CPU's gate acts on the RF chain
    // itself. Here: word 00 bit 23 AND route 2 (DSP running) AND the key timer (P_TX_TMAX after the
    // last key word) AND TX_EN. Any of them false = DAC mid-scale, AMS low at once.
    reg [31:0] tx_t; reg tx_tout; reg [7:0] tx_touts;
    always @(posedge clk) begin
        if (rst) begin tx_t <= 0; tx_tout <= 1'b0; tx_touts <= 0; end
        else if (tx_key) begin tx_t <= 0; tx_tout <= 1'b0; end
        else if (tx) begin
            if (tx_t != TX_TMAX) tx_t <= tx_t + 1'b1;
            else if (!tx_tout) begin tx_tout <= 1'b1; tx_touts <= tx_touts + 1'b1; end
        end else begin tx_t <= 0; tx_tout <= 1'b0; end
    end
    wire tx_on = (TX_EN != 0) && tx && (rt_mode == 2'd2) && !tx_tout;
    assign dbg_tx_on = tx_on;
    assign dac_rev = dac_rev_w;
    always @(posedge clk)
        dac_d <= tx_on ? {dac_s[11] ^ `P_DAC_OFFSET_BINARY, dac_s[10:0]} : 12'h800;

    // ---------------- boot / SPI routing
    boot_ctrl u_boot (.clk(clk), .rst(rst), .mode(rt_mode),
        .rbt_cs_o(rbt_cs_o), .rbt_ck_o(rbt_ck_o), .rbt_do_o(rbt_do_o), .rbt_oe(rbt_oe),
        .rbt_cs_i(rbt_cs_i), .rbt_ck_i(rbt_ck_i), .rbt_do_i(rbt_do_i), .rbt_di(rbt_di),
        .rbt_cs_dv(rbt_cs_dv), .rbt_ck_dv(rbt_ck_dv), .rbt_do_dv(rbt_do_dv), .rbt_di_dv(), .rbt_di_dv_oe(),
        .rbt_cs_if_o(rbt_cs_if_o), .rbt_ck_if_o(rbt_ck_if_o), .rbt_do_if_o(rbt_do_if_o), .rbt_if_oe(rbt_if_oe),
        .rbt_cs_if_i(rbt_cs_if_i), .rbt_ck_if_i(rbt_ck_if_i), .rbt_do_if_i(rbt_do_if_i), .rbt_di_if(rbt_di_if),
        .scs_adc(scs_adc), .adc_csb(adc_csb), .adc_sclk(adc_sclk), .adc_sdio_o(adc_sdio_o),
        .adc_sdio_oe(adc_sdio_oe), .adc_sdio_i(adc_sdio_i),
        .r1_opt(r1_opt), .dbg_state(b_state), .dbg_bits(b_bits), .dbg_csedges(b_cse),
        .dbg_cmd(b_cmd), .dbg_w0(b_w0), .dbg_tag(b_tag), .dbg_cnt(b_cnt));

    // ---------------- DV-DSP boot buffer (OWN21D, dvboot.v): the C5517 boots from here, never from IC553
    wire [32*10-1:0] dvb_dbg;
    dvboot u_dvb (.clk(clk), .rst(rst), .word_v(cw_v), .word(cw), .route3(rt_mode == 2'd3),
        .cs_n(rbt_cs_dv), .sck(rbt_ck_dv), .mosi(rbt_do_dv), .miso(rbt_di_dv), .miso_oe(rbt_di_dv_oe),
        .dbg(dvb_dbg));

    // ---------------- ADC control observation (2026-12-09): does the IF-DSP try to write the AD9266?
    // ICOM's program sends its ADC list with SCS_ADC (FLAG7, to C14 only) low and the data on its SPI
    // master (RBT_CK_IF / RBT_DO_IF, SPIBAUD 10, a few MHz) [I, dsp/CONVERTERS.md 2]. We only listen.
    reg [2:0] sa_s, sk_s, sd_s; reg [4:0] b2_lvl;
    reg [7:0] scs_n; reg [15:0] adc_spi_n; reg [23:0] adc_spi_sh, adc_spi_w;
    always @(posedge clk) begin
        sa_s <= {sa_s[1:0], scs_adc}; sk_s <= {sk_s[1:0], rbt_ck_if_i}; sd_s <= {sd_s[1:0], rbt_do_if_i};
        b2_lvl <= bank2;
        if (rst) begin scs_n <= 0; adc_spi_n <= 0; adc_spi_sh <= 0; adc_spi_w <= 0; end
        else begin
            if (sa_s[2] && !sa_s[1]) scs_n <= scs_n + 1'b1;
            if (!sa_s[1] && sk_s[1] && !sk_s[2]) begin adc_spi_sh <= {adc_spi_sh[22:0], sd_s[1]}; adc_spi_n <= adc_spi_n + 1'b1; end
            if (!sa_s[2] && sa_s[1]) adc_spi_w <= adc_spi_sh;
        end
    end

    // ---------------- AD9266 set-up (adc_spi.v)
    wire [7:0] spi_runs; wire [2:0] spi_k; wire spi_busy;
    // the format detector seeing offset binary again (decided, automatic, not forced) = the ADC lost
    // ICOM's list (14 = 81): rewrite it
    reg ob_d; always @(posedge clk) ob_d <= adc_fmt_dec & adc_fmt_ob & ~r1_opt[5];
    wire adc_lost = adc_fmt_dec & adc_fmt_ob & ~r1_opt[5] & ~ob_d;
    adc_spi #(.BOOT_K(ADC_BOOT_K)) u_aspi (.clk(clk), .rst(rst), .go(spi_go), .k_cmd(spi_cmd[2:0]), .lost(adc_lost),
        .test(spi_cmd[8]), .test_tc(spi_cmd[9]), .bank2_o(bank2_o), .bank2_oe(bank2_oe),
        .runs(spi_runs), .last_k(spi_k), .busy(spi_busy));

    // ---------------- debug read-out (dbg_port.v; register map in SPEC 4.5)
    // live levels: what the FPGA sees on its pins right now (synchronised where the logic uses them)
    wire [31:0] live = {16'd0, 2'd0, pll_locked, rbt_if_oe, rbt_oe, rbt_cs_i, rbt_ck_i, rbt_di,
                        hsk0, psvs, scs_adc, dspcs, dspck, dspr, rt_mode};
    dbg_port u_dbg (.sck(dspck), .cs_n(dspcs), .mosi(dspr), .miso(dbg_miso), .miso_oe(dbg_oe),
        .frz(dbg_frz), .nreads(dbg_nreads), .saddr(dbg_saddr), .sdata(snap_word),
        .regs({ {2*32{1'b0}},                                   // 63..62 read 0
                {tx_on, tx, tx_tout, dac_rev_w, (TX_EN != 0), 3'd0, tx_touts, 16'd0}, // 61 TX: [31] on, [30] key bit, [29] timed out, [28] DAC order reversed, [27] TX image, [23:16] timeouts
                {12'd0, spi_busy, spi_k, spi_runs, 8'd0},       // 60 ADC SPI: [19] busy, [18:16] last k, [15:8] sequences sent
                dvb_dbg,                                        // 59..50 DV boot buffer (dvboot.v): 59 RBT_CK_DV rises, 58 last READ address, 57 serving / last command / fetched, 56 written + sum, 55 CS falls / frames, 54..52 first / second / last frame header, 51 address sum, 50 bytes fetched
                {5*32{1'b0}},                                   // 49..45 read 0
                {wb_mode, 1'b0, wt_mode, wb_gain, wt_gain, wb_slips}, // 44 wide IQ: [31:30] RX mode, [28] TX sample mode, [27:24] RX gain, [23:16] TX gain, [15:0] RX frames with a wrong sample count
                {8'd0, adc_spi_w},                              // 43 last 24 bits on RBT_DO_IF while SCS_ADC was low (the DSP's AD9266 word)
                {b2_lvl, 3'd0, scs_n[7:0], adc_spi_n[15:0]}, // 42 [31:27] J2 J1 N1 P2 P1 live, [23:16] SCS_ADC falls, [15:0] bits clocked with SCS_ADC low
                {slip0, slip2},                                 // 41 DFR_RXIF frames with no new sample / with >= 2 (samples lost)
                {dbg_nreads, n_holds},                          // 40 A9 read frames, frame-clock holds
                {8'd0, lsp_q}, {8'd0, lsp_i},                   // 39, 38 peak |Q| (L) / |I| (R) sent on DFR_RXIF, last window
                rxr_w, rxl_w,                                   // 37, 36 last DFR_RXIF R / L word as sent
                n_rxif,                                         // 35 DFR_RXIF frames sent (48 000 / s)
                {adc_fmt_ob, r1_opt[5], adc_fmt_dec, 16'd0, adc_fmt_cnt}, // 34 [31] ADC format in use (1 = offset binary), [30] manual, [29] decided, [12:0] D15 != D14 of 4096
                {lr_or, lr_and},                                // 33 raw ADC bits seen 1 / always 1 (window)
                {lr_tog, adc_raw},                              // 32 raw ADC bits that toggled (window), last raw sample
                {from_dial, fp_seen, 14'd0, demod, sc_d[7:0]},  // 31 [31] tuned from dial, [30] FP frame seen, demod byte, scope D
                {2'b00, fhz},                                   // 30 tuning frequency in use (Hz)
                {hf_fils, 7'd0, dial},                          // 29 HF_FILS, dial / 100 Hz (word 13)
                {wl8, wl24},                                    // 28 WFM level byte, level word
                {8'd0, rx_q}, {8'd0, rx_i},                     // 27, 26 last DDC output Q, I
                {8'd0, lp_q}, {8'd0, lp_i},                     // 25, 24 peak |Q|, |I| of the last window
                m_rx_n,                                         // 23 DDC outputs (48 000 / s)
                m_dco_n,                                        // 22 DCO half-rate edges (32.256 M / s)
                {adc_resyncs, m_ovf_n[15:0]},                   // 21 ADC FIFO re-syncs, OR samples
                {l_max, l_min},                                 // 20 ADC max / min (two's complement) of the last window
                m_adc_n,                                        // 19 ADC samples into the DDC (64.512 M / s)
                inc_rx,                                         // 18 NCO phase increment
                {fp_frames[15:0], fp_bad[15:0]},                // 17 FP-link frames good / bad
                fp_word,                                        // 16 last FP-link word (bits 29..0 Hz)
                live,                                           // 15
                mck_n,                                          // 14 MCLK rising edges since reset
                b_cnt, b_tag,                                   // 13, 12 last loader header COUNT / TAG
                b_w0, b_cmd,                                    // 11 first stream word (LSB first), 10 command (MSB first)
                b_cse, b_bits,                                  //  9 RBT_CS falls / rises,  8 RBT_CK bits with CS low
                b_state,                                        //  7 route-1 follower state
                {sn_csf, sn_ckr},                               //  6 DSPCS falls / DSPCK rises with CS low
                {sn_dropped, adc_opt, r1_opt},                  //  5 dropped word frames, A8 bits 15..8 (ADC), 7..0
                {sn_words[15:0], 11'd0, tx, rt_flag, 1'b0, rt_mode}, // 4 words committed, decoded state
                cw,                                             //  3 last committed word
                {8'd0, dc_cfg},                                 //  2 DC-DC word
                `P_DBG_VERSION, `P_DBG_ID }));                  //  1, 0

    // ---------------- control outputs [G meanings]
    always @(posedge clk) begin
        ams     <= (demod == 8'h0a) & tx_on;        // AM transmit (never with TX_EN = 0)
        hf_fils <= (dial != 0) && (dial < 24'd250000); // below 25 MHz: direct sampling
        nasbs   <= 1'b0;
    end

    assign dbg_rx_inc = inc_rx;
    assign dbg_rx_v = rx_v; assign dbg_rx_i = rx_i; assign dbg_rx_q = rx_q;
    assign dbg_tx = tx;
    assign dbg_rt_mode = rt_mode;
endmodule
