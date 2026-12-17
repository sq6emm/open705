# Minimal IF-DSP firmware for the IC-705 (ADSP-21478), tools/sharc/sasm.py syntax.
# What the stock main CPU firmware needs from the DSP to boot to the main screen
# (docs/CUSTOM_DSP.md section 5):
#   1. the boot handshake: HSK1 low once the program runs, high again ~0.1 s later;
#   2. the link: the CPU's command words are taken, every 0x80000000 request is answered with a
#      status word (class 1, S-meter 0) under HSK0;
#   3. the version replies to the six identity queries (0xE0): DSP Program 3.06 / FPGA 3.00 /
#      DSP Data 3.00, as the stock firmware expects; the Version screen shows DSP 0.01.
# No audio: the speaker codec is set up but nothing is sent to it (the SPORTs stay off).
# The core timer interrupts every 10 us; the core sleeps in IDLE in between.
# Build: tools/sharc/examples/build.sh  ->  build/dsp_min.ldr (upload it in the live page's
# Firmware panel, IF-DSP row).
.equ HSK1_TICKS, 10000          # 10000 x 10 us = 0.1 s

.vector 4, tmr_isr              # TMZHI: core timer, high priority (pushes ASTAT / MODE1)
.org 0x8C100
.entry start
start:
    CALL board_init
    CALL link_init
    TPERIOD = 2457              # 10 us at 245.76 MHz (the counter reloads from TPERIOD)
    TCOUNT = 2457
    BIT SET MODE2 0x20          # TIMEN
    BIT SET IMASK 0x10          # TMZHI
    BIT SET MODE1 IRPTEN
main:
    IDLE                        # everything happens in the interrupt
    JUMP main

tmr_isr:
    CALL link_poll
    RTI

app_cmd:                        # R3 = command word, R6 = opcode (CMDTAB keeps it): nothing to do
    RTS

.include "ic705_dsp.inc"        # board set-up and the CPU link (code follows here)
