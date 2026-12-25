#!/bin/sh
# Fixtures of the RADE V2 cases of fw-fdv (emu/fw/test_fw_fdv.py rx_radev2 / tx_radev2; docs/FREEDV_RADE.md section 12), made with the
# A9 harness (tools/rade/arm: rade_c 9d7a950's V2 transmitter / receiver with the int8 weights + the mini-FARGAN, the firmware's
# flags and NEON kernels, on the emulated Cortex-A9) - the same code the firmware's module RADE runs. From the repository root:
#   sh emu/fw/radegen.sh          (needs tools/rade/arm.sh build8m done; Docker only)
# emu/fw/fixtures/fdv/
#   speech16.s16.gz     hts1a of codec2 (the speech.s16.gz fixture, LGPL-2.1 with codec2) twice, 6 s, 8 -> 16 kS/s: the microphone
#   tx_RADEV2.s16.gz    rade_tx_v2 (TX band-pass on) of it, the real part x 16384 (rade_api.h RADE_INT16_SCALE), without the EOO
#                       frame: the modem samples the firmware must hand to apath_tx_write; also the RX case's signal
#   rx_RADEV2.s16.gz    rade_rx_v2 + mini-FARGAN of tx_RADEV2 (real input: imaginary part 0, x 2 / 16384, as rade_c's real path):
#                       16 kS/s speech, the reference for the envelope comparison
set -e
cd "$(dirname "$0")/../.."
R="${RADE_DIR:-/data/claude/rade-open705}"; O=emu/fw/fixtures/fdv; T="$R/q/fixt"; mkdir -p "$T"
D="docker run --rm --label owner=claude --user $(id -u):$(id -g) -e HOME=/tmp -v $PWD:/work -v $R:/r -w /work"
$D --name open705-radegen-a o705-radeloss:1 python3 -I -c "
import gzip, numpy as np
x = np.frombuffer(gzip.open('$O/speech.s16.gz').read(), dtype='<i2').astype(np.float64)
x = np.concatenate([x, x])
h = np.sinc(np.arange(-64, 65) / 2.0) * np.hamming(129)          # 8 -> 16 kS/s: zero stuffing + a half-band low-pass
y = np.zeros(2 * len(x)); y[::2] = x
y = np.convolve(y, h, mode='same')
np.clip(np.round(y), -32767, 32767).astype('<i2').tofile('/r/q/fixt/speech16.s16')
print('speech16', len(y))"
tools/rade/arm.sh decode v2_8m q/fixt/speech16.s16 q/fixt/tx.iq q/fixt/txf.f32
$D --name open705-radegen-b o705-radeloss:1 python3 -I -c "
import numpy as np
iq = np.fromfile('/r/q/fixt/tx.iq', dtype=np.complex64)[:-1920]        # (the harness appends the EOO frame + a zero frame: 2 x 960)
v = np.real(iq).astype(np.float64) * 16384.0
s = np.clip(np.where(v >= 0, np.floor(v + 0.5), np.ceil(v - 0.5)), -32767, 32767).astype('<i2')
s.tofile('/r/q/fixt/tx.s16')
c = np.zeros(len(s), dtype=np.complex64); c.real = s.astype(np.float32) * (2.0 / 16384.0)
c.tofile('/r/q/fixt/rxin.iq')
print('tx', len(s))"
tools/rade/arm.sh decode v2_8m q/fixt/rxin.iq q/fixt/rx.s16 q/fixt/rxf.f32
gzip -9 -n -c "$T/speech16.s16" > $O/speech16.s16.gz; gzip -9 -n -c "$T/tx.s16" > $O/tx_RADEV2.s16.gz; gzip -9 -n -c "$T/rx.s16" > $O/rx_RADEV2.s16.gz
ls -l $O/speech16.s16.gz $O/tx_RADEV2.s16.gz $O/rx_RADEV2.s16.gz
