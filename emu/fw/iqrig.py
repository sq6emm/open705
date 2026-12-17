"""IQ stream rig of the product-firmware suite fw-iq (docs/M3_PLAN.md WP2, owner: agent M3-B): our IF-DSP program's extension words and
its stream mode 2 on DCX_FMT, on top of the receiver rig (rxrig) or any rig that has dsprig's board + m_audio_rig's SSIF / DMAC models.

  IqDsp(s, caps=0xFE4F0165, tone_hz=1000.0, dbfs=-20.0, just="lj32")
    - every command word that reaches the running IF-DSP model (audiomodel.ifdsp.IfDsp.frame_end) is looked at:
        7E 00 00 00   caps is not None: the answer FE 4F vv cc queued like an identity (the first word of the next reply block,
                      CONTRACT 7); caps = None: no answer (ICOM's program: opcode 7E is a bare return)
        7E 01 mm xx   mm 0..3, xx 0..2: the stream (re)starts (sequence from 0, one zero frame first, CONTRACT 6.2); FF: query,
                      answered FE 49 vm sc
        7E 02 ..      recorded in .w7e02 (the transmit data source: the receive side must never send it)
      .w7e = [(t, word)] every 7E word, .starts = stream starts
    - SSIF3's receive data (s.board.ssif[SSIF].rx_take) come from here while mode 2 on stream 0 runs: groups of 8 words (HDR A5 seq16 00,
      INFO 5A 1 2 flags 00, Q, I, 0 x 4; flag bit 8 TX = .tx(), bit 9 SETTLING for the first 20 groups), a complex tone
      z = A exp(j 2 pi tone_hz n / 12000) at dbfs (I = A cos, Q = A sin: + = above the dial), int32 full scale 2^31.
      just: "lj32" the words as sent, "lj24" low byte 0 (a 24-bit left-justified receiver), "rj24" right-justified 24 bit
      (sign-extended), the three cases `iq stat` tells apart.
    - a SHARC reset (receiver stop / restart) ends the stream (the program boots in mode 0).
  IqDsp(..., burst25k=True): the stream as 25K put it on the wire (radio 2026-12-15, CPU 20261216v01f, iq_diag3 / 4): two DSP frames
                      handled back to back, 4 words into SPORT6 B's 2-word buffer with BHD -> per frame pair (2k, 2k + 1) the wire carries
                      [L(2k), R(2k + 1)] and then a junk frame (underrun: c0000000 00000000 / 01ffffff ffffffff as read on the radio).
                      25M queues the words (ifdsp/src/iqout.inc iq_put / iq_flush): the default model is the clean stream.
  stall(s, secs)      the firmware's re-enable of the DMA's next register set (CHCFG write of ch 8) is dropped for `secs` of virtual
                      time: the channel stops after the queued set = a forced overrun (as a main loop away for longer than a set)
  consume(s)          the consumer: tail_set = head_set (what the application does after reading)
  ring(s)             the ring header as a dict
  deframe(words)      CONTRACT 6.6 rx12 on a word list -> (samples [(i, q, seq, flags)], lost groups, relocks)"""
import math, struct

IQ_AREA = 0x20600000
SET_WORDS, NSETS = 4800, 16
CHB = 0xE8200400                         # DMAC channel 8 (SSIF3 = DCX_FMT on P7_10: RZ/A1H table 54.25)
SSIF, DMA_CH = 3, 8


class IqDsp:
    def __init__(self, s, caps=0xFE4F0165, tone_hz=1000.0, dbfs=-20.0, just="lj32", burst25k=False):
        self.s, self.b = s, s.board; self.burst25k = burst25k
        self.caps, self.just, self.tx = caps, just, (lambda: False)
        self.mode = self.stream = 0; self.f0 = 0; self.starts = 0
        self.w7e, self.w7e02 = [], []
        self.set_tone(tone_hz, dbfs)
        b = self.b; d = b.ifdsp
        fe0 = d.frame_end
        def frame_end(mosi, miso):
            fe0(mosi, miso)
            if d.booted and mosi >> 24 == 0x7E: self.word(mosi)
        d.frame_end = frame_end
        self._hooked_sharc = None
        b.ssif[SSIF].rx_take = self.rx_take
        sv0 = b.dmac.service
        def service(n):                                     # as the radio showed (2026-12-15, CHSTAT c5 while running, 62 when it
            sv0(n)                                          # stopped): no END at a register-set switch - SR toggles, TC is set,
            c = b.dmac.ch[n]                                # END only when the channel stops
            if n == DMA_CH and c["stat"] & 1: c["stat"] &= ~0x20
        b.dmac.service = service
        b.iq = self

    def set_tone(self, hz, dbfs):
        a = min(10 ** (dbfs / 20.0) * 2 ** 31, 2 ** 31 - 1)
        self.tab = [(int(round(a * math.sin(2 * math.pi * hz * n / 12000.0))) & 0xFFFFFFFF,
                     int(round(a * math.cos(2 * math.pi * hz * n / 12000.0))) & 0xFFFFFFFF) for n in range(12000)]

    def _sharc(self):
        sh = self.b.dspfpga.sharc
        if sh is not self._hooked_sharc:                    # (the rig may swap the SHARC model: hook its reset once per object)
            r0 = sh.reset
            def reset(r0=r0):
                self.mode = 0
                return r0()
            sh.reset = reset; self._hooked_sharc = sh
        return sh

    def word(self, w):
        sh = self._sharc()
        self.w7e.append((self.s.m.t(), w))
        sub, mm, xx = (w >> 16) & 0xFF, (w >> 8) & 0xFF, w & 0xFF
        if sub == 0x00 and self.caps is not None: sh.queue_id(self.caps)
        elif sub == 0x01 and mm == 0xFF: sh.queue_id(0xFE490000 | (1 << 12) | (self.mode << 8) | (self.stream << 4) | 7)
        elif sub == 0x01 and mm <= 3 and xx <= 2:
            self.mode, self.stream = mm, xx
            self.f0 = self.b.audio.frames() + 1             # (one zero frame first: the model's empty transmit buffer)
            if mm: self.starts += 1
        elif sub == 0x02: self.w7e02.append(w)

    def _group(self, g):
        if self.just == "rj24":
            fl = (1 if self.tx() else 0) | (2 if g < 20 else 0)
            q, i = self.tab[g % 12000]
            sx = lambda v: ((v >> 8) | (0xFF000000 if v & 0x80000000 else 0)) & 0xFFFFFFFF
            return [0xFFA50000 | (g & 0xFFFF), 0x005A0000 | 0x1200 | fl, sx(q), sx(i), 0, 0, 0, 0]
        fl = (0x100 if self.tx() else 0) | (0x200 if g < 20 else 0)
        q, i = self.tab[g % 12000]
        if self.just == "lj24": q &= 0xFFFFFF00; i &= 0xFFFFFF00
        return [0xA5000000 | (g & 0xFFFF) << 8, 0x5A120000 | fl, q, i, 0, 0, 0, 0]

    def words(self, j, n):
        """n words of the SSIF3 stream from word index j (= 2 x frame + slot of the audio clock)"""
        if self.mode != 2 or self.stream != 0: return [0] * n
        k = j - 2 * self.f0
        out = [0] * max(0, min(n, -k))
        if len(out) == n: return out
        k0 = max(k, 0); g0, g1 = k0 // 8, (k + n - 1) // 8
        flat = []
        for g in range(g0, g1 + 1): flat += self._group(g)
        if self.burst25k:                                   # (flat starts on a group = on a frame pair)
            junk = ((0xC0000000, 0), (0x01FFFFFF, 0xFFFFFFFF))
            for q in range(0, len(flat), 4): flat[q + 1], flat[q + 2], flat[q + 3] = flat[q + 3], junk[(q // 4) & 1][0], junk[(q // 4) & 1][1]
        st = k0 - 8 * g0
        return out + flat[st:st + n - len(out)]

    def rx_take(self, n):
        ss = self.b.ssif[SSIF]
        j = 2 * ss.rx_frame + ss.rx_phase
        out = self.words(j, n)
        j += n; ss.rx_frame, ss.rx_phase = j // 2, j % 2
        return out


def stall(s, secs):
    d = s.board.dmac; until = s.m.t() + secs
    w0 = d.write
    def write(a, size, v):
        if a == CHB + 0x2C and s.m.t() < until: return     # (the REN re-enable dropped)
        return w0(a, size, v)
    d.write = write


def ring(s):
    v = struct.unpack("<9I", s.m.mem(IQ_AREA, 36))
    return dict(magic=v[0], set_words=v[1], n_sets=v[2], fmt=v[3], head=v[4], tail=v[5], lost=v[6], epoch=v[7], words=v[8])


def consume(s):
    s.m.uc.mem_write(IQ_AREA + 20, struct.pack("<I", ring(s)["head"]))


def set_words(s, k):
    a = IQ_AREA + 128 + (k % NSETS) * SET_WORDS * 4
    return list(struct.unpack("<%dI" % SET_WORDS, s.m.mem(a, SET_WORDS * 4)))


def deframe(w):
    """CONTRACT 6.6 rx12 (left-justified words): samples (i, q, seq, flags), lost groups, relocks"""
    def hdr(p): return p + 1 < len(w) and w[p] >> 24 == 0xA5 and w[p + 1] >> 24 == 0x5A
    def seq(p): return (w[p] >> 8) & 0xFFFF
    out, lost, relock, locked, last, p = [], 0, 0, False, 0, 0
    while p + 8 <= len(w):
        if not locked:
            if p + 24 <= len(w) and hdr(p) and hdr(p + 8) and hdr(p + 16) and seq(p + 8) == (seq(p) + 1) & 0xFFFF and seq(p + 16) == (seq(p) + 2) & 0xFFFF:
                locked = True; last = (seq(p) - 1) & 0xFFFF
            else: p += 1; continue
        if not hdr(p): locked = False; relock += 1; p += 1; continue
        d = (seq(p) - last) & 0xFFFF
        if d == 0 or d >= 0x8000: p += 8; continue
        if d > 1: lost += d - 1
        last = seq(p)
        sg = lambda v: v - (1 << 32) if v & 0x80000000 else v
        out.append((sg(w[p + 3]), sg(w[p + 2]), last, (w[p + 1] >> 8) & 0xFF))
        p += 8
    return out, lost, relock
