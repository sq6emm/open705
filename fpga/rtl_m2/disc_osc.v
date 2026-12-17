// M2 discovery: the Cyclone 10 LP internal oscillator (WYSIWYG atom cyclone10lp_oscillator, the
// one the CRC/remote-update logic uses; about 80 MHz, not a specified frequency). It only feeds the
// level/pair correlator and is itself counted as channel 61, so its frequency is measured, not
// assumed. The edge counters and the SPI read-out do not use it.
// Simulation: 80 MHz by default; +osc_dead keeps it low (to prove nothing else depends on it),
// +osc_hp_ps=<n> sets the half period.
`timescale 1ns/1ps
module disc_osc (output wire clk);
`ifdef IC705_SYNTH
    cyclone10lp_oscillator u_int_osc (.oscena(1'b1), .clkout(clk));
`else
    reg c = 1'b0;
    integer hp_ps = 6250;
    reg dead = 1'b0;
    initial begin
        if ($test$plusargs("osc_dead")) dead = 1'b1;
        if ($value$plusargs("osc_hp_ps=%d", hp_ps)) begin end
        if (!dead) forever #(hp_ps / 1000.0) c = ~c;
    end
    assign clk = c;
`endif
endmodule
