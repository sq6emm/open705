/* open705 product firmware - the FPGA bitstream and the IF-DSP program of this release, built into the image
 * (PRODUCT_FW_PLAN 1.1 main/firmware/images/; manifest: main/firmware/images/MANIFEST, checked at build time by main/firmware/Makefile `imgcheck` and at
 * every RX start by main/firmware/rtcore/images.c against the firmware's own allow-list).
 * M2: TX_BUILD=1 builds in the transmit pair OWN22AT + 25W (20261219v07: the one FPGA image with RDS + wide IQ + the DV boot buffer and the one IF-DSP program with wide.inc + the tone squelch; OWN19T + 25U until 20261218v48; OWN19T from 20261218v33: OWN18T + RDS in WFM, OWN18T until v31; 25U from 20261218v17: the 0x18 codec board variant; 25S 20261217v09 .. 20261218v16; 25Q until 20261217v03; 25O until 20261216v06, 25M until 20261216v04, 25K until 20261216v01, 25I until 20261215v06, 25G until 20261215v05, 25E until 20261215v03, 25C until 20261215v02, 25A until 20261215v01, 23Y until v22, 23W until v21, 23U until v20, 23S until v19, 23Q until v18, 23O until v17, 23K until v15; it receives as OWN18 + 24D: no reload for transmit). */
    .section .rodata.images, "a"
    .balign 4
    .global img_fpga, img_fpga_end, img_dsp, img_dsp_end
img_fpga:
#if TX_BUILD
    .incbin "images/OWN22AT.RBF"                /* 20261219v07: OWN22AT = RDS (OWN19T) + wide IQ (OWN20WT) + the DV boot buffer (OWN21E, words AD / AE) in one image */
#else
    .incbin "images/OWN18.RBF"
#endif
img_fpga_end:
    .balign 4
img_dsp:
#if TX_BUILD
    .incbin "images/O705RX27E.LDR"              /* 20261225 (issue 12): 27E = 27C + CESSB (7E 0E, src/cessb.inc); 20261225 (issue 7): 27C = 27A + the recorder (7E 0C bit 1); 20261219v12: 27A = 25W + src/apath.inc (the CPU audio paths 7E 0C / 7E 0D) */
#else
    .incbin "images/O705RX24D.LDR"
#endif
img_dsp_end:
    .balign 4
    .global img_dvdsp, img_dvdsp_end      /* 20261219v02: the DV-DSP program (rtcore/dvdsp.c), TX_BUILD=1 only (its FPGA OWN21E has the boot buffer) */
img_dvdsp:
#if TX_BUILD
    .incbin "images/O705DV13.BIN"
#endif
img_dvdsp_end:
    .balign 4
