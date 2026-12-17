// AD9266 set-up by our FPGA (2026-12-09, OWN16): replaces the ICOM priming. ICOM's DSP 3.06 writes
// 14 words through ICOM's FPGA, gated by SCS_ADC (captured by our 0d3e9980, out/radio2/
// own12_adc_list_icomdsp.txt): 08=00 09=01 0B=00 0D=00 10=00 14=81 15=00 16=00 17=00 2A=01 101=01
// FF=01 08=00 FF=01. Which bank-2 balls carry CSB / SCLK / SDIO is NOT known (SM p.82: the RX ADC
// block is blank; p.61: J2 J1 N1 P2 P1 through R521..R525, traced off the layer), so the wiring is
// a candidate k chosen at run time, and nothing is driven unless asked:
//   k = 0..5: CSB = {J2, J1, P2}[k / 2]; k even: SCLK = N1, SDIO = P1; k odd: SCLK = P1, SDIO = N1.
//   (CSB has a 30k pull-up: J2 / J1 / P2 idle high; SCLK / SDIO 30k pull-downs: N1 / P1 idle low.)
// Triggers: the command word 0xAA (cmd_snoop.v) or, if BOOT_K < 6, once 10 ms after reset.
// Word: 16-bit address + 8-bit data, MSB first, SPI mode 0 at 1 MHz (AD9266 samples on the rising
// edge, tDS / tDH 2 ns, period >= 40 ns [D AD9266 p.8, p.25]); CSB high >= 1 us between words.
// The balls are driven only during a sequence (bank2_oe), then released; 2 mA drive (.qsf).
// bank2 bit order: [4] J2, [3] J1, [2] N1, [1] P2, [0] P1.
`include "ic705_params.vh"
module adc_spi #(
    parameter BOOT_K   = 7,              // 0..5 = write the list at start-up on candidate k; else never
    parameter BOOT_DLY = 645120          // 10 ms of clk_sys
) (
    input  wire        clk,
    input  wire        rst,
    input  wire        go,               // pulse: start a sequence
    input  wire [2:0]  k_cmd,            // candidate for a commanded sequence
    input  wire        test,             // commanded: only 14 = 80 / 81 and FF = 01 (format flip probe)
    input  wire        test_tc,          // test word: 1 = 0x14 = 0x81 (two's complement), 0 = 0x80
    input  wire        lost,             // pulse: the ADC delivers offset binary again (lost its set-up): rewrite on BOOT_K
    output reg  [4:0]  bank2_o,
    output reg  [4:0]  bank2_oe,
    output reg  [7:0]  runs,             // sequences sent
    output reg  [2:0]  last_k,
    output wire        busy
);
    function [23:0] rom(input [3:0] i);
        case (i)
            4'd0: rom = 24'h000800;  4'd1: rom = 24'h000901;  4'd2: rom = 24'h000B00;  4'd3: rom = 24'h000D00;
            4'd4: rom = 24'h001000;  4'd5: rom = 24'h001481;  4'd6: rom = 24'h001500;  4'd7: rom = 24'h001600;
            4'd8: rom = 24'h001700;  4'd9: rom = 24'h002A01;  4'd10: rom = 24'h010101; 4'd11: rom = 24'h00FF01;
            4'd12: rom = 24'h000800; default: rom = 24'h00FF01;
        endcase
    endfunction
    localparam IDLE = 2'd0, CSL = 2'd1, BITS = 2'd2, GAP = 2'd3;
    reg [1:0]  st; reg [5:0] ph; reg [4:0] nb; reg [3:0] w; reg [3:0] nw; reg [2:0] k; reg [23:0] sh;
    reg        cs, ck, sd, tst, tval;
    reg [19:0] bt; reg booted;
    assign busy = (st != IDLE);
    wire [2:0] k_cs = (k < 3'd2) ? 3'd4 : (k < 3'd4) ? 3'd3 : 3'd1;
    wire [2:0] k_ck = k[0] ? 3'd0 : 3'd2;
    wire [2:0] k_d  = k[0] ? 3'd2 : 3'd0;
    // automatic writes: once BOOT_DLY after reset, and again whenever `lost` (rail cycle without an
    // FPGA reconfiguration), at most every BOOT_DLY
    reg [19:0] gap_t;
    wire boot_go = (BOOT_K < 6) && ((!booted && bt == BOOT_DLY[19:0]) || (booted && lost && gap_t == 0));
    always @(posedge clk) begin
        if (rst) begin
            st <= IDLE; bank2_oe <= 5'd0; bank2_o <= 5'd0; runs <= 0; last_k <= 3'd7;
            cs <= 1'b1; ck <= 1'b0; sd <= 1'b0; bt <= 0; booted <= 1'b0; gap_t <= 0;
        end else begin
            if (!booted) begin bt <= bt + 1'b1; if (bt == BOOT_DLY[19:0]) booted <= 1'b1; end
            if (boot_go) gap_t <= BOOT_DLY[19:0]; else if (gap_t != 0) gap_t <= gap_t - 1'b1;
            case (st)
            IDLE: begin
                bank2_oe <= 5'd0;
                if ((go && k_cmd < 3'd6) || boot_go) begin
                    k <= boot_go ? BOOT_K[2:0] : k_cmd; last_k <= boot_go ? BOOT_K[2:0] : k_cmd;
                    tst <= boot_go ? 1'b0 : test; tval <= test_tc;
                    nw <= (!boot_go && test) ? 4'd2 : 4'd14;
                    w <= 0; ph <= 0; cs <= 1'b1; ck <= 1'b0; sd <= 1'b0; runs <= runs + 1'b1; st <= GAP;
                end
            end
            GAP: begin
                ph <= ph + 1'b1; ck <= 1'b0;
                if (&ph) begin
                    if (w == nw) st <= IDLE;
                    else begin
                        sh <= tst ? (w[0] ? 24'h00FF01 : (tval ? 24'h001481 : 24'h001480)) : rom(w);
                        nb <= 0; cs <= 1'b0; st <= CSL;
                    end
                end
            end
            CSL: begin
                ph <= ph + 1'b1;
                if (&ph) begin st <= BITS; sd <= sh[23]; end
            end
            BITS: begin                                  // 64 clk per bit: SCLK low 32, high 32
                ph <= ph + 1'b1;
                ck <= ph[5];
                if (&ph) begin
                    sh <= {sh[22:0], 1'b0}; nb <= nb + 1'b1;
                    if (nb == 5'd23) begin cs <= 1'b1; sd <= 1'b0; w <= w + 1'b1; st <= GAP; end
                    else sd <= sh[22];
                end
            end
            endcase
            if (st != IDLE) begin
                bank2_oe <= (5'd1 << k_cs) | (5'd1 << k_ck) | (5'd1 << k_d);
                bank2_o  <= ({4'd0, cs} << k_cs) | ({4'd0, ck} << k_ck) | ({4'd0, sd} << k_d);
            end
        end
    end
endmodule
