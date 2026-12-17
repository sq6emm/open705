# Stand-in when the g21k compiler is not available (cc/ccbuild.sh): same entry labels, no C.
# recalc_c falls back to the assembly version, so even a wrongly selected C_RECALC = 1 is functional.
cc_init:
    RTS
recalc_c:
    JUMP recalc_asm
