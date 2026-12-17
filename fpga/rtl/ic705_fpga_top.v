// IC521 pad-level top for the 10CL025ZU256I8G. Net names follow the Service Manual (p.83);
// balls are in fpga/quartus/ic705_fpga.qsf. Bidirectional nets get their tri-states here.
module ic705_fpga_top (
    input  wire        CLK64,        // T9  (IC412, TCXO 64.512 MHz)        [G ball]
    // AD9266 (banks 2/3, 1.8 V)
    input  wire        ADC_DCO,      // T8                                     [G]
    input  wire [7:0]  ADC_D,        // [0..7] = T7 R7 T6 R6 T5 R5 T3 R3 (D1_D0 .. D15_D14)
                                     //   [M3 2026-12-08: reversed against the old guess]
    inout  wire        ADC_OR,       // P1  (bank-2: driven only while adc_spi.v writes the AD9266)
    // J2 / J1 / P2: INPUTS since 2026-12-08 (never driven; roles unproven, J2 / J1 read high [M])
    inout  wire        ADC_CSB,      // P2
    inout  wire        ADC_SCLK,     // J2
    inout  wire        ADC_SDIO,     // J1
    inout  wire        ADC_N1,       // N1 (R523)
    // AD9706 (banks 4/5, 3.3 V)
`ifdef IC705_TX
    output wire [11:0] DAC_D,        // TX image (OWN16T): DAC_D[i] = i-th ball along R491..R493 (qsf)
`else
    input  wire [11:0] DAC_D,        // normal image: INPUTS (never driven)
`endif
    // sub CPU FP link
    input  wire        FP_STB, input wire FP_CLK, input wire FP_TXD,
    // main CPU
    input  wire        DSPCS, input wire DSPCK, input wire DSPR, input wire PSVS, input wire HSK0,
    // IF-DSP / DV-DSP / codec / CPU serial audio clocks and data (MCLK 12.288 MHz from the PLL)
    output wire        MCLK, output wire BCLK, output wire FRM,
    output wire        DFR_RXIF, output wire DFR_SCIF, output wire DFR_WFM,
    input  wire        DFX_TXIF,
    // configuration flash IC553 and DSP boot
    inout  wire        RBT_CS, inout wire RBT_CK, inout wire RBT_DO,
    input  wire        RBT_DI,
    input  wire        RBT_CS_DV, input wire RBT_CK_DV, input wire RBT_DO_DV,
    output wire        RBT_DI_DV,
    inout  wire        RBT_CS_IF, inout wire RBT_CK_IF, inout wire RBT_DO_IF,
    output wire        RBT_DI_IF,
    input  wire        SCS_ADC,
    // misc
    output wire        DCCLK1_P, output wire DCCLK1_N, output wire DCCLK2_P, output wire DCCLK2_N,
    output wire        AMS, output wire HF_FILS, output wire NASBS
);
    // power-on reset: 2^16 clocks (~1 ms) after the clock runs
    reg [16:0] por = 0;
    always @(posedge CLK64) if (!por[16]) por <= por + 1'b1;
    wire rst = ~por[16];

    wire adc_sdio_o, adc_sdio_oe, adc_csb, adc_sclk;
    wire [4:0] b2_o, b2_oe;
    // bank-2 balls [4] J2 [3] J1 [2] N1 [1] P2 [0] P1: released except while adc_spi.v writes the ADC
    assign ADC_SCLK = b2_oe[4] ? b2_o[4] : 1'bz;
    assign ADC_SDIO = b2_oe[3] ? b2_o[3] : 1'bz;
    assign ADC_N1   = b2_oe[2] ? b2_o[2] : 1'bz;
    assign ADC_CSB  = b2_oe[1] ? b2_o[1] : 1'bz;
    assign ADC_OR   = b2_oe[0] ? b2_o[0] : 1'bz;
    wire rbt_di_dv, rbt_di_dv_oe;
    wire [11:0] dac_d; wire dac_rev;
    wire rbt_cs_o, rbt_ck_o, rbt_do_o, rbt_oe;
    wire cs_if_o, ck_if_o, do_if_o, if_oe;
`ifdef IC705_TX
    localparam TXE = 1;
`else
    localparam TXE = 0;
`endif
    ic705_core #(.TX_EN(TXE)) u_core (
        .clk(CLK64), .rst(rst),
        .adc_dco(ADC_DCO), .adc_d(ADC_D), .adc_or(ADC_OR), .adc_csb(adc_csb), .adc_sclk(adc_sclk),
        .adc_sdio_o(adc_sdio_o), .adc_sdio_oe(adc_sdio_oe), .adc_sdio_i(ADC_SDIO),
        .dac_d(dac_d), .fp_clk(FP_CLK), .fp_txd(FP_TXD), .fp_stb(FP_STB),
        .dspcs(DSPCS), .dspck(DSPCK), .dspr(DSPR), .psvs(PSVS), .hsk0(HSK0),
        .mclk(MCLK), .bclk(BCLK), .frm(FRM), .dfr_rxif(DFR_RXIF), .dfr_scif(DFR_SCIF), .dfr_wfm(DFR_WFM),
        .dfx_txif(DFX_TXIF),
        .rbt_cs_o(rbt_cs_o), .rbt_ck_o(rbt_ck_o), .rbt_do_o(rbt_do_o), .rbt_oe(rbt_oe),
        .rbt_cs_i(RBT_CS), .rbt_ck_i(RBT_CK), .rbt_do_i(RBT_DO), .rbt_di(RBT_DI),
        .rbt_cs_dv(RBT_CS_DV), .rbt_ck_dv(RBT_CK_DV), .rbt_do_dv(RBT_DO_DV), .rbt_di_dv(rbt_di_dv), .rbt_di_dv_oe(rbt_di_dv_oe),
        .rbt_cs_if_o(cs_if_o), .rbt_ck_if_o(ck_if_o), .rbt_do_if_o(do_if_o), .rbt_if_oe(if_oe),
        .rbt_cs_if_i(RBT_CS_IF), .rbt_ck_if_i(RBT_CK_IF), .rbt_do_if_i(RBT_DO_IF), .rbt_di_if(RBT_DI_IF),
.scs_adc(SCS_ADC), .bank2({ADC_SCLK, ADC_SDIO, ADC_N1, ADC_CSB, ADC_OR}), .bank2_o(b2_o), .bank2_oe(b2_oe),
        .dcclk1_p(DCCLK1_P), .dcclk1_n(DCCLK1_N), .dcclk2_p(DCCLK2_P), .dcclk2_n(DCCLK2_N),
        .ams(AMS), .hf_fils(HF_FILS), .nasbs(NASBS),
        .dbg_rx_inc(), .dbg_rx_v(), .dbg_rx_i(), .dbg_rx_q(), .dbg_tx(), .dbg_tx_on(), .dac_rev(dac_rev), .dbg_rt_mode(),
        .dbg_sc_periods(), .dbg_sc_sent());

    // Bank 2 (J2 / J1 / P2 = ADC SCLK / SDIO / CSB) is a GUESS, and one of the five bank-2 stubs may
    // be an ADC output (OR): never driven (2026-12-08). Undriven, the AD9266 stays in pin mode (CSB
    // 30k up, SCLK/DFS and SDIO/PDWN 30k down: running, offset binary [D DATASHEET_CHECK 12]), the
    // state measured in the M3 run. The ports are plain inputs (no output buffer at all); the core's
    // SPI bridge outputs stay unconnected until the ball roles are proven.
    // DAC balls (banks 4 / 5, IC401): NOT driven (2026-12-08). Transmit is banned (TX_EN = 0), so the
    // DAC needs no data; and in the M3 run all 12 balls read high in 256 / 256 polls with no pull on
    // either side [M, out/radio2/DISC_levels.txt]: something may hold them. Never drive what is not
    // understood.
    // The ports are plain inputs; the core's dac_d stays unconnected.
`ifdef IC705_TX
    // TX image: the DUC word (offset binary; 0x800 = mid-scale whenever the gate is closed), bit order
    // forward or reversed along the arrays as word AA selects (the radio test picks the clean one)
    genvar gi;
    generate for (gi = 0; gi < 12; gi = gi + 1) begin : g_dac
        assign DAC_D[gi] = dac_rev ? dac_d[11 - gi] : dac_d[gi];
    end endgenerate
`endif
    // RBT_DI_DV (C5517 P6, R657 100k up): driven only in route 3
    assign RBT_DI_DV = rbt_di_dv_oe ? rbt_di_dv : 1'bz;
    assign RBT_CS    = rbt_oe ? rbt_cs_o : 1'bz;
    assign RBT_CK    = rbt_oe ? rbt_ck_o : 1'bz;
    assign RBT_DO    = rbt_oe ? rbt_do_o : 1'bz;
    assign RBT_CS_IF = if_oe ? cs_if_o : 1'bz;
    assign RBT_CK_IF = if_oe ? ck_if_o : 1'bz;
    assign RBT_DO_IF = if_oe ? do_if_o : 1'bz;
endmodule
