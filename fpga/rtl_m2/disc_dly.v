// M2 discovery: a fixed delay of a few ns (a chain of logic cells) for the second sampling phase of
// the pair sampler. The value is not calibrated: it only has to move the sampling instant by a
// fraction of the 7.75 ns half period of the ADC's data clock. Simulation: 3.9 ns.
`timescale 1ns/1ps
module disc_dly #(parameter N = 6) (input wire a, output wire y);
`ifdef IC705_SYNTH
    wire [N:0] t /* synthesis keep */;
    assign t[0] = a;
    genvar i;
    generate
        for (i = 0; i < N; i = i + 1) begin : d
            lcell u (.in(t[i]), .out(t[i+1]));
        end
    endgenerate
    assign y = t[N];
`else
    assign #3.9 y = a;
`endif
endmodule
