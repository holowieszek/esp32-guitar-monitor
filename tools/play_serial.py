#!/usr/bin/env python3
"""Play a 48 kHz WAV file through the guitar monitor transmitter (ESP32-C6 on USB) and print its statistics.

  play_serial.py PORT WAV [--buffer-ms 10] [--volume-db -20]
  play_serial.py PORT --info 5          only the statistics, no audio

PORT is for example /dev/serial/by-id/usb-Espressif_USB_JTAG_serial_debug_unit_AA:BB:CC:DD:EE:FF-if00.
Needs pyserial. Protocol: docs/PROTOCOL.md, "Protocol v2". Ctrl-C stops.
"""
import argparse
import array
import json
import os
import random
import struct
import sys
import threading
import time
import wave
import zlib

import serial

FS, FRAMES = 48000, 64
AUDIO, PING, PONG, STATS, CONTROL = 1, 2, 3, 4, 5
SYNC = b"\xa5\x5a"


def frame(kind, payload):
    body = struct.pack("<BBH", kind, 0, len(payload)) + payload
    return SYNC + body + struct.pack("<I", zlib.crc32(body))


class Parser:
    """Bytes to (type, payload); skips anything that is not a valid frame."""

    def __init__(self):
        self.buf = bytearray()
        self.bad = 0

    def feed(self, data):
        self.buf += data
        out = []
        while True:
            i = self.buf.find(SYNC)
            if i < 0:
                del self.buf[: max(0, len(self.buf) - 1)]
                return out
            del self.buf[:i]
            if len(self.buf) < 6:
                return out
            kind, zero, n = struct.unpack_from("<BBH", self.buf, 2)
            if zero or n > 3000 or kind not in (PONG, STATS):
                del self.buf[:1]
                continue
            if len(self.buf) < n + 10:
                return out
            if zlib.crc32(self.buf[2 : 6 + n]) != struct.unpack_from("<I", self.buf, 6 + n)[0]:
                self.bad += 1
                del self.buf[:1]
                continue
            out.append((kind, bytes(self.buf[6 : 6 + n])))
            del self.buf[: n + 10]


class Link:
    """The port, a reader thread, and the last answers."""

    def __init__(self, port, raw_json=False):
        self.port = serial.Serial(timeout=0.05, write_timeout=1)
        self.port.port, self.port.baudrate = port, 115200  # the rate has no meaning on USB
        self.port.dtr = self.port.rts = True  # both on: no reset of the board
        self.port.exclusive = True  # guitar-monitor-tx locks the port too
        self.port.open()
        self.raw_json, self.parser, self.rtt = raw_json, Parser(), []
        self.last, self.late_ms, self.error, self.alive = None, 0.0, None, False
        self.lock = threading.Lock()
        threading.Thread(target=self._read, daemon=True).start()

    def send(self, data):
        with self.lock:
            self.port.write(data)

    def ping(self, i):
        self.send(frame(PING, struct.pack("<IQ", i & 0xFFFFFFFF, time.monotonic_ns())))

    def _read(self):
        try:
            while True:
                data = self.port.read(self.port.in_waiting or 1)
                for kind, p in self.parser.feed(data):
                    if kind == PONG and len(p) == 12:
                        self.rtt.append((time.monotonic_ns() - struct.unpack_from("<Q", p, 4)[0]) / 1e6)
                        self.alive = True
                    elif kind == STATS:
                        self.last = json.loads(p)
                        self.show(self.last)
        except (serial.SerialException, OSError, TypeError) as e:
            self.error = e

    def show(self, s):
        if self.raw_json:
            print(json.dumps(s), flush=True)
            return
        t, r = s["tx"], s["rx"]
        rtt, self.rtt = self.rtt, []
        late, self.late_ms = self.late_ms, 0.0
        print(f"tx ch {t['channel']} blocks {t['blocks']} | serial crc {t['serial_crc_errors']} gaps {t['serial_gaps']} | "
              f"queue {t['queue_max']} drops {t['drops']} no-ack {t['ack_failures']} | ack {t['ack_ms_avg']}/"
              f"{t['ack_ms_max']} ms | usb rtt {max(rtt, default=0):.1f} ms, PC late {late:.1f} ms (max)")
        if r is None:
            print("rx no answer from the receiver", flush=True)
            return
        print(f"rx {r['state']} rssi {r['rssi']} | lost {r['lost_blocks']} rec {r['recovered_blocks']} conc "
              f"{r['concealed_blocks']} late {r['late_blocks']} undr {r['underruns']} | jitter {r['jitter_ms_p50']}/"
              f"{r['jitter_ms_p99']}/{r['jitter_ms_max']} | buffer {r['buffer_ms_min']}/{r['buffer_ms_avg']} of "
              f"{r['buffer_ms_target']} ms | drift {r['drift_ppm']} ppm | {r['volume_db']} dB"
              f"{' MUTED' if r['mute'] else ''}", flush=True)


def blocks_of(w, stereo):
    """Yields the bytes of one 64-frame block after the other."""
    ch, width = w.getnchannels(), w.getsampwidth()
    while True:
        raw = w.readframes(FRAMES)
        if not raw:
            return
        raw += bytes(FRAMES * ch * width - len(raw))
        if width > 2:  # keep the upper 16 bits
            raw = b"".join(raw[i + width - 2 : i + width] for i in range(0, len(raw), width))
        a = array.array("h", raw)
        if sys.byteorder == "big":
            a.byteswap()
        if ch == 2 and not stereo:
            a = array.array("h", [(x + y) >> 1 for x, y in zip(a[0::2], a[1::2])])
        elif ch == 1 and stereo:
            a = array.array("h", [x for x in a for _ in (0, 1)])
        if sys.byteorder == "big":
            a.byteswap()
        yield a.tobytes()


def play(link, blocks, stereo):
    head = struct.pack("<BBH", FRAMES, 2 if stereo else 1, 0)
    stream, period = random.getrandbits(32), FRAMES / FS
    k = 0
    t0 = time.monotonic() + 0.02
    for pcm in blocks:
        due = t0 + k * period
        wait = due - time.monotonic()
        if wait > 0:
            time.sleep(wait)
        elif wait < -0.1:  # the PC stood still: go on from now instead of sending a burst of old audio
            t0 -= wait
        link.send(frame(AUDIO, struct.pack("<II", k & 0xFFFFFFFF, stream) + head + pcm))
        link.late_ms = max(link.late_ms, (time.monotonic() - due) * 1000)
        if k % 188 == 0:
            link.ping(k)
        if link.error:
            sys.exit(f"serial port: {link.error}")
        k += 1
    return k


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("port")
    ap.add_argument("wav", nargs="?")
    ap.add_argument("--buffer-ms", type=float, default=10.0, help="jitter buffer of the receiver, 2..60 (default 10)")
    ap.add_argument("--volume-db", type=float, default=-20.0, help="-60..0 (default -20)")
    ap.add_argument("--mute", action="store_true", help="receiver silent, for link tests")
    ap.add_argument("--stereo", action="store_true", help="send two channels (default: mix to mono)")
    ap.add_argument("--channel", type=int, choices=range(1, 14), metavar="1..13",
                    help="set and store the Wi-Fi channel of the transmitter (the receiver: console command source)")
    ap.add_argument("--info", type=float, metavar="SECONDS", help="no audio, only statistics")
    ap.add_argument("--json", action="store_true", help="print the raw statistics")
    a = ap.parse_args()
    if (a.wav is None) == (a.info is None):
        ap.error("give either a WAV file or --info SECONDS")
    if not 2 <= a.buffer_ms <= 60 or not -60 <= a.volume_db <= 0:
        ap.error("--buffer-ms must be 2..60, --volume-db -60..0")
    w = None
    if a.wav:
        try:
            w = wave.open(a.wav, "rb")
        except (OSError, EOFError, wave.Error) as e:
            sys.exit(f"{a.wav}: {e}")
        if w.getframerate() != FS or w.getnchannels() not in (1, 2) or w.getsampwidth() not in (2, 3, 4):
            sys.exit("the WAV file must be 48 kHz, mono or stereo, 16, 24 or 32 bit PCM")

    try:
        link = Link(a.port, a.json)
    except serial.SerialException as e:
        sys.exit(f"cannot open {a.port}: {e.strerror or e}")
    end = time.monotonic() + 8  # the board may be starting
    i = 0
    while not link.alive:
        if time.monotonic() > end or link.error:
            sys.exit(f"no answer from the transmitter ({link.error or 'wrong port or firmware?'})")
        try:
            link.ping(i)
        except serial.SerialTimeoutException:
            pass
        i += 1
        time.sleep(0.1)

    # mute is always sent: a value left over from an earlier test must not stay in effect unnoticed
    control = {} if a.info else {"buffer_ms": a.buffer_ms, "volume_db": a.volume_db, "mute": a.mute}
    if a.channel:
        control["tx_channel"] = a.channel
    if control:
        link.send(frame(CONTROL, json.dumps(control).encode()))
        time.sleep(0.1)
    try:
        if w:
            try:
                os.nice(-10)  # works only with the right to do so
            except OSError:
                pass
            n = play(link, blocks_of(w, a.stereo), a.stereo)
            time.sleep(1.2)
            print(f"played {n * FRAMES / FS:.1f} s, {n} blocks")
        else:
            end = time.monotonic() + a.info
            while time.monotonic() < end and not link.error:
                i += 1
                link.ping(i)
                time.sleep(0.25)
    except KeyboardInterrupt:
        pass
    if link.error:
        sys.exit(f"serial port: {link.error}")
    if link.last is None or link.last["rx"] is None:
        sys.exit("the receiver did not answer: same channel? switched on? (receiver console: status)")


if __name__ == "__main__":
    main()
