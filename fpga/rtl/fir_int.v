// Interpolating complex FIR (x L), polyphase, one MAC per rail.
// in_v pushes x[m]; each out_tick then produces y[mL + p] for p = 0..L-1 in turn:
//   y = sum_{j<NT/L} h[p + L j] x[m - j];  out = sat(rnd(acc, SH), DW).
// Bit-exact with ic705model.fir_int() when every in_v is followed by L out_ticks.
`include "ic705_params.vh"
module fir_int #(
    parameter NT = 256,
    parameter L  = 8,
    parameter SH = 16,
    parameter COEF_FILE = "coef_tx.hex",
    parameter DW = `P_DW
) (
    input  wire                 clk,
    input  wire                 rst,
    input  wire                 in_v,
    input  wire signed [DW-1:0] i_in,
    input  wire signed [DW-1:0] q_in,
    input  wire                 out_tick,
    output reg                  dv_out,
    output reg  signed [DW-1:0] i_out,
    output reg  signed [DW-1:0] q_out
);
    localparam NP = NT / L;                  // taps per phase
    localparam AW = $clog2(NP) + 1;
    localparam CW = $clog2(NT);
    reg [17:0]   coef [0:NT-1];
    initial $readmemh(COEF_FILE, coef);
    reg [DW-1:0] bi [0:(1<<AW)-1];
    reg [DW-1:0] bq [0:(1<<AW)-1];
    integer z;
    initial for (z = 0; z < (1 << AW); z = z + 1) begin bi[z] = 0; bq[z] = 0; end

    reg [AW-1:0] wp;
    reg [$clog2(L)-1:0] ph;
    always @(posedge clk)
        if (rst) wp <= 0;
        else if (in_v) begin bi[wp] <= i_in; bq[wp] <= q_in; wp <= wp + 1'b1; end

    reg          run, v1, v2, l1, l2, l3, first;
    reg [$clog2(NP)-1:0] j;
    reg [CW-1:0] ka;
    reg [AW-1:0] rp;
    reg signed [DW-1:0] xi, xq;
    reg signed [17:0]   hk;
    reg signed [DW+17:0] pi, pq;
    localparam AWID = DW + 18 + $clog2(NP) + 1;
    reg signed [AWID-1:0] ai, aq;
    wire signed [AWID-1:0] ri = (ai + (1 <<< (SH - 1))) >>> SH;
    wire signed [AWID-1:0] rq = (aq + (1 <<< (SH - 1))) >>> SH;
    localparam signed [AWID-1:0] MAXV = (1 <<< (DW - 1)) - 1;
    localparam signed [AWID-1:0] MINV = -(1 <<< (DW - 1));
    always @(posedge clk) begin
        if (rst) begin
            run <= 0; v1 <= 0; v2 <= 0; l1 <= 0; l2 <= 0; l3 <= 0; first <= 1; dv_out <= 0;
            ph <= 0; ai <= 0; aq <= 0;
        end else begin
            dv_out <= 1'b0;
            if (in_v) ph <= 0;
            if (out_tick) begin
                run <= 1'b1; j <= 0; ka <= ph; rp <= wp - 1'b1;
                ph <= ph + 1'b1;
            end else if (run) begin
                j <= j + 1'b1; ka <= ka + L; rp <= rp - 1'b1;
                if (j == NP - 1) run <= 1'b0;
            end
            v1 <= run; l1 <= run && (j == NP - 1);
            xi <= bi[rp]; xq <= bq[rp]; hk <= coef[ka];
            v2 <= v1; l2 <= l1;
            pi <= xi * hk; pq <= xq * hk;
            if (v2) begin
                ai <= (first ? 0 : ai) + pi;
                aq <= (first ? 0 : aq) + pq;
                first <= l2;
            end
            l3 <= l2;
            if (l3) begin
                i_out <= (ri > MAXV) ? MAXV[DW-1:0] : (ri < MINV) ? MINV[DW-1:0] : ri[DW-1:0];
                q_out <= (rq > MAXV) ? MAXV[DW-1:0] : (rq < MINV) ? MINV[DW-1:0] : rq[DW-1:0];
                dv_out <= 1'b1;
            end
        end
    end
endmodule
