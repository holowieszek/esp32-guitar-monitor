#!/usr/bin/env python3
"""Synthesize a short guitar demo (plucked strings: clean arpeggio, then a driven riff): make_guitar_demo.py OUT.wav"""
import array
import math
import random
import sys
import wave

FS = 48000
random.seed(1)


def pluck(out, start, midi, dur, gain, bright=0.5, damp=0.4985):
    """Karplus-Strong string with a fractional delay, mixed into out."""
    period = FS / (440 * 2 ** ((midi - 69) / 12)) - 0.5
    n = int(period)
    frac = period - n
    buf, y = [], 0.0
    for _ in range(n + 1):
        y += bright * (random.uniform(-1, 1) - y)
        buf.append(y)
    mean = sum(buf) / len(buf)
    buf = [b - mean for b in buf]
    size, i, last = n + 1, 0, 0.0
    s0, total = int(start * FS), int(dur * FS)
    for k in range(total):
        a = buf[i]
        b = buf[(i + 1) % size]
        x = a * frac + b * (1 - frac)
        buf[i] = damp * (x + last)
        last = x
        i = (i + 1) % size
        if s0 + k < len(out):
            out[s0 + k] += gain * x * min(1.0, (total - k) / 960)


clean, drive = [0.0] * (8 * FS), [0.0] * (int(8.5 * FS))
for bar, chord in enumerate(([40, 52, 55, 59, 64], [36, 48, 55, 60, 64], [43, 50, 55, 59, 67], [38, 50, 57, 62, 66])):
    t = bar * 2.0
    pluck(clean, t, chord[0], 2.0, 0.8)
    for j, s in enumerate((1, 2, 3, 4, 3, 2, 3, 1)):
        pluck(clean, t + j * 0.25, chord[s], min(1.2, 2.0 - j * 0.25), 0.7)
riff = [(0, 40, .22, 1), (.25, 40, .22, 1), (.5, 43, .45, 0), (1, 40, .22, 1), (1.25, 45, .45, 0), (1.75, 46, .22, 0),
        (2, 45, .45, 0), (2.5, 43, .45, 0), (3, 40, .95, 0)]
for rep in (0, 4):
    for t, note, dur, muted in riff:
        for offset in (0, 7, 12):
            pluck(drive, rep + t, note + offset, dur, 0.5, 0.35, 0.485 if muted else 0.4985)

lp1 = lp2 = 0.0
for i, v in enumerate(drive):  # overdrive and a simple speaker low-pass
    v = math.tanh(6 * v)
    lp1 += 0.38 * (v - lp1)
    lp2 += 0.38 * (lp1 - lp2)
    drive[i] = lp2


def level(x, rms_db):
    g = 10 ** (rms_db / 20) / math.sqrt(sum(v * v for v in x) / len(x))
    return [v * g for v in x]


mix = level(clean, -24) + level(drive, -25)
peak = max(map(abs, mix))
mix = [v * min(1, 0.5 / peak) for v in mix]
pcm = array.array("h")
for v in mix:
    pcm.extend((int(v * 32767),) * 2)
with wave.open(sys.argv[1], "wb") as w:
    w.setnchannels(2)
    w.setsampwidth(2)
    w.setframerate(FS)
    w.writeframes(pcm.tobytes())
print(f"{len(mix) / FS:.1f} s, peak {20 * math.log10(max(map(abs, mix))):.1f} dBFS")
