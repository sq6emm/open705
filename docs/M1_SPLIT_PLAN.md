# M1.2 driver split - boundary (approved 2026-12-10)

Findings (M0 agent): main/diag/m_boot.c (869 lines) is console + CRC allow-lists + no-ICOM refusal + m_boot_fpga_auto/m_boot_dsp_auto;
the hardware lives in one compilation unit main/diag/t_dsp.c (448 lines), which #includes main/probes/dsp_boot/main.c (verified bring-up:
dsp_begin/dsp_end, dsp_fpga, dsp_ifboot, IC553 read; mostly static), main/diag/m_boot_glue.h (763 lines: passive-serial load from RAM with
CRC re-check, SHARC boot from RAM, IC553 read, discovery read-out, A7/A8/A9/AA words), main/diag/m_ifdsp_glue.h (receiver bring-up) and
main/diag/m_audio_glue.h (audio-session bring-up). t_dsp.c tests live in the same unit and call the static helpers.

Boundary:
1. main/drivers/dspfpga.c = t_dsp.c minus tests + m_boot_glue.h + m_ifdsp_glue.h + m_audio_glue.h + #include "../probes/dsp_boot/main.c"
   (FPGA load, IF-DSP boot, bring-up for diag and fw). t_dsp.c tests stay in diag; the helpers they use become non-static via
   main/drivers/dspfpga.h. main/probes/ is not edited.
2. m_boot.c split: CRC check + allow-list lookup function -> drv (fw keeps its own embedded-image list OWN18 047e888d, 24B a1f782b1);
   console, file handling, ICOM allow-list stay in diag; the no-ICOM rule becomes one drv function, ICOM_CODE only in the emulation build.
3. m_ifdsp.c (1305 lines) -> main/drivers/ifdsp.c: word link, hold, PLL-lock wait, status poll, scope frame reader, frame-announce/word-resend,
   7E 00 capability query. Mode/filter/AGC policy and the `ifdsp` console stay in diag.

Proof: diag + sub + diag-ship suites green on ship and emulation builds; test_ship (no-ICOM) holds; m_radio word_resend unchanged;
disassembly of bit-banged loops (mb_dclk_byte, mb_fpga_ram, SHARC boot loop) compared old vs new ship build before any radio check.
