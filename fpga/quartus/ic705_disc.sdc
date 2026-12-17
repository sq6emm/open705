# M2 discovery bitstream: timing constraints.
# sck = the main CPU's DSPCK (bit-banged, well below 1 MHz in practice). 40 ns leaves the
# address -> read mux -> shift register half-cycle path 20 ns.
create_clock -name sck -period 40.000 [get_ports DSPCK]
# Internal oscillator: 80 MHz in Intel's simulation model of the atom (12.5 ns); its real frequency is
# measured on the radio (channel 61). The timing model also carries a 21.23 ns minimum period on
# the atom's own enable register (u_int_osc~OBSERVABLEOSCENAREG); oscena is tied high here, so
# that one report item is not a path of this design.
create_clock -name osc -period 12.500 [get_pins -compatibility_mode {*u_int_osc|clkout}]
# Every other input ball clocks the first stage of its own edge counter (three flip-flops).
# 7.75 ns = twice the 64.512 MHz the fastest expected signal has. The ripple stages behind it are
# clocked by flip-flop outputs and are left unconstrained on purpose (each only toggles itself).
set grp [list -group sck -group osc]
foreach_in_collection p [all_inputs] {
    set n [get_port_info -name $p]
    if {$n ne "DSPCK"} {
        # DSPCS and DSPR come from the same bit-banging CPU as DSPCK
        set per [expr {($n eq "DSPCS" || $n eq "DSPR") ? 40.000 : 7.750}]
        create_clock -name "ck_$n" -period $per $p
        lappend grp -group "ck_$n"
    }
}
# The pair sampler (s_r / s_f: channel A latched by the edges of channel B, both through the
# channel multiplexers) is asynchronous by design: its sampling instant is not a timing
# requirement. A clock defined on the sampler's clock node stops the 60 ball clocks from being
# traced through the channel multiplexer (their pulse width behind 12 ns of multiplexer is not
# a requirement either); the data paths are cut.
create_clock -name smp -period 15.500 [get_pins -compatibility_mode {*u_core|b_smp|combout}]
lappend grp -group smp
derive_clock_uncertainty
# All of them are unrelated: the gate / clear / select crossings are synchronised or static.
eval set_clock_groups -asynchronous $grp
set_false_path -to   [get_registers {*u_core|s_r *u_core|s_f}]
set_false_path -from [get_registers {*u_core|s_r *u_core|s_f}]
# FRM is sampled by a bit-banging master half a clock (>= 500 ns) after it changes.
set_false_path -to [get_ports FRM]
