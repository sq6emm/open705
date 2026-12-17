// FP link receiver: sub CPU STM32 USART1 in synchronous mode (CPOL=0, CPHA=0, LBCL=1, LSB first,
// 8 clock pulses per byte, no clock on start/stop bits), FP_STB (PA10) rises after the 4th byte.
// The 32-bit word is big-endian; bits 29..0 = DDC frequency in Hz, bits 31..30 = flags.
// FP_CLK is a few MHz at most, so all three lines are oversampled in clk_sys.
module fplink_rx (
    input  wire        clk,
    input  wire        rst,
    input  wire        fp_clk,
    input  wire        fp_txd,
    input  wire        fp_stb,
    output reg         word_v,      // one-clock strobe: a complete 32-bit frame arrived
    output reg  [31:0] word,
    output reg  [31:0] frames,      // statistics
    output reg  [31:0] bad_frames   // STB with a bit count != 32
);
    reg [2:0] sc, sd, ss;
    always @(posedge clk) begin
        sc <= {sc[1:0], fp_clk};
        sd <= {sd[1:0], fp_txd};
        ss <= {ss[1:0], fp_stb};
    end
    wire clk_rise = sc[1] & ~sc[2];
    wire stb_rise = ss[1] & ~ss[2];
    reg [5:0]  nbits;
    reg [7:0]  byte_sr;
    reg [31:0] sr;
    always @(posedge clk) begin
        word_v <= 1'b0;
        if (rst) begin
            nbits <= 0; frames <= 0; bad_frames <= 0; word <= 0;
        end else if (stb_rise) begin
            if (nbits == 6'd32) begin word <= sr; word_v <= 1'b1; frames <= frames + 1'b1; end
            else bad_frames <= bad_frames + 1'b1;
            nbits <= 0;
        end else if (clk_rise && !ss[1]) begin
            byte_sr <= {sd[1], byte_sr[7:1]};
            if (nbits[2:0] == 3'd7) sr <= {sr[23:0], sd[1], byte_sr[7:1]};
            if (nbits != 6'd63) nbits <= nbits + 1'b1;
        end
    end
endmodule
