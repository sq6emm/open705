"""Waterfall measurement rig (docs/WATERFALL.md): the receiver rig of uirig.py with LIVE panorama frames - a band that moves, so
the waterfall has something to show: a noise floor with per-frame noise, carriers at fractional bin positions (spread over two
bins like the 1024-point FFT's max-hold groups do), a keyed CW signal, a slowly drifting carrier, FT8-like tones that come and go,
an SSB-like hump. Deterministic: every frame is a function of its sequence number only.

    measure(s, secs)     rows pushed / 3D frames presented per second, their intervals (min / max / spread), the longest
                         application pass (app_poll_us_max), the scope drawing time (rad_scope_us) - sampled every 5 ms of
                         emulated time
    strip(s, n, dt, box) n captures of the panel box dt seconds apart (a frame strip / GIF for the owner)
    write_gif(...)       a small stdlib GIF writer (popularity palette, LZW)"""
import math, os, random, struct, sys, types
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import uirig as U
import rxrig
import dsprig
import test_m_ifdsp as ti
import test_m_radio as tr

FRAME_HZ_DEFAULT = 20


def live_bins(seq, span_hz=48000):
    """240 bins (dBFS + 160) x 2 of frame `seq` (20 frames a second assumed for the time axis)"""
    t = seq / 20.0
    r = random.Random(seq * 7919 + 1)
    bw = span_hz / 240.0
    p = [(-125.0 + 160) * 2 + r.gauss(0, 3.5) for _ in range(240)]          # floor -125 dBFS, noise ~ +-1.75 dB

    def tone(hz, dbfs, width=0.55):
        c = 120 + hz / bw
        for k in range(int(c) - 3, int(c) + 5):
            if 0 <= k < 240:
                v = (dbfs + 160) * 2 - 12.0 * ((k - c) / width) ** 2
                if v > p[k]: p[k] = v
    tone(1000, -60 + 2 * math.sin(t * 1.3))                                # a steady strong carrier 1 kHz above the dial
    if int(t * 8) % 3 != 2: tone(-6150, -84)                                 # CW, keyed
    tone(-14000 + 300 * t, -90)                                              # a carrier drifting 300 Hz a second
    for i, f in enumerate((2300, 3150, 4400, 5100, 7700, 9350)):              # FT8-like tones: 2 s on, 1 s off, staggered
        if (t + i * 0.37) % 3.0 < 2.0: tone(f + 6.25 * ((int(t * 6.25) + i) % 8), -95 + 4 * i)
    for k in range(-30, -18):                                                # an SSB-like hump, 2.4 kHz wide
        c = 120 + k + 0.4
        v = (-100 + 6 * math.sin(t * 3.1 + k)) + 160
        if 0 <= int(c) < 240: p[int(c)] = max(p[int(c)], 2 * v + r.gauss(0, 4))
    for i, f in enumerate(range(15000, 22000, 700)):                         # a busy group on the right
        tone(f + 37 * i, -88 + (i * 7) % 15)
    return [max(0, min(255, int(round(x)))) for x in p]


class LiveScopeSharc(tr.ScopeSharc):
    def _tick(self):
        ti.MSharc._tick(self)
        if self.state != "running": return
        rb = self.b.rxm.b
        w = rb.ifdsp.p.get(0x6C, 0); rate = (w >> 16) & 0xFF
        if not rate: return
        now = self.b.now()
        if now < getattr(self, "sc_next", 0.0): return
        self.sc_next = now + 1.0 / (10 * rate); self.sc_seq = getattr(self, "sc_seq", 0) + 1
        span = (w >> 8) & 3
        bins = live_bins(int(self.sc_seq * 2 / rate), tr.SPAN_HZ[span])
        words = [((0xC0 | span) << 24) | (self.sc_seq & 0xFF) << 16 | 60 << 8]
        for i in range(0, 240, 4): words.append(bins[i] << 24 | bins[i + 1] << 16 | bins[i + 2] << 8 | bins[i + 3])
        rb.scope_sent = getattr(rb, "scope_sent", 0) + 1
        words = words + [0] * getattr(rb, "scope_pad", 2)
        self.pending.extend((now + dsprig.Q_W, x) for x in words)


def session(settle=1.0, **kw):
    rxrig.ti = types.SimpleNamespace(**vars(ti)); rxrig.ti.MSharc = LiveScopeSharc
    s = rxrig.session(stations=(), **kw)
    s.run_for(settle)
    return s


def has(s, name): return name in s.syms


def measure(s, secs=3.0, step=0.005):
    """the scope's motion over `secs`: times of each history line pushed (rad_hist_lines), each 2D waterfall row painted
    (rad_wf_rows, when the image has it), each 3D frame finished (rad_3d_frames), each scope draw (rad_scope_drawn); the longest
    application pass; the scope drawing time"""
    names = [n for n in ("rad_hist_lines", "rad_wf_rows", "rad_3d_frames", "rad_3d_starts", "rad_scope_drawn", "rad_scope_frames", "scope_records", "rt_passes") if has(s, n)]
    s.m.uc.mem_write(s.syms["app_poll_us_max"], b"\0\0\0\0")
    if has(s, "rad_scope_us_max"): s.m.uc.mem_write(s.syms["rad_scope_us_max"], b"\0\0\0\0")
    last = {n: s.u32(n) for n in names}; ev = {n: [] for n in names}; rec = {n: [] for n in names}; t0 = s.m.t(); us = []; prof = []; s3 = []
    while s.m.t() - t0 < secs:
        s.run_for(step)
        t = s.m.t() - t0
        for n in names:
            v = s.u32(n)
            if v != last[n]: ev[n].extend([t] * (v - last[n])); rec[n].extend([s.u32("scope_records")] * (v - last[n])); last[n] = v
        us.append(s.u32("app_poll_us"))
        if has(s, "rad_prof_us"):
            pr = struct.unpack("<4I", s.m.mem(s.syms["rad_prof_us"], 16)); prof.append(pr)
        if has(s, "rad_3d_us"): s3.append(s.u32("rad_3d_us"))
    out = dict(secs=secs, pass_us_max=s.u32("app_poll_us_max"))
    if prof: out["prof_us_max"] = dict(zip(("spectrum", "waterfall", "3d", "present"), [max(p[i] for p in prof) for i in range(4)]))
    if s3 and max(s3): out["surface_us_max"] = max(s3)
    if has(s, "rad_scope_us_max"): out["scope_us_max"] = s.u32("rad_scope_us_max")
    for n in names:
        e = ev[n]; d = [round((b - a) * 1000, 1) for a, b in zip(e, e[1:]) if b != a]
        out[n] = dict(per_s=round(len(e) / secs, 1), dt_ms_min=min(d) if d else None, dt_ms_max=max(d) if d else None,
                      dt_ms_mean=round(sum(d) / len(d), 1) if d else None,
                      same_step=sum(1 for a, b in zip(e, e[1:]) if b == a),
                      off=sum(1 for x in d if abs(x - sum(d) / len(d)) > 0.25 * sum(d) / len(d)) if d else 0)   # (intervals more than 25 % off the mean)
        rs = [b - a for a, b in zip(rec[n], rec[n][1:])]               # (the same in DSP frames: independent of the main loop's timing)
        out[n]["frames_steps"] = {str(k): rs.count(k) for k in sorted(set(rs))}
    return out


def crop(img, box):
    w, h, rows = img; x, y, bw, bh = box
    return bw, bh, [r[x:x + bw] for r in rows[y:y + bh]]


def strip(s, n, dt, box):
    out = []
    for i in range(n):
        out.append(crop(U.grab(s), box)); s.run_for(dt)
    return out


def stack(frames, gap=2):
    """frames (w, h, rows) one under the other, a grey gap between them"""
    w = frames[0][0]; rows = []
    for i, (fw, fh, fr) in enumerate(frames):
        if i: rows.extend([[(90, 90, 90)] * w for _ in range(gap)])
        rows.extend(fr)
    return w, len(rows), rows


def side(a, b, gap=4):
    """two pictures side by side (the same height)"""
    h = max(a[1], b[1]); rows = []
    for y in range(h):
        ra = a[2][y] if y < a[1] else [(0, 0, 0)] * a[0]
        rb = b[2][y] if y < b[1] else [(0, 0, 0)] * b[0]
        rows.append(list(ra) + [(255, 255, 255)] * gap + list(rb))
    return a[0] + gap + b[0], h, rows




def depth_steps(img, box, jump=40):
    """how often the picture jumps in brightness from one pixel row to the next inside box (the 3D panel): a surface drawn as
    separate strips has a step at every row's edge, a continuous one changes gradually - the share of vertical neighbour pairs (both
    not the sky) whose luminance differs by more than `jump` (0..255)"""
    w, h, rows = img; x0, y0, bw, bh = box
    lum = lambda p: (p[0] * 3 + p[1] * 6 + p[2]) // 10
    n = k = 0
    for y in range(y0, y0 + bh - 1):
        a, b = rows[y], rows[y + 1]
        for x in range(x0, x0 + bw):
            la, lb = lum(a[x]), lum(b[x])
            if la < 20 and lb < 20: continue
            n += 1; k += abs(la - lb) > jump
    return round(k / n, 4) if n else 0.0
