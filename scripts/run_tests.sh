#!/bin/sh
# Full emulation test run (on the remote build host, in the repository, after scripts/build.sh):
#   bootloader: core (SD, log, CMD.TXT, interlocks), start code, USB console, firmware-main, menu, Restore ICOM,
#   blupdate, USB/monitor/GDB, UI probes, screen + touch menu, DSP/FPGA and audio probes.
# Logs go to out/. From the notebook: ./remote.sh scripts/run_tests.sh
set -u
cd "$(dirname "$0")/.." || exit 2
mkdir -p out
rc=0
scripts/dk.sh test-core python3 emu/test_core.py            > out/test_core.log 2>&1 || rc=1
# open705 bootloader: own start code at flash offset 0 (reset vector, register trace vs ICOM's stage, damaged image, installer model)
scripts/dk.sh test-bl   python3 emu/test_bootloader.py      > out/test_bootloader.log 2>&1 || rc=1
scripts/dk.sh test-int  python3 emu/test_integration.py     > out/test_integration.log 2>&1 || rc=1
# firmware-main: package format, install, start, confirmation contract, boot attempts
scripts/dk.sh test-fwm  python3 emu/test_fwm.py             > out/test_fwm.log 2>&1 || rc=1
# POWER key at power-on, the menu by POWER / console / CMD.TXT, LED codes
scripts/dk.sh test-menu python3 emu/test_menu.py            > out/test_menu.log 2>&1 || rc=1
# Restore ICOM (dry run, real run, power cuts, recovery.dat) - several complete 16 MiB restores: slow
scripts/dk.sh test-restore python3 emu/test_restore.py      > out/test_restore.log 2>&1 || rc=1
# blupdate: the bootloader replaces itself (power cuts at every command; the brick window is reported)
scripts/dk.sh test-blupd python3 emu/test_blupdate.py       > out/test_blupdate.log 2>&1 || rc=1
# bootloader 0.3: XIP view after a write (stale read-cache model, flash xipcheck, the 0.2 probe) and the ICOM byte scan
scripts/dk.sh test-xipc python3 emu/test_xipcache.py       > out/test_xipcache.log 2>&1 || rc=1
scripts/dk.sh test-scan python3 -I tools/icom_scan.py --json out/icom_scan_bootloader.json out/open705_bootloader.bin build/boot.sym build/svc.sym build/svc.map > out/test_icomscan.log 2>&1 || rc=1
if [ -f emu/usbmodel/test_usbmon.py ]; then
  scripts/dk.sh test-usb python3 emu/usbmodel/test_usbmon.py > out/test_usbmon.log 2>&1 || rc=1
fi
# the hardware USB acceptance check (tools/hw_usb_check.py) against the emulated radio and against injected defects
if [ -f emu/usbmodel/test_hwcheck.py ]; then
  scripts/dk.sh test-hwcheck python3 emu/usbmodel/test_hwcheck.py > out/test_hwcheck.log 2>&1 || rc=1
fi
# UI probes (display / backlight / front panel) on the UI board models; needs the probes built by scripts/build.sh
if [ -f emu/uimodel/test_ui.py ]; then
  scripts/dk.sh test-ui python3 emu/uimodel/test_ui.py > out/test_ui.log 2>&1 || rc=1
fi
# the bootloader's screen (LCD + backlight): boot screen, menu, touch, frames, exits, fault paths
if [ -f emu/uimodel/test_display.py ]; then
  scripts/dk.sh test-display python3 emu/uimodel/test_display.py > out/test_display.log 2>&1 || rc=1
fi
# FPGA / DSP probes (IC553 check, FPGA configuration, DSP boot) + the stock firmware's own sequences in the same model
if [ -f emu/dspfpga/test_dspfpga.py ]; then
  scripts/dk.sh test-dsp python3 emu/dspfpga/test_dspfpga.py > out/test_dspfpga.log 2>&1 || rc=1
fi
# audio / rx probes (audio_capture, audio_tone, rx_tune) on the SSIF / DMAC / IF-DSP-link models + the stock drivers in the same models
if [ -f emu/audiomodel/test_audio.py ]; then
  scripts/dk.sh test-audio python3 emu/audiomodel/test_audio.py > out/test_audio.log 2>&1 || rc=1
fi
grep -hE "^(PASS|FAIL|TOTAL)" out/test_core.log out/test_bootloader.log out/test_integration.log out/test_fwm.log out/test_menu.log out/test_restore.log out/test_blupdate.log out/test_usbmon.log out/test_hwcheck.log out/test_ui.log out/test_display.log out/test_dspfpga.log out/test_audio.log 2>/dev/null | cut -c1-100
exit $rc
