// AD9266 interleaved CMOS capture. Pin k carries D(2k+1) in the first half of a DCO period and
// D(2k) in the second; with the ADC's DCO delay (register 0x17) set so the DCO edges fall in the
// middle of each half, the rising edge takes the odd bits and the falling edge the even bits
// (SWAP = 1 exchanges them if the board needs the opposite). Then a gray-pointer async FIFO into
// clk_sys (same frequency, unknown phase).
// Output format (2026-12-08, radio run of 4a943104): the AD9266 does NOT stay in offset binary while
// ICOM's DSP program runs. With the IF-DSP in reset (M3 discovery, DISC.BIN) the pins showed offset
// binary just above mid-scale (D15 != D14, D13..D8 = 0); with program 3.06 running, the same input
// came out as 0x0080..0x00BF (D15 = D14 = 0): two's complement, +128..+191 LSB. Our fixed offset-
// binary conversion turned that into -32640..-32577 (a full-scale DC, the receiver deaf). The format
// is now detected from the data: for any input below half scale, offset binary has D15 != D14 and
// two's complement D15 == D14. Per window of 2^12 samples (63 us): > 3/4 with D15 != D14 -> offset
// binary, < 1/4 -> two's complement, else keep the last decision (any sine wave, even at full scale,
// stays inside 1/4 .. 3/4 in both formats, so a large signal never flips it). Until the first window
// after reset has decided, x = 0 (no wrong-format full-scale sample reaches the DDC). fmt_force[1]
// overrides it with fmt_force[0] (1 = offset binary); A8 option bits 5 / 6.
`include "ic705_params.vh"
module adc_capture #(
    parameter SWAP = 0,
    parameter OFFSET_BINARY = `P_ADC_OFFSET_BINARY   // format assumed until the first window decides
) (
    input  wire        dco,
    input  wire [7:0]  d,            // D1_D0 .. D15_D14
    input  wire        orr,          // MODE/OR (sampled with the odd half)
    input  wire        clk,
    input  wire        rst,          // clk domain
    output reg         v,
    output reg  signed [15:0] x,
    output reg         ovf,
    input  wire [1:0]  fmt_force,    // [1] manual, [0] 1 = offset binary (clk domain)
    input  wire [1:0]  pair_mode,    // which DCO edges make one sample (static; re-synchronised to DCO)
    output reg  [15:0] raw,          // last sample as captured, before the format conversion
    output reg         fmt_ob,       // format in use: 1 = offset binary, 0 = two's complement
    output reg  [12:0] fmt_cnt,      // last window: samples with D15 != D14 (of 4096)
    output reg         fmt_dec,      // the detector has decided at least once since reset
    // debug (dbg_port.v)
    output reg  [15:0] resyncs,      // read pointer re-centred because the FIFO was seen full
    output wire        dco_tog       // toggles every DCO period (DCO domain): is the DCO running?
);
    reg tog = 1'b0;
    always @(posedge dco) tog <= ~tog;
    assign dco_tog = tog;
    // ---- DCO domain (in the I/O registers: DDIO_IN)
    // Only r_pos / r_neg sample the pins (I/O registers, constrained in the .sdc); everything else
    // works on registered copies, one DCO period later than before.
    reg [7:0] r_pos, r_neg, r_pos_d, r_neg_d;
    reg       or_pos;
    always @(posedge dco) begin r_pos <= d; or_pos <= orr; r_pos_d <= r_pos; r_neg_d <= r_neg; end
    always @(negedge dco) r_neg <= d;
    reg [15:0] w;
    reg        w_or;
    // pair_mode (A8 bits 9..8, 2026-12-08). ICOM's DSP leaves the AD9266 DCO delay at 0 (register
    // 0x17 = 00, ifdsp/CONVERTERS.md 8.3), so the DCO edges sit on the data transitions and which
    // edge sees which half is a matter of board / clock-tree delay. With R(k) / F(k) the pin values
    // at the k-th rising / following falling edge, a sample is (odd bits, even bits) =
    //   0: (R(k), F(k))      the design value: odd half at the rising edge
    //   1: (F(k), R(k+1))    odd half at the falling edge (the old SWAP = 1)
    //   2: (R(k+1), F(k))    rising = odd, falling = even, but the even half from the edge before
    //   3: (F(k), R(k))      falling = odd, the even half from the rising edge before it
    reg [1:0] pm_s1 = 2'd0, pm_s2 = 2'd0;
    always @(posedge dco) begin pm_s1 <= pair_mode ^ (SWAP ? 2'd1 : 2'd0); pm_s2 <= pm_s1; end
    integer k;
    always @(posedge dco) begin
        // here r_pos = R(k+1), r_pos_d = R(k), r_neg_d = F(k)
        for (k = 0; k < 8; k = k + 1)
            case (pm_s2)
                2'd0: begin w[2*k+1] <= r_pos_d[k]; w[2*k] <= r_neg_d[k]; end
                2'd1: begin w[2*k+1] <= r_neg_d[k]; w[2*k] <= r_pos[k];   end
                2'd2: begin w[2*k+1] <= r_pos[k];   w[2*k] <= r_neg_d[k]; end
                2'd3: begin w[2*k+1] <= r_neg_d[k]; w[2*k] <= r_pos_d[k]; end
            endcase
        w_or <= or_pos;          // (OR one DCO period earlier than the data: debug count only)
    end
    // ---- async FIFO, 8 deep
    reg [16:0] mem [0:7];
    reg [3:0]  wp_b = 0, wp_g = 0;
    reg [3:0]  rp_b, rp_g;
    reg [3:0]  rpg_s1 = 0, rpg_s2 = 0;     // read pointer into dco (only for reset of wp)
    reg [3:0]  wpg_s1, wpg_s2;
    reg [2:0]  rst_d = 3'b111;
    always @(posedge dco) rst_d <= {rst_d[1:0], rst};
    always @(posedge dco) begin
        if (rst_d[2]) begin wp_b <= 0; wp_g <= 0; end
        else begin
            mem[wp_b[2:0]] <= {w_or, w};
            wp_b <= wp_b + 1'b1;
            wp_g <= (wp_b + 1'b1) ^ ((wp_b + 1'b1) >> 1);
        end
    end
    function [3:0] g2b(input [3:0] g);
        g2b = {g[3], g[3]^g[2], g[3]^g[2]^g[1], g[3]^g[2]^g[1]^g[0]};
    endfunction
    reg [3:0] fill;
    reg [11:0] fw_n;                 // samples in the current detector window
    reg [12:0] fw_x;                 // ... with D15 != D14
    reg        det_ob;
    wire [16:0] m_rd = mem[rp_b[2:0]];
    wire        ob_now = fmt_force[1] ? fmt_force[0] : det_ob;
    always @(posedge clk) begin
        wpg_s1 <= wp_g; wpg_s2 <= wpg_s1;
        v <= 1'b0;
        fmt_ob <= ob_now;
        if (rst) begin
            rp_b <= 0; rp_g <= 0; ovf <= 1'b0; resyncs <= 0;
            fw_n <= 0; fw_x <= 0; det_ob <= (OFFSET_BINARY != 0); fmt_cnt <= 0; raw <= 0; fmt_dec <= 1'b0;
        end else begin
            fill = g2b(wpg_s2) - rp_b;
            if (fill != 0 && fill < 4'd8) begin
                raw <= m_rd[15:0];
                x   <= (fmt_dec | fmt_force[1]) ? {m_rd[15] ^ ob_now, m_rd[14:0]} : 16'sd0;
                ovf <= m_rd[16];
                v   <= 1'b1;
                rp_b <= rp_b + 1'b1;
                fw_n <= fw_n + 1'b1;
                if (&fw_n) begin
                    fmt_cnt <= fw_x + (m_rd[15] ^ m_rd[14]);
                    fmt_dec <= 1'b1;
                    if (fw_x + (m_rd[15] ^ m_rd[14]) > 13'd3072) det_ob <= 1'b1;
                    else if (fw_x + (m_rd[15] ^ m_rd[14]) < 13'd1024) det_ob <= 1'b0;
                    fw_x <= 0;
                end else fw_x <= fw_x + (m_rd[15] ^ m_rd[14]);
            end else if (fill >= 4'd8) begin
                // seen full (or beyond): with equal clock rates it would never drain again and the
                // DDC would get no sample at all. Re-centre 3 entries behind the writer (2026-12-08).
                rp_b    <= g2b(wpg_s2) - 4'd3;
                resyncs <= resyncs + 1'b1;
            end
        end
    end
endmodule
