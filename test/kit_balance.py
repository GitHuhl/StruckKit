#!/usr/bin/env python3
"""Loudness of each kit piece in kit_balance_*.wav (written by pm-drumkit-render).

Each stroke's level is its maximum momentary loudness (ITU-R BS.1770 K-weighting, 400 ms window,
stereo sum), the measure a listener's sense of "how loud was that hit" tracks best. Printed in LU
relative to the snare. The levels come from the physics (pressure at 1 m, see "Radiation: the
heads' sound at 1 m" in DrumKitModule.cpp); nothing per piece is trimmed.

usage: kit_balance.py <render dir>
"""
import sys, math
import numpy as np

SR = 48000
NAMES = ["kick", "snare", "rimshot", "tom floor", "tom mid", "tom high",
         "hat closed", "hat half", "hat open", "crash 1", "crash 2", "ride", "ride bell"]

def read(path):
    b = open(path, "rb").read()
    i = b.find(b"data")
    x = np.frombuffer(b[i + 8:], dtype=np.float32)
    return x[0::2].astype(np.float64), x[1::2].astype(np.float64)

def biquad(x, b, a):
    y = np.zeros_like(x); x1 = x2 = y1 = y2 = 0.0
    for n, v in enumerate(x):
        o = b[0] * v + b[1] * x1 + b[2] * x2 - a[1] * y1 - a[2] * y2
        x2, x1, y2, y1 = x1, v, y1, o
        y[n] = o
    return y

# BS.1770 K-weighting at 48 kHz
SHELF = ([1.53512485958697, -2.69169618940638, 1.19839281085285], [1.0, -1.69065929318241, 0.73248077421585])
HPF   = ([1.0, -2.0, 1.0], [1.0, -1.99004745483398, 0.99007225036621])

def kweight(x):
    return biquad(biquad(x, *SHELF), *HPF)

def momentary_max(L, R, t0, dur=2.9):
    a, b = int(t0 * SR), int((t0 + dur) * SR)
    l, r = kweight(L[a:b]), kweight(R[a:b])
    p = l * l + r * r
    w = int(0.4 * SR)
    c = np.concatenate([[0.0], np.cumsum(p)])
    ms = (c[w:] - c[:-w]) / w
    return -0.691 + 10 * math.log10(max(ms.max(), 1e-12))

def main(d):
    for tag in ("f", "mp"):
        L, R = read(f"{d}/kit_balance_{tag}.wav")
        starts = [0.1 + 3.0 * i for i in range(11)]
        off = 0.1 + 3.0 * 11 - 0.1
        starts += [off + 0.1, off + 3.1]
        lv = [momentary_max(L, R, t - 0.05) for t in starts]
        ref = lv[1]
        print(f"velocity {'0.75' if tag == 'f' else '0.375'} (snare at {ref:.1f} LUFS momentary):")
        for n, v in zip(NAMES, lv):
            print(f"  {n:<11} {v - ref:+6.1f} LU")

if __name__ == "__main__":
    main(sys.argv[1])
