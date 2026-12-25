#!/bin/sh
# Run every emulation suite of the tree, independent suites in parallel, each in its own --rm container.
#   scripts/test_all.sh                  everything (after scripts/build_all.sh)
#   scripts/test_all.sh boot|diag|sub    one group (several may be given)
#   scripts/test_all.sh diag-m_bt ...    single suites by name (names as printed in the summary)
#   JOBS=8 scripts/test_all.sh           containers at a time (default 12)
# Logs: out/test_all/<suite>.log (TEST_ALL_LOG=<dir> for another place, e.g. when another run is busy in
# out/test_all); one summary line per suite; exit code 0 = every suite passed.
# Groups: boot = bootloader 0.3 (15 suites: the ones of scripts/run_tests.sh + XIP cache model + ICOM byte scan), diag = diagnostics 0.7 (21 suites,
# emu/diag/), sub = sub-CPU firmware 2.10 (9 suites, sub/emu/) + the embedded-image check, rel = the release
# packages (emu/test_release.py; needs tools/build_release.sh; not default) + rel-policy (installer decisions, host gcc:13, ASan fuzz), fw = product firmware
# (main/firmware/, emu/fw/: fw-boot, fw-api, fw-rx, fw-noicom, fw-settings, fw-console, fw-ui (pixel goldens emu/fw/golden/), fw-input, ..., fw-fdv (FreeDV, docs/FREEDV.md), fw-mod (loadable modules, docs/MODULES.md); needs scripts/build_fw.sh; not part of the default set until the product is released).
cd "$(dirname "$0")/.." || exit 2
SELF="$PWD/scripts/$(basename "$0")"
L="${TEST_ALL_LOG:-out/test_all}"

suites() {      # name | command
cat <<'EOF'
boot-core|scripts/dk.sh t-boot-core python3 -u emu/test_core.py
boot-bootloader|scripts/dk.sh t-boot-bootloader python3 -u emu/test_bootloader.py
boot-integration|scripts/dk.sh t-boot-integration python3 -u emu/test_integration.py
boot-fwm|scripts/dk.sh t-boot-fwm python3 -u emu/test_fwm.py
boot-menu|scripts/dk.sh t-boot-menu python3 -u emu/test_menu.py
boot-restore|scripts/dk.sh t-boot-restore python3 -u emu/test_restore.py
boot-blupdate|scripts/dk.sh t-boot-blupdate python3 -u emu/test_blupdate.py
boot-usbmon|scripts/dk.sh t-boot-usbmon python3 -u emu/usbmodel/test_usbmon.py
boot-hwcheck|scripts/dk.sh t-boot-hwcheck python3 -u emu/usbmodel/test_hwcheck.py
boot-ui|scripts/dk.sh t-boot-ui python3 -u emu/uimodel/test_ui.py
boot-display|scripts/dk.sh t-boot-display python3 -u emu/uimodel/test_display.py
boot-dspfpga|scripts/dk.sh t-boot-dspfpga python3 -u emu/dspfpga/test_dspfpga.py
boot-audio|scripts/dk.sh t-boot-audio python3 -u emu/audiomodel/test_audio.py
boot-xipcache|scripts/dk.sh t-boot-xipcache python3 -u emu/test_xipcache.py
boot-icomscan|scripts/dk.sh t-boot-icomscan python3 -I tools/icom_scan.py --json out/icom_scan_bootloader.json out/open705_bootloader.bin build/boot.sym build/svc.sym build/svc.map
diag-diag|scripts/dk.sh t-diag-diag python3 -u emu/diag/test_diag.py
diag-dsp|scripts/dk.sh t-diag-dsp python3 -u emu/diag/test_dsp.py
diag-rf|scripts/dk.sh t-diag-rf python3 -u emu/diag/test_rf.py
diag-i2c|scripts/dk.sh t-diag-i2c python3 -u emu/diag/test_i2c.py
diag-subdiag|scripts/dk.sh t-diag-subdiag python3 -u emu/diag/test_subdiag.py
diag-qemu_defaults|scripts/dk.sh t-diag-qemu_defaults python3 -u emu/diag/test_qemu_defaults.py
diag-m_bt|scripts/dk.sh t-diag-m_bt python3 -u emu/diag/test_m_bt.py
diag-m_dvdsp|scripts/dk.sh t-diag-m_dvdsp python3 -u emu/diag/test_m_dvdsp.py
diag-m_ifdsp|scripts/dk.sh t-diag-m_ifdsp python3 -u emu/diag/test_m_ifdsp.py
diag-m_wlan|scripts/dk.sh t-diag-m_wlan python3 -u emu/diag/test_m_wlan.py
diag-m_gps|scripts/dk.sh t-diag-m_gps python3 -u emu/diag/test_m_gps.py
diag-m_ntp|scripts/dk.sh t-diag-m_ntp python3 -u emu/diag/test_m_ntp.py
diag-m_power|scripts/dk.sh t-diag-m_power python3 -u emu/diag/test_m_power.py
diag-m_tx|scripts/dk.sh t-diag-m_tx python3 -u emu/diag/test_m_tx.py
diag-m_audio|scripts/dk.sh t-diag-m_audio python3 -u emu/diag/test_m_audio.py
diag-m_rxtx|scripts/dk.sh t-diag-m_rxtx python3 -u emu/diag/test_m_rxtx.py
diag-m_txmod|scripts/dk.sh t-diag-m_txmod python3 -u emu/diag/test_m_txmod.py
diag-m_lftime|scripts/dk.sh t-diag-m_lftime python3 -u emu/diag/test_m_lftime.py
diag-m_shot|scripts/dk.sh t-diag-m_shot python3 -u emu/diag/test_m_shot.py
diag-m_boot|scripts/dk.sh t-diag-m_boot python3 -u emu/diag/test_m_boot.py
diag-m_radio|scripts/dk.sh t-diag-m_radio python3 -u emu/diag/test_m_radio.py
diag-ship|scripts/dk.sh t-diag-ship python3 -u emu/diag/test_ship.py
sub-boot|sub/dk.sh t-sub-boot sh -c "cd emu && python3 -u -m unittest test_boot"
sub-stub|sub/dk.sh t-sub-stub sh -c "cd emu && python3 -u -m unittest test_stub"
sub-diagfw|sub/dk.sh t-sub-diagfw sh -c "cd emu && python3 -u -m unittest test_diagfw"
sub-operate|sub/dk.sh t-sub-operate sh -c "cd emu && python3 -u -m unittest test_operate"
sub-stock_compare|sub/dk.sh t-sub-stock_compare sh -c "cd emu && python3 -u -m unittest test_stock_compare"
sub-subprog|sub/dk.sh t-sub-subprog sh -c "cd emu && python3 -u -m unittest test_subprog"
sub-update_cycle|sub/dk.sh t-sub-update_cycle sh -c "cd emu && python3 -u -m unittest test_update_cycle"
sub-tools|sub/dk.sh t-sub-tools sh -c "cd emu && python3 -u -m unittest test_tools"
sub-safety|sub/dk.sh t-sub-safety sh -c "cd emu && python3 -u -m unittest test_safety"
fw-boot|scripts/dk.sh t-fw-boot python3 -u emu/fw/test_fw_boot.py
fw-rigtime|scripts/dk.sh t-fw-rigtime python3 -u emu/fw/test_fw_rigtime.py
fw-splash|scripts/dk.sh t-fw-splash python3 -u emu/splash/test_splash.py
fw-api|scripts/dk.sh t-fw-api python3 -u emu/fw/test_fw_api.py
fw-rx|scripts/dk.sh t-fw-rx python3 -u emu/fw/test_fw_rx.py
fw-noicom|scripts/dk.sh t-fw-noicom python3 -u emu/fw/test_fw_noicom.py
fw-settings|scripts/dk.sh t-fw-settings python3 -u emu/fw/test_fw_settings.py
fw-console|scripts/dk.sh t-fw-console python3 -u emu/fw/test_fw_console.py
fw-ui|scripts/dk.sh t-fw-ui python3 -u emu/fw/test_fw_ui.py
fw-input|scripts/dk.sh t-fw-input python3 -u emu/fw/test_fw_input.py
fw-power|scripts/dk.sh t-fw-power python3 -u emu/fw/test_fw_power.py
fw-state|scripts/dk.sh t-fw-state python3 -u emu/fw/test_fw_state.py
fw-tx|scripts/dk.sh t-fw-tx python3 -u emu/fw/test_fw_tx.py
fw-usb2|scripts/dk.sh t-fw-usb2 python3 -u emu/fw/test_fw_usb2.py
fw-civ|scripts/dk.sh t-fw-civ python3 -u emu/fw/test_fw_civ.py
fw-ext|scripts/dk.sh t-fw-ext python3 -u emu/fw/test_fw_ext.py
fw-fm|scripts/dk.sh t-fw-fm python3 -u emu/fw/test_fw_fm.py
fw-wlan|scripts/dk.sh t-fw-wlan python3 -u emu/fw/test_fw_wlan.py
fw-ota|scripts/dk.sh t-fw-ota python3 -u emu/fw/test_fw_ota.py
fw-bt|scripts/dk.sh t-fw-bt python3 -u emu/fw/test_fw_bt.py
fw-apath|scripts/dk.sh t-fw-apath python3 -u emu/fw/test_fw_apath.py
fw-datv|main/datv/video_tools/streams.sh && scripts/dk.sh t-fw-datv python3 -u emu/fw/test_fw_datv.py
fw-rds|scripts/dk.sh t-fw-rds python3 -u emu/fw/test_fw_rds.py
fw-platform|scripts/dk.sh t-fw-platform python3 -u emu/fw/test_fw_platform.py
fw-time|scripts/dk.sh t-fw-time python3 -u emu/fw/test_fw_time.py
fw-motion|scripts/dk.sh t-fw-motion python3 -u emu/fw/test_fw_motion.py
fw-gnss|scripts/dk.sh t-fw-gnss python3 -u emu/fw/test_fw_gnss.py
fw-iq|scripts/dk.sh t-fw-iq python3 -u emu/fw/test_fw_iq.py
fw-iqw|scripts/dk.sh t-fw-iqw python3 -u emu/fw/test_fw_iqw.py
fw-digi|scripts/dk.sh t-fw-digi python3 -u emu/fw/test_fw_digi.py
fw-dec|scripts/dk.sh t-fw-dec python3 -u emu/fw/test_fw_dec.py
fw-dvdsp|scripts/dk.sh t-fw-dvdsp python3 -u emu/fw/test_fw_dvdsp.py
fw-dvsim|scripts/dk.sh t-fw-dvsim python3 -u emu/dvdsp/test_dvdsp_sim.py
fw-dechost|docker run --rm --name o705-dechost-t --label owner=claude --user "$(id -u):$(id -g)" -e HOME=/tmp -v "$PWD:/work" -w /work gcc:13 sh main/firmware/dg/test/run.sh
fw-fdv|scripts/dk.sh t-fw-fdv python3 -u emu/fw/test_fw_fdv.py
fw-mod|scripts/dk.sh t-fw-mod python3 -u emu/fw/test_fw_mod.py
fw-dec3|scripts/dk.sh t-fw-dec3 python3 -u emu/fw/test_fw_dec3.py
fw-jtty|scripts/dk.sh t-fw-jtty python3 -u emu/fw/test_fw_jtty.py
fw-mic|scripts/dk.sh t-fw-mic python3 -u emu/fw/test_fw_mic.py
fw-aprs|scripts/dk.sh t-fw-aprs python3 -u emu/fw/test_fw_aprs.py
fw-aprs-host|sh emu/fw/aprs_host/run.sh host
fw-aprs-ref|APRS_OUT=out/aprs_ref sh emu/fw/aprs_host/run.sh host >/dev/null && APRS_OUT=out/aprs_ref sh emu/fw/aprs_host/run.sh ref
rel-check|scripts/dk.sh t-rel-check python3 -u emu/test_release.py
rel-regions|scripts/dk.sh t-rel-regions python3 -u emu/test_regions.py
rel-twostep|sh scripts/run_qemu_twostep.sh
rel-policy|docker run --rm --name o705-inst-t-rel-policy --label owner=claude --user "$(id -u):$(id -g)" -e HOME=/tmp -v "$PWD:/work" -w /work gcc:13 sh emu/inst/run_policy.sh
EOF
}

if [ "${1:-}" = "--one" ]; then         # internal: run one suite, write its log + result file
    name="$2"; cmd=$(suites | grep "^$name|" | cut -d'|' -f2-)
    t0=$(date +%s)
    sh -c "$cmd" > "$L/$name.log" 2>&1; rc=$?
    echo "$rc $(( $(date +%s) - t0 ))" > "$L/$name.rc"
    exit 0
fi

# which suites
[ $# -eq 0 ] && set -- boot diag sub
SEL=""
for a in "$@"; do
    case "$a" in
        boot|diag|sub|fw|rel) SEL="$SEL $(suites | cut -d'|' -f1 | grep "^$a-")" ;;
        *) suites | grep -q "^$a|" || { echo "unknown suite or group: $a"; exit 2; }; SEL="$SEL $a" ;;
    esac
done
SEL=$(printf '%s\n' $SEL | awk '!s[$0]++')            # each suite once
NEED="out/open705_bootloader.bin build/svc.sym out/open705_diag.fwm build/diag/diag.sym"
case " $(echo $SEL)" in *" fw-"*) NEED="$NEED out/open705_fw.fwm build/fw/fw.sym out/open705_fw_eepw.fwm build/fw_eepw/fw.sym" ;; esac      # fw: scripts/build_fw.sh
for f in $NEED; do
    [ -f "$f" ] || { echo "$f missing: run scripts/build_all.sh first"; exit 2; }
done
mkdir -p "$L"
rc=0

# ---- before the fan-out (things several suites would otherwise do at the same moment)
case " $(echo $SEL)" in *" sub-"*)              # sub-CPU build is current + the image embedded in the diagnostics is that build
    if tools/sync_sub_image.sh > "$L/sub-image-sync.log" 2>&1; then echo "PASS sub-image-sync      $(grep '^TOTAL' "$L/sub-image-sync.log")"
    else echo "FAIL sub-image-sync      see $L/sub-image-sync.log"; rc=1; fi ;;
esac
# the decoded stock main program is cached in build/ by the first suite that needs it: make it once here
scripts/dk.sh t-prep python3 -c "import sys; sys.path[:0] = ['emu', 'tools']; from audiomodel.stockrun import stock_main; stock_main()" > "$L/prep.log" 2>&1 \
    || { echo "FAIL prep (stock main cache), see $L/prep.log"; rc=1; }
[ -x build/diag_lftime_ref/ecz_sim_ref ] || echo "note: build/diag_lftime_ref incomplete - the host_* / ref_* tests of diag-m_lftime will be SKIPPED (emu/diag/m_lftime_ref/build.sh)"
[ -x build/m_dvdsp_ref/c55link ] || echo "note: build/m_dvdsp_ref/c55link missing - the 6 ref_* tests of diag-m_dvdsp will be SKIPPED (emu/diag/m_dvdsp_ref/build.sh)"

# ---- fan-out
for n in $SEL; do rm -f "$L/$n.rc"; done
echo $SEL | tr ' ' '\n' | xargs -P "${JOBS:-12}" -I{} sh "$SELF" --one {}

# ---- summary
for n in $SEL; do
    set -- $(cat "$L/$n.rc" 2>/dev/null || echo "99 0")
    sum=$(grep -aE "^TOTAL|^==== |^Ran [0-9]+ tests? |^OK|^FAILED" "$L/$n.log" | tr '\n' ' ' | cut -c1-110)
    if [ "$1" = 0 ]; then st=PASS; else st=FAIL; rc=1; fi
    printf "%s %-20s %4ss  %s\n" "$st" "$n" "$2" "$sum"
done
exit $rc
