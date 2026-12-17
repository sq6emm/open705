// M2 discovery core: 64 observation channels, edge counters, level sampler, pair correlator and the
// SPI read-out. No pads here (ic705_disc_top.v), no outputs except miso / miso_oe.
//
// Clocks:
//   sck   the main CPU's DSPCK. The whole read-out, the control register and the level sampler run
//         on it; it only toggles inside a frame. Nothing needs a free-running clock.
//   ch[i] every observed signal clocks its own edge counter (disc_chan.v).
//   osc   internal oscillator: only the pair correlator (C_OSC, C_A, C_B, C_X). If it does not
//         run, those four registers stay 0 and STATUS bit 2 never follows the gate.
//
// Frame (SPI mode 0, MSB first, cs_n low for the whole frame, idle sck low):
//   byte 0  MAGIC 0xA7
//   byte 1  bit 7 = 1 write / 0 read, bits 6..0 = register address
//   then 32-bit words, address auto-incrementing (wraps 0x7F -> 0x00):
//     write: the word is taken on its 32nd rising edge;
//     read : miso is enabled on the falling edge after byte 1 and carries bit 31; it changes on
//            falling edges, the master samples on (or before) the rising edges.
//   miso_oe is 1 only inside a read frame whose byte 0 was MAGIC, and never while cs_n is high.
//
// Registers (see fpga/M2_DISCOVERY.md):
//   00 ID 705D15C1   01 VERSION   02 CTRL (rw)   03 STATUS   04 SCRATCH (rw)   05 ~SCRATCH
//   06 LEVEL0 (ch 31..0)   07 LEVEL1 (ch 63..32): levels sampled together at the end of byte 1
//   08 C_OSC  09 C_A  0A C_B  0B C_X: oscillator samples while the gate was open: all / A high /
//      B high / A != B
//   40..7F CNT[ch]: rising edges of channel ch while the gate was open
//   CTRL: bit 0 GATE, bit 1 CLR (only effective with GATE = 0), bits 13..8 SEL_A, 21..16 SEL_B,
//         bit 24 B_DLY (channel B through a delay of a few ns before it latches A: a second
//         sampling phase for channels 62 / 63)
`timescale 1ns/1ps
module disc_core #(
    parameter [63:0] CH_MASK = 64'hFFFF_FFFF_FFFF_FFFF,   // channels that have a counter
    parameter [31:0] ID      = 32'h705D15C1,
    parameter [31:0] VERSION = 32'h4D320340,
    parameter [7:0]  MAGIC   = 8'hA7
) (
    input  wire [61:0] ch,        // observed signals; 62 / 63 are made here
    input  wire        osc,
    input  wire        sck,
    input  wire        cs_n,
    input  wire        mosi,
    output wire        miso,
    output wire        miso_oe
);
    // ------------------------------------------------------------------ SPI slave
    reg [5:0]  cnt = 6'd0;            // rising edges seen in this frame (16..47 in the data phase)
    reg [31:0] sh_in = 32'd0;
    reg        magic_ok = 1'b0, hdr_ok = 1'b0, rw = 1'b0;
    reg [6:0]  addr = 7'd0;
    wire [31:0] din = {sh_in[30:0], mosi};
    wire        word_end = (cnt == 6'd47);

    always @(posedge sck) sh_in <= din;
    always @(posedge sck or posedge cs_n) begin
        if (cs_n) begin
            cnt <= 6'd0; magic_ok <= 1'b0; hdr_ok <= 1'b0; rw <= 1'b0; addr <= 7'd0;
        end else begin
            cnt <= word_end ? 6'd16 : cnt + 6'd1;
            if (cnt == 6'd7)  magic_ok <= (din[7:0] == MAGIC);
            if (cnt == 6'd15) begin hdr_ok <= magic_ok; rw <= din[7]; addr <= din[6:0]; end
            if (word_end)     addr <= addr + 7'd1;
        end
    end

    // ------------------------------------------------------------------ control registers
    reg        gate = 1'b0, clr = 1'b0;
    reg [5:0]  sel_a = 6'd0, sel_b = 6'd0;
    reg        b_dly = 1'b0;
    reg [31:0] scratch = 32'd0;
    wire       wr = hdr_ok & rw & word_end;
    always @(posedge sck) begin
        if (wr && addr == 7'h02) begin
            gate  <= din[0];
            clr   <= din[1] & ~din[0];        // registered: no decode glitch can clear a count
            sel_a <= din[13:8];
            sel_b <= din[21:16];
            b_dly <= din[24];
        end
        if (wr && addr == 7'h04) scratch <= din;
    end

    // ------------------------------------------------------------------ channels
    wire [63:0] chx;
    wire        a_mux = chx[sel_a];
    wire        b_mux = chx[sel_b];
    (* preserve *) reg s_r = 1'b0;     // A latched at the rising edge of B
    (* preserve *) reg s_f = 1'b0;     // A latched at the falling edge of B
    wire        b_del;
    disc_dly u_dly (.a(b_mux), .y(b_del));
    wire        b_smp /* synthesis keep */;
    assign      b_smp = b_dly ? b_del : b_mux;
    always @(posedge b_smp) s_r <= a_mux;
    always @(negedge b_smp) s_f <= a_mux;
    assign chx = {s_f, s_r, ch};

    wire [64*32-1:0] cnt_flat;
    genvar i;
    generate
        for (i = 0; i < 64; i = i + 1) begin : c
            if (CH_MASK[i]) begin : on
                disc_chan #(.W(32)) u (.sig(chx[i]), .gate(gate), .clr(clr),
                                       .cnt(cnt_flat[i*32 +: 32]));
            end else begin : off
                assign cnt_flat[i*32 +: 32] = 32'd0;
            end
        end
    endgenerate

    // level sampler: two flip-flops on sck, all 64 held together at the end of byte 1
    (* preserve *) reg [63:0] l1 = 64'd0;
    (* preserve *) reg [63:0] l2 = 64'd0;
    reg [63:0] lh = 64'd0;
    always @(posedge sck) begin
        l1 <= chx; l2 <= l1;
        if (cnt == 6'd15) lh <= l2;
    end

    // ------------------------------------------------------------------ pair correlator (osc)
    (* preserve *) reg [1:0] gs = 2'b00;
    (* preserve *) reg [1:0] as = 2'b00;
    (* preserve *) reg [1:0] bs = 2'b00;
    reg        en_o = 1'b0, en_a = 1'b0, en_b = 1'b0, en_x = 1'b0;
    wire [31:0] c_osc, c_a, c_b, c_x;
    wire run = gs[1];
    always @(posedge osc) begin
        gs <= {gs[0], gate};
        as <= {as[0], a_mux};
        bs <= {bs[0], b_mux};
        en_o <= run;
        en_a <= run & as[1];
        en_b <= run & bs[1];
        en_x <= run & (as[1] ^ bs[1]);
    end
    disc_rip #(.W(32)) u_co (.clk(osc), .en(en_o), .clr(clr), .cnt(c_osc));
    disc_rip #(.W(32)) u_ca (.clk(osc), .en(en_a), .clr(clr), .cnt(c_a));
    disc_rip #(.W(32)) u_cb (.clk(osc), .en(en_b), .clr(clr), .cnt(c_b));
    disc_rip #(.W(32)) u_cx (.clk(osc), .en(en_x), .clr(clr), .cnt(c_x));
    (* preserve *) reg [1:0] rs = 2'b00;          // "the oscillator saw the gate", back on sck
    always @(posedge sck) rs <= {rs[0], run};

    // ------------------------------------------------------------------ read mux and miso
    reg [31:0] rdata;
    always @* begin
        if (addr[6]) rdata = cnt_flat[addr[5:0]*32 +: 32];
        else case (addr[5:0])
            6'h00: rdata = ID;
            6'h01: rdata = VERSION;
            6'h02: rdata = {7'd0, b_dly, 2'd0, sel_b, 2'd0, sel_a, 6'd0, clr, gate};
            6'h03: rdata = {29'd0, rs[1], clr, gate};
            6'h04: rdata = scratch;
            6'h05: rdata = ~scratch;
            6'h06: rdata = lh[31:0];
            6'h07: rdata = lh[63:32];
            6'h08: rdata = c_osc;
            6'h09: rdata = c_a;
            6'h0A: rdata = c_b;
            6'h0B: rdata = c_x;
            default: rdata = 32'd0;
        endcase
    end

    reg [31:0] sh_out = 32'd0;
    reg        oe_r = 1'b0;
    always @(negedge sck) begin
        if (cnt == 6'd16) sh_out <= rdata;
        else              sh_out <= {sh_out[30:0], 1'b0};
    end
    always @(negedge sck or posedge cs_n) begin
        if (cs_n) oe_r <= 1'b0;
        else if (hdr_ok && !rw && cnt == 6'd16) oe_r <= 1'b1;
    end
    assign miso    = sh_out[31];
    assign miso_oe = oe_r & ~cs_n;
endmodule
