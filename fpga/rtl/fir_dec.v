// Decimating complex FIR with one time-shared MAC per rail (I and Q in parallel).
// y[m] = sum_{k<NT} h[k] x[mD + D-1 - k]; out = sat(rnd(acc, SH), OW). Bit-exact with
// ic705model.fir_dec(). Needs NT + 4 clocks between output samples (D input strobes).
`include "ic705_params.vh"
module fir_dec #(
    parameter NT = 256,
    parameter D  = 8,
    parameter SH = 11,
    parameter OW = 24,
    parameter COEF_FILE = "coef_rx.hex",
    parameter DW = `P_DW
) (
    input  wire                 clk,
    input  wire                 rst,
    input  wire                 dv_in,
    input  wire signed [DW-1:0] i_in,
    input  wire signed [DW-1:0] q_in,
    output reg                  dv_out,
    output reg  signed [OW-1:0] i_out,
    output reg  signed [OW-1:0] q_out
);
    localparam AW = $clog2(NT) + 1;          // buffer depth 2*NT >= NT + D
    localparam CW = $clog2(NT);

    reg [17:0]   coef [0:NT-1];
    initial $readmemh(COEF_FILE, coef);
    reg [DW-1:0] bi [0:(1<<AW)-1];
    reg [DW-1:0] bq [0:(1<<AW)-1];
    integer z;
    initial for (z = 0; z < (1 << AW); z = z + 1) begin bi[z] = 0; bq[z] = 0; end

    reg [AW-1:0] wp;
    reg [$clog2(D)-1:0] dcnt;
    reg          start;
    always @(posedge clk) begin
        start <= 1'b0;
        if (rst) begin
            wp <= 0; dcnt <= 0;
        end else if (dv_in) begin
            bi[wp] <= i_in; bq[wp] <= q_in;
            wp <= wp + 1'b1;
            if (dcnt == D - 1) begin dcnt <= 0; start <= 1'b1; end
            else dcnt <= dcnt + 1'b1;
        end
    end

    // MAC sequencer
    reg          run, v1, v2, last1, last2;
    reg [CW-1:0] k;
    reg [AW-1:0] rp;
    reg signed [DW-1:0] xi, xq;
    reg signed [17:0]   hk;
    reg signed [DW+17:0] pi, pq;
    reg signed [DW+18+CW-1:0] ai, aq;
    localparam AWID = DW + 18 + CW;
    wire signed [AWID-1:0] ri = (ai + (1 <<< (SH - 1))) >>> SH;
    wire signed [AWID-1:0] rq = (aq + (1 <<< (SH - 1))) >>> SH;
    localparam signed [AWID-1:0] MAXV = (1 <<< (OW - 1)) - 1;
    localparam signed [AWID-1:0] MINV = -(1 <<< (OW - 1));
    always @(posedge clk) begin
        if (rst) begin
            run <= 1'b0; v1 <= 1'b0; v2 <= 1'b0; last1 <= 1'b0; last2 <= 1'b0; dv_out <= 1'b0;
            k <= 0; ai <= 0; aq <= 0;
        end else begin
            dv_out <= 1'b0;
            // stage 0: address
            if (start) begin run <= 1'b1; k <= 0; rp <= wp - 1'b1; end
            else if (run) begin
                k <= k + 1'b1; rp <= rp - 1'b1;
                if (k == NT - 1) run <= 1'b0;
            end
            // stage 1: read
            v1 <= run; last1 <= run && (k == NT - 1);
            xi <= bi[rp]; xq <= bq[rp]; hk <= coef[k];
            // stage 2: multiply
            v2 <= v1; last2 <= last1;
            pi <= xi * hk; pq <= xq * hk;
            // stage 3: accumulate
            if (v2) begin
                ai <= (ai_first ? 0 : ai) + pi;
                aq <= (ai_first ? 0 : aq) + pq;
            end
            if (last3) begin
                i_out <= (ri > MAXV) ? MAXV[OW-1:0] : (ri < MINV) ? MINV[OW-1:0] : ri[OW-1:0];
                q_out <= (rq > MAXV) ? MAXV[OW-1:0] : (rq < MINV) ? MINV[OW-1:0] : rq[OW-1:0];
                dv_out <= 1'b1;
            end
        end
    end
    // first product of a run clears the accumulator; last3 = the accumulator is complete
    reg ai_first, last3;
    always @(posedge clk) begin
        if (rst) begin ai_first <= 1'b1; last3 <= 1'b0; end
        else begin
            last3 <= last2;
            if (v2) ai_first <= last2;
        end
    end
endmodule
