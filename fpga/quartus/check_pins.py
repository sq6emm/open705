#!/usr/bin/env python3
"""Pin-direction check of the M2 discovery fit. Fails the build (exit 1, no "PINCHECK PASS" line)
if the fitted design could drive anything but FRM, or if one of the 27 hidden balls is not a plain
input, or if a weak pull-up sits on a net with a board pull-down (DCCLK1/2, NASBS, AMS).

  python3 quartus/check_pins.py <output_files dir> <ic705_disc.qsf>
  python3 quartus/check_pins.py --selftest <output_files dir> <ic705_disc.qsf>

Configuration-pin check of the FULL design's fit (quartus/build.sh): passive serial, DCLK (H1 =
RBT_CK) and DATA0 (H2 = RBT_DI) not driven after configuration, the other dual-purpose
configuration balls as intended, no non-user output but TDO. It also checks statically that no
DC-DC sync output (DCCLK1_P/N, DCCLK2_P/N) can leave the sync range of a converter on its net
(sync_static(): data-sheet ranges against rtl/ic705_params.vh and the structure of the RTL). It
does NOT make the full design safe to load (its hidden-ball assignments are guesses).

  python3 quartus/check_pins.py --full <output_files dir> <ic705_fpga.qsf>
  python3 quartus/check_pins.py --full-selftest <output_files dir> <ic705_fpga.qsf>

Sources: the fitter's pin-out file (.pin: what every ball of the package is), the fit report
(Input / Output / Bidir pin tables, Fitter Device Options) and the .qsf. The expected state of
every ball comes from model/m2_map.py.
"""
import os
import re
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'model'))
import m2_map as M  # noqa: E402

FAILS = []
N = [0]


def chk(ok, what):
    N[0] += 1
    if not ok:
        FAILS.append(what)
        print('FAIL', what)


def read_pin(path):
    rows = {}
    for ln in open(path):
        f = [x.strip() for x in ln.split(':')]
        if len(f) >= 7 and not ln.lstrip().startswith('--') and re.match(r'^[A-T]\d+$', f[1]):
            rows[f[1]] = dict(name=f[0], dir=f[2], std=f[3], bank=f[5], user=f[6])
    return rows


def table(rpt, title):
    """rows of a '; title ;' table of a Quartus report as dicts (empty list if absent)"""
    out, i = [], 0
    while i < len(rpt):
        if rpt[i].startswith('; ' + title + ' '):
            hdr = [x.strip() for x in rpt[i + 2].strip().strip(';').split(';')]
            i += 4
            while i < len(rpt) and rpt[i].startswith(';'):
                v = [x.strip() for x in rpt[i].strip().strip(';').split(';')]
                out.append(dict(zip(hdr, v)))
                i += 1
            return out
        i += 1
    return out


# names a ball may have in the .pin file without being a user pin of this design
PASSIVE = re.compile(r'^(RESERVED_INPUT|GND\+|GND|GNDA\d*|VCCINT|VCCIO\d+|VCCA\d*|VCCD_PLL\d*|nSTATUS|CONF_DONE|'
                     r'nCONFIG|nCE|MSEL\d|TCK|TMS|TDI|TDO|~ALTERA_DCLK~ / RESERVED_INPUT|'
                     r'~ALTERA_(DATA0|ASDO_DATA1|FLASH_nCE_nCSO)~ / RESERVED_INPUT(_WITH_WEAK_PULLUP)?)$')


def selftest(odir, qsf_path):
    """Damage copies of the fitter's files in ways a wrong build would look like; every one must
    make the check fail. Guards against a check that passes by not looking."""
    import shutil
    import subprocess
    import tempfile
    muts = [
        ('hidden ball T9 is an output', 'pin', r'^(HB_T9 +: T9 +: )input ', r'\1output'),
        ('hidden ball J1 has a weak pull-up', 'rpt', r'^(; HB_J1 .*; no +; )Off( +; 1\.8 V)', r'\1On \2'),
        ('hidden ball N1 has a weak pull-up', 'rpt', r'^(; HB_N1 .*; no +; )Off( +; 1\.8 V)', r'\1On \2'),
        ('hidden ball N1 is not assigned (unused)', 'pin', r'^HB_N1( +: N1 +: )input ', r'RESERVED_INPUT\1      '),
        ('DCCLK2_N has a weak pull-up (board pull-down)', 'rpt', r'^(; DCCLK2_N .*; no +; )Off( +; 3\.3-V)', r'\1On \2'),
        ('NASBS has a weak pull-up (board pull-down)', 'rpt', r'^(; NASBS .*; no +; )Off( +; 3\.3-V)', r'\1On \2'),
        ('AMS has a weak pull-up (20k to ground in Q1056)', 'rpt', r'^(; AMS .*; no +; )Off( +; 3\.3-V)', r'\1On \2'),
        ('MCLK lost its weak pull-up', 'rpt', r'^(; MCLK .*; no +; )On ( +; 3\.3-V)', r'\1Off\2'),
        ('unused ball B1 has a weak pull-up', 'pin', r'^RESERVED_INPUT( +: B1 )', r'RESERVED_INPUT_WITH_WEAK_PULLUP\1'),
        ('unused ball F16 drives (nCEO)', 'pin', r'^RESERVED_INPUT( +: F16 +: ) {6}', r'~ALTERA_nCEO~\1output'),
        ('configuration scheme active serial', 'rpt', r'^(; Configuration scheme +; )Passive Serial', r'\1Active Serial '),
        ('DCLK driving ground', 'rpt', r'^(; DCLK +; )As input tri-stated', r'\1As output driving ground'),
        ('MCLK is a second output', 'rpt', r'^(; FRM)( +; A3 .*)$', r'\1\2\n; MCLK\2'),
        ('FRM without tri-state', 'rpt', r'^(; FRM +; A3 (?:[^;]*;){11} )yes', r'\1no '),
        ('named ball DCCLK2_N is bidirectional', 'pin', r'^(DCCLK2_N +: E8 +: )input ', r'\1bidir '),
    ]
    bad = []
    # a mutation only counts if the undamaged reports pass: otherwise every damage looks "detected"
    r = subprocess.run([sys.executable, os.path.abspath(__file__), odir, qsf_path], stdout=subprocess.PIPE, text=True)
    if r.returncode != 0 or 'PINCHECK PASS' not in r.stdout:
        print('  MISSED   baseline: the undamaged reports do not pass, the self-test proves nothing')
        bad.append('baseline')
    for what, which, pat, rep in muts:
        d = tempfile.mkdtemp()
        try:
            for f in ('ic705_disc.pin', 'ic705_disc.fit.rpt'):
                shutil.copy(os.path.join(odir, f), d)
            f = os.path.join(d, 'ic705_disc.pin' if which == 'pin' else 'ic705_disc.fit.rpt')
            t = open(f, encoding='latin-1').read()
            t2, n = re.subn(pat, rep, t, count=1, flags=re.M)
            open(f, 'w', encoding='latin-1').write(t2)
            r = subprocess.run([sys.executable, os.path.abspath(__file__), d, qsf_path], stdout=subprocess.PIPE, text=True)
            ok = n == 1 and r.returncode == 1 and 'PINCHECK PASS' not in r.stdout and 'PINCHECK FAIL' in r.stdout   # a crash is not a detection
            print('  %-8s %s' % ('detected' if ok else 'MISSED', what))
            if not ok:
                bad.append(what)
        finally:
            shutil.rmtree(d)
    print('PINCHECK SELFTEST %s: %d of %d damaged reports rejected' % ('FAIL' if bad else 'PASS', len(muts) - len([b for b in bad if b != 'baseline']), len(muts)))
    return 1 if bad else 0


# ---------------------------------------------------------------------------- full design
# Dual-purpose configuration balls of the 10CL025 U256 and what the board has on them (SM p.83:
# bank 1 p83 735 150 230 135, bank 6 p83 515 640 220 125, bank 8 p83 735 465 230 150).
#   ball: (pin function, expected name in the .pin file (regex), expected direction or None)
FULL_CFG = {
    'H1': ('DCLK = RBT_CK', r'~ALTERA_DCLK~ / RESERVED_INPUT(_WITH_WEAK_PULLUP)?', 'input'),
    'H2': ('DATA0 = RBT_DI', r'~ALTERA_DATA0~ / RESERVED_INPUT(_WITH_WEAK_PULLUP)?', 'input'),
    'C1': ('DATA1/ASDO, not connected', r'~ALTERA_ASDO_DATA1~ / RESERVED_INPUT(_WITH_WEAK_PULLUP)?', 'input'),
    'D2': ('FLASH_nCE/nCSO, not connected', r'~ALTERA_FLASH_nCE_nCSO~ / RESERVED_INPUT(_WITH_WEAK_PULLUP)?', 'input'),
    'F16': ('nCEO, not connected', r'RESERVED_INPUT(_WITH_WEAK_PULLUP)?', ''),
    'F15': ('CLKUSR, not connected', r'RESERVED_INPUT(_WITH_WEAK_PULLUP)?', ''),
    'G15': ('CRC_ERROR, not connected', r'RESERVED_INPUT(_WITH_WEAK_PULLUP)?', ''),
    'E7': ('DATA5, not connected', r'RESERVED_INPUT(_WITH_WEAK_PULLUP)?', ''),
    'E6': ('DATA6, not connected', r'RESERVED_INPUT(_WITH_WEAK_PULLUP)?', ''),
    'G16': ('INIT_DONE = NASBS (user output, INIT_DONE option off)', r'NASBS', 'output'),
    'E8': ('DATA2 = DCCLK2_N (user output)', r'DCCLK2_N', 'output'),
    'F8': ('DATA3 = DCCLK2_P (user output)', r'DCCLK2_P', 'output'),
    'B7': ('DATA4 = RBT_CS_IF (user bidirectional)', r'RBT_CS_IF', 'bidir'),
    'A5': ('DATA7 = DSPCK (user input)', r'DSPCK', 'input'),
}
FULL_DEV = (('Configuration scheme', 'Passive Serial'), ('DCLK', 'As input tri-stated'),
            ('Data[0]', 'As input tri-stated'), ('Data[1]/ASDO', 'As input tri-stated'),
            ('FLASH_nCE/nCSO', 'As input tri-stated'), ('Enable INIT_DONE output', 'Off'),
            ('Enable device-wide output enable (DEV_OE)', 'Off'), ('Enable device-wide reset (DEV_CLRn)', 'Off'),
            ('Enable user-supplied start-up clock (CLKUSR)', 'Off'), ('Error detection CRC', 'Off'))


# DC-DC converters on the four sync nets. Net -> ball, and per converter: reference, part, sync
# range in Hz, duty range of the external clock, high / low threshold in V, source. Nets and parts
# read on SM p80 40 130 350 380, p80 640 120 300 170, p81 40 100 420 130, p83 50 90 340 150,
# p83 50 440 340 130; numbers from the documents in fpga/docs/datasheets (DATASHEET_CHECK.md 7):
#   tps62110.pdf (SLVS585E) p.7 and 9.3.6; tps62300.pdf (SLVS528E) p.4 / p.5;
#   adp2370_2371_archive.pdf (Rev. E) Table 1, with FSEL = VIN as drawn (R6 / R11 10k to VIN).
SYNC_NETS = {
    'DCCLK1_P': ('B6', [('IC2', 'ADP2370', 0.8e6, 1.6e6, 0.20, 0.55, 1.2, 0.4),
                        ('IC3', 'ADP2370', 0.8e6, 1.6e6, 0.20, 0.55, 1.2, 0.4)]),
    'DCCLK1_N': ('A6', [('IC1', 'TPS62110', 0.8e6, 1.4e6, 0.30, 0.90, 1.5, 0.3)]),
    'DCCLK2_P': ('F8', [('IC41', 'TPS62300', 2.65e6, 3.35e6, 0.20, 0.80, 1.3, 0.4),
                        ('IC201', 'TPS62300', 2.65e6, 3.35e6, 0.20, 0.80, 1.3, 0.4)]),
    'DCCLK2_N': ('E8', [('IC501', 'TPS62300', 2.65e6, 3.35e6, 0.20, 0.80, 1.3, 0.4),
                        ('IC502', 'TPS62300', 2.65e6, 3.35e6, 0.20, 0.80, 1.3, 0.4)]),
}
SYNC_MARGIN = 0.05          # distance kept from each end of a sync range
# 3.3-V LVCMOS output of the FPGA at 2 mA: VOH = VCCIO - 0.2 V, VOL = 0.2 V (Cyclone 10 LP data
# sheet 683251, Table 14); VCCIO 3.3 V - 5 %
FPGA_VOH_MIN, FPGA_VOL_MAX = 3.3 * 0.95 - 0.2, 0.2


def sync_static(qsf):
    """No DC-DC sync output can leave the range of a converter on its net: the divider windows of
    rtl/ic705_params.vh against the data-sheet ranges, and the RTL structure that enforces them."""
    rtl = os.environ.get('IC705_RTL_DIR') or os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'rtl')
    src = {f: open(os.path.join(rtl, f)).read() for f in
           ('ic705_params.vh', 'dcsync.v', 'cmd_snoop.v', 'ic705_core.v', 'ic705_fpga_top.v', 'timing.v')}
    hdr = src['ic705_params.vh']
    par = dict(re.findall(r"^`define\s+(P_DC[12]_N(?:MIN|MAX)|P_FS_HZ)\s+(?:8'd)?(\d+)", hdr, flags=re.M))
    chk(sorted(par) == ['P_DC1_NMAX', 'P_DC1_NMIN', 'P_DC2_NMAX', 'P_DC2_NMIN', 'P_FS_HZ'], 'sync: divider windows and P_FS_HZ are defined in ic705_params.vh (%s)' % sorted(par))
    if len(par) != 5:
        return
    fs = int(par['P_FS_HZ'])
    lines = []
    for net, (ball, convs) in sorted(SYNC_NETS.items()):
        g = net[5]
        lo, hi = int(par['P_DC%s_NMIN' % g]), int(par['P_DC%s_NMAX' % g])
        chk(2 <= lo <= hi <= 255, 'sync %s: divider window %d .. %d is a window' % (net, lo, hi))
        bad = []
        for n in range(max(lo, 1), hi + 1):
            f = fs / n
            duty = (n // 2) / n if net.endswith('_P') else (n - n // 2) / n     # dcsync.v: P high floor(N / 2), N the rest
            for ref, part, fmin, fmax, dmin, dmax, vih, vil in convs:
                if not (fmin * (1 + SYNC_MARGIN) <= f <= fmax * (1 - SYNC_MARGIN) and dmin < duty < dmax):
                    bad.append('N=%d %.4f MHz duty %.3f against %s %s' % (n, f / 1e6, duty, ref, part))
        chk(not bad, 'sync %s: every divider %d .. %d is inside the range of every converter on the net%s' % (net, lo, hi, ': ' + '; '.join(bad[:3]) if bad else ''))
        chk(all(FPGA_VOH_MIN >= c[6] and FPGA_VOL_MAX <= c[7] for c in convs), 'sync %s: 3.3-V LVCMOS levels meet the thresholds of %s' % (net, ' '.join(c[0] for c in convs)))
        chk(('set_location_assignment PIN_%s -to %s\n' % (ball, net)) in qsf
            and ('set_instance_assignment -name IO_STANDARD "3.3-V LVCMOS" -to %s\n' % net) in qsf, 'sync %s: ball %s, 3.3-V LVCMOS in the .qsf' % (net, ball))
        lines.append('  %-8s %-3s %-28s clk / %d .. %d = %.4f .. %.4f MHz' % (
            net, ball, ', '.join('%s %s' % (c[0], c[1]) for c in convs), lo, hi, fs / hi / 1e6, fs / lo / 1e6))
    # structure: the windows are what the RTL enforces, and nothing else can drive the four nets
    nocom = {f: re.sub(r'//[^\n]*', '', s) for f, s in src.items()}
    dc, core, top, snoop = nocom['dcsync.v'], nocom['ic705_core.v'], nocom['ic705_fpga_top.v'], nocom['cmd_snoop.v']
    chk('wire legal = (n >= NMIN) && (n <= NMAX);' in dc and 'wire want  = legal && (mode_p == M_CLK || mode_n == M_CLK);' in dc
        and 'run <= want;' in dc, 'sync: dcsync.v runs a group only with a divider inside its window')
    chk(bool(re.search(r'if \(rst\) begin\s+run <= 1\'b0;', dc)) and bool(re.search(r'if \(rst\) begin\s+out_p <= 1\'b0; out_n <= 1\'b0;', dc)),
        'sync: dcsync.v resets to idle, outputs low')
    chk("else if (!run || cnt == n_act - 8'd1) begin" in dc and dc.count('n_act <= n;') == 1 and dc.count('mp <= mode_p;') == 1,
        'sync: divider and modes are taken over only when idle or at the end of a period')
    for g in '12':
        chk(bool(re.search(r'dcsync_grp #\(\.NMIN\(`P_DC%s_NMIN\), \.NMAX\(`P_DC%s_NMAX\)\) u_g%s \(\s*\.clk\(clk\), \.rst\(rst\), [^;]*'
                           r'\.out_p\(dcclk%s_p\), \.out_n\(dcclk%s_n\)\);' % (g, g, g, g, g), dc)),
            'sync: group %s of dcsync.v uses the window P_DC%s_NMIN .. P_DC%s_NMAX and drives DCCLK%s_P / _N' % (g, g, g, g))
    for net in sorted(SYNC_NETS):
        lc = net.lower()
        chk(len(re.findall(r'\b%s\b' % lc, core)) == 3 and ('output wire        dcclk1_p, output wire dcclk1_n, output wire dcclk2_p, output wire dcclk2_n,' in core)
            and bool(re.search(r'dcsync u_dc \(\.clk\(clk\), \.rst\(rst\), \.cfg\(dc_cfg\),[^;]*\.%s\(%s\)[^;]*;' % (lc, lc), core)),
            'sync %s: in ic705_core.v only the dcsync instance drives it' % net)
        chk(len(re.findall(r'\b%s\b' % net, top)) == 2 and ('.%s(%s)' % (lc, net)) in top, 'sync %s: the pad is the core output, nothing else in the top' % net)
    chk('dcclk' not in nocom['timing.v'].lower(), 'sync: timing.v no longer makes a sync clock')
    # (the debug read-out's one read-only tap {8'd0, dc_cfg} into dbg_port.v, 2026-12-08, is not a use)
    chk(len(re.findall(r'\bdc_cfg\b', core.replace("{8'd0, dc_cfg}", '', 1))) == 4 and snoop.count('dc_cfg <=') == 2 and "dc_cfg <= `P_DC_DEFAULT;" in snoop
        and '`P_DC_OPCODE: dc_cfg <= word[23:0];' in snoop
        and re.search(r"^`define P_DC_DEFAULT +24'h553815\b", src['ic705_params.vh'], re.M) is not None,
        'sync: the configuration comes from the command word only; after reset 55 38 15 (clk / 56, clk / 21, windows 49..76 / 21..23)')
    print('DC-DC sync outputs (static check; power-on state: sync 1.152 / 3.072 MHz, N = complement of P):')
    print('\n'.join(lines))


def full(odir, qsf_path):
    qsf = open(qsf_path).read()
    pin = read_pin(os.path.join(odir, 'ic705_fpga.pin'))
    rptf = os.path.join(odir, 'ic705_fpga.fit.rpt')
    rpt = open(rptf, encoding='latin-1').read().split('\n')
    chk(len(pin) == 256, '.pin lists 256 balls (got %d)' % len(pin))
    rbf = os.path.join(odir, 'ic705_fpga.rbf')
    if os.path.exists(rbf):
        chk(os.path.getmtime(rbf) >= os.path.getmtime(rptf), '.rbf is not older than the fit report')
    chk(os.path.getmtime(rptf) >= os.path.getmtime(qsf_path), 'fit report is not older than the .qsf')
    chk('CYCLONEIII_CONFIGURATION_SCHEME "PASSIVE SERIAL"' in qsf, '.qsf: CYCLONEIII_CONFIGURATION_SCHEME "PASSIVE SERIAL"')
    dev = {r.get('Option'): r.get('Setting') for r in table(rpt, 'Fitter Device Options')}
    for k, want in FULL_DEV:
        chk(dev.get(k) == want, 'device option "%s" = %s (want %s)' % (k, dev.get(k), want))
    for ball, (what, name, want_dir) in sorted(FULL_CFG.items()):
        p = pin.get(ball, {})
        chk(bool(re.match('^(%s)$' % name, p.get('name', ''))) and p.get('dir') == want_dir,
            '%s (%s): "%s", direction "%s" (want %s, "%s")' % (ball, what, p.get('name'), p.get('dir'), name, want_dir))
    drivers = sorted('%s@%s' % (p['name'], b) for b, p in pin.items() if p['dir'] in ('output', 'bidir') and p['user'] != 'Y')
    chk(drivers == ['TDO@J4'], 'non-user output entries in the .pin file: %s (want TDO only)' % drivers)
    alt = sorted('%s@%s' % (p['name'], b) for b, p in pin.items() if '~ALTERA' in p['name'] and p['dir'] != 'input')
    chk(not alt, 'configuration pins that are not inputs: %s' % alt)
    for net, (ball, _) in sorted(SYNC_NETS.items()):
        p = pin.get(ball, {})
        chk(p.get('name') == net and p.get('dir') == 'output' and p.get('std') == '3.3-V LVCMOS', 'sync %s: %s is "%s" %s %s in the fit' % (net, ball, p.get('name'), p.get('dir'), p.get('std')))
    sync_static(qsf)
    print('device options: %s' % '; '.join('%s = %s' % (k, dev.get(k)) for k, _ in FULL_DEV[:5]))
    for ball in ('H1', 'H2', 'C1', 'D2', 'F16'):
        print('  %-3s %-28s "%s" %s' % (ball, FULL_CFG[ball][0], pin.get(ball, {}).get('name'), pin.get(ball, {}).get('dir') or '(not driven)'))
    if FAILS:
        print('PINCHECK-FULL FAIL: %d of %d checks failed' % (len(FAILS), N[0]))
        return 1
    print('PINCHECK-FULL PASS: %d checks (configuration balls only; NOT a release for loading)' % N[0])
    return 0


def full_selftest(odir, qsf_path):
    import shutil
    import subprocess
    import tempfile
    muts = [
        ('configuration scheme active serial', 'rpt', r'^(; Configuration scheme +; )Passive Serial', r'\1Active Serial '),
        ('DCLK driving ground (device option)', 'rpt', r'^(; DCLK +; )As input tri-stated', r'\1As output driving ground'),
        ('H1 (DCLK) is an output', 'pin', r'^~ALTERA_DCLK~ / RESERVED_INPUT\S*( +: H1 +: )input ', r'~ALTERA_DCLK~\1output'),
        ('H2 (DATA0) is a regular I/O', 'pin', r'^~ALTERA_DATA0~ / RESERVED_INPUT\S*( +: H2 +: )input ', r'RBT_DI\1bidir '),
        ('Data[0] unreserved', 'rpt', r'^(; Data\[0\] +; )As input tri-stated', r'\1Unreserved        '),
        ('F16 drives (nCEO)', 'pin', r'^RESERVED_INPUT\S*( +: F16 +: ) {6}', r'~ALTERA_nCEO~\1output'),
        ('INIT_DONE enabled', 'rpt', r'^(; Enable INIT_DONE output +; )Off', r'\1On '),
        ('DCCLK1_N (A6) is not the sync output', 'pin', r'^DCCLK1_N( +: A6 +: )output', r'DCCLK2_N\1output'),
        # the DC-DC sync rule: damaged copies of the RTL
        ('DCCLK1 window reaches 3.072 MHz (the old design)', 'ic705_params.vh', r"^(`define P_DC1_NMIN +8'd)49", r'\g<1>21'),
        ('DCCLK1 window one step too fast for the margin', 'ic705_params.vh', r"^(`define P_DC1_NMIN +8'd)49", r'\g<1>48'),
        ('DCCLK1 window below 0.8 MHz', 'ic705_params.vh', r"^(`define P_DC1_NMAX +8'd)76", r'\g<1>81'),
        ('DCCLK2 window reaches 1 MHz', 'ic705_params.vh', r"^(`define P_DC2_NMAX +8'd)23", r'\g<1>64'),
        ('DCCLK2 window above 3.35 MHz', 'ic705_params.vh', r"^(`define P_DC2_NMIN +8'd)21", r'\g<1>19'),
        ('dcsync accepts any divider', 'dcsync.v', r'wire legal = \(n >= NMIN\) && \(n <= NMAX\);', "wire legal = 1'b1;"),
        ('dcsync takes a new divider in mid period', 'dcsync.v', r"else if \(!run \|\| cnt == n_act - 8'd1\) begin", 'else if (1) begin'),
        ('group 2 uses the DCCLK1 window', 'dcsync.v', r'\.NMIN\(`P_DC2_NMIN\)', '.NMIN(`P_DC1_NMIN)'),
        ('sync configuration after reset not the checked default', 'ic705_params.vh', r"^(`define P_DC_DEFAULT +24'h)553815", r'\g<1>554013'),
        ('BCLK wired to DCCLK1_N in the core', 'ic705_core.v', r'\.dcclk1_n\(dcclk1_n\)', '.dcclk1_n());\n    assign dcclk1_n = bclk_i;\n    wire unused_x = (1'),
        ('timing.v makes a sync clock again', 'timing.v', r'(output reg +frm)\n', r'\1,\n    output reg         dcclk_p\n'),
    ]
    rtl = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'rtl')
    bad = []
    # a mutation only counts if the undamaged reports pass: otherwise every damage looks "detected"
    r = subprocess.run([sys.executable, os.path.abspath(__file__), '--full', odir, qsf_path], stdout=subprocess.PIPE, text=True)
    if r.returncode != 0 or 'PINCHECK-FULL PASS' not in r.stdout:
        print('  MISSED   baseline: the undamaged reports do not pass, the self-test proves nothing')
        bad.append('baseline')
    for what, which, pat, rep in muts:
        d = tempfile.mkdtemp()
        try:
            for f in ('ic705_fpga.pin', 'ic705_fpga.fit.rpt'):
                shutil.copy(os.path.join(odir, f), d)
            env = dict(os.environ)
            if which in ('pin', 'rpt'):
                f = os.path.join(d, 'ic705_fpga.pin' if which == 'pin' else 'ic705_fpga.fit.rpt')
            else:                                   # a damaged copy of the RTL
                env['IC705_RTL_DIR'] = os.path.join(d, 'rtl')
                os.mkdir(env['IC705_RTL_DIR'])
                for g in os.listdir(rtl):
                    if g.endswith(('.v', '.vh')):
                        shutil.copy(os.path.join(rtl, g), env['IC705_RTL_DIR'])
                f = os.path.join(env['IC705_RTL_DIR'], which)
            t = open(f, encoding='latin-1').read()
            t2, n = re.subn(pat, rep, t, count=1, flags=re.M)
            open(f, 'w', encoding='latin-1').write(t2)
            r = subprocess.run([sys.executable, os.path.abspath(__file__), '--full', d, qsf_path], stdout=subprocess.PIPE, text=True, env=env)
            ok = n == 1 and r.returncode == 1 and 'PINCHECK-FULL PASS' not in r.stdout and 'PINCHECK-FULL FAIL' in r.stdout
            print('  %-8s %s' % ('detected' if ok else 'MISSED', what))
            if not ok:
                bad.append(what)
        finally:
            shutil.rmtree(d)
    print('PINCHECK-FULL SELFTEST %s: %d of %d damaged reports rejected' % ('FAIL' if bad else 'PASS', len(muts) - len([b for b in bad if b != 'baseline']), len(muts)))
    return 1 if bad else 0


def main():
    if sys.argv[1] == '--selftest':
        return selftest(sys.argv[2], sys.argv[3])
    if sys.argv[1] == '--full':
        return full(sys.argv[2], sys.argv[3])
    if sys.argv[1] == '--full-selftest':
        return full_selftest(sys.argv[2], sys.argv[3])
    odir, qsf = sys.argv[1], open(sys.argv[2]).read()
    pin = read_pin(os.path.join(odir, 'ic705_disc.pin'))
    rpt = open(os.path.join(odir, 'ic705_disc.fit.rpt'), encoding='latin-1').read().split('\n')
    chk(len(pin) == 256, '.pin lists 256 balls (got %d)' % len(pin))
    rbf = os.path.join(odir, 'ic705_disc.rbf')
    if os.path.exists(rbf):          # (absent in the self-test copies) the bitstream must come from this fit
        chk(os.path.getmtime(rbf) >= os.path.getmtime(os.path.join(odir, 'ic705_disc.fit.rpt')), '.rbf is not older than the fit report')
    chk(os.path.getmtime(os.path.join(odir, 'ic705_disc.fit.rpt')) >= os.path.getmtime(sys.argv[2]),
        'fit report is not older than the .qsf')

    # 1. settings
    chk('RESERVE_ALL_UNUSED_PINS_WEAK_PULLUP "AS INPUT TRI-STATED"' in qsf, '.qsf: unused pins as input tri-stated')
    opt = {r.get('Option'): r.get('Setting') for r in table(rpt, 'Fitter Settings')}
    chk(opt.get('Reserve all unused pins') == 'As input tri-stated', 'fit report: Reserve all unused pins = %s' % opt.get('Reserve all unused pins'))
    dev = {r.get('Option'): r.get('Setting') for r in table(rpt, 'Fitter Device Options')}
    for k, want in (('Enable INIT_DONE output', 'Off'), ('Configuration scheme', 'Passive Serial'),
                    ('Enable device-wide output enable (DEV_OE)', 'Off'), ('Error detection CRC', 'Off'),
                    ('Data[0]', 'As input tri-stated'), ('Data[1]/ASDO', 'As input tri-stated'),
                    ('FLASH_nCE/nCSO', 'As input tri-stated')):
        chk(dev.get(k) == want, 'device option "%s" = %s (want %s)' % (k, dev.get(k), want))
    chk(dev.get('DCLK') == 'As input tri-stated', 'device option "DCLK" = %s (want As input tri-stated)' % dev.get('DCLK'))

    # 2. the fit report's pin tables
    tin = {r['Name']: r for r in table(rpt, 'Input Pins')}
    tout = {r['Name']: r for r in table(rpt, 'Output Pins')}
    tbi = table(rpt, 'Bidir Pins')
    chk(sorted(tout) == ['FRM'], 'fit report: output pins = %s (want FRM only)' % sorted(tout))
    chk(not tbi, 'fit report: %d bidirectional pins (want 0)' % len(tbi))
    f = tout.get('FRM', {})
    chk(f.get('TRI Primitive') == 'yes' and f.get('Open Drain') == 'no', 'FRM is a tri-state output (TRI primitive %s)' % f.get('TRI Primitive'))
    chk(f.get('Pin #') == M.FRM.ball and f.get('Weak Pull Up') == 'On' and f.get('I/O Standard') == M.FRM.std, 'FRM on %s, %s, weak pull-up' % (M.FRM.ball, M.FRM.std))
    chk(len(tin) == len(M.CHANNELS), 'fit report: %d input pins (want %d)' % (len(tin), len(M.CHANNELS)))

    # 3. every ball this design names
    chk(M.N_HIDDEN == 27 and 'N1' in M.BY_BALL, 'the map has 27 hidden balls, N1 among them (got %d)' % M.N_HIDDEN)
    pd = [c for c in M.CHANNELS if c.klass == 'outpd']
    chk(sorted(c.port for c in pd) == ['AMS', 'DCCLK1_N', 'DCCLK1_P', 'DCCLK2_N', 'DCCLK2_P', 'NASBS'] and not any(c.pull for c in pd),
        'DCCLK1_P/N, DCCLK2_P/N, NASBS and AMS are plain inputs in the map (board pull-downs)')
    chk(sum(c.pull for c in M.CHANNELS) == 8, 'the map has 8 inputs with the weak pull-up (got %d)' % sum(c.pull for c in M.CHANNELS))
    hidden_ok = 0
    for c in M.CHANNELS:
        p, t = pin.get(c.ball, {}), tin.get(c.port, {})
        ok = (p.get('name') == c.port and p.get('dir') == 'input' and p.get('std') == c.std and p.get('user') == 'Y'
              and t.get('Pin #') == c.ball and t.get('Bus Hold') == 'no'
              and t.get('Weak Pull Up') == ('On' if c.pull else 'Off'))
        chk(ok, '%s %s: %s / dir %s / %s / pull-up %s / bus hold %s' % (c.ball, c.port, p.get('name'), p.get('dir'), p.get('std'), t.get('Weak Pull Up'), t.get('Bus Hold')))
        hidden_ok += ok and c.klass == 'hidden'
    p = pin.get(M.FRM.ball, {})
    chk(p.get('name') == 'FRM' and p.get('dir') == 'output', 'A3 = FRM output')

    # 4. every other ball: nothing that drives, no pull-up on unused balls
    used = {c.ball for c in M.CHANNELS} | {M.FRM.ball}
    drivers, unused = [], 0
    for ball, p in sorted(pin.items()):
        if ball in used:
            continue
        chk(bool(PASSIVE.match(p['name'])), 'ball %s is "%s"' % (ball, p['name']))
        unused += p['name'] == 'RESERVED_INPUT'
        if p['dir'] in ('output', 'bidir'):
            drivers.append('%s@%s' % (p['name'], ball))
    # TDO is the JTAG output (dedicated pin, only active in a JTAG shift). With the passive serial
    # scheme DCLK is an input (H1 = "~ALTERA_DCLK~ / RESERVED_INPUT"); with Quartus' default
    # (active serial) the fitter makes it "output driving ground", which must never reach this board.
    chk(drivers == ['TDO@J4'], 'non-user output entries in the .pin file: %s (want TDO only)' % drivers)
    chk(pin.get('H1', {}).get('dir') == 'input', 'H1 (DCLK) is an input: %s' % pin.get('H1', {}).get('dir'))

    print('hidden balls that are plain inputs (no pull-up, no bus hold, right IO standard): %d / %d' % (hidden_ok, M.N_HIDDEN))
    print('named balls as inputs: %d (%d with weak pull-up); user outputs: %s; bidirectional: %d; unused balls tri-stated: %d'
          % (len(M.CHANNELS) - M.N_HIDDEN, sum(c.pull for c in M.CHANNELS), ' '.join(sorted(tout)), len(tbi), unused))
    print('plain inputs on board pull-downs (weak pull-up Off in the fit report): %s'
          % ' '.join(c.port for c in pd if tin.get(c.port, {}).get('Weak Pull Up') == 'Off'))
    print('device options: %s' % '; '.join('%s = %s' % (k, dev.get(k)) for k in ('Configuration scheme', 'DCLK', 'Data[0]', 'Enable INIT_DONE output', 'nCEO')))
    if FAILS or hidden_ok != M.N_HIDDEN:
        print('PINCHECK FAIL: %d of %d checks failed' % (len(FAILS), N[0]))
        return 1
    print('PINCHECK PASS: %d checks' % N[0])
    return 0


if __name__ == '__main__':
    sys.exit(main())
