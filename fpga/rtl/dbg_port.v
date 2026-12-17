// Debug read-out of the full design (2026-12-08), on the pins the M2 discovery read-out used and with
// its framing (fpga/M2_DISCOVERY.md 5; main/diag/m_boot_glue.h disc_frame / disc_word_in work unchanged
// with a different magic): SPI mode 0, MSB first, DSPCK / DSPCS / DSPR from the CPU (bit-banged port
// pins, never RSPI3), the answer on FRM (CPU P2_9 as a port input) only inside a read frame.
//   frame: DSPCS low, byte P_DBG_MAGIC (0xA9), byte {0, addr[6:0]}, then 32 x n clocks: words addr,
//   addr + 1, ... MSB first; FRM changes after each falling DSPCK edge, the CPU samples it before the
//   next rising edge. Write frames do not exist (bit 7 of the address byte set = no answer).
// Clocked by DSPCK itself (as disc_core.v, which worked on the radio). The register values come from
// the clk_sys domain and are taken as they are at the start of each word: a counter may tear by one
// count; read twice. A frame that does not start with 0xA9 never drives FRM. cmd_snoop sees the same
// frame: 16 + 32 n bits in one DSPCS frame is never 32 bits between idle gaps unless n = 0 (no data),
// and 0xA9 is not an opcode it acts on.
// frz (2026-12-08): high from the 8th DSPCK rise of a frame that starts with 0xA9 until DSPCS rises,
// i.e. from 8 DSPCK periods before FRM is borrowed until after it is given back. ic705_core stops the
// frame counters (BCLK / FRM stand still) for that time: see timing.v. nreads counts such frames.
// Words 0..63 from regs (41..63 read 0); 64..127 from sdata, which the core selects by saddr (the raw
// ADC snapshot, ic705_core.v; it is frozen while frz holds).
`include "ic705_params.vh"
module dbg_port (
    input  wire          sck,          // DSPCK
    input  wire          cs_n,         // DSPCS
    input  wire          mosi,         // DSPR
    input  wire [64*32-1:0] regs,      // register file (clk_sys domain), word k at [32k +: 32]
    output wire          miso,
    output wire          miso_oe,
    output wire          frz,
    output wire [6:0]    saddr,        // current word address (DSPCK domain) for the sdata lookup
    input  wire [31:0]   sdata,        // word saddr for saddr >= 64          // an A9 read frame is in progress (async, DSPCK / DSPCS domain)
    output reg  [15:0]   nreads = 16'd0 // A9 headers seen (DSPCK domain; stable while a word is read)
);
    reg [5:0]  cnt = 6'd0;
    reg [15:0] sh_in = 16'd0;
    reg        magic_ok = 1'b0, hdr_ok = 1'b0;
    reg [6:0]  addr = 7'd0;
    wire [15:0] din = {sh_in[14:0], mosi};
    wire        word_end = (cnt == 6'd47);
    always @(posedge sck) sh_in <= din;
    always @(posedge sck) if (!cs_n && cnt == 6'd15 && magic_ok) nreads <= nreads + 1'b1;
    always @(posedge sck or posedge cs_n) begin
        if (cs_n) begin
            cnt <= 6'd0; magic_ok <= 1'b0; hdr_ok <= 1'b0; addr <= 7'd0;
        end else begin
            cnt <= word_end ? 6'd16 : cnt + 6'd1;
            if (cnt == 6'd7)  magic_ok <= (din[7:0] == `P_DBG_MAGIC);
            if (cnt == 6'd15) begin hdr_ok <= magic_ok & ~din[7]; addr <= din[6:0]; end
            if (word_end)     addr <= addr + 7'd1;
        end
    end
    wire [31:0] rdata = (addr < 7'd64) ? regs[{addr[5:0], 5'd0} +: 32] : sdata;
    assign saddr = addr;
    assign frz = magic_ok;
    reg [31:0] sh_out = 32'd0;
    reg        oe_r = 1'b0;
    always @(negedge sck) begin
        if (cnt == 6'd16) sh_out <= rdata;
        else              sh_out <= {sh_out[30:0], 1'b0};
    end
    always @(negedge sck or posedge cs_n) begin
        if (cs_n) oe_r <= 1'b0;
        else if (hdr_ok && cnt == 6'd16) oe_r <= 1'b1;
    end
    assign miso    = sh_out[31];
    assign miso_oe = oe_r & ~cs_n;
endmodule
