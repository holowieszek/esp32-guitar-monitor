#!/usr/bin/env python3
"""Stand-in for the ESP32-C6 transmitter (protocol v2, serial side) on a pseudo-terminal.

Creates a pty and a symlink to its slave (like /dev/serial/by-id/...), checks every byte the sender writes
(sync, length, CRC, sequence, frames, channels, CONTROL before audio), answers PING with PONG, sends STATS once
per second while it gets valid frames, and can simulate unplug/replug, boot text/garbage and a missing receiver.

  fake_c6.py --link PATH --report FILE [--wav FILE] [--duration S] [--start-after S]
             [--unplug-at S --unplug-for S] [--garbage] [--rx-after S] [--no-pong] [--lock-for S]

Only for the automatic tests; it never touches a real serial port.
"""
import argparse
import fcntl
import json
import os
import select
import signal
import struct
import sys
import time
import tty
import wave
import zlib

AUDIO, PING, PONG, STATS, CONTROL = 1, 2, 3, 4, 5
SYNC = b"\xa5\x5a"
BLOCK_S = 64 / 48000
BOOT_TEXT = (b"ESP-ROM:esp32c6-20220919\r\nBuild:Sep 19 2022\r\nrst:0x15 (USB_UART_HP_SYS),boot:0x6c (SPI_FAST_FLASH_BOOT)\r\n"
             b"SPIWP:0xee\r\nmode:DIO, clock div:2\r\nload:0x40875720,len:0x1804\r\n")


def frame(kind, payload):
    body = struct.pack("<BBH", kind, 0, len(payload)) + payload
    return SYNC + body + struct.pack("<I", zlib.crc32(body))


def valid_len(kind, n):
    return (kind == AUDIO and n in (140, 268)) or (kind == PING and n == 12) or (kind == CONTROL and 2 <= n <= 240)


class Fake:
    def __init__(self, a):
        self.a = a
        self.t0 = time.monotonic()
        self.master = self.slave = None
        self.buf = bytearray()
        self.conn = -1
        self.r = {"crc_errors": 0, "garbage_bytes": 0, "bad_frames": 0, "frames": 0, "audio_frames": 0, "pings": 0,
                  "controls": [], "connections": [], "streams": [], "stats_sent": 0, "garbage_injected": 0,
                  "audio_before_control": 0, "wrong_header": 0}
        self.cur = None  # current stream dict
        self.arr = {}  # stream index -> arrival times
        self.pcm = {}  # stream index -> list of bytes
        self.last_valid = -1e9
        self.next_stats = 0
        self.ctl_seen = False
        self.unlock_at = 0

    def now(self):
        return time.monotonic() - self.t0

    # -- the "USB device" ---------------------------------------------------------------------------
    def plug(self):
        self.master, self.slave = os.openpty()
        tty.setraw(self.slave)
        if self.a.lock_for and self.conn < 0:  # another program has the port (flock, as pyserial exclusive=True)
            fcntl.flock(self.slave, fcntl.LOCK_EX)
            self.unlock_at = self.now() + self.a.lock_for
        os.set_blocking(self.master, False)
        tmp = self.a.link + ".tmp"
        if os.path.lexists(tmp):
            os.unlink(tmp)
        os.symlink(os.ttyname(self.slave), tmp)
        os.rename(tmp, self.a.link)
        self.conn += 1
        self.r["connections"].append({"plug": self.now(), "unplug": None, "pty": os.ttyname(self.slave)})
        self.buf.clear()
        self.cur = None
        self.ctl_seen = False
        self.boot_pending = True

    def unplug(self):
        if os.path.lexists(self.a.link):
            os.unlink(self.a.link)
        os.close(self.master)
        os.close(self.slave)
        self.master = self.slave = None
        self.r["connections"][-1]["unplug"] = self.now()
        self.cur = None

    def write(self, data):
        try:
            os.write(self.master, data)
        except (BlockingIOError, OSError):
            pass

    # -- parsing ------------------------------------------------------------------------------------
    def feed(self, data, t):
        self.buf += data
        b = self.buf
        while True:
            i = b.find(SYNC)
            if i < 0:
                keep = 1 if b[-1:] == b"\xa5" else 0
                self.r["garbage_bytes"] += len(b) - keep
                del b[: len(b) - keep]
                return
            if i:
                self.r["garbage_bytes"] += i
                del b[:i]
            if len(b) < 6:
                return
            kind, zero, n = struct.unpack_from("<BBH", b, 2)
            if zero or not valid_len(kind, n):
                self.r["garbage_bytes"] += 1
                del b[:1]
                continue
            if len(b) < n + 10:
                return
            if zlib.crc32(b[2:6 + n]) != struct.unpack_from("<I", b, 6 + n)[0]:
                self.r["crc_errors"] += 1
                self.r["garbage_bytes"] += 1
                del b[:1]
                continue
            payload = bytes(b[6:6 + n])
            del b[:n + 10]
            self.r["frames"] += 1
            self.handle(kind, payload, t)

    def handle(self, kind, p, t):
        self.last_valid = t
        if self.boot_pending and self.a.garbage:  # the board "booted" while the PC was already connected
            self.write(BOOT_TEXT)
            self.r["garbage_injected"] += len(BOOT_TEXT)
            self.boot_pending = False
        if kind == PING:
            self.r["pings"] += 1
            if not self.a.no_pong:
                self.write(frame(PONG, p))
        elif kind == CONTROL:
            try:
                j = json.loads(p)
            except ValueError:
                self.r["bad_frames"] += 1
                return
            self.ctl_seen = True
            self.r["controls"].append({"t": t, "conn": self.conn, "json": j,
                                       "audio_before": self.cur["n"] if self.cur else 0})
        elif kind == AUDIO:
            seq, sid, frames, ch, res = struct.unpack_from("<IIBBH", p)
            if frames != 64 or ch not in (1, 2) or res != 0 or len(p) != 12 + 128 * ch:
                self.r["wrong_header"] += 1
                return
            self.r["audio_frames"] += 1
            if not self.ctl_seen:
                self.r["audio_before_control"] += 1
            s = self.cur
            if s is None or s["sid"] != sid or s["conn"] != self.conn:
                s = {"sid": sid, "conn": self.conn, "channels": ch, "first_seq": seq, "last_seq": seq, "n": 0,
                     "gaps": 0, "dups": 0, "t_first": t, "t_last": t, "channel_changes": 0}
                self.r["streams"].append(s)
                self.cur = s
                k = len(self.r["streams"]) - 1
                self.arr[k], self.pcm[k] = [], []
            else:
                d = (seq - s["last_seq"]) & 0xFFFFFFFF
                if d == 0 or d > 0x80000000:
                    s["dups"] += 1
                elif d > 1:
                    s["gaps"] += d - 1
                s["last_seq"] = seq
            if ch != s["channels"]:
                s["channel_changes"] += 1
            s["n"] += 1
            s["t_last"] = t
            k = len(self.r["streams"]) - 1
            self.arr[k].append(t)
            self.pcm[k].append(p[12:])

    def stats(self, t):
        rx = None
        if t >= self.a.rx_after:
            c = self.r["controls"][-1]["json"] if self.r["controls"] else {}
            rx = {"state": "playing", "rssi": -48, "channel": 8, "packets": self.r["audio_frames"], "lost_blocks": 0,
                  "recovered_blocks": 0, "concealed_blocks": 0, "late_blocks": 0, "jitter_ms_p50": 0.31,
                  "jitter_ms_p99": 1.2, "jitter_ms_max": 1.9, "buffer_ms_target": c.get("buffer_ms", 10.0),
                  "buffer_ms_min": 6.1, "buffer_ms_avg": 8.4, "underruns": 0, "drift_ppm": -12,
                  "volume_db": c.get("volume_db", 0.0), "mute": bool(c.get("mute", False))}
        s = self.cur or {}
        tx = {"channel": 8, "uptime_s": int(t), "reset_reason": 1, "blocks": self.r["audio_frames"],
              "serial_crc_errors": self.r["crc_errors"], "serial_garbage_bytes": self.r["garbage_bytes"],
              "serial_bad_frames": self.r["bad_frames"], "serial_gaps": s.get("gaps", 0),
              "serial_duplicates": s.get("dups", 0), "drops": 0, "packets": self.r["audio_frames"], "ack_failures": 0,
              "send_errors": 0, "callback_timeouts": 0, "control_lost": 0, "acks_over_5ms": 0, "rssi": -50,
              "queue_max": 1, "ack_ms_avg": 0.6, "ack_ms_max": 1.4}
        out = b""
        if self.a.garbage:  # noise between frames: text, a fake sync with a bad length, a frame with a bad CRC
            junk = b"I (1234) gm: hello\r\n" + SYNC + b"\x04\x00\xff\xff" + frame(STATS, b"{}")[:-1] + b"\x00"
            out += junk
            self.r["garbage_injected"] += len(junk)
        out += frame(STATS, json.dumps({"tx": tx, "rx_age_ms": 120 if rx else -1, "rx": rx}).encode())
        self.write(out)
        self.r["stats_sent"] += 1

    # -- main loop ----------------------------------------------------------------------------------
    def run(self):
        a = self.a
        stop = []
        signal.signal(signal.SIGTERM, lambda *_: stop.append(1))
        signal.signal(signal.SIGINT, lambda *_: stop.append(1))
        unplug_done = replugged = False
        if a.start_after <= 0:
            self.plug()
        while not stop:
            t = self.now()
            if a.duration and t > a.duration:
                break
            if self.master is None and not unplug_done and t >= a.start_after:
                self.plug()
            if a.unplug_at and self.master is not None and not unplug_done and t >= a.unplug_at:
                self.unplug()
                unplug_done = True
            if unplug_done and not replugged and t >= a.unplug_at + a.unplug_for:
                self.plug()
                replugged = True
            if self.master is None:
                time.sleep(0.01)
                continue
            if self.unlock_at and t >= self.unlock_at:
                fcntl.flock(self.slave, fcntl.LOCK_UN)
                self.unlock_at = 0
            r, _, _ = select.select([self.master], [], [], 0.01)
            t = self.now()
            if r:
                try:
                    data = os.read(self.master, 65536)
                except BlockingIOError:
                    data = b""
                except OSError:  # EIO: no process has the slave open (only possible if we closed ours)
                    data = b""
                if data:
                    self.feed(data, t)
            if t >= self.next_stats:
                self.next_stats = t + 1.0
                if t - self.last_valid < 3.0:
                    self.stats(t)
        self.finish()

    def finish(self):
        a, r = self.a, self.r
        if self.master is not None:
            self.unplug()
        for k, s in enumerate(r["streams"]):
            arr = self.arr[k]
            gaps = sorted((y - x) * 1000 for x, y in zip(arr, arr[1:]))
            if gaps:
                s["gap_p50_ms"] = gaps[len(gaps) // 2]
                s["gap_p99_ms"] = gaps[min(len(gaps) - 1, int(0.99 * len(gaps)))]
                s["gap_max_ms"] = gaps[-1]
                s["short_gap_fraction"] = sum(1 for g in gaps if g < 0.4) / len(gaps)
            # most blocks within any 100 ms: old audio sent after a (re)connect would show as a burst
            j, most = 0, 0
            for i in range(len(arr)):
                while arr[i] - arr[j] > 0.1:
                    j += 1
                most = max(most, i - j + 1)
            s["max_blocks_in_100ms"] = most
            s["blocks_vs_time"] = s["n"] - ((s["t_last"] - s["t_first"]) / BLOCK_S + 1)
        if a.wav and r["streams"]:
            k = max(range(len(r["streams"])), key=lambda i: r["streams"][i]["n"])
            with wave.open(a.wav, "wb") as w:
                w.setnchannels(r["streams"][k]["channels"])
                w.setsampwidth(2)
                w.setframerate(48000)
                w.writeframes(b"".join(self.pcm[k]))
            r["wav_stream"] = k
        with open(a.report, "w") as f:
            json.dump(r, f, indent=1)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--link", required=True)
    ap.add_argument("--report", required=True)
    ap.add_argument("--wav")
    ap.add_argument("--duration", type=float, default=0)
    ap.add_argument("--start-after", type=float, default=0)
    ap.add_argument("--unplug-at", type=float, default=0)
    ap.add_argument("--unplug-for", type=float, default=1.5)
    ap.add_argument("--garbage", action="store_true")
    ap.add_argument("--rx-after", type=float, default=0)
    ap.add_argument("--no-pong", action="store_true")
    ap.add_argument("--lock-for", type=float, default=0, help="hold a flock on the port for S seconds after plugging")
    a = ap.parse_args()
    if os.path.lexists(a.link) and not os.path.islink(a.link):
        sys.exit("refusing to replace %s: not a symlink" % a.link)
    Fake(a).run()


if __name__ == "__main__":
    main()
