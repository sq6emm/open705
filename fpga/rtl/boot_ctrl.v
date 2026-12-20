// SPI routing between IC553 (flash, shared with the CPU's RSPI4), the IF-DSP's SPI port
// (RBT_*_IF), the DV-DSP's SPI master (RBT_*_DV) and the AD9266's 1.8 V SPI.
// The main CPU drives every DSP boot itself (docs/research/sharc.md section 3, FUN_2011d3e0,
// FUN_2011d328) [C]; the FPGA never masters the flash. It routes the nets as the CPU's FPGA
// control word 02 00 00 {flag, 0, mode, 0000} on RSPI3 selects (cmd_snoop.v) [C word, G meaning]:
//  mode 0 (reset, idle): nothing is driven on either side; the CPU owns IC553 (configuration,
//         SD updater).
//  mode 1 (1,0) IF-DSP boot: the CPU opens 03 04 00 08 on RSPI4 while the SHARC is in reset,
//         releases DRESD and clocks the flash; the FPGA only passes RBT_CS -> RBT_CS_IF,
//         RBT_CK -> RBT_CK_IF and the flash SO (RBT_DI) -> RBT_DO_IF (the SHARC's SPI-slave MOSI,
//         sampled LSB first: the reason region 1 is stored bit-reversed). The flash side is an
//         input only.
//  mode 2 (2,1) IF-DSP running: the SHARC is SPI master on the same DPI pins and reads region 2
//         itself (03 + 24-bit address): RBT_CS_IF/CK_IF/DO_IF -> RBT_CS/CK/DO (driven by the FPGA:
//         the CPU has returned its RSPI4 pins to GPIO, FUN_2011d128), RBT_DI -> RBT_DI_IF. While
//         SCS_ADC is low the same SPI goes to the AD9266 instead (SDIO turned around after the
//         16-bit instruction of a read, bit 15 = 1).
//  mode 3 (3,0) DV-DSP boot: until OWN20 the C5517 mastered the flash here (RBT_*_DV -> RBT_*); since OWN21D
//         NOTHING is routed: the C5517 reads the FPGA's own boot buffer (dvboot.v), never IC553 (ICOM's DV program).
// The routed paths are combinational (pad to pad), as a pass-through must be.
`include "ic705_params.vh"
module boot_ctrl (
    input  wire       clk,
    input  wire       rst,
    input  wire [1:0] mode,
    // flash IC553 / CPU RSPI4 side
    output wire rbt_cs_o, output wire rbt_ck_o, output wire rbt_do_o, output wire rbt_oe,
    input  wire rbt_cs_i, input wire rbt_ck_i,
    input  wire rbt_do_i,                                 // RBT_DO pad (CPU MOSI), debug only
    input  wire rbt_di,
    // DV-DSP
    input  wire rbt_cs_dv, input wire rbt_ck_dv, input wire rbt_do_dv,
    output wire rbt_di_dv, output wire rbt_di_dv_oe,
    // IF-DSP SPI port
    output wire rbt_cs_if_o, output wire rbt_ck_if_o, output wire rbt_do_if_o, output wire rbt_if_oe,
    input  wire rbt_cs_if_i, input wire rbt_ck_if_i, input wire rbt_do_if_i,
    output wire rbt_di_if,
    // ADC SPI (bank 2, 1.8 V)
    input  wire scs_adc,
    output wire adc_csb, output wire adc_sclk, output wire adc_sdio_o, output wire adc_sdio_oe,
    input  wire adc_sdio_i,
    // route-1 options (word A8, cmd_snoop.v): bit 0 = pass RBT_CS to RBT_CS_IF unchanged
    input  wire [7:0] r1_opt,
    // debug (dbg_port.v): state of the last route-1 session, kept after the route is left
    output wire [31:0] dbg_state, output reg [31:0] dbg_bits, output wire [31:0] dbg_csedges,
    output reg  [31:0] dbg_cmd, output reg [31:0] dbg_w0, output reg [31:0] dbg_tag, output reg [31:0] dbg_cnt
);
    wire m_ifboot = (mode == `P_RT_IFBOOT);
    wire m_ifrun  = (mode == `P_RT_IFRUN);
    wire m_dv     = (mode == `P_RT_DVBOOT);

    // flash side: driven only when the IF-DSP is the flash master. OWN21D (2026-12-19): route 3 NO LONGER connects
    // the C5517 to IC553 - region 0 there is ICOM's DV program, which must never run (docs/DVDSP.md 3). The C5517
    // boots from the FPGA's own buffer instead (dvboot.v drives RBT_DI_DV; ic705_core.v); these two outputs stay 0.
    wire unused_dv = m_dv & rbt_cs_dv & rbt_ck_dv & rbt_do_dv;
    assign rbt_oe   = m_ifrun;
    assign rbt_cs_o = rbt_cs_if_i;
    assign rbt_ck_o = rbt_ck_if_i;
    assign rbt_do_o = rbt_do_if_i;
    assign rbt_di_dv    = 1'b1;
    assign rbt_di_dv_oe = 1'b0;

    // IF-DSP side: driven only while the CPU streams the boot image to the SHARC's SPI slave, and
    // RELEASED at the end of that stream (2026-12-08). ICOM's program 3.06 makes RBT_DO_IF / CK_IF /
    // CS_IF its own SPI-master outputs early in its init (12cde1, before HSK1 low at 128bbe:
    // dsp/CONVERTERS.md 2.3) while the CPU is still clocking in route 1 until it sees HSK1 low and
    // sends 020000a0 (stock: about 10 000 words = 20 ms later). Neither HSK1 (not on this FPGA) nor
    // RBT_CS (raised only after HSK1 low) comes early enough, so the router follows the boot stream
    // itself (ADI loader format, dsp/tools/sharc/r1ldr.py, dsp/docs/ref/sharc.md 2): first 32
    // clocks = the CPU's READ command (or the RAM boot's opcode-00 phase), then the 384-word kernel,
    // then blocks TAG / COUNT / ADDRESS + payload (tag & ff: 0 = FINAL_INIT, 384 words, last; 1, 2 no
    // payload; 3 ceil(COUNT / 2); 4 COUNT; 5 3 x ceil(COUNT / 2)). The IF side is let go at the first
    // RBT_CK low after the last FINAL_INIT word - before the kernel has even jumped to the program -
    // and at once on anything it cannot follow (unknown tag, COUNT >= 2^18, more than 64 Ki words,
    // RBT_CS released): a broken boot instead of two drivers.
    // Driving starts only once the CPU has selected the flash (RBT_CS low, synchronised: the SHARC is
    // still in reset then), so a route-1 word without a boot stream never drives these nets.
    // SPI_DS_I (RBT_CS_IF): HWR 24-14 wants it asserted only after RESETOUT (333 us after DRESD).
    // By default (A8 bit 0 = 0) it is held HIGH through the CPU's READ command and the reset wait and
    // follows RBT_CS only once RBT_CK has been quiet P_DS_QUIET clocks after the command (ds_on);
    // A8 bit 0 = 1 passes RBT_CS straight through (the first design, which failed on the radio).
    wire boot_end, boot_on;
    reg  ds_on;
    assign rbt_if_oe   = m_ifboot & boot_on & ~boot_end;
    assign rbt_cs_if_o = (r1_opt[0] | ds_on) ? rbt_cs_i : 1'b1;
    assign rbt_ck_if_o = rbt_ck_i;
    assign rbt_do_if_o = rbt_di;

    // ---------------- boot-stream follower (route 1)
    // RBT_CK at most ~16.7 MHz (stock RSPI4), 31 ns high / low = 2 clk_sys: 3-stage synchronisers,
    // data taken with the clock's rising edge through the same delay (it changes at the falling edge)
    reg [2:0] pcs, pck, pdi;
    reg [2:0] pdo;
    always @(posedge clk) begin pcs <= {pcs[1:0], rbt_cs_i}; pck <= {pck[1:0], rbt_ck_i}; pdi <= {pdi[1:0], rbt_di}; pdo <= {pdo[1:0], rbt_do_i}; end
    wire prise = pck[1] & ~pck[2];
    localparam PH_CMD = 3'd0, PH_KERN = 3'd1, PH_TAG = 3'd2, PH_CNT = 3'd3, PH_ADR = 3'd4, PH_PAY = 3'd5;
    reg        in1, started, last, done_r;
    reg [4:0]  pb;
    reg [31:0] pw, ptag, pcnt;
    reg [2:0]  ph;
    reg [19:0] rem;
    reg        fin;
    reg [16:0] nw;
    reg [2:0]  why;                                       // release reason (debug)
    reg [14:0] quiet;                                     // clk_sys since the last RBT_CK edge (saturating)
    reg [15:0] cs_f, cs_r;
    reg [7:0]  entries;
    wire [31:0] wnow = {pdi[1], pw[31:1]};               // LSB first, as the SHARC's boot SPI takes it
    reg  [31:0] csr;                                      // MSB-first shift (the CPU's command as sent)
    wire [31:0] cnow = {csr[30:0], pdo[1]};              // (the command is on RBT_DO, not on the flash SO)
    wire [17:0] half = pcnt[17:0] + 18'd1;               // ceil(COUNT / 2) = half[17:1]
    localparam W_NONE = 3'd0, W_FINAL = 3'd1, W_CSUP = 3'd2, W_TAG = 3'd3, W_COUNT = 3'd4, W_LIMIT = 3'd5;
    always @(posedge clk) begin
        in1 <= m_ifboot;
        if (rst) entries <= 0;
        else if (m_ifboot && !in1) entries <= entries + 1'b1;
        if (rst || (m_ifboot && !in1)) begin             // fresh on every entry into route 1; kept after it
            started <= 1'b0; last <= 1'b0; done_r <= 1'b0; pb <= 0; ph <= PH_CMD; rem <= 0; fin <= 1'b0; nw <= 0;
            why <= W_NONE; ds_on <= 1'b0; quiet <= 0; cs_f <= 0; cs_r <= 0; dbg_bits <= 0;
            dbg_cmd <= 0; dbg_w0 <= 0; dbg_tag <= 0; dbg_cnt <= 0;
        end else if (m_ifboot) begin
            if (pcs[2] && !pcs[1]) cs_f <= cs_f + 1'b1;
            if (!pcs[2] && pcs[1]) cs_r <= cs_r + 1'b1;
            if (!pcs[1] && prise) dbg_bits <= dbg_bits + 1'b1;
            // SPI_DS_I release: the command is over (ph left PH_CMD) and RBT_CK has been quiet long enough
            if (pck[1] != pck[2]) quiet <= 0;
            else if (quiet != `P_DS_QUIET) quiet <= quiet + 1'b1;
            if (ph != PH_CMD && quiet == `P_DS_QUIET) ds_on <= 1'b1;
            if (!done_r) begin
                if (!pcs[1]) started <= 1'b1;
                if (pcs[1] && started) begin done_r <= 1'b1; why <= W_CSUP; end   // CS released: stream over
                else if (last) begin
                    if (!pck[1]) begin done_r <= 1'b1; why <= W_FINAL; end      // clock low after the last word
                end else if (!pcs[1] && prise) begin
                    pw <= wnow; csr <= cnow; pb <= pb + 1'b1;
                    if (pb == 5'd31) begin
                        nw <= nw + 1'b1;
                        if (&nw[15:0]) begin done_r <= 1'b1; why <= W_LIMIT; end  // 64 Ki words
                        if (nw == 17'd0) dbg_cmd <= cnow;
                        if (nw == 17'd1) dbg_w0 <= wnow;
                        case (ph)
                        PH_CMD:  begin ph <= PH_KERN; rem <= 20'd384; end
                        PH_KERN: if (rem == 20'd1) ph <= PH_TAG; else rem <= rem - 1'b1;
                        PH_TAG:  begin ptag <= wnow; dbg_tag <= wnow; ph <= PH_CNT; end
                        PH_CNT:  begin pcnt <= wnow; dbg_cnt <= wnow; ph <= PH_ADR; end
                        PH_ADR:  begin
                            ph <= PH_TAG;
                            if (ptag[7:0] != 8'd0 && ptag[7:0] != 8'd1 && ptag[7:0] != 8'd2 && pcnt[31:18] != 0) begin
                                done_r <= 1'b1; why <= W_COUNT;            // implausible COUNT
                            end else case (ptag[7:0])
                                8'd0: begin rem <= 20'd384; fin <= 1'b1; ph <= PH_PAY; end
                                8'd1, 8'd2: ;
                                8'd3: if (pcnt != 0) begin rem <= {3'd0, half[17:1]}; ph <= PH_PAY; end
                                8'd4: if (pcnt != 0) begin rem <= pcnt[19:0]; ph <= PH_PAY; end
                                8'd5: if (pcnt != 0) begin rem <= {3'd0, half[17:1]} + {2'd0, half[17:1], 1'b0}; ph <= PH_PAY; end
                                default: begin done_r <= 1'b1; why <= W_TAG; end   // unknown tag
                            endcase
                        end
                        default: // PH_PAY
                            if (rem == 20'd1) begin if (fin) last <= 1'b1; else ph <= PH_TAG; end
                            else rem <= rem - 1'b1;
                        endcase
                    end
                end
            end
        end
    end
    assign boot_end = done_r;
    assign boot_on  = started;
    // [31:28] route-1 entries, [27:25] release reason (0 none, 1 FINAL_INIT end, 2 RBT_CS released,
    // 3 unknown tag, 4 COUNT, 5 word limit), [24:22] phase (0 command, 1 kernel, 2..4 header, 5
    // payload), [21] started (RBT_CS seen low), [20] SPI_DS_I asserted (ds_on), [19] last word seen,
    // [18] released, [17] FINAL_INIT block reached, [16] A8 bit 0, [15:0] 32-bit words seen
    assign dbg_state   = {entries[3:0], why, ph, started, ds_on, last, done_r, fin, r1_opt[0], nw[15:0]};
    assign dbg_csedges = {cs_f, cs_r};

    // ---------------- AD9266 SPI bridge (mode 2, SCS_ADC low)
    reg [2:0] sscs, ssck;
    reg [4:0] nclk;
    reg       rd, turn;
    always @(posedge clk) begin
        sscs <= {sscs[1:0], scs_adc}; ssck <= {ssck[1:0], rbt_ck_if_i};
        if (rst || sscs[1]) begin nclk <= 0; rd <= 1'b0; turn <= 1'b0; end
        else if (ssck[1] & ~ssck[2]) begin
            if (nclk == 0) rd <= rbt_do_if_i;
            if (nclk != 5'd31) nclk <= nclk + 1'b1;
            if (nclk == 5'd15) turn <= rd;        // after the 16th rising edge
        end
    end
    wire bridge = m_ifrun & ~scs_adc;
    assign adc_csb     = ~bridge;
    assign adc_sclk    = bridge ? rbt_ck_if_i : 1'b0;
    assign adc_sdio_o  = rbt_do_if_i;
    assign adc_sdio_oe = bridge & ~turn;
    assign rbt_di_if   = (bridge & turn) ? adc_sdio_i : rbt_di;
endmodule
