#!/usr/bin/env python3
"""Compare transmit power and radio rate where the receiver is now: range_test.py PORT WAV [--volume-db -20] [--rounds 2] [--mono] [--mute] [--settings 15:24,20:12]

Plays WAV in a loop and changes the setting every 10 s; prints one line per setting. The first 2 s of each are not counted.
Every status message (about one per second) also goes to measurements/range/DATE_TIME.jsonl next to the folder of this script:
first line = conditions (add your own with --note), then one line per message with its setting.
Afterwards both ends are set back to the default (17 dBm, automatic rate, U.FL antenna, tx_mode 1, buffer 10 ms)."""
import argparse
import json
import pathlib
import random
import struct
import time
import wave

import play_serial as ps

SETTINGS = [(20, 0), (15, 24), (20, 24), (20, 18), (20, 12)]
STEP, SKIP = 10, 2

ap = argparse.ArgumentParser()
ap.add_argument("port")
ap.add_argument("wav")
ap.add_argument("--volume-db", type=float, default=-20)
ap.add_argument("--mute", action="store_true")
ap.add_argument("--settings", help="for example 15:24,20:12 (dBm:Mbit/s) or 8:24:1 (third value: 1 = U.FL antenna; fourth: tx_mode, see gm_txq.h; fifth: buffer in ms)")
ap.add_argument("--channel", type=int, help="Wi-Fi channel of the transmitter, stored; set the receiver separately")
ap.add_argument("--note", default="", help="conditions of this test, stored with the raw data")
ap.add_argument("--mono", action="store_true")
ap.add_argument("--rounds", type=int, default=2)
a = ap.parse_args()
if a.settings:
    SETTINGS = [tuple(float(v) for v in x.split(":")) for x in a.settings.split(",")]


class Link(ps.Link):
    log = []

    def show(self, s):
        self.log.append((time.monotonic(), s))


def loop():
    while True:
        yield from ps.blocks_of(wave.open(a.wav, "rb"), not a.mono)


link = Link(a.port)
while not link.alive:
    link.ping(0)
    time.sleep(0.2)


def control(**kw):
    link.send(ps.frame(ps.CONTROL, json.dumps(kw).encode()))


control(buffer_ms=10, volume_db=a.volume_db, mute=a.mute, **({"tx_channel": a.channel} if a.channel else {}))
stream, head = random.getrandbits(32), struct.pack("<BBH", ps.FRAMES, 1 if a.mono else 2, 0)
plan = SETTINGS * a.rounds
t0, per_step, marks = time.monotonic() + 0.05, STEP * ps.FS // ps.FRAMES, []
for k, pcm in zip(range(per_step * len(plan)), loop()):
    wait = t0 + k * ps.FRAMES / ps.FS - time.monotonic()
    if wait > 0:
        time.sleep(wait)
    if k % per_step == 0:
        marks.append(time.monotonic())
    if k % per_step in (0, 300, 600):  # repeated: at the edge of the range a message can be lost
        p, r, *ant = plan[k // per_step]
        control(power_dbm=p, rate_mbps=r, **({"ext_antenna": int(ant[0])} if ant else {}), **({"tx_mode": int(ant[1])} if len(ant) > 1 else {}),
                **({"buffer_ms": ant[2]} if len(ant) > 2 and k % per_step == 0 else {}))
    link.send(ps.frame(ps.AUDIO, struct.pack("<II", k, stream) + head + pcm))
    if link.error:
        raise SystemExit(link.error)
time.sleep(0.8)
end = time.monotonic()
for _ in range(3):
    control(power_dbm=17, rate_mbps=0, ext_antenna=1, tx_mode=1, buffer_ms=10)
    time.sleep(0.2)
raw = pathlib.Path(__file__).resolve().parent.parent / "measurements/range" / time.strftime("%Y-%m-%d_%H%M%S.jsonl")
raw.parent.mkdir(parents=True, exist_ok=True)
epoch = time.time() - time.monotonic()
with open(raw, "w") as f:
    f.write(json.dumps({"start": round(marks[0] + epoch, 2), "note": a.note, "settings": a.settings, "rounds": a.rounds, "channel_set": a.channel, "mono": a.mono,
                        "mute": a.mute, "volume_db": a.volume_db, "step_s": STEP, "skip_s": SKIP, "wav": a.wav}) + "\n")
    for u, x in link.log:
        i = sum(m <= u for m in marks) - 1
        if i >= 0 and u < end:
            (p, r, *ant) = plan[i]
            f.write(json.dumps({"t": round(u + epoch, 2), "step": i, "t_step": round(u - marks[i], 2), "power_dbm": p, "rate_mbps_set": r,
                                "ext_antenna": int(ant[0]) if ant else None, "tx_mode_set": int(ant[1]) if len(ant) > 1 else None,
                                "buffer_ms_set": ant[2] if len(ant) > 2 else None, **x}) + "\n")
print(f"raw data: {raw}")
for (p, r, *ant), t in zip(plan, marks):
    if ant:
        print("U.FL    " if ant[0] else "built-in", f"mode {ant[1]:g}" if len(ant) > 1 else "", f"buffer {ant[2]:g} ms" if len(ant) > 2 else "", end=" ")
    s = [x for u, x in link.log if t + SKIP <= u < min(t + STEP + 0.3, end)]
    rx = [x["rx"] for x in s if x["rx"]]
    if len(rx) < 2:
        print(f"{p:g} dBm {r:2g} Mbit/s: no answer from the receiver ({len(rx)} of {len(s)} s)", flush=True)
        continue
    d = {key: rx[-1][key] - rx[0][key] for key in ("concealed_blocks", "lost_blocks", "late_blocks")}
    n = (len(s) - 1) * ps.FS / ps.FRAMES
    dropped = s[-1]["tx"]["drops"] - s[0]["tx"]["drops"]
    if min(d.values()) < 0:
        print(f"{p:g} dBm {r:2g} Mbit/s: receiver restarted or new stream, not valid; dropped by the transmitter {100 * dropped / n:.0f} %")
        continue
    if rx[-1]["packets"] - rx[0]["packets"] < n / 20:  # without ACK the transmitter cannot notice it
        print(f"{p:g} dBm {r:2g} Mbit/s: NO LINK, only {rx[-1]['packets'] - rx[0]['packets']} packets arrived in {n / 750:.0f} s")
        continue
    if dropped > n / 2:  # the counters of the receiver stand still
        print(f"{p:g} dBm {r:2g} Mbit/s: NO LINK, dropped by the transmitter {100 * dropped / n:.0f} % of the blocks")
        continue
    print(f"{p:g} dBm {r:2g} Mbit/s: concealed {100 * d['concealed_blocks'] / n:6.2f} %, radio loss {100 * d['lost_blocks'] / n:6.2f} %, "
          f"rssi {sum(x['rssi'] for x in rx) / len(rx):.0f} (at C6 {s[-1]['tx']['rssi']}), rates {sorted({x['tx'].get('rate_mbps') for x in s})}, "
          f"no-ack {s[-1]['tx']['ack_failures'] - s[0]['tx']['ack_failures']}, drops {s[-1]['tx']['drops'] - s[0]['tx']['drops']}, "
          f"ack max {max(x['tx']['ack_ms_max'] for x in s)} ms, silent s {len(s) - len(rx)}", flush=True)
