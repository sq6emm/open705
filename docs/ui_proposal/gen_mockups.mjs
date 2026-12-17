// open705 main-screen proposal: mock-up generator (docs only, no firmware code).
// Writes svg/*.svg (480 x 272, scope rasters embedded as PNG) and, when @resvg/resvg-js and the
// static Nunito weights are available, png/*.png (1:1 pixels). Run inside a container, see README.md.
//   node gen_mockups.mjs <out_dir> [<fonts_dir>]
import fs from 'node:fs';
import zlib from 'node:zlib';
import path from 'node:path';

const OUT = process.argv[2] || '.';
const FONTS = process.argv[3] || '';
const W = 480, H = 272;

// ---------------------------------------------------------------- palette (README section 2)
const DARK = {
  bg: '#0B0F14', surface: '#18212C', line: '#2B3848', text: '#E8EEF4', dim: '#93A1B2',
  accent: '#FFB224', data: '#5CC8F5', tx: '#FF5A4F', shade: '#2A2415', fill: '#123044', sel: '#2A2415',
  ramp: [[0, '#0B0F14'], [0.14, '#0D1D2C'], [0.38, '#1A5A86'], [0.64, '#5CC8F5'], [1, '#F2FBFF']],
};
const SUN = {
  bg: '#000000', surface: '#000000', line: '#8A96A3', text: '#FFFFFF', dim: '#C9D1DA',
  accent: '#FFB224', data: '#FFFFFF', tx: '#FF5A4F', shade: '#3A2A00', fill: '#3A3A3A', sel: '#3A2A00',
  ramp: [[0, '#000000'], [0.16, '#1E1400'], [0.45, '#8A5A00'], [0.72, '#FFB224'], [1, '#FFFFFF']],
};

// ---------------------------------------------------------------- small helpers
const hex = (c) => [1, 3, 5].map((i) => parseInt(c.slice(i, i + 2), 16));
const lin = (v) => { v /= 255; return v <= 0.03928 ? v / 12.92 : ((v + 0.055) / 1.055) ** 2.4; };
const lum = (c) => { const [r, g, b] = hex(c); return 0.2126 * lin(r) + 0.7152 * lin(g) + 0.0722 * lin(b); };
export const contrast = (a, b) => { const x = lum(a), y = lum(b); return (Math.max(x, y) + 0.05) / (Math.min(x, y) + 0.05); };
function rampRGB(ramp, v) {
  v = Math.max(0, Math.min(1, v));
  for (let i = 1; i < ramp.length; i++) if (v <= ramp[i][0]) {
    const [a, ca] = ramp[i - 1], [b, cb] = ramp[i], t = (v - a) / (b - a), A = hex(ca), B = hex(cb);
    return A.map((x, j) => Math.round(x + (B[j] - x) * t));
  }
  return hex(ramp[ramp.length - 1][1]);
}
function rng(seed) { let a = seed >>> 0; return () => { a = (a + 0x6D2B79F5) | 0; let t = Math.imul(a ^ (a >>> 15), 1 | a); t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t; return ((t ^ (t >>> 14)) >>> 0) / 4294967296; }; }
function png(w, h, rgb) {
  const raw = Buffer.alloc((w * 3 + 1) * h);
  for (let y = 0; y < h; y++) { raw[y * (w * 3 + 1)] = 0; rgb.copy(raw, y * (w * 3 + 1) + 1, y * w * 3, (y + 1) * w * 3); }
  const chunk = (t, d) => { const b = Buffer.alloc(12 + d.length); b.writeUInt32BE(d.length, 0); b.write(t, 4, 'ascii'); d.copy(b, 8); b.writeUInt32BE(zlib.crc32(b.subarray(4, 8 + d.length)) >>> 0, 8 + d.length); return b; };
  const ih = Buffer.alloc(13); ih.writeUInt32BE(w, 0); ih.writeUInt32BE(h, 4); ih[8] = 8; ih[9] = 2;
  return Buffer.concat([Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]), chunk('IHDR', ih), chunk('IDAT', zlib.deflateSync(raw, { level: 9 })), chunk('IEND', Buffer.alloc(0))]);
}

// ---------------------------------------------------------------- synthetic band: 40 m around 7.074 MHz, 240 bins of 100 Hz (span 24 kHz)
const BINS = 240, CENTRE = 120;
const r0 = rng(705);
const FT8 = Array.from({ length: 15 }, () => ({ f: CENTRE + 3 + r0() * 26, a: 0.34 + r0() * 0.6, slot: r0() < 0.5 ? 0 : 1 }));
const CWBITS = '1011101110001010111000101110100011101110111000101000111010001'.split('').map(Number);
const FORMANT = Array.from({ length: 28 }, (_, i) => 0.35 + 0.65 * Math.abs(Math.sin(i * 0.55 + 0.4)) * Math.exp(-i / 40));
function vnoise(t, cell, seed) { const i = Math.floor(t / cell), f = t / cell - i; const h = (n) => rng(seed + n * 7919)(); return h(i) + (h(i + 1) - h(i)) * f; }
// rows[0] = newest. tx > 0: the newest `tx` rows are our own SSB transmission (only the pass band is filled).
function genRows(n, dt, seed, tx = 0) {
  const r = rng(seed), rows = [], T0 = 1000.3;
  for (let k = 0; k < n; k++) {
    const t = T0 - k * dt, row = new Float32Array(BINS);
    const add = (b, v) => { if (b >= 0 && b < BINS && v > row[b]) row[b] = v; };
    for (let b = 0; b < BINS; b++) row[b] = 0.07 + 0.075 * r() + 0.02 * Math.sin(b / 37);
    if (k < tx) {
      const e = Math.max(0, vnoise(t, 0.35, 11) * 1.5 - 0.25);
      for (let i = 3; i < 27; i++) add(CENTRE + i, e * FORMANT[i] * (0.75 + 0.5 * r()));
      rows.push(row); continue;
    }
    const slot = Math.floor(t / 15) % 2, inSlot = (t % 15) < 12.64;
    for (const s of FT8) if (s.slot === slot && inSlot) for (let d = -1; d <= 2; d++) { const b = Math.floor(s.f) + d; add(b, s.a * Math.max(0, 1 - Math.abs(b - s.f) / 0.9) * (0.9 + 0.1 * r())); }
    add(58, 0.5 + 0.08 * Math.sin(t / 3)); add(57, 0.2); add(59, 0.2);                       // a steady carrier at -6.2 kHz
    if (CWBITS[Math.floor(t / 0.21) % CWBITS.length]) { add(85, 0.72); add(84, 0.25); add(86, 0.25); }   // CW at -3.5 kHz
    const m = r() < 0.5; add(m ? 30 : 32, 0.6); add(m ? 32 : 30, 0.16);                        // RTTY at -9 kHz
    const e = Math.max(0, vnoise(t, 0.4, 3) * 1.5 - 0.3);                                      // SSB voice at +7 .. +9.7 kHz
    for (let i = 0; i < 28; i++) add(190 + i, e * FORMANT[27 - i] * (0.7 + 0.6 * r()));
    add(228, 0.3 + 0.05 * r());
    rows.push(row);
  }
  return rows;
}
const smooth = (rows, n) => { const o = new Float32Array(BINS); for (let b = 0; b < BINS; b++) { let s = 0; for (let k = 0; k < n; k++) s += rows[k][b]; o[b] = s / n; } return o; };

// 2D waterfall: one screen row per history line, 2 px a bin (what the firmware does: scroll + one new line)
function waterfall(rows, h, ramp) {
  const buf = Buffer.alloc(W * h * 3);
  for (let y = 0; y < h; y++) for (let b = 0; b < BINS; b++) {
    const c = rampRGB(ramp, (rows[y][b] - 0.02) / 0.86);
    for (let d = 0; d < 2; d++) { const o = (y * W + b * 2 + d) * 3; buf[o] = c[0]; buf[o + 1] = c[1]; buf[o + 2] = c[2]; }
  }
  return png(W, h, buf);
}
// 3D waterfall: rows drawn back to front; per column one interpolated sample, a vertical fill to the row's base line
// (hides the rows behind it) and the trace pixel. One multiply per pixel, no blending, no z-buffer.
function waterfall3d(rows, h, P, pb) {
  const buf = Buffer.alloc(W * h * 3), bg = hex(P.bg), sh = hex(P.shade), mk = hex(P.accent), mkd = [122, 85, 16];
  for (let i = 0; i < W * h; i++) { buf[i * 3] = bg[0]; buf[i * 3 + 1] = bg[1]; buf[i * 3 + 2] = bg[2]; }
  const put = (x, y, c) => { if (x >= 0 && x < W && y >= 0 && y < h) { const o = (y * W + x) * 3; buf[o] = c[0]; buf[o + 1] = c[1]; buf[o + 2] = c[2]; } };
  const N = rows.length, sB = 0.58, yF = h - 15, yBk = 60, yv = (yBk - yF * sB) / (1 - sB), c = (1 / sB - 1) / (N - 1);
  for (let k = N - 1; k >= 0; k--) {
    const s = 1 / (1 + k * c), yb = Math.round(yv + (yF - yv) * s), amp = 50 * s, dimf = 0.4 + 0.6 * (s - sB) / (1 - sB);
    const xl = Math.ceil(240 - 240 * s), xr = Math.floor(240 + 240 * s) - 1;
    let py = null;
    for (let x = xl; x <= xr; x++) {
      const fb = (x - 240) / s / 2 + CENTRE, b0 = Math.max(0, Math.min(BINS - 2, Math.floor(fb))), t = Math.max(0, Math.min(1, fb - b0));
      const v = rows[k][b0] + (rows[k][b0 + 1] - rows[k][b0]) * t, vn = Math.max(0, Math.min(1, (v - 0.115) / 0.8));
      const y = yb - Math.round(vn * amp), inPb = fb >= CENTRE + pb[0] && fb <= CENTRE + pb[1], isMk = x === 240;
      const fillc = isMk ? mkd : inPb ? sh : bg;
      for (let yy = y + 1; yy <= yb; yy++) put(x, yy, fillc);
      const col = isMk ? mk : rampRGB(P.ramp, 0.3 + vn * 0.7).map((q, j) => Math.round(bg[j] + (q - bg[j]) * dimf));
      const y0 = py === null ? y : Math.min(y, py + (py < y ? 1 : 0)), y1 = py === null ? y : Math.max(y, py - (py > y ? 1 : 0));
      for (let yy = Math.min(y0, y); yy <= Math.max(y1, y); yy++) put(x, yy, col);
      py = y;
    }
  }
  return png(W, h, buf);
}

// ---------------------------------------------------------------- SVG helpers
const esc = (s) => String(s).replace(/&/g, '&amp;').replace(/</g, '&lt;');
const rect = (x, y, w, h, fill, o = {}) => `<rect x="${x}" y="${y}" width="${w}" height="${h}" fill="${fill}"${o.rx ? ` rx="${o.rx}"` : ''}${o.stroke ? ` stroke="${o.stroke}" stroke-width="${o.sw || 1}"` : ''}/>`;
const text = (x, y, s, size, weight, fill, anchor = 'start') => `<text x="${x}" y="${y}" font-family="Nunito, 'Nunito Sans', 'Segoe UI', Arial, sans-serif" font-size="${size}" font-weight="${weight}" fill="${fill}" text-anchor="${anchor}">${esc(s)}</text>`;
const img = (y, h, data) => `<image x="0" y="${y}" width="${W}" height="${h}" image-rendering="pixelated" href="data:image/png;base64,${data.toString('base64')}"/>`;
// a chip: the control IS its value. sel = this chip's picker is open.
function chip(P, x, y, w, h, value, o = {}) {
  let s = rect(x + (o.sel || o.outline ? 0.5 : 0), y + (o.sel || o.outline ? 0.5 : 0), w - (o.sel || o.outline ? 1 : 0), h - (o.sel || o.outline ? 1 : 0), o.sel ? P.sel : P.surface, { rx: 6, stroke: o.sel ? P.accent : o.outline ? P.line : null, sw: o.sel ? 1.5 : 1 });
  const size = o.size || (value.length > 4 ? 15 : 19), by = y + h / 2 + size * 0.36;
  if (o.prefix) { s += text(x + w / 2 - 6, by - 1, o.prefix, 11, 600, P.dim, 'end'); s += text(x + w / 2 - 1, by, value, size, 800, o.sel ? P.accent : P.text, 'start'); }
  else s += text(x + w / 2, by, value, size, 800, o.sel ? P.accent : P.text, 'middle');
  return s;
}
// frequency in fixed digit cells (tabular, as the firmware draws it), 1 Hz resolution. groups = [GHz,] MHz, kHz, Hz.
// Everything left of the kHz group (MHz, or GHz.MHz) is drawn in the accent = the BAND target; the Hz group is small.
function freq(P, x, base, groups, o = {}) {
  const S = o.size || 52, s2 = o.small || 34, pitch = Math.round(S * 0.6), p2 = Math.round(s2 * 0.6), dot = Math.round(S * 0.24), sdot = Math.round(S * 0.2);
  const nb = groups.length - 2, bandW = groups.slice(0, nb).join('').length * pitch + (nb - 1) * dot;
  let s = '', cx = x, hzX = 0;
  const cell = (ch, size, p, col, w = 700) => { s += text(cx + p / 2, base, ch, size, w, col, 'middle'); cx += p; };
  if (o.bandOpen) s += rect(x - 4, base - S * 0.74 - 6, bandW + 8, S * 0.74 + 14, P.sel, { rx: 6, stroke: P.accent, sw: 1.5 });
  groups.forEach((g, i) => {
    const last = i === groups.length - 1;
    if (i) cell('.', last ? s2 : S, last ? sdot : dot, i < nb ? P.accent : P.dim);
    if (last) hzX = cx;
    for (const ch of g) last ? cell(ch, s2, p2, P.dim, 600) : cell(ch, S, pitch, i < nb ? P.accent : P.text);
  });
  s += rect(hzX + 3, base + 5, p2 - 6, 2, P.text);                         // tuning step = 100 Hz: the bar under that digit
  if (cx > (o.limit || W - 8)) throw new Error('frequency does not fit: ends at ' + cx);
  return { svg: s, end: cx };
}
function svgDoc(P, body, title) {
  return `<svg xmlns="http://www.w3.org/2000/svg" width="${W}" height="${H}" viewBox="0 0 ${W} ${H}" role="img" aria-label="${esc(title)}">\n<title>${esc(title)}</title>\n${rect(0, 0, W, H, P.bg)}\n${body}\n</svg>\n`;
}

// ---------------------------------------------------------------- shared pieces
// status row (y 0..20) + frequency (x 8..328) + the two value chips (y 26..70).
// Digit size by the number of groups, not by the value: below 1 GHz 52 / 34 px, from 1 GHz (12 digits) 44 / 28 px.
const F_HF = ['7', '074', '000'], F_10G = ['10', '368', '100', '000'], F_MAX = ['999', '999', '999', '999'];
function header(P, o = {}) {
  const f = o.f || F_HF, big = f.length > 3 ? [44, 28] : [52, 34];
  let s = '';
  s += text(8, 15, '20:41z', 11, 600, P.dim);
  if (o.rit) s += text(64, 15, 'RIT +120', 11, 700, P.text);
  s += text(386, 15, '13.7 V', 11, 600, P.dim, 'end') + text(424, 15, '10 W', 11, o.tx ? 800 : 600, o.tx ? P.text : P.dim, 'end');
  s += o.tx ? rect(432, 3, 40, 16, P.tx, { rx: 4 }) + text(452, 15, 'TX', 11, 800, P.bg, 'middle')
            : rect(432.5, 3.5, 39, 15, 'none', { rx: 4, stroke: P.line }) + text(452, 15, 'RX', 11, 800, P.text, 'middle');
  s += freq(P, 8, 66, f, { size: big[0], small: big[1], bandOpen: o.open === 'band', limit: 328 }).svg;
  s += chip(P, 336, 26, 64, 44, 'USB', { sel: o.open === 'mode' });
  s += chip(P, 404, 26, 64, 44, '2.4k', { sel: o.open === 'filter' });
  return s;
}
// S-meter row (y 76..98). IARU R1: S1..S9 in 6 dB steps, then dB over S9. v = S units (9 + dB/…); here in px.
function meterRow(P, o = {}) {
  const x0 = 64, x9 = 309, x1 = 472, sx = (su, db = 0) => su <= 9 ? x0 + (x9 - x0) * su / 9 : x9 + (x1 - x9) * db / 60;
  let s = '';
  if (o.tx) {
    const xe = 388;                                                     // Po bar (10 W = full scale), SWR as a number at the right
    s += text(8, 91, '10 W', 14, 800, P.text) + rect(x0, 83, xe - x0, 4, P.line, { rx: 2 }) + rect(x0, 83, xe - x0, 4, P.data, { rx: 2 });
    for (const [w, l] of [[0, '0'], [2.5, '2.5'], [5, '5'], [7.5, '7.5'], [10, '10']]) s += text(x0 + (xe - x0) * w / 10, 98, l, 10, 600, P.dim, w === 0 ? 'start' : w === 10 ? 'end' : 'middle');
    s += text(472, 91, 'SWR 1.2', 14, 800, P.text, 'end');
    return s;
  }
  s += text(8, 91, 'S9+10', 14, 800, P.text);
  s += rect(x0, 83, x1 - x0, 4, P.line, { rx: 2 }) + rect(x0, 83, sx(10, 10) - x0, 4, P.data, { rx: 2 }) + rect(sx(10, 22), 81, 2, 8, P.text);
  for (const su of [1, 3, 5, 7, 9]) s += text(sx(su), 98, su, 10, su === 9 ? 800 : 600, su === 9 ? P.text : P.dim, 'middle');
  for (const db of [20, 40, 60]) s += text(sx(10, db), 98, '+' + db, 10, 600, P.dim, db === 60 ? 'end' : 'middle');
  return s;
}
// frequency scale: absolute below 1 GHz; from 1 GHz offsets from the dial (the absolute value is in the header)
function scale(P, y, rel) {
  const L = rel ? ['\u221212 kHz', '\u22126', '0', '+6', '+12 kHz'] : ['7.062', '7.068', '7.074', '7.080', '7.086'];
  let s = '';
  for (const [x, i, a] of [[4, 0, 'start'], [120, 1, 'middle'], [360, 3, 'middle'], [476, 4, 'end']]) s += text(x, y, L[i], 10, 600, P.dim, a);
  return s + text(240, y, L[2], 10, 800, P.accent, 'middle');
}
// live spectrum (y .. y+h): pass band shade, filled trace, tuned-frequency marker
function spectrum(P, live, y, h, pb, o = {}) {
  let s = rect(240 + pb[0] * 2, y, (pb[1] - pb[0]) * 2, h, P.shade);
  let pts = '';
  for (let b = 0; b < BINS; b++) { const v = Math.max(0, Math.min(1, (live[b] - 0.06) / 0.66)); pts += `${b * 2 + 1},${(y + h - 1 - v * (h - 4)).toFixed(1)} `; }
  s += `<polygon points="0,${y + h} ${pts}${W},${y + h}" fill="${P.fill}"/>`;
  s += `<polyline points="${pts}" fill="none" stroke="${o.trace || P.data}" stroke-width="1"/>`;
  s += rect(240 + pb[0] * 2, y + h - 2, (pb[1] - pb[0]) * 2, 2, P.accent);          // pass band bracket on the spectrum / waterfall border
  return s;
}
const marker = (P, y0, y1) => rect(240, y0, 1, y1 - y0, P.accent);
const PB = [3, 27];                                                                   // USB FIL2 = 300 .. 2700 Hz, in 100 Hz bins

// ---------------------------------------------------------------- the screens
const screens = {};

const scrA = (f) => (P = DARK) => {
  const rows = genRows(120, 0.2, 1);
  return header(P, { f }) + meterRow(P) + scale(P, 110, f && f.length > 3) + spectrum(P, smooth(rows, 3), 112, 48, PB) + img(160, 112, waterfall(rows, 112, P.ramp)) + marker(P, 112, 272);
};
screens['A_waterfall_2d'] = { title: 'Variant A: 2D waterfall dominant', make: scrA(F_HF) };
screens['A_freq_10GHz'] = { title: 'Variant A at 10.368 GHz', make: scrA(F_10G) };
screens['A_freq_999GHz'] = { title: 'Variant A, worst case 999.999.999.999 Hz', make: scrA(F_MAX) };

screens['A_waterfall_2d_tx'] = { title: 'Variant A while transmitting', make: (P = DARK) => {
  const rows = genRows(120, 0.2, 1, 34);
  return header(P, { tx: 1 }) + meterRow(P, { tx: 1 }) + scale(P, 110) + spectrum(P, smooth(rows, 3), 112, 48, PB, { trace: P.tx }) + img(160, 112, waterfall(rows, 112, P.ramp)) + marker(P, 112, 272);
} };

const scrB = (f) => (P = DARK) => {
  const rows = genRows(60, 0.5, 2);
  let s = header(P, { f }) + img(76, 196, waterfall3d(rows, 196, P, PB));
  s += text(8, 99, 'S9+10', 19, 800, P.text) + text(8, 113, '\u221263 dBm', 11, 600, P.dim);
  s += rect(8, 120, 72, 4, P.line, { rx: 2 }) + rect(8, 120, 50, 4, P.data, { rx: 2 }) + rect(60, 118, 2, 8, P.text);
  s += text(472, 99, '24 kHz', 14, 800, P.text, 'end') + text(472, 113, '2 lines/s', 11, 600, P.dim, 'end');
  return s + scale(P, 268, f && f.length > 3);
};
screens['B_waterfall_3d'] = { title: 'Variant B: 3D waterfall', make: scrB(F_HF) };
screens['B_freq_999GHz'] = { title: 'Variant B, worst case 999.999.999.999 Hz', make: scrB(F_MAX) };

// C: the frequency owns the full width at ONE size (62 / 40 px) for every frequency; the S-meter is the third slot of the chip row
const scrC = (f) => (P = SUN) => {
  const rows = genRows(76, 0.2, 1);
  let s = '';
  s += text(8, 15, '20:41z', 12, 700, P.dim) + text(386, 15, '13.7 V', 12, 700, P.dim, 'end') + text(424, 15, '10 W', 12, 700, P.dim, 'end');
  s += rect(432.5, 3.5, 39, 15, 'none', { rx: 4, stroke: P.text }) + text(452, 15, 'RX', 11, 800, P.text, 'middle');
  s += freq(P, 8, 78, f, { size: 62, small: 40 }).svg;
  s += chip(P, 8, 96, 150, 52, 'USB', { outline: 1, size: 24 }) + chip(P, 165, 96, 150, 52, '2.4k', { outline: 1, size: 24 });
  s += text(322, 122, 'S9+10', 24, 800, P.text);
  s += rect(322, 132, 150, 8, P.fill, { rx: 3 }) + rect(322, 132, 106, 8, P.text, { rx: 3 }) + rect(412, 130, 2, 12, P.bg);
  s += text(413, 111, '9', 10, 800, P.dim, 'middle') + text(472, 111, '+60', 10, 800, P.dim, 'end');
  s += spectrum(P, smooth(rows, 3), 156, 40, PB) + img(196, 76, waterfall(rows, 76, P.ramp)) + marker(P, 156, 272);
  return s;
};
screens['C_outdoor'] = { title: 'Variant C: outdoor, high contrast', make: scrC(F_HF) };
screens['C_freq_999GHz'] = { title: 'Variant C, worst case 999.999.999.999 Hz', make: scrC(F_MAX) };

const BANDS = [['630m', '0.474 USB'], ['160m', '1.850 LSB'], ['80m', '3.700 LSB'], ['60m', '5.357 USB'], ['40m', '7.074 USB'], ['30m', '10.136 USB'], ['20m', '14.230 USB'], ['17m', '18.100 USB'], ['15m', '21.074 USB'], ['12m', '24.915 USB'], ['10m', '28.500 USB'], ['6m', '50.313 USB'], ['4m', '70.200 USB'], ['2m', '144.300 USB'], ['70cm', '432.200 USB']];
function tile(P, x, y, w, h, l1, l2, on, o = {}) {
  const sz = o.size || 19, c = y + h / 2;
  return rect(x + (on ? 0.75 : 0), y + (on ? 0.75 : 0), w - (on ? 1.5 : 0), h - (on ? 1.5 : 0), on ? P.sel : P.surface, { rx: 6, stroke: on ? P.accent : null, sw: 1.5 })
    + text(x + w / 2, l2 ? c - 2 + (sz - 19) * 0.2 : c + sz * 0.36, l1, sz, 800, on ? P.accent : P.text, 'middle')
    + (l2 ? text(x + w / 2, c + 15 + (sz - 19) * 0.35, l2, 11, 600, on ? P.text : P.dim, 'middle') : '');
}
screens['sheet_band'] = { title: 'BAND menu, opened by a tap on the MHz digits', make: (P = DARK) => {
  let s = header(P, { open: 'band' }) + rect(0, 76, W, 1, P.line);
  BANDS.forEach(([b, f], i) => { s += tile(P, 8 + (i % 5) * 94, 84 + Math.floor(i / 5) * 62, 88, 56, b, f, b === '40m'); });
  return s;
} };
screens['sheet_mode'] = { title: 'Mode picker, opened by a tap on the mode chip', make: (P = DARK) => {
  let s = header(P, { open: 'mode' }) + rect(0, 76, W, 1, P.line);
  [['LSB'], ['USB'], ['CW', '600 Hz pitch'], ['CW-R', '600 Hz pitch'], ['RTTY', '170 Hz shift'], ['RTTY-R', '170 Hz shift'], ['AM'], ['FM', '12.5 k step'], ['WFM'], ['DV']]
    .forEach(([m, sub], i) => { s += tile(P, 8 + (i % 5) * 94, 84 + Math.floor(i / 5) * 93, 88, 87, m, sub, m === 'USB', { size: m.length > 4 ? 17 : 22 }); });
  return s;
} };
screens['sheet_filter'] = { title: 'Filter picker, opened by a tap on the filter chip', make: (P = DARK) => {
  let s = header(P, { open: 'filter' }) + rect(0, 76, W, 1, P.line);
  [['3.0k', '0 – 3000 Hz', 0, 3000], ['2.4k', '300 – 2700 Hz', 300, 2700], ['1.8k', '600 – 2400 Hz', 600, 2400]].forEach(([w, r, lo, hi], i) => {
    const x = 8 + i * 157, on = i === 1, c = on ? P.accent : P.data;
    s += rect(x + (on ? 0.75 : 0), 84 + (on ? 0.75 : 0), 150 - (on ? 1.5 : 0), 180 - (on ? 1.5 : 0), on ? P.sel : P.surface, { rx: 6, stroke: on ? P.accent : null, sw: 1.5 });
    s += text(x + 75, 134, w, 34, 800, on ? P.accent : P.text, 'middle') + text(x + 75, 156, r, 11, 600, on ? P.text : P.dim, 'middle');
    // pass band drawn to scale: 0 .. 3.2 kHz over 120 px, the carrier at the left tick
    const bx = x + 15, by = 232, px = (hz) => bx + hz * 120 / 3200;
    s += rect(bx, by, 120, 1, P.dim) + rect(bx, by - 46, 1, 52, P.dim);
    s += `<polygon points="${px(lo) - 3},${by} ${px(lo) + 3},${by - 36} ${px(hi) - 3},${by - 36} ${px(hi) + 3},${by}" fill="${on ? '#5A3F0C' : P.fill}" stroke="${c}" stroke-width="1.5" stroke-linejoin="round"/>`;
    s += text(bx, by + 16, '0', 10, 600, P.dim, 'middle') + text(px(3000), by + 16, '3 kHz', 10, 600, P.dim, 'middle');
  });
  return s;
} };

// ---------------------------------------------------------------- write
fs.mkdirSync(path.join(OUT, 'svg'), { recursive: true }); fs.mkdirSync(path.join(OUT, 'png'), { recursive: true });
let Resvg = null;
try { ({ Resvg } = await import('@resvg/resvg-js')); } catch { console.log('no @resvg/resvg-js: SVG only'); }
for (const [name, sc] of Object.entries(screens)) {
  const P = name.startsWith('C_') ? SUN : DARK, svg = svgDoc(P, sc.make(), 'open705 ' + sc.title);
  fs.writeFileSync(path.join(OUT, 'svg', name + '.svg'), svg);
  if (Resvg && FONTS) {
    const r = new Resvg(svg, { font: { fontFiles: fs.readdirSync(FONTS).filter((f) => /^Nunito-\d+\.ttf$/.test(f)).map((f) => path.join(FONTS, f)), loadSystemFonts: false, defaultFontFamily: 'Nunito' }, shapeRendering: 2, textRendering: 2, imageRendering: 1 });
    fs.writeFileSync(path.join(OUT, 'png', name + '.png'), r.render().asPng());
  }
  console.log(name, (svg.length / 1024).toFixed(0) + ' kB');
}
console.log('\ncontrast against bg (WCAG 2.x):');
for (const [P, n] of [[DARK, 'dark'], [SUN, 'outdoor']]) {
  console.log(' ' + n + ': ' + ['text', 'dim', 'accent', 'data', 'tx', 'line', 'surface'].map((k) => `${k} ${P[k]} ${contrast(P[k], P.bg).toFixed(1)}`).join(' | '));
  console.log('   text on surface ' + contrast(P.text, P.surface).toFixed(1) + ', dim on surface ' + contrast(P.dim, P.surface).toFixed(1) + ', accent on sel ' + contrast(P.accent, P.sel).toFixed(1) + ', bg on tx ' + contrast(P.bg, P.tx).toFixed(1));
}
