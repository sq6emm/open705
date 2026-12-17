"""Reference analysis of the M2 discovery read-out: from edge counts, level polls and the pair
correlator to "which hidden ball is what". Pure Python; the host tool of M3 is meant to reuse it.

Method (also in fpga/M2_DISCOVERY.md, section 6):
  1. first_map(): one gate with a signal on the ADC. The balls with the highest count (equal
     within +-3 edges) are continuous clocks. Bank voltage separates them: the one on a 1.8 V bank
     is the AD9266 DCO, the one on a 3.3 V bank is the FPGA's copy of the TCXO. Other active balls
     on the 1.8 V banks are ADC data pins; the rest is static (level from the LEVEL polls).
  2. order_pins(): per data pin one gate with A = the pin, B = the DCO. Channels 62 / 63 count the
     rising edges of "A latched at the rising / falling edge of B", i.e. of the two bits that
     share the pin. A bit of weight 2^b crosses its threshold 4 A f / 2^b times per second for a
     slow tone, so the rate halves per bit weight until it saturates at fs / 4 rising edges per
     second (a random bit). rho = rate / (fs / 4). Pins whose slower bit is below saturation are
     ranked by the product of their two rho values (two bits that only toggle together, as the
     bits above the noise do without a signal, tie on the slower one); pins that saturate with
     the strong tone are ranked from the next (weaker / no signal) run. Pins that saturate in
     every run are only separated by a small rate difference of bit 3 (about 1 % with 4.6 LSB
     rms noise): 'fine', needs a long gate, low confidence.
"""
import m2_map as M

CLOCK_TOL = 3          # edges: two clocks of the same frequency differ by at most this in one gate
ACTIVE_MIN = 16        # edges: below this a ball is called static


def level_summary(levels, idx):
    """levels: list of 64-bit LEVEL samples. Returns 'low', 'high' or 'mixed'."""
    if not levels:
        return '?'
    n = sum((v >> idx) & 1 for v in levels)
    return 'low' if n == 0 else 'high' if n == len(levels) else 'mixed'


def first_map(cnt, levels=None):
    hid = [c.idx for c in M.HIDDEN]
    top = max(cnt[i] for i in hid)
    res = {'max': top, 'clocklike': [], 'clk': None, 'dco': None, 'data': [], 'other': [],
           'static': {}, 'notes': []}
    if top < ACTIVE_MIN:
        res['notes'].append('no activity on any hidden ball')
    else:
        res['clocklike'] = [i for i in hid if abs(cnt[i] - top) <= CLOCK_TOL]
    for name, group in (('clk', M.HIDDEN_33), ('dco', M.HIDDEN_18)):
        c = [i for i in res['clocklike'] if i in group]
        if len(c) == 1:
            res[name] = c[0]
        else:
            res['notes'].append('%s: %d clock-like balls on its banks (%s)' % (name, len(c), c))
    for i in hid:
        if i in res['clocklike']:
            continue
        if cnt[i] >= max(ACTIVE_MIN, top // 200):
            (res['data'] if i in M.HIDDEN_18 else res['other']).append(i)
        else:
            res['static'][i] = level_summary(levels, i)
    if len(res['data']) != 8:
        res['notes'].append('%d active non-clock balls on the 1.8 V banks, expected 8' % len(res['data']))
    return res


def check_expected_levels(levels):
    """The stock-output nets with a known board level (M.EXPECT_LEVEL: DCCLK1/2, NASBS and AMS low
    on their board pull-downs, the nets with the FPGA's weak pull-up high) against the LEVEL polls.
    Returns [(port, expected, seen)] for every channel that does not read its level in every
    poll; an empty list is the pass. What a deviation means (abort, or finish and review) is
    M.level_severity(port); split_level_deviations() sorts a result by it (STATUS.md)."""
    bad = []
    for idx, want in sorted(M.EXPECT_LEVEL.items()):
        seen = level_summary(levels, idx)
        if seen != want:
            bad.append((M.CHANNELS[idx].port, want, seen))
    return bad


def split_level_deviations(bad):
    """bad: the list check_expected_levels() returns -> (abort, review), each a list of the same
    tuples. abort: a DCCLK net or NASBS not low (M3 abort criterion); review: the rest."""
    abort = [b for b in bad if M.level_severity(b[0]) == 'abort']
    review = [b for b in bad if M.level_severity(b[0]) != 'abort']
    return abort, review


def adc_hypothesis(order):
    """order: data balls (channel indices) from D15_D14 down to D1_D0, as order_pins() returns.
    Says which hypothesis of the ADC pin order (M.ADC_ORDER) the measurement supports."""
    balls = [M.CHANNELS[i].ball for i in order][::-1]          # D1_D0 first, as in ADC_ORDER
    for name, hyp in M.ADC_ORDER.items():
        if balls == hyp:
            return name
    n = min(len(balls), 8)
    for name, hyp in M.ADC_ORDER.items():                      # the top six are measured reliably
        if n == 8 and balls[2:] == hyp[2:] and sorted(balls[:2]) == sorted(hyp[:2]):
            return name + ' (lowest two pins not resolved)'
    return 'neither'


def dac_report(cnt, levels=None):
    """What a listen-only run can say about the two DAC bit-order hypotheses (M.DAC_ORDER).
    They use the same 12 balls and differ only in DB8..DB11, and nothing drives a DAC input
    while the FPGA does not: the order is NOT measurable here. What is measurable is the premise
    both share: that these 12 balls are undriven inputs of the DAC (no edges). Returns a dict:
      premise   True if none of the 12 balls shows activity
      active    balls that do (a clock or data there contradicts BOTH hypotheses)
      levels    ball -> 'low' / 'high' / 'mixed' / '?'  (floating inputs may read anything)
      differ    DB index -> (design ball, layout ball) where the hypotheses differ
      verdict   text
    """
    idx = {b: M.BY_BALL[b].idx for b in M.DAC_BALLS}
    active = sorted(b for b, i in idx.items() if cnt[i] >= ACTIVE_MIN)
    differ = {k: (d, l) for k, (d, l) in enumerate(zip(M.DAC_ORDER['design'], M.DAC_ORDER['layout'])) if d != l}
    if active:
        verdict = 'premise broken: %s toggle, so they are not DAC inputs; both hypotheses need review' % ' '.join(active)
    else:
        verdict = ('undecided: the 12 balls are quiet (consistent with both hypotheses); DB%s need a test that '
                   'drives the DAC or a continuity measurement' % ', DB'.join(str(k) for k in sorted(differ)))
    return {'premise': not active, 'active': active, 'differ': differ, 'verdict': verdict,
            'levels': {b: level_summary(levels, i) for b, i in sorted(idx.items())}}


def order_pins(runs, thr=0.6):
    """runs: [{pin_channel: (rho_r, rho_f)}, ...], the strongest signal first.
    Returns (pins from D15_D14 down to D1_D0, 'r' or 'f' = the edge of B at which the odd bit of
    a pin is latched, {pin: 'ladder' | 'fine'})."""
    remaining = set(runs[0])
    order, how, votes = [], {}, {'r': 0, 'f': 0}
    for run in runs:
        un = sorted((p for p in remaining if min(run[p]) < thr), key=lambda p: run[p][0] * run[p][1])
        for p in un:
            rr, rf = run[p]
            if abs(rr - rf) > 0.2 * max(rr, rf):
                votes['r' if rr < rf else 'f'] += 1      # the slower stream is the higher (odd) bit
            order.append(p)
            how[p] = 'ladder'
        remaining -= set(un)
    rest = sorted(remaining, key=lambda p: min(runs[-1][p]))
    for p in rest:
        how[p] = 'fine'          # told apart only by a small rate difference: low confidence
    return order + rest, ('r' if votes['r'] >= votes['f'] else 'f'), how


def describe(res, order=None, odd_on=None):
    ball = lambda i: M.CHANNELS[i].ball  # noqa: E731
    o = ['clock copy : %s' % (ball(res['clk']) if res['clk'] is not None else 'not found'),
         'ADC DCO    : %s' % (ball(res['dco']) if res['dco'] is not None else 'not found')]
    if order:
        for j, p in enumerate(order):
            o.append('ADC D%d_D%d  : %s' % (15 - 2 * j, 14 - 2 * j, ball(p)))
        o.append('odd bit latched at the %s edge of the DCO' % ('rising' if odd_on == 'r' else 'falling'))
    else:
        o.append('ADC data   : %s (order not measured)' % ' '.join(ball(i) for i in res['data']))
    o.append('static     : %s' % ' '.join('%s=%s' % (ball(i), v) for i, v in sorted(res['static'].items())))
    if order and len(order) == 8:
        o.append('ADC order  : hypothesis "%s"' % adc_hypothesis(order))
    o += ['note       : ' + n for n in res['notes']]
    return '\n'.join(o)
