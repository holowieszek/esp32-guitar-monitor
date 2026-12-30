#!/usr/bin/env python3
"""Delay of every chirp recorded by latency_probe: analyse_latency.py OUT [OUT ...]   (paths without extension)

Delay = arrival of the chirp at the sound card input minus the start of the JACK cycle that produced it, plus the chirp's
position in the period. Writes OUT.delays.csv."""
import csv, json, sys
import numpy as np

FS, CL = 48000, 192
t = np.arange(CL) / FS; T = CL / FS
REF = (0.5 - 0.5 * np.cos(2 * np.pi * np.arange(CL) / (CL - 1))) * np.sin(2 * np.pi * (1000 * t + 7000 * t * t / (2 * T)))
REF /= np.sqrt((REF ** 2).sum())

for base in sys.argv[1:]:
    x = np.fromfile(base + ".raw", "<i2").reshape(-1, 2) / 32768
    st = np.loadtxt(base + ".stamps.csv", delimiter=",", skiprows=1)
    ev = np.loadtxt(base + ".chirps.csv", delimiter=",", skiprows=1)
    meta = json.load(open(base + ".json"))
    f, ts = st[:, 0], st[:, 1]; t0 = ts[0]; keep = np.arange(len(f)) > 20
    for _ in range(4):                                   # straight line, outliers dropped
        k, b = np.polyfit(f[keep], ts[keep] - t0, 1); r = ts - t0 - (k * f + b)
        keep &= np.abs(r) < max(4 * r[keep].std(), 2e-5)
    rows = []
    for i, (cy, off, per) in enumerate(ev):
        start = cy + off / FS; s0 = int((start - t0 - b) / k)
        best = None
        for c in range(2):
            seg = x[max(s0, 0):s0 + int(.08 * FS) + CL, c]
            if len(seg) < 2 * CL: continue
            seg = seg - seg.mean(); m = np.correlate(seg, REF, "valid"); a = np.abs(m); p = int(a.argmax())
            q = a[p] / np.sqrt((seg[p:p + CL] ** 2).sum() + 1e-12)      # 1 = the chirp and nothing else
            snr = a[p] / (np.median(a) + 1e-12)
            if best is None or a[p] > best[0]:
                d = 0
                if 0 < p < len(a) - 1:
                    y0, y1, y2 = a[p - 1:p + 2]; d = .5 * (y0 - y2) / (y0 - 2 * y1 + y2)
                best = (a[p], (k * (max(s0, 0) + p + d) + b + t0 - start) * 1e3, q, snr, "LR"[c])
        if best: rows.append((i, start, int(off), best[1], best[2], best[3], best[4]))
    with open(base + ".delays.csv", "w", newline="") as h:
        w = csv.writer(h); w.writerow("chirp,start_monotonic_s,offset_frames,delay_ms,match,peak_to_median,channel".split(","))
        w.writerows((i, f"{s:.6f}", o, f"{d:.3f}", f"{q:.3f}", f"{n:.1f}", c) for i, s, o, d, q, n, c in rows)
    good = np.array([r[3] for r in rows if r[4] > .6]); al = np.array([r[3] for r in rows])
    print(base.split("/")[-1], "period", meta["jack_period"], "| clock fit: rate %.2f Hz, residual %.0f us, used %d/%d" % (1 / k, r[keep].std() * 1e6, keep.sum(), len(f)))
    print("  chirps %d, clear %d, match median %.2f" % (len(ev), len(good), np.median([r[4] for r in rows])))
    if len(good): print("  delay ms: median %.2f  mean %.2f  min %.2f  max %.2f  sd %.2f" % (np.median(good), good.mean(), good.min(), good.max(), good.std()))
    print("  all:", " ".join("%.1f%s" % (r[3], "" if r[4] > .6 else "?") for r in rows))
