// Complex CIC decimator of order N with a run-time decimation d (1..DMAX) and a run-time output
// shift sh, for the band scope: out = clamp(rnd(y * 2^PRE, sh)), clamp = +-0x7FFFFE so a data
// sample never equals the link's control pairs. Gain d^N * 2^PRE / 2^sh.
// Serial: one W-bit adder does the 2N integrator updates of a complex input in 2N clocks (inputs
// must be >= 2N + 1 clocks apart), a second one the 2N comb updates of every d-th input. Outputs
// correspond to inputs d-1, 2d-1, ... counted from clr. Bit-exact with ic705model.cic_var().
`include "ic705_params.vh"
module cic_var #(
    parameter N    = `P_SC2_N,
    parameter W    = `P_SC2_W,
    parameter DW   = `P_DW,
    parameter OW   = `P_SC_OW,
    parameter PRE  = `P_SC2_PRE
) (
    input  wire                 clk,
    input  wire                 rst,
    input  wire                 clr,       // restart (decimation or shift changed)
    input  wire                 ce,
    input  wire signed [DW-1:0] i_in,
    input  wire signed [DW-1:0] q_in,
    input  wire [8:0]           d,         // 1..DMAX, constant between clr
    input  wire [6:0]           sh,
    output reg                  dv,
    output reg  signed [OW-1:0] i_out,
    output reg  signed [OW-1:0] q_out
);
    localparam NN = 2 * N;
    localparam SW = $clog2(NN + 1);
    localparam KW = $clog2(N);

    // ---------------- integrators: circular shift register, head = stage being updated
    reg signed [W-1:0] ig [0:NN-1];
    reg signed [W-1:0] prev, xq_hold;
    reg [SW-1:0] s;
    reg [KW-1:0] k;
    reg          ib;                         // integrator pass running
    reg [8:0]    dc;                         // inputs since the last output
    reg          take;                       // this pass ends a decimation period
    reg signed [W-1:0] snap_i, snap_q;
    reg          cstart;
    wire signed [W-1:0] xin = (k == 0) ? ((s == 0) ? {{(W-DW){i_in[DW-1]}}, i_in} : xq_hold) : prev;
    // OWN22A: the two rings (NN x W bits each, 2 x 2040 flip-flops in OWN20W) have no reset, so Quartus maps them to M9K shift
    // registers (altshift_taps); the clear (rst / clr) is carried by one valid bit per entry instead: an entry not written since
    // the clear reads 0, exactly what the zeroed register read before. Same values, same clocks.
    reg [NN-1:0] ivld;
    wire         ishift = !(rst || clr) && ((ce && !ib) || ib);
    wire signed [W-1:0] isum = (ivld[0] ? ig[0] : {W{1'b0}}) + xin;
    integer j;
    always @(posedge clk) if (ishift) begin
        for (j = 0; j < NN - 1; j = j + 1) ig[j] <= ig[j + 1];
        ig[NN-1] <= isum;
    end
    always @(posedge clk) begin
        if (rst || clr) ivld <= {NN{1'b0}};
        else if (ishift) ivld <= {1'b1, ivld[NN-1:1]};
    end
    always @(posedge clk) begin
        cstart <= 1'b0;
        if (rst || clr) begin
            ib <= 1'b0; s <= 0; k <= 0; dc <= 0; take <= 1'b0;
        end else if (ce && !ib) begin
            // first step in the same clock (stage 1 of I uses i_in directly)
            xq_hold <= {{(W-DW){q_in[DW-1]}}, q_in};
            prev <= isum;
            s <= 1; k <= 1; ib <= 1'b1;
            take <= (dc == d - 1'b1) || (d <= 9'd1);
            dc <= ((dc == d - 1'b1) || (d <= 9'd1)) ? 9'd0 : dc + 1'b1;
        end else if (ib) begin
            prev <= isum;
            if (s == N - 1) snap_i <= isum;
            if (s == NN - 1) begin
                snap_q <= isum; ib <= 1'b0; cstart <= take;
            end
            s <= (s == NN - 1) ? 0 : s + 1'b1;
            k <= (k == N - 1) ? 0 : k + 1'b1;
        end
    end

    // ---------------- combs: circular shift register of the delayed values
    reg signed [W-1:0] cd [0:NN-1];
    reg signed [W-1:0] cprev;
    reg [SW-1:0] t;
    reg [KW-1:0] ck;
    reg          cb;
    wire signed [W-1:0] cin  = (ck == 0) ? ((t == 0) ? snap_i : snap_q) : cprev;
    reg [NN-1:0]        cvld;                // (OWN22A) as ivld
    wire                cshift = !(rst || clr) && (cstart || cb);
    wire signed [W-1:0] cres = cin - (cvld[0] ? cd[0] : {W{1'b0}});
    reg                 yv, yrail;
    reg signed [W-1:0]  y;
    always @(posedge clk) if (cshift) begin
        for (j = 0; j < NN - 1; j = j + 1) cd[j] <= cd[j + 1];
        cd[NN-1] <= cin;
    end
    always @(posedge clk) begin
        if (rst || clr) cvld <= {NN{1'b0}};
        else if (cshift) cvld <= {1'b1, cvld[NN-1:1]};
    end
    always @(posedge clk) begin
        yv <= 1'b0;
        if (rst || clr) begin
            cb <= 1'b0; t <= 0; ck <= 0;
        end else if (cstart || cb) begin
            cprev <= cres;
            if (ck == N - 1) begin y <= cres; yv <= 1'b1; yrail <= (t == NN - 1); end
            cb <= (t != NN - 1);
            t  <= (t == NN - 1) ? 0 : t + 1'b1;
            ck <= (ck == N - 1) ? 0 : ck + 1'b1;
        end
    end

    // ---------------- output: rnd(y * 2^PRE, sh) = ((y * 2^(PRE+1)) >>> sh + 1) >>> 1, clamp
    localparam XW = W + PRE + 2;
    localparam signed [XW-1:0] CMAX = 24'sh7FFFFE;
    localparam signed [XW-1:0] CMIN = -24'sh7FFFFE;
    wire signed [XW-1:0] yx = {{2{y[W-1]}}, y, {PRE{1'b0}}};
    reg signed [XW-1:0] ts;
    reg                 tv, trail, rv, rrail;
    reg signed [XW-1:0] r;                   // (OWN22A) registered: ts -> rounding -> clamp was the clk64 critical path at 99 % LE
    always @(posedge clk) begin
        tv <= yv; trail <= yrail;
        ts <= (yx <<< 1) >>> sh;
        rv <= tv; rrail <= trail;
        r  <= (ts + 1) >>> 1;
        dv <= 1'b0;
        if (rst || clr) dv <= 1'b0;
        else if (rv) begin
            if (!rrail) i_out <= (r > CMAX) ? CMAX[OW-1:0] : (r < CMIN) ? CMIN[OW-1:0] : r[OW-1:0];
            else begin
                q_out <= (r > CMAX) ? CMAX[OW-1:0] : (r < CMIN) ? CMIN[OW-1:0] : r[OW-1:0];
                dv <= 1'b1;
            end
        end
    end
endmodule
