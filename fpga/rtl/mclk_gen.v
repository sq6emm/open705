// MCLK = 12.288 MHz = 256 x 48 kHz for the SHARC's CLKIN and the AK4951 MCKI (and the DV-DSP).
//   * AK4951: EXT slave mode (PMPLL = 0, M/S = 0), CM1-0 = 00 -> MCKI = 256 fs, FS = 48 kHz
//     (Icom's TWI writes 01h = 01/03, 06h = 0B; datasheet tables 3 and 12) [C]
//   * SHARC: PMCTL ends at PLLM = 20, PLLD = 00 (/2), INDIV = 0 (FUN_sw_001274fe), so
//     VCO = 2 x 20 x CLKIN = 491.52 MHz and CCLK = 20 x CLKIN = 245.76 MHz; the boot ratio of the
//     CLK_CFG straps (10 = 16x) gives 196.6 MHz [C decode; with the old 32.256 MHz it would be
//     645 MHz, beyond any 2147x grade]
// 64.512 MHz x 4 / 21 = 12.288 MHz exactly; 21/4 is not an integer, so a PLL makes it (a
// fractional divider would put 15.5 ns of jitter on CLKIN and MCKI). FRM = MCLK / 256 and
// BCLK = MCLK / 4 in frequency; their phase to MCLK is fixed after lock but not specified (the
// AK4951 requires MCKI synchronous with LRCK, phase free).
// Synthesis (IC705_SYNTH defined in the .qsf): Cyclone 10 LP ALTPLL, c0 = inclk x 4 / 21.
// Simulation: a fractional divider with the same mean frequency.
`include "ic705_params.vh"
module mclk_gen (
    input  wire clk,
    input  wire rst,
    output wire mclk,
    output wire locked
);
`ifdef IC705_SYNTH
    wire [4:0] c;
    altpll #(
        .operation_mode("NORMAL"), .compensate_clock("CLK0"), .pll_type("AUTO"),
        .intended_device_family("Cyclone 10 LP"), .lpm_type("altpll"),
        .inclk0_input_frequency(15501),
        .clk0_multiply_by(`P_MCLK_MUL), .clk0_divide_by(`P_MCLK_DIV), .clk0_duty_cycle(50),
        .clk0_phase_shift("0"), .bandwidth_type("AUTO"), .width_clock(5),
        .port_inclk0("PORT_USED"), .port_inclk1("PORT_UNUSED"), .port_clk0("PORT_USED"),
        .port_clk1("PORT_UNUSED"), .port_clk2("PORT_UNUSED"), .port_clk3("PORT_UNUSED"),
        .port_clk4("PORT_UNUSED"), .port_locked("PORT_USED"), .port_areset("PORT_USED")
    ) u_pll (
        .inclk({1'b0, clk}), .areset(rst), .clk(c), .locked(locked)
    );
    assign mclk = c[0];
`else
    reg [4:0] acc;
    reg       m;
    always @(posedge clk)
        if (rst) begin acc <= 0; m <= 1'b0; end
        else if (acc + 5'd8 >= `P_MCLK_DIV) begin acc <= acc + 5'd8 - `P_MCLK_DIV; m <= ~m; end
        else acc <= acc + 5'd8;
    assign mclk = m;
    assign locked = ~rst;
`endif
endmodule
