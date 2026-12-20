// DV-DSP boot buffer (2026-12-19, images OWN21D / OWN21E; docs/DVDSP.md section 3): the FPGA answers the C5517's boot-ROM
// SPI reads on RBT_*_DV like a 24-bit serial flash, from a RAM the main CPU fills over RSPI3. IC553 is NEVER connected to
// the C5517 in this design (boot_ctrl.v route 3 no longer routes the flash): ICOM's DV program (IC553 region 0) cannot
// reach the DSP, whatever word the CPU sends.
//
// Straps of IC602 (SM p84): BootMode[3:0] = EM_A18..15 = 0110 = "SPI 16/24-bit address boot, SPI_CLK < 10 MHz" on
// SPI_CS0; the C5517 is the SPI master on RBT_CS_DV (CS0) / RBT_CK_DV (SPI_CLK) / RBT_DO_DV (SPI_TX), it reads
// RBT_DI_DV (SPI_RX, ball P6, R622 10R). The ROM reads the 09AA table (SPRABP1A Table 3) with READ 03 + address, mode 0
// (SPRABL7D Figure 1: SCK idles low, data on the falling edge after the 32nd clock).
//
// CPU side, our own RSPI3 words (strict commit in cmd_snoop.v: exactly 32 bits between two idle gaps):
//   AD 0f xx xx   f bit 0 = serve (drive RBT_DI_DV and answer reads), bit 1 = clear the counters (written, CS falls).
//   AE 0a aa dd   (OWN21E as AC; AD / AE since OWN22A, AB / AC are the wide IQ words) one byte dd at address aaa (12 bits). Each word carries its address, so a word sent twice
//                 (drivers/ifdsp.c ifd_put sends a word again when HSK0 rose under it) does no harm - in OWN21D (AC d0 d1
//                 d2 at an auto-incremented address) a repeated word shifted the rest of the image. Ignored while serving.
// The stock boot-select word 02 00 00 30 (route 3) serves as well (stock-compatible sequence), never the flash.
//
// DSP side: a flash model clocked by RBT_CK_DV itself (as dbg_port.v), no clk_sys synchroniser in the path (the ROM's SPI
// clock is close to 10 MHz; two synchroniser stages would eat most of a half period). MOSI is taken on the rising edge;
// the RAM is read on the rising edge that completes the address (READ: the 32nd, its last address bit taken straight from
// the pin) and on every 8th edge after it, and the byte goes into a shift register on the FOLLOWING falling edge, so MISO
// changes only after falling edges and is stable for half a period before the master samples (SPI mode 0 and mode 3).
// Commands: 03 READ, 0B FAST READ (8 dummy clocks), 05 RDSR (00 = ready), anything else reads FF. Addresses beyond the
// buffer read 00 (a zero word ends the 09AA section list).
// Debug words (dbg_port.v): 50 bytes fetched (32 bit), 51 sum of the written addresses, 52 / 53 / 54 command + address of the
// last / second / first SPI frame with >= 32 clocks, 55 RBT_CS_DV falls / frames with >= 8 clocks, 56 bytes written + their
// sum, 57 serving state / last command / bytes fetched (16 bit), 58 last READ address, 59 RBT_CK_DV rising edges (32 bit).
`include "ic705_params.vh"
module dvboot (
    input  wire        clk,
    input  wire        rst,
    input  wire        word_v,           // cmd_snoop: a committed word
    input  wire [31:0] word,
    input  wire        route3,           // rt_mode == 3 (stock DV boot select)
    input  wire        cs_n,             // RBT_CS_DV
    input  wire        sck,              // RBT_CK_DV
    input  wire        mosi,             // RBT_DO_DV
    output wire        miso,             // RBT_DI_DV
    output wire        miso_oe,
    output wire [32*10-1:0] dbg          // words 50..59, word 50 at [31:0]
);
    localparam AW = `P_DVB_AW;

    // ---------------- CPU side (clk_sys): the write port, one byte per AE word at its own address
    reg           serve = 1'b0;
    reg  [15:0]   wcount = 16'd0, wsum = 16'd0, wasum = 16'd0;
    wire          serve_eff = serve | route3;
    wire          we = word_v && (word[31:24] == `P_DVB_DATA) && !serve_eff;
    wire [AW-1:0] waddr = word[AW+7:8];
    wire [7:0]    wdata = word[7:0];
    reg  [2:0]    csy = 3'b111;
    reg  [15:0]   cs_falls = 16'd0;      // RBT_CS_DV falling edges (3-stage synchroniser: the ROM's SPI is < 10 MHz)
    always @(posedge clk) begin
        csy <= {csy[1:0], cs_n};
        if (rst) begin
            serve <= 1'b0; wcount <= 16'd0; wsum <= 16'd0; wasum <= 16'd0; cs_falls <= 16'd0;
        end else begin
            if (csy[2] && !csy[1]) cs_falls <= cs_falls + 1'b1;
            if (we) begin wcount <= wcount + 1'b1; wsum <= wsum + {8'd0, wdata}; wasum <= wasum + {{(16-AW){1'b0}}, waddr}; end
            if (word_v && word[31:24] == `P_DVB_OPCODE) begin
                serve <= word[16];
                if (word[17]) begin wcount <= 16'd0; wsum <= 16'd0; wasum <= 16'd0; cs_falls <= 16'd0; end
            end
        end
    end

    // ---------------- DSP side, rising edges (RBT_CK_DV; CS high = reset): command, address, RAM read
    reg  [19:0] r = 20'd0;               // rising edges in this CS frame (saturating)
    reg  [7:0]  sr = 8'd0, cmd = 8'd0;
    reg  [23:0] addr = 24'd0;
    wire [7:0]  din = {sr[6:0], mosi};
    wire [19:0] rn = r + 1'b1;           // the number of this edge
    wire        is_fast = (cmd == 8'h0B);
    wire [19:0] dstart = is_fast ? 20'd40 : 20'd32;
    wire [19:0] kn = rn - dstart;        // data bit index from this edge on
    wire        rd_cmd = (cmd == 8'h03) || is_fast;
    wire        fetch = rd_cmd && (rn >= dstart) && (kn[2:0] == 3'd0);
    // READ: the 32nd edge completes the address - its last byte is din; later edges (and FAST READ) use addr
    wire [23:0] abase = (!is_fast && rn == 20'd32) ? {addr[15:0], din} : addr;
    wire [23:0] fa = abase + {7'd0, kn[19:3]};
    wire [7:0]  q;
    reg         q_oor = 1'b0;
    // The RAM: written on clk_sys, read on the rising SPI edge (address registered in the M9K, q unregistered; q only matters at
    // the falling edge after a fetch edge, and the address stays on the same byte for the 7 edges after it). Quartus does not infer
    // this dual-clock RAM from behavioural code ("asynchronous read logic", it built 4096 x 8 of registers), so the M9K is
    // instantiated for synthesis; simulation uses the behavioural model.
`ifdef IC705_SYNTH
    altsyncram #(
        .operation_mode("DUAL_PORT"), .intended_device_family("Cyclone 10 LP"), .lpm_type("altsyncram"), .ram_block_type("M9K"),
        .width_a(8), .widthad_a(AW), .numwords_a(1 << AW), .width_b(8), .widthad_b(AW), .numwords_b(1 << AW),
        .address_reg_b("CLOCK1"), .outdata_reg_b("UNREGISTERED"), .clock_enable_input_a("BYPASS"),
        .clock_enable_input_b("BYPASS"), .clock_enable_output_b("BYPASS"), .power_up_uninitialized("FALSE"),
        .read_during_write_mode_mixed_ports("DONT_CARE"), .width_byteena_a(1)
    ) u_ram (
        .clock0(clk), .wren_a(we), .address_a(waddr), .data_a(wdata),
        .clock1(sck), .address_b(fa[AW-1:0]), .q_b(q)
    );
`else
    reg [7:0] mem [0:(1 << AW) - 1];
    reg [7:0] q_r = 8'hFF;
    always @(posedge clk) if (we) mem[waddr] <= wdata;
    always @(posedge sck) q_r <= mem[fa[AW-1:0]];
    assign q = q_r;
`endif
    // diagnostics in the SPI clock domain (no reset: they count since configuration; read twice, a value may tear)
    reg  [31:0] sck_rises = 32'd0;
    reg  [15:0] frames = 16'd0;
    reg  [31:0] hdr_first = 32'd0, hdr_second = 32'd0, hdr_last = 32'd0;
    always @(posedge sck) sck_rises <= sck_rises + 1'b1;
    always @(posedge sck or posedge cs_n) begin
        if (cs_n) begin
            r <= 20'd0; sr <= 8'd0;
        end else begin
            sr <= din;
            if (r != 20'hFFFFF) r <= rn;
            if (rn == 20'd8) begin cmd <= din; frames <= frames + 1'b1; end
            if (rn == 20'd16 || rn == 20'd24 || rn == 20'd32) addr <= {addr[15:0], din};
            if (rn == 20'd32) begin
                hdr_last <= {cmd, addr[15:0], din};
                if (frames == 16'd1) hdr_first <= {cmd, addr[15:0], din};
                if (frames == 16'd2) hdr_second <= {cmd, addr[15:0], din};
            end
            if (fetch) q_oor <= (fa[23:AW] != 0);
        end
    end

    // ---------------- DSP side, falling edges: MISO shift register (loaded half a period after the fetch)
    reg  [7:0]  sh = 8'hFF;
    reg         in_data = 1'b0, rdsr = 1'b0;
    reg  [31:0] served = 32'd0;
    reg  [23:0] last_addr = 24'd0;
    wire [19:0] k = r - dstart;          // at a falling edge, r rising edges have been seen
    wire        dphase = rd_cmd && (r >= dstart);
    always @(negedge sck or posedge cs_n) begin
        if (cs_n) begin
            in_data <= 1'b0; rdsr <= 1'b0; sh <= 8'hFF;
        end else begin
            rdsr <= (cmd == 8'h05) && (r >= 20'd8);
            in_data <= dphase;
            if (dphase && k[2:0] == 3'd0) begin
                sh <= q_oor ? 8'h00 : q;
                served <= served + 1'b1;
                if (k[19:3] == 17'd0) last_addr <= addr;
            end else sh <= {sh[6:0], 1'b1};
        end
    end
    assign miso    = in_data ? sh[7] : rdsr ? 1'b0 : 1'b1;
    assign miso_oe = serve_eff;

    assign dbg = { sck_rises,                                       // 59
                   {8'd0, last_addr},                               // 58
                   {serve_eff, route3, serve, 5'd0, cmd, served[15:0]},  // 57
                   {wcount, wsum},                                  // 56
                   {cs_falls, frames},                              // 55
                   hdr_first, hdr_second, hdr_last,                 // 54, 53, 52
                   {16'd0, wasum},                                  // 51
                   served };                                        // 50
endmodule
