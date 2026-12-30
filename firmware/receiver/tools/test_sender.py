#!/usr/bin/env python3
"""Send a quiet sine to the guitar monitor receiver over UDP (no JACK needed) and print its STATS and ping times.

  test_sender.py guitar-monitor.local
  test_sender.py 192.168.1.50 --buffer-ms 5 --volume-db -30 --loss 1

Timing comes from Python's sleep, so the sender itself adds some jitter. Judge the network with the real sender.
"""
import argparse
import collections
import json
import math
import random
import socket
import struct
import sys
import threading
import time

FS = 48000
MAGIC = 0x4E4F4D47
AUDIO, PING, PONG, STATS, CONTROL = 1, 2, 3, 4, 5


def header(kind):
    return struct.pack("<IBBH", MAGIC, 1, kind, 0)


def receive(sock, raw_json):
    """Own thread, so that the ping time does not include waiting for the next audio packet."""
    rtt = []
    while True:
        try:
            d = sock.recv(2048)
            now = time.monotonic_ns()
        except OSError:  # connection refused: the receiver is not running (yet)
            time.sleep(0.05)
            continue
        if d[:8] == header(PONG) and len(d) == 20:
            rtt.append((now - struct.unpack_from("<Q", d, 12)[0]) / 1e6)
        elif d[:8] == header(STATS):
            s = json.loads(d[8:])
            if raw_json:
                print(json.dumps(s), flush=True)
                continue
            r = f"rtt {min(rtt):.1f}/{sum(rtt) / len(rtt):.1f}/{max(rtt):.1f} ms" if rtt else "rtt -"
            print(f"{s.get('state', '')} rssi {s['rssi']} ch {s['channel']} | lost {s['lost_blocks']} rec "
                  f"{s['recovered_blocks']} conc {s['concealed_blocks']} late {s['late_blocks']} undr "
                  f"{s['underruns']} | jitter {s['jitter_ms_p50']}/{s['jitter_ms_p99']}/{s['jitter_ms_max']} | "
                  f"buffer {s['buffer_ms_min']}/{s['buffer_ms_avg']} of {s['buffer_ms_target']} ms | "
                  f"drift {s['drift_ppm']} ppm | {r} (min/avg/max)", flush=True)
            rtt.clear()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("host")
    ap.add_argument("--port", type=int, default=5005)
    ap.add_argument("--hz", type=float, default=440.0)
    ap.add_argument("--level-db", type=float, default=-20.0, help="sine level in dBFS, at most -6 (default -20)")
    ap.add_argument("--channel", choices=("both", "left", "right"), default="both")
    ap.add_argument("--frames", type=int, default=64)
    ap.add_argument("--blocks", type=int, default=2)
    ap.add_argument("--seconds", type=float, default=0, help="0 = until Ctrl-C")
    ap.add_argument("--ppm", type=float, default=0, help="simulated clock offset of the sender")
    ap.add_argument("--loss", type=float, default=0, help="percent of packets not sent")
    ap.add_argument("--start-seq", type=lambda s: int(s, 0), default=0)
    ap.add_argument("--buffer-ms", type=float)
    ap.add_argument("--volume-db", type=float)
    ap.add_argument("--mute", choices=("on", "off"))
    ap.add_argument("--json", action="store_true", help="print raw STATS JSON lines")
    a = ap.parse_args()
    if not 16 <= a.frames <= 128 or not 1 <= a.blocks <= 3 or 20 + a.frames * a.blocks * 4 > 1400:
        ap.error("frames must be 16..128, blocks 1..3, payload <= 1400 bytes")

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.IPPROTO_IP, socket.IP_TOS, 0xB8)  # DSCP EF: a WMM router queues it with priority
    sock.connect((socket.gethostbyname(a.host), a.port))

    control = {k: v for k, v in (("buffer_ms", a.buffer_ms), ("volume_db", a.volume_db),
                                 ("mute", None if a.mute is None else a.mute == "on")) if v is not None}
    if control:
        sock.send(header(CONTROL) + json.dumps(control).encode())

    amp = 32767 * 10 ** (min(a.level_db, -6.0) / 20)
    left, right = a.channel != "right", a.channel != "left"
    step = 2 * math.pi * a.hz / FS
    stream = random.getrandbits(32)
    history = collections.deque([bytes(a.frames * 4)] * (a.blocks - 1), maxlen=max(a.blocks - 1, 1))
    period = a.frames / FS / (1 + a.ppm * 1e-6)
    k, ping_id, next_ping, last_second = 0, 0, 0.0, 0
    threading.Thread(target=receive, args=(sock, a.json), daemon=True).start()
    t0 = time.monotonic()
    try:
        while not a.seconds or k * period < a.seconds:
            pcm = []
            for i in range(k * a.frames, (k + 1) * a.frames):
                v = int(round(amp * math.sin(step * i)))
                pcm += (v if left else 0, v if right else 0)
            block = struct.pack(f"<{len(pcm)}h", *pcm)
            wait = t0 + (k + 1) * period - time.monotonic()
            if wait > 0:
                time.sleep(wait)
            pkt = header(AUDIO) + struct.pack("<IIHBB", (a.start_seq + k) & 0xFFFFFFFF, stream, a.frames, 2, a.blocks)
            older = list(history)[::-1] if a.blocks > 1 else []
            try:
                if random.random() * 100 >= a.loss:
                    sock.send(pkt + block + b"".join(older))
                if time.monotonic() >= next_ping:
                    sock.send(header(PING) + struct.pack("<IQ", ping_id, time.monotonic_ns()))
                    ping_id += 1
                    next_ping = time.monotonic() + 0.1
            except OSError as e:  # e.g. connection refused while the receiver restarts
                if int(time.monotonic()) != last_second:
                    last_second = int(time.monotonic())
                    print(f"send: {e}", file=sys.stderr)
            history.append(block)
            k += 1
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
