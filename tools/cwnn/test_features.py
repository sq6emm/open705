"""The firmware's front end (cwnn.c at 8 kS/s) against EMMdecoder's (nn/features.py at 12 kS/s, what the network was
trained on): the normalised 32-bin strip around a station, frame by frame.

    python -I test_features.py EMM_NN_DIR CW_NN_BIN file.wav tone_hz SCRATCH
prints the mean / 99th percentile |difference| and the correlation; exit 1 if the mean difference is over 0.05.
"""
import os
import subprocess
import sys
import wave

import numpy as np
from scipy.signal import resample_poly


def main():
    nn_dir, binary, wav, tone, tmp = sys.argv[1], sys.argv[2], sys.argv[3], float(sys.argv[4]), sys.argv[5]
    sys.path.insert(0, nn_dir)
    from features import Norm, spectrum, strip   # EMMdecoder nn/features.py
    with wave.open(wav) as w:
        assert w.getframerate() == 12000
        x = np.frombuffer(w.readframes(w.getnframes()), "<i2").astype(np.float64)[:12000 * 29]
    ref = Norm()(strip(spectrum(x.astype(np.float32)), tone))
    raw = os.path.join(tmp, "feat.s16")
    np.clip(np.round(resample_poly(x, 2, 3)), -32768, 32767).astype("<i2").tofile(raw)
    out = os.path.join(tmp, "feat.f32")
    subprocess.run([binary, "--feat", raw, str(tone), out], check=True, capture_output=True)
    got = np.fromfile(out, "<f4").reshape(-1, 32)
    n = min(len(got), len(ref))
    d = np.abs(got[:n] - ref[:n])
    c = np.corrcoef(got[:n].ravel(), ref[:n].ravel())[0, 1]
    print(f"{os.path.basename(wav)} tone {tone}: {n} frames, mean |diff| {d.mean():.4f}, p99 {np.percentile(d, 99):.4f}, corr {c:.4f}")
    sys.exit(0 if d.mean() < 0.05 else 1)


if __name__ == "__main__":
    main()
