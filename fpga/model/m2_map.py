"""M2 "listen-only pin-discovery" bitstream: the one table of every IC521 ball it touches.

Single source for: the generated pad-level top (rtl_m2/ic705_disc_top.v), the generated pin
section of quartus/ic705_disc.qsf, the pin-direction check (quartus/check_pins.py), the test bench
(sim/test_disc.py) and the table in M2_DISCOVERY.md (python3 model/gen_m2.py --table).

Classes (what the ball is on the board, from SPEC.md section 1):
  hidden  one of the 27 stubs with no net name on SM p.83, net unknown  -> input, NO pull
  in      named net on which the FPGA is an input or bidirectional      -> input, NO pull
          (somebody else drives it or may drive it)
  out     named net whose only driver is the FPGA in the stock design,  -> input + weak pull-up
          no board pull-down drawn (not driven here; the pull-up keeps the level the net has
          while the FPGA is unconfigured)
  outpd   as "out", but the board has a resistance to ground on the net -> input, NO pull
          (DCCLK1_P/N, DCCLK2_P/N, NASBS: 100k pull-downs; AMS, since revision 3: the 20k of the
          two built-in resistors of Q1056. The board holds a solid low; a weak pull-up would only
          make a divider level). Table STOCK_OUT below, M2_DISCOVERY.md 2.3.
  miso    FRM: the one ball this bitstream drives, only inside a read frame

Schematic evidence (IC-705 service manual, PDF page + region in points for tools/smview.sh crop,
re-checked 2026-12-07):
  N1 (DIFFIO_L13n, bank 2) is drawn with a stub, no net name and no cross, like J2/J1/P2/P1,
  while N2 above it is crossed: p83 590 195 80 70. It is the 27th hidden ball -> channel 60
  (the numbers of channels 0..59 are unchanged).
"""

V18 = '1.8 V'
V33 = '3.3-V LVCMOS'

# (ball, bank, port, class, note)
_HIDDEN = [
    ('J2', 2), ('J1', 2), ('P2', 2), ('P1', 2),
    ('R3', 3), ('T3', 3), ('R5', 3), ('T5', 3), ('R6', 3), ('T6', 3), ('R7', 3), ('T7', 3), ('T8', 3),
    ('R11', 4), ('T11', 4), ('R12', 4), ('T12', 4), ('R13', 4), ('T13', 4), ('T14', 4), ('T15', 4),
    ('T9', 4),
    ('N15', 5), ('N16', 5), ('R16', 5), ('P16', 5),
]
_HIDDEN_60 = ('N1', 2)          # the 27th stub (SM p83 590 195 80 70), channel 60
_NAMED = [
    ('C2', 1, 'DFR_WFM', 'out', 'IC202 DAI_P06 (IF-DSP in reset)'),
    ('D1', 1, 'DFR_RXIF', 'out', 'IC202 DAI_P01 (IF-DSP in reset)'),
    ('G2', 1, 'DFR_SCIF', 'out', 'IC202 DAI_P07 (IF-DSP in reset)'),
    ('G1', 1, 'DFX_TXIF', 'in', 'IC202 DAI_P03 drives it in operation'),
    ('K15', 5, 'FP_STB', 'in', 'sub CPU PA10'),
    ('K16', 5, 'FP_CLK', 'in', 'sub CPU PA8'),
    ('L16', 5, 'FP_TXD', 'in', 'sub CPU PA9'),
    ('C15', 6, 'AMS', 'outpd', 'Q1056 emitter (LDTA114EE: R2 + R1 = 20k to ground) and Q1054 gate (APC loop); meaning guessed'),
    ('C16', 6, 'HF_FILS', 'out', 'into the RX ADC block; meaning guessed'),
    ('G16', 6, 'NASBS', 'outpd', 'Q1051 gate, R1086 100k to ground; meaning guessed; INIT_DONE option OFF'),
    ('D9', 7, 'RBT_DO_IF', 'in', 'IC202 DPI (bidirectional net)'),
    ('C9', 7, 'RBT_DI_IF', 'out', 'IC202 K1 DPI_P02 (IF-DSP in reset)'),
    ('B10', 7, 'RBT_CS', 'in', 'IC553 CE#, CPU P4_1, R586 100k pull-up'),
    ('A10', 7, 'RBT_CK', 'in', 'IC553 SCK, CPU P4_0, DCLK, R585 100k'),
    ('B11', 7, 'RBT_DO', 'in', 'IC553 SI, CPU P4_2, R583 100k'),
    ('A11', 7, 'RBT_DI', 'in', 'IC553 SO, CPU P4_3, DATA0, R584 100k'),
    ('B12', 7, 'RBT_CS_DV', 'in', 'IC602 (DV-DSP in reset)'),
    ('A12', 7, 'RBT_CK_DV', 'in', 'IC602'),
    ('B13', 7, 'RBT_DO_DV', 'in', 'IC602'),
    ('A13', 7, 'RBT_DI_DV', 'out', 'IC602 P6 (DV-DSP in reset), R657 100k to 3R3V'),
    ('D14', 7, 'HSK0', 'in', 'IC202 HSK0, CPU P7_6, R331 220k pull-up'),
    ('C14', 7, 'SCS_ADC', 'in', 'IC202 flag (ADC chip select)'),
    ('A2', 8, 'MCLK', 'out', 'IC202 CLKIN, codecs MCKI, IC602 (all without clock: both DSPs in reset)'),
    ('B3', 8, 'BCLK', 'out', 'IC202 DAI_P04, codecs BICK, IC602, CPU P2_8'),
    ('B4', 8, 'RBT_CK_IF', 'in', 'IC202 DPI (bidirectional net)'),
    ('B7', 8, 'RBT_CS_IF', 'in', 'IC202 DPI (bidirectional net)'),
    ('A4', 8, 'DSPCS', 'in', 'CPU RSPI3 SSL (P3_1): read-out chip select'),
    ('B5', 8, 'DSPR', 'in', 'CPU RSPI3 MOSI (P3_2): read-out data in'),
    ('A5', 8, 'DSPCK', 'in', 'CPU RSPI3 RSPCK (P3_0): read-out clock'),
    ('A7', 8, 'PSVS', 'in', 'CPU P7_3'),
    ('B6', 8, 'DCCLK1_P', 'outpd', 'IC2 and IC3 ADP2370 SYNC (pin 4), R7 100k to ground'),
    ('A6', 8, 'DCCLK1_N', 'outpd', 'IC1 TPS62110 SYNC (pin 5), R2 100k to ground'),
    ('F8', 8, 'DCCLK2_P', 'outpd', 'IC41 and IC201 TPS62300 MODE/SYNC, R45 and R203 100k to ground'),
    ('E8', 8, 'DCCLK2_N', 'outpd', 'IC501 (1R8V) and IC502 (FPGA1R0V) TPS62300 MODE/SYNC, R504 and R507 100k to ground'),
]
MISO = ('A3', 8, 'FRM', 'miso', 'CPU P2_9 (read-out data out); also IC202 DAI_P14, codecs LRCK, IC602 FSX/FSR')

# The 14 nets whose only driver is the FPGA in the stock design: what the board itself puts on the
# net, and what the FPGA pin mode makes of it. Every "pull" entry was read on the crop named in
# "where" (SM PDF page, region in points). R_PU = the FPGA's weak pull-up, 7 / 25 / 41 k (min /
# typ / max) at VCCIO 3.3 V [D: Cyclone 10 LP data sheet 683251, Table 11]. From the end of POR,
# while nCONFIG is low and during Icom's own configuration every user and dual-purpose I/O is
# tri-stated with that pull-up on [D: handbook 683777, 6.3.2 / 6.3.2.2], so "weak pull-up"
# reproduces the configuration-phase level of every net; "plain" leaves the net to the board.
# Divider levels: VCCIO (3.3 V +-5 %) x R_board / (R_board + R_PU).
#   expect: the level LEVEL0/1 should read in M3 ('high', 'low', or None = not a logic level /
#           unknown: no expectation and no abort criterion).
# port: (board pull as drawn, where, level as plain input, level with weak pull-up, expect)
STOCK_OUT = {
    'DFR_WFM': ('none drawn (R533 22 series, straight to IC202 M11)', 'p83 735 150 230 135; p81 500 440 200 160',
                'floats', 'high', 'high'),
    'DFR_RXIF': ('none drawn (R534 22 series, straight to IC202 N6)', 'p83 735 150 230 135; p81 500 440 200 160',
                 'floats', 'high', 'high'),
    'DFR_SCIF': ('none drawn (R535 22 series, straight to IC202 M8)', 'p83 735 150 230 135; p81 500 440 200 160',
                 'floats', 'high', 'high'),
    'AMS': ('no discrete resistor drawn; Q1056 (LDTA114EE, PNP with R1 = R2 = 10k [D]): emitter on AMS, base lead on ground, '
            '= 20k (14 .. 26k) from AMS to ground; gate of Q1054',
            'p86 860 290 300 320; p86 890 530 150 90 1200',
            'low', 'about 1.1 .. 1.4 V: between the logic levels, Q1056 / Q1055 / Q1054 partly on', 'low'),
    'HF_FILS': ('unknown: leaves to MAIN 3/8, not drawn there', 'p83 960 150 200 160',
                'unknown', 'high unless the hidden block pulls down', None),
    'NASBS': ('R1086 100k to ground (at the gate of Q1051)', 'p86 900 300 230 300',
              'low', '2.2 .. 3.2 V (divider)', 'low'),
    'RBT_DI_IF': ('none drawn (R527 22, R236 22 series to IC202 K1)', 'p83 960 150 200 160; p81 230 620 300 170',
                  'floats', 'high', 'high'),
    'RBT_DI_DV': ('R657 100k to 3R3V', 'p84 800 570 230 110; p84 780 300 140 290',
                  'high (R657)', 'high', 'high'),
    'MCLK': ('none drawn (R537 22; IC202 F1, codecs MCKI R260 / R310, IC602 A8)',
             'p83 735 465 230 150; p81 590 250 180 60; p84 230 370 140 60', 'floats', 'high', 'high'),
    'BCLK': ('none drawn (R544 22; IC202 L14 R246, codecs BICK, IC602 R673, CPU P2_8 R703)',
             'p83 735 465 230 150; p81 500 440 200 160; p84 420 130 300 190; p85 480 205 160 170',
             'floats', 'high', 'high'),
    'DCCLK1_P': ('R7 100k to ground (R5 0 series; SYNC of IC2 and IC3)', 'p80 50 140 330 150; p80 50 250 330 250',
                 'low', '2.2 .. 3.2 V (divider)', 'low'),
    'DCCLK1_N': ('R2 100k to ground (R1 0 series; SYNC of IC1)', 'p80 50 140 330 150',
                 'low', '2.2 .. 3.2 V (divider)', 'low'),
    'DCCLK2_P': ('R45 100k (IC41) and R203 100k (IC201) to ground = 50k', 'p80 780 150 330 130; p81 50 110 400 110',
                 'low', '1.7 .. 3.0 V (divider)', 'low'),
    'DCCLK2_N': ('R504 100k (IC501) and R507 100k (IC502) to ground = 50k', 'p83 60 100 320 130; p83 100 460 300 210',
                 'low', '1.7 .. 3.0 V (divider)', 'low'),
}

CH_OSC = 61          # internal oscillator (cyclone10lp_oscillator)
CH_AR = 62           # correlator: channel A latched at the rising edge of channel B
CH_AF = 63           # correlator: channel A latched at the falling edge of channel B
N_CH = 64


def std_of(bank):
    return V18 if bank in (2, 3) else V33


class Ch:
    def __init__(self, idx, ball, bank, port, klass, note):
        self.idx, self.ball, self.bank, self.port, self.klass, self.note = idx, ball, bank, port, klass, note
        self.std = std_of(bank)
        self.pull = klass == 'out' or klass == 'miso'        # the FPGA's weak pull-up is on

    def __repr__(self):
        return 'Ch(%d %s %s)' % (self.idx, self.ball, self.port)


# CHANNELS[i].idx == i: 0..25 hidden, 26..59 named, 60 the hidden ball N1
CHANNELS = [Ch(i, b, k, 'HB_' + b, 'hidden', 'hidden stub') for i, (b, k) in enumerate(_HIDDEN)]
CHANNELS += [Ch(len(_HIDDEN) + i, *t) for i, t in enumerate(_NAMED)]
CHANNELS += [Ch(60, _HIDDEN_60[0], _HIDDEN_60[1], 'HB_' + _HIDDEN_60[0], 'hidden', 'hidden stub')]
FRM = Ch(-1, *MISO)
assert len(CHANNELS) == 61 and len({c.ball for c in CHANNELS}) == 61
assert all(c.idx == i for i, c in enumerate(CHANNELS))
BY_PORT = {c.port: c for c in CHANNELS}
BY_BALL = {c.ball: c for c in CHANNELS}
HIDDEN = [c for c in CHANNELS if c.klass == 'hidden']       # 27 balls, in bench / role order
NAMED = [c for c in CHANNELS if c.klass != 'hidden']        # 34 balls
N_HIDDEN = len(HIDDEN)
HIDDEN_18 = [c.idx for c in HIDDEN if c.bank in (2, 3)]     # 14 balls on the 1.8 V banks
HIDDEN_33 = [c.idx for c in HIDDEN if c.bank in (4, 5)]     # 13 balls on the 3.3 V banks
assert N_HIDDEN == 27 and len(HIDDEN_18) == 14 and len(HIDDEN_33) == 13
assert sorted(STOCK_OUT) == sorted(c.port for c in CHANNELS if c.klass in ('out', 'outpd'))
assert all((c.klass == 'outpd') == (STOCK_OUT[c.port][2] == 'low') for c in CHANNELS if c.port in STOCK_OUT)
# level each stock-output channel should read in M3 (channel index -> 'high' / 'low')
EXPECT_LEVEL = {BY_PORT[p].idx: v[4] for p, v in STOCK_OUT.items() if v[4]}
# What a wrong level means in M3 (STATUS.md, "Abort"):
#   'abort'  the four DCCLK nets and NASBS reading high: only the FPGA drives them by the drawing
#            and the board pulls them low, so the board is not what the drawing says.
#   'review' finish the read-out, then stop and review: a pulled-up net reading low (a load the
#            drawing does not show), and AMS reading high (its load is known from one symbol).
ABORT_PORTS = ('DCCLK1_P', 'DCCLK1_N', 'DCCLK2_P', 'DCCLK2_N', 'NASBS')
assert all(BY_PORT[p].klass == 'outpd' for p in ABORT_PORTS)


def level_severity(port):
    """'abort' or 'review' for a stock-output net that does not read its expected level."""
    if BY_PORT[port].idx not in EXPECT_LEVEL:
        raise KeyError('%s has no expected level' % port)
    return 'abort' if port in ABORT_PORTS else 'review'

# TX DAC bit order on the 12 balls of banks 4 / 5: two hypotheses (SPEC.md 3), index = DB0..DB11.
#   design : what quartus/ic705_fpga.qsf assigns today (a guess from the ball names)
#   layout : the order of the resistor arrays R491..R493 between IC521 and IC401 on the board
#            layout, SM p.61 (crop p61 704 461 36 44 2200), assuming IC401's data pins are in
#            bit order along the package [R]; the whole word may also be reversed.
# They differ only in DB8..DB11. A listen-only bitstream cannot tell them apart (nothing drives
# these balls while the FPGA does not); m2_analyze.dac_report() says what M3 can and cannot show.
DAC_ORDER = {
    'design': ['R11', 'T11', 'R12', 'T12', 'R13', 'T13', 'T14', 'T15', 'N15', 'N16', 'R16', 'P16'],
    'layout': ['R11', 'T11', 'R12', 'T12', 'R13', 'T13', 'T14', 'T15', 'R16', 'P16', 'N15', 'N16'],
}
DAC_BALLS = sorted(DAC_ORDER['design'])
assert sorted(DAC_ORDER['layout']) == DAC_BALLS
# RX ADC pin order on the 8 balls of bank 3, index = D1_D0 .. D15_D14: the design's guess; the
# layout (arrays R478 / R479, SM p.61) shows the same sequence, so it is this or its reverse.
ADC_ORDER = {'design': ['R3', 'T3', 'R5', 'T5', 'R6', 'T6', 'R7', 'T7']}
ADC_ORDER['reversed'] = ADC_ORDER['design'][::-1]
CH_MASK = sum(1 << c.idx for c in CHANNELS) | 1 << CH_OSC | 1 << CH_AR | 1 << CH_AF

# read-out protocol constants (rtl_m2/disc_core.v)
MAGIC = 0xA7
ID_WORD = 0x705D15C1
VERSION = 0x4D320340          # 'M' '2', revision 3 (as 2, and AMS a plain input: no pull-up), 0x40 channels
REG_ID, REG_VERSION, REG_CTRL, REG_STATUS, REG_SCRATCH, REG_NSCRATCH = 0, 1, 2, 3, 4, 5
REG_LEVEL0, REG_LEVEL1 = 6, 7
REG_C_OSC, REG_C_A, REG_C_B, REG_C_X = 8, 9, 10, 11
REG_CNT = 0x40
CTRL_GATE, CTRL_CLR = 1, 2


def ctrl(gate=0, clr=0, a=0, b=0, dly=0):
    return (gate & 1) | (clr & 1) << 1 | (a & 63) << 8 | (b & 63) << 16 | (dly & 1) << 24
