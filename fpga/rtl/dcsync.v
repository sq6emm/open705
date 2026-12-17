// DC-DC converter synchronisation outputs DCCLK1_P / DCCLK1_N / DCCLK2_P / DCCLK2_N.
//
// What hangs on the nets (SM p80 40 130 350 380, p80 640 120 300 170, p81 40 100 420 130,
// p83 50 90 340 150, p83 50 440 340 130; every SYNC input has a 100k pull-down) and what each
// part accepts on its sync input (data sheets in fpga/docs/datasheets, DATASHEET_CHECK.md 7):
//   DCCLK1_P -> IC2, IC3 ADP2370 (FSEL = VIN)   0.8 .. 1.6 MHz,   duty 20 .. 55 %, high >= 1.2 V
//   DCCLK1_N -> IC1 TPS62110                    0.8 .. 1.4 MHz,   duty 30 .. 90 %, high >= 1.5 V
//   DCCLK2_P -> IC41, IC201 TPS62300            2.65 .. 3.35 MHz, duty 20 .. 80 %, high >= 1.3 V
//   DCCLK2_N -> IC501, IC502 TPS62300           2.65 .. 3.35 MHz, duty 20 .. 80 %
// Static low = automatic PWM / power-save on the converter's own oscillator (the state the board
// pull-downs give without an FPGA); static high = forced PWM on its own oscillator. Both are
// documented static modes of all three parts.
//
// Which frequency Icom's bitstream sends is NOT known [G]; it has to be measured (STATUS.md).
// So the power-on state is "all four static low", and anything else is selected at run time by
// the command word `P_DC_OPCODE (cmd_snoop.v):
//   cfg[17:16] DCCLK1_P mode   cfg[19:18] DCCLK1_N mode   cfg[15:8] N1: DCCLK1 = clk / N1
//   cfg[21:20] DCCLK2_P mode   cfg[23:22] DCCLK2_N mode   cfg[7:0]  N2: DCCLK2 = clk / N2
//   mode 00 = static low, 01 = clock, 10 = static high, 11 = static low (reserved)
// Safety properties (sim/test_dcsync.py, quartus/check_pins.py --full):
//   - a divider outside `P_DCx_NMIN..`P_DCx_NMAX never produces a clock: the net stays low;
//   - divider and modes of a running group change only at a period boundary, so no period is
//     ever shorter than NMIN clocks and no pulse shorter than NMIN / 2;
//   - P is high for floor(N / 2) clocks, N is its complement while it is a clock (P duty 49.0 .. 50 % in group 1,
//     47.6 .. 50 % in group 2; N the rest);
//     a net that is not in clock mode is static, never the complement of the other.
// All four outputs are registers (glitch-free).
`include "ic705_params.vh"
module dcsync_grp #(
    parameter [7:0] NMIN = 8'd255,
    parameter [7:0] NMAX = 8'd255
) (
    input  wire       clk,
    input  wire       rst,
    input  wire [7:0] n,          // requested divider
    input  wire [1:0] mode_p,
    input  wire [1:0] mode_n,
    output reg        out_p,
    output reg        out_n
);
    localparam [1:0] M_CLK = 2'b01, M_HIGH = 2'b10;
    wire legal = (n >= NMIN) && (n <= NMAX);
    wire want  = legal && (mode_p == M_CLK || mode_n == M_CLK);
    reg        run;               // a period is in progress
    reg  [7:0] n_act, cnt;        // divider of this period, position in it
    reg  [1:0] mp, mn;            // modes of this period
    always @(posedge clk) begin
        if (rst) begin
            run <= 1'b0; n_act <= 8'd0; cnt <= 8'd0; mp <= 2'b00; mn <= 2'b00;
        end else if (!run || cnt == n_act - 8'd1) begin   // idle, or the last clock of a period
            run <= want; n_act <= n; cnt <= 8'd0; mp <= mode_p; mn <= mode_n;
        end else cnt <= cnt + 8'd1;
    end
    wire ph = run && (cnt < {1'b0, n_act[7:1]});          // first floor(N / 2) clocks of a period
    always @(posedge clk) begin
        if (rst) begin
            out_p <= 1'b0; out_n <= 1'b0;
        end else begin
            out_p <= (mp == M_CLK) ? ph          : (mp == M_HIGH);
            out_n <= (mn == M_CLK) ? (run & ~ph) : (mn == M_HIGH);
        end
    end
endmodule

module dcsync (
    input  wire        clk,
    input  wire        rst,
    input  wire [23:0] cfg,       // from cmd_snoop (reset value 0 = all static low)
    output wire        dcclk1_p,
    output wire        dcclk1_n,
    output wire        dcclk2_p,
    output wire        dcclk2_n
);
    dcsync_grp #(.NMIN(`P_DC1_NMIN), .NMAX(`P_DC1_NMAX)) u_g1 (
        .clk(clk), .rst(rst), .n(cfg[15:8]), .mode_p(cfg[17:16]), .mode_n(cfg[19:18]),
        .out_p(dcclk1_p), .out_n(dcclk1_n));
    dcsync_grp #(.NMIN(`P_DC2_NMIN), .NMAX(`P_DC2_NMAX)) u_g2 (
        .clk(clk), .rst(rst), .n(cfg[7:0]), .mode_p(cfg[21:20]), .mode_n(cfg[23:22]),
        .out_p(dcclk2_p), .out_n(dcclk2_n));
endmodule
