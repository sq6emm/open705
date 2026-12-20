// Wide IQ receive (OWN20W, docs/BANDWIDTH.md): the scope DDC's output (3.072 MHz / d, 24 bit) ->
// x18 = sat18(rnd(s >> P_WB_IN_SH)) -> compensating FIR /2 (fir_dec, coef_wb.hex) -> gain 2^g ->
// 16-bit (modes 1, 2) or 8-bit (mode 3) samples, packed into the words of the coming 48 kHz frame:
//   mode 1   96 kS/s  line A (DFR_SCIF) L = s0, R = s1              word = {Q16, I16}
//   mode 2  192 kS/s  A L = s0, A R = s1, B L = s2, B R = s3 (B = DFR_WFM)
//   mode 3  384 kS/s  A L = {s1, s0}, A R = {s3, s2}, B L = {s5, s4}, B R = {s7, s6}, s = {Q8, I8}
// so the little-endian memory image of a line's words is I, Q, I, Q, ... (s0 = the oldest sample).
// After a restart: P_WB_PRE frames of zero words, one marker frame (L = P_WB_MARK | mode << 4 | line,
// R = ~L on every line in use), then data; the first data frame holds the first samples after the
// marker frame was taken. pat = 1: I = n, Q = ~n (n = sample count from the marker) instead of the
// signal. slips counts data frames that did not get exactly 2 / 4 / 8 new samples (expected 0: the
// sample strobes and the frame are divisions of the same clock).
// The words are combinational outputs of the sample register: the serialiser takes them at ld (the
// frame load of dsp_links.v). One gain / rounding / saturation stage serves I and Q in turn.
// Bit-exact with ic705model.wide_fir() / wide_pack().
`include "ic705_params.vh"
module wide_rx (
    input  wire               clk,
    input  wire               rst,
    input  wire [1:0]         mode,        // 0 = off
    input  wire [3:0]         gain,
    input  wire               pat,
    input  wire               restart,
    input  wire               sv,          // scope DDC sample
    input  wire signed [23:0] si,
    input  wire signed [23:0] sq,
    input  wire               ld,          // once per frame: the words are taken at this clock edge
    output wire [31:0]        wal,
    output wire [31:0]        war,
    output wire [31:0]        wbl,
    output wire [31:0]        wbr,
    output reg  [15:0]        slips
);
    // ---------------- 24 -> 18 bit
    function signed [17:0] in18(input signed [23:0] v);
        reg signed [24:0] r;
        begin
            r = ($signed({v[23], v}) + (25'sd1 <<< (`P_WB_IN_SH - 1))) >>> `P_WB_IN_SH;
            in18 = (r > 25'sd131071) ? 18'sd131071 : (r < -25'sd131072) ? 18'sh20000 : r[17:0];
        end
    endfunction
    reg               xv;
    reg signed [17:0] xi, xq;
    always @(posedge clk) begin
        xv <= sv & ~rst;
        if (sv) begin xi <= in18(si); xq <= in18(sq); end
    end

    // ---------------- FIR /2
    wire               fv;
    wire signed [23:0] fi, fq;
    fir_dec #(.NT(`P_WB_NT), .D(`P_WB_D), .SH(`P_WB_SH), .OW(`P_WB_OW), .COEF_FILE("coef_wb.hex")) u_fir (
        .clk(clk), .rst(rst), .dv_in(xv), .i_in(xi), .q_in(xq), .dv_out(fv), .i_out(fi), .q_out(fq));

    // ---------------- gain, rounding, saturation: I in the clock after fv, Q in the next one
    wire b8 = (mode == 2'd3);
    function signed [15:0] gsat(input signed [23:0] v, input [3:0] g, input w8);
        reg signed [39:0] s, r;
        begin
            s = $signed({{16{v[23]}}, v}) <<< g;
            if (w8) begin
                r = (s + 40'sd32768) >>> 16;
                gsat = (r > 40'sd127) ? 16'sd127 : (r < -40'sd128) ? -16'sd128 : r[15:0];
            end else begin
                r = (s + 40'sd128) >>> 8;
                gsat = (r > 40'sd32767) ? 16'sd32767 : (r < -40'sd32768) ? 16'sh8000 : r[15:0];
            end
        end
    endfunction
    reg               g1, gv;
    reg signed [15:0] gi, gq;
    wire signed [15:0] gs = gsat(g1 ? fq : fi, gain, b8);       // fi / fq hold until the next FIR output
    always @(posedge clk) begin
        g1 <= fv & ~rst;
        gv <= g1 & ~rst;
        if (fv) gi <= gs;
        if (g1) gq <= gs;
    end

    // ---------------- samples of the frame
    reg [127:0] sr;
    reg [15:0]  cnt;                       // samples since the marker (test pattern)
    reg [3:0]   n;                         // samples since the last ld
    reg [5:0]   pf;                        // frames since the restart, saturating at P_WB_PRE + 1
    wire        live = (pf == `P_WB_PRE + 1) || (ld && pf == `P_WB_PRE);   // from the clock the marker frame is taken
    wire [3:0]  need = (mode == 2'd1) ? 4'd2 : (mode == 2'd2) ? 4'd4 : 4'd8;
    wire [15:0] pi = b8 ? {8'd0, cnt[7:0]} : cnt;
    wire [15:0] pq = b8 ? {8'd0, ~cnt[7:0]} : ~cnt;
    wire [15:0] oi = pat ? pi : gi;
    wire [15:0] oq = pat ? pq : gq;
    wire [31:0] mk = `P_WB_MARK | {26'd0, mode, 4'd0};
    wire        zero = (pf < `P_WB_PRE), mark = (pf == `P_WB_PRE);
    assign wal = zero ? 32'd0 : mark ? mk : (mode == 2'd1) ? sr[63:32] : (mode == 2'd2) ? sr[127:96] : {sr[111:96], sr[127:112]};
    assign war = zero ? 32'd0 : mark ? ~mk : (mode == 2'd1) ? sr[31:0] : (mode == 2'd2) ? sr[95:64] : {sr[79:64], sr[95:80]};
    assign wbl = zero ? 32'd0 : mark ? (mk | 32'd1) : (mode == 2'd2) ? sr[63:32] : {sr[47:32], sr[63:48]};
    assign wbr = zero ? 32'd0 : mark ? ~(mk | 32'd1) : (mode == 2'd2) ? sr[31:0] : {sr[15:0], sr[31:16]};
    always @(posedge clk) begin
        if (rst || restart) begin
            pf <= 0; n <= 0; cnt <= 0; sr <= 0;
            if (rst) slips <= 0;
        end else begin
            if (gv && live) begin
                sr  <= b8 ? {sr[111:0], oq[7:0], oi[7:0]} : {sr[95:0], oq, oi};
                cnt <= cnt + 1'b1;
            end
            if (ld) begin
                n <= (gv && live) ? 4'd1 : 4'd0;
                if (pf <= `P_WB_PRE) pf <= pf + 1'b1;
                else if (n != need && slips != 16'hFFFF) slips <= slips + 1'b1;
            end else if (gv && live && n != 4'd15) n <= n + 1'b1;
        end
    end
endmodule
