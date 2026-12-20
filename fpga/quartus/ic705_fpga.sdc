# IC521 timing constraints.
# clk_sys: T9, 64.512 MHz from the TCXO through IC412 [C freq].
create_clock -name clk64 -period 15.500 [get_ports CLK64]
# AD9266 DCO: same frequency, unknown phase -> asynchronous to clk64 (gray FIFO in adc_capture.v).
create_clock -name adc_dco -period 15.500 [get_ports ADC_DCO]
# MCLK = clk64 x 4 / 21 = 12.288 MHz from the PLL (mclk_gen.v); it only drives the MCLK pin.
derive_pll_clocks
derive_clock_uncertainty

# ADC data: DDR, EDGE-aligned (corrected 2026-12-08). ICOM's DSP writes AD9266 register 0x17 = 00
# (no DCO delay; dsp/CONVERTERS.md 8.3), so the data change on the DCO edges: tSKEW -0.53..+0.72 ns
# (AD9266 Table 4) plus +-0.5 ns board. Launch = a virtual copy of the DCO at the pin. Each register
# samples the half launched at the OPPOSITE edge before it: rise -> fall (r_neg) and fall -> rise
# (r_pos), setup only; the hold check is against the transition at the capture edge itself
# (rise -> rise, fall -> fall, relation 0): data must reach the register >= 1.0 ns after the clock.
# The fitter therefore places the sampling instant inside each half, for all eight pins alike.
# Which half is the odd one: pair mode (A8 bits 9..8).
# The old model used -waveform {-3.875 3.875}, which Quartus rejects ("Invalid waveform definition",
# Warning 332049): adc_virt was never created and ADC_D / ADC_OR were UNCONSTRAINED in every build up
# to 4a943104 ("Unconstrained Input Ports"). That build's STA under this model: r_pos (I/O register,
# FAST_INPUT_REGISTER) sampled 0.1..0.2 ns after the transition, i.e. ON it; r_neg ~4 ns before.
create_clock -name adc_virt -period 15.500 -waveform {0.000 7.750}
set_clock_groups -asynchronous -group {clk64} -group {adc_dco adc_virt}
set_input_delay -clock adc_virt -max  1.2 [get_ports {ADC_D[*] ADC_OR}]
set_input_delay -clock adc_virt -min -1.0 [get_ports {ADC_D[*] ADC_OR}]
set_input_delay -clock adc_virt -clock_fall -max  1.2 [get_ports {ADC_D[*]}] -add_delay
set_input_delay -clock adc_virt -clock_fall -min -1.0 [get_ports {ADC_D[*]}] -add_delay
set_false_path -setup -rise_from [get_clocks adc_virt] -rise_to [get_clocks adc_dco]
set_false_path -setup -fall_from [get_clocks adc_virt] -fall_to [get_clocks adc_dco]
set_false_path -hold  -rise_from [get_clocks adc_virt] -fall_to [get_clocks adc_dco]
set_false_path -hold  -fall_from [get_clocks adc_virt] -rise_to [get_clocks adc_dco]

# AD9706 data: latched on the rising edge of DACCLK, which is the TCXO through IC413 (a sibling of
# the IC412 that clocks us): tS 1.6 ns, tH 0.6 ns over -40 .. +85 C (AD9704/05/06/07 Rev. F,
# Table 3, 3.3 V; Rev. 0 as recalled earlier said 1.3 / 0.7: the hold figure is kept at 0.7);
# +-0.5 ns board/buffer skew [G].
set_output_delay -clock clk64 -max  2.1 [get_ports {DAC_D[*]}]
set_output_delay -clock clk64 -min -1.2 [get_ports {DAC_D[*]}]

# Slow or self-timed interfaces (all re-synchronised or sampled by counters in clk64; their own
# clocks are <= 12.3 MHz outputs generated from registers or the PLL). The SPI routing in
# boot_ctrl.v is combinational pad to pad (a pass-through, as on the board):
set_false_path -from [get_ports {FP_* DSPCS DSPCK DSPR PSVS HSK0 DFX_TXIF RBT_* SCS_ADC ADC_SDIO ADC_SCLK ADC_CSB ADC_N1}]
set_false_path -to   [get_ports {MCLK BCLK FRM DFR_* DCCLK* AMS HF_FILS NASBS RBT_* ADC_CSB ADC_SCLK ADC_SDIO ADC_N1 ADC_OR}]

# Debug read-out (dbg_port.v, 2026-12-08): a small SPI slave clocked by the CPU's DSPCK itself (as the
# M2 read-out was), bit-banged far below 1 MHz; asynchronous to everything else. Its data come from
# clk64 registers taken at the start of each word (a counter may tear: read twice); FRM is sampled by
# the CPU half a DSPCK period after it changes.
create_clock -name dspck -period 100.000 [get_ports DSPCK]
set_clock_groups -asynchronous -group {dspck} -group {clk64} -group {adc_dco adc_virt}
# MCLK (PLL output) counted in clk64 through a 3-stage synchroniser: the first stage is asynchronous
set_false_path -to [get_registers {*u_core|mck_s[0]}]
# DV-DSP boot buffer (dvboot.v, OWN21D, 2026-12-19): an SPI flash model clocked by the C5517's boot SPI clock RBT_CK_DV
# itself (< 10 MHz in boot mode 0110, sprs727 Table 6-33; 20 MHz here for margin and FAST READ); rising and falling edges
# are used (address / fetch on the rising, MISO shift register on the falling edge). Asynchronous to everything else: the
# CPU-side write port (clk64) is idle while the buffer serves (writes are ignored then).
create_clock -name rbt_ck_dv -period 50.000 [get_ports RBT_CK_DV]
set_clock_groups -asynchronous -group {rbt_ck_dv} -group {dspck} -group {clk64} -group {adc_dco adc_virt}
