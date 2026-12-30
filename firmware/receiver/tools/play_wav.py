#!/usr/bin/env python3
"""Play a 48 kHz 16-bit stereo WAV through the receiver over UDP and print its STATS."""
import argparse
import json
import random
import socket
import struct
import threading
import time
import wave

from test_sender import AUDIO, CONTROL, FS, PING, header, receive

ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument("host")
ap.add_argument("wav")
ap.add_argument("--buffer-ms", type=float, default=10)
ap.add_argument("--volume-db", type=float, default=-20)
ap.add_argument("--frames", type=int, default=64)
ap.add_argument("--blocks", type=int, default=2)
a = ap.parse_args()

with wave.open(a.wav) as w:
    assert (w.getframerate(), w.getnchannels(), w.getsampwidth()) == (FS, 2, 2), "48 kHz 16-bit stereo only"
    data = w.readframes(w.getnframes())
size = a.frames * 4
blocks = [data[i:i + size].ljust(size, b"\0") for i in range(0, len(data), size)]
silence = bytes(size)
blocks = [silence] * (FS // a.frames) + blocks + [silence] * (FS // 2 // a.frames)  # 1 s for the start of the stream

sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
sock.setsockopt(socket.IPPROTO_IP, socket.IP_TOS, 0xB8)
sock.connect((socket.gethostbyname(a.host), 5005))
sock.send(header(CONTROL) + json.dumps({"buffer_ms": a.buffer_ms, "volume_db": a.volume_db, "mute": False}).encode())
threading.Thread(target=receive, args=(sock, False), daemon=True).start()
stream, t0 = random.getrandbits(32), time.monotonic()
for k in range(len(blocks)):
    wait = t0 + (k + 1) * a.frames / FS - time.monotonic()
    if wait > 0:
        time.sleep(wait)
    body = b"".join(blocks[k - j] if k >= j else silence for j in range(a.blocks))
    sock.send(header(AUDIO) + struct.pack("<IIHBB", k, stream, a.frames, 2, a.blocks) + body)
    if k % 75 == 0:
        sock.send(header(PING) + struct.pack("<IQ", k, time.monotonic_ns()))
time.sleep(0.3)
