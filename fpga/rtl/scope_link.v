// Band-scope sample framing for the IF-DSP, as Icom's program 3.06 parses it (FUN_sw_0012c055,
// docs/research/sharc_core.md section 6.2) [C]: every 48 kHz frame carries two complex 24-bit
// pairs (x = Q, y = I) in three words
//     SP3A L (DFR_SCIF L) = {x0, y1[23:16]}
//     SP3A R (DFR_SCIF R) = {y0, y1[15:8]}
//     SP4B R (DFR_WFM  R) = {x1, y1[7:0]}
// pair (7FFFFF, 7FFFFF) = trigger: the DSP FFTs the NBURST samples before it; (800000, 800000)
// = filler. Data samples are clamped to +-7FFFFE by scope_ddc, so they never alias a control.
// Our sender [G, the same scheme as the emulator's sharc_scif.h]: periods of PERIOD frames
// (1/30 s). If fs * PERIOD / 48 kHz <= NBURST (D >= 64 * PERIOD / NBURST = 50) the samples stream
// continuously and a trigger follows the period's last sample; otherwise NBURST contiguous samples
// are captured at the period start, sent at the link rate (2 per frame), then one trigger, then
// filler. While the scope is hidden (0x30 bit 1) only filler is sent.
`include "ic705_params.vh"
module scope_link #(
    parameter NBURST = `P_SC_NBURST,
    parameter PERIOD = `P_SC_PERIOD
) (
    input  wire               clk,
    input  wire               rst,
    input  wire [8:0]         d,           // current decimation (mode select)
    input  wire               hidden,
    input  wire               restart,     // config changed: new period, FIFO flushed
    input  wire               sv,
    input  wire signed [23:0] si,
    input  wire signed [23:0] sq,
    input  wire               ld,          // once per frame, >= 8 clk before the words are taken
    output reg  [31:0]        w3l,
    output reg  [31:0]        w3r,
    output reg  [31:0]        w4r,
    output reg  [31:0]        periods,     // status counters
    output reg  [31:0]        sent
);
    localparam AW = $clog2(NBURST);
    localparam PW = $clog2(PERIOD + 1);
    wire cont = (d * NBURST) >= (64 * PERIOD);

    reg [47:0]   mem [0:NBURST-1];         // {Q, I}
    reg [AW-1:0] wp, rp;
    reg [AW:0]   cnt;
    reg [AW:0]   cap;                      // samples still to capture in this period (burst)
    reg [PW-1:0] fr;                       // frame in the period
    reg          trig;                     // a trigger is due once the FIFO is empty

    // pair sequencer: 0 idle, 1 decide pair 0, 2 decide pair 1, 3 take pair 1 data, 4 build
    reg [2:0]  st;
    reg [1:0]  k0, k1;                     // 0 data, 1 trigger, 2 filler
    reg [47:0] p0, rd;
    wire       pop = (st == 3'd1 || st == 3'd2) && (cnt != 0);
    wire       push = sv && !hidden && (cont || cap != 0) && (cnt != NBURST || pop);
    always @(posedge clk) begin
        if (rst || restart) begin
            wp <= 0; rp <= 0; cnt <= 0; fr <= 0; trig <= 1'b0; st <= 0;
            cap <= (cont || hidden) ? 0 : NBURST;
            w3l <= 32'h80000080; w3r <= 32'h80000000; w4r <= 32'h80000000;
            if (rst) begin periods <= 0; sent <= 0; end
        end else begin
            if (push) begin mem[wp] <= {sq, si}; wp <= wp + 1'b1; end
            if (pop) begin rd <= mem[rp]; rp <= rp + 1'b1; end
            cnt <= cnt + (push ? 1'b1 : 1'b0) - (pop ? 1'b1 : 1'b0);
            if (push && !cont) begin
                cap <= cap - 1'b1;
                if (cap == 1) trig <= 1'b1;            // last sample of the burst
            end
            // frame bookkeeping and the pair sequencer
            case (st)
            3'd0: if (ld) begin
                st <= 3'd1;
                if (fr == PERIOD - 1) begin
                    fr <= 0; periods <= periods + 1'b1;
                    if (!hidden) begin
                        if (cont) trig <= 1'b1;
                        else cap <= NBURST;
                    end
                end else fr <= fr + 1'b1;
            end
            3'd1: begin
                k0 <= (cnt != 0) ? 2'd0 : (trig ? 2'd1 : 2'd2);
                if (cnt == 0 && trig) trig <= 1'b0;
                st <= 3'd2;
            end
            3'd2: begin
                p0 <= rd;
                k1 <= (cnt != 0) ? 2'd0 : ((trig && k0 != 2'd1) ? 2'd1 : 2'd2);
                if (cnt == 0 && trig && k0 != 2'd1) trig <= 1'b0;
                st <= 3'd3;
            end
            3'd3: st <= 3'd4;                   // rd now holds pair 1 if popped
            default: begin
                begin : build
                    reg [23:0] x0, y0, x1, y1;
                    x0 = (k0 == 2'd0) ? p0[47:24] : (k0 == 2'd1) ? 24'h7FFFFF : 24'h800000;
                    y0 = (k0 == 2'd0) ? p0[23:0]  : (k0 == 2'd1) ? 24'h7FFFFF : 24'h800000;
                    x1 = (k1 == 2'd0) ? rd[47:24] : (k1 == 2'd1) ? 24'h7FFFFF : 24'h800000;
                    y1 = (k1 == 2'd0) ? rd[23:0]  : (k1 == 2'd1) ? 24'h7FFFFF : 24'h800000;
                    w3l <= {x0, y1[23:16]};
                    w3r <= {y0, y1[15:8]};
                    w4r <= {x1, y1[7:0]};
                end
                sent <= sent + (k0 == 2'd0) + (k1 == 2'd0);
                st <= 3'd0;
            end
            endcase
        end
    end
endmodule
