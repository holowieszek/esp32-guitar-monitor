#!/usr/bin/env python3
"""fake_receiver.py - PC-side stand-in for the ESP32 receiver of guitar-monitor protocol v1.

It implements the receiver half of PROTOCOL.md closely enough to test the sender:
  * validates every datagram (magic, version, sizes, constant frames, payload <= 1400 B),
  * tracks sequence numbers (gaps, duplicates, reordering, stream_id reset),
  * checks the redundancy (older blocks must equal what was received before; zeros at stream start),
  * measures arrival jitter against the ideal schedule (block n at t0 + n*frames/48000),
  * simulates a jitter buffer (target buffer_ms) and counts lost / recovered / concealed / late
    blocks and underruns,
  * answers PING with PONG at once, sends STATS once a second to the source of the last AUDIO,
  * applies CONTROL (buffer_ms, volume_db, mute),
  * can drop packets on purpose (--drop) to exercise the redundancy and can write the played-out
    audio to a WAV file (--wav).
It uses only the Python standard library.
"""
import argparse
import collections
import json
import math
import random
import signal
import socket
import struct
import sys
import time
import wave

MAGIC = 0x4E4F4D47
RATE = 48000
T_AUDIO, T_PING, T_PONG, T_STATS, T_CONTROL = 1, 2, 3, 4, 5
HDR = struct.Struct("<IBBH")
AUDIO_FIX = struct.Struct("<IIHBB")  # seq, stream_id, frames, channels, blocks


def pct(sorted_vals, p):
    if not sorted_vals:
        return 0.0
    i = max(0, min(len(sorted_vals) - 1, math.ceil(p * len(sorted_vals)) - 1))
    return sorted_vals[i]


class Stream:
    """State that is reset whenever stream_id changes."""

    def __init__(self, stream_id, first_seq, frames, blocks, t0, buffer_ms):
        self.id = stream_id
        self.frames = frames
        self.blocks = blocks
        self.T = frames / RATE
        self.first = first_seq          # unwrapped index 0 == first_seq
        self.hi = -1                    # highest block index seen (relative)
        self.t0 = t0                    # arrival of first block
        self.play_t0 = t0 + buffer_ms / 1000.0
        self.next_play = 0
        self.store = {}                 # block index -> bytes (waiting for playout)
        self.seen = collections.OrderedDict()  # recent payloads for redundancy check
        self.lost_set = set()
        self.d_win = collections.deque(maxlen=256)


class Receiver:
    def __init__(self, a):
        self.a = a
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.setsockopt(socket.IPPROTO_IP, socket.IP_RECVTOS, 1)
        self.sock.bind((a.bind, a.port))
        self.sock.settimeout(0.002)
        self.rng = random.Random(a.seed)
        self.buffer_ms = a.buffer_ms
        self.volume_db = 0.0
        self.mute = False
        self.st = None
        self.last_audio_src = None
        self.last_seq_unwrapped = None
        self.wav = bytearray()
        self.errors = []
        self.tos_seen = collections.Counter()
        # cumulative counters
        self.c = collections.Counter()
        # per-second windows
        self.jit = []
        self.jit_all = []
        self.buf_levels = []
        self.min_d_hist = collections.deque(maxlen=10)
        self.sec_min_d = None
        self.last_stats = time.perf_counter()
        self.last_audio_t = None
        self.first_audio_t = None
        self.drift_ppm = 0.0
        self.stop = False

    # ------------------------------------------------------------------ util
    def err(self, msg):
        self.c["errors"] += 1
        if len(self.errors) < 20:
            self.errors.append(msg)
            print("ERROR:", msg, file=sys.stderr)

    def due(self, b):
        s = self.st
        return s.play_t0 + b * s.T

    # --------------------------------------------------------------- playout
    def advance(self, now):
        s = self.st
        if not s:
            return
        while s.next_play <= s.hi and self.due(s.next_play) <= now:
            n = s.next_play
            data = s.store.pop(n, None)
            if data is None:
                self.c["concealed_blocks"] += 1
                self.c["underruns"] += 1
                if self.a.wav:
                    self.wav += bytes(s.frames * 4)
            else:
                self.c["played_blocks"] += 1
                if self.a.wav:
                    self.wav += data
            s.next_play += 1

    # ----------------------------------------------------------------- audio
    def on_audio(self, data, t, src, tos):
        a = self.a
        self.c["datagrams_audio"] += 1
        if len(data) > 1400:
            self.err("payload %d > 1400" % len(data))
        if len(data) < 8 + AUDIO_FIX.size:
            self.err("short AUDIO packet (%d B)" % len(data))
            return
        seq, sid, frames, ch, blocks = AUDIO_FIX.unpack_from(data, 8)
        if not (16 <= frames <= 128) or ch != 2 or not (1 <= blocks <= 3):
            self.err("bad AUDIO fields frames=%d ch=%d blocks=%d" % (frames, ch, blocks))
            return
        if len(data) != 20 + blocks * frames * 4:
            self.err("AUDIO length %d != expected %d" % (len(data), 20 + blocks * frames * 4))
            return
        if a.drop and self.rng.random() < a.drop:
            self.c["dropped_on_purpose"] += 1
            return
        self.tos_seen[tos] += 1
        self.last_audio_src = src
        self.last_audio_t = t
        if self.first_audio_t is None:
            self.first_audio_t = t

        s = self.st
        if s is None or s.id != sid:
            if s is not None:
                self.c["stream_resets"] += 1
            s = self.st = Stream(sid, seq, frames, blocks, t, self.buffer_ms)
            self.last_seq_unwrapped = 0
            self.c["streams"] += 1
        elif frames != s.frames:
            self.err("frames changed inside a stream (%d -> %d)" % (s.frames, frames))
            return
        elif blocks != s.blocks:
            s.blocks = blocks  # not forbidden by the protocol, just note it
            self.c["blocks_changed"] += 1

        # unwrap seq relative to the first block (signed 32-bit distance to the previous one)
        prev_abs = s.first + self.last_seq_unwrapped
        delta = ((seq - prev_abs + 2**31) & 0xFFFFFFFF) - 2**31
        idx = self.last_seq_unwrapped + delta
        if idx > s.hi:
            self.last_seq_unwrapped = idx
        elif idx < 0:
            self.err("seq before stream start (%d)" % idx)
            return

        self.advance(t)

        # ---- jitter against the ideal schedule (reference = min over recent packets)
        if idx > s.hi:
            d = t - (s.t0 + idx * s.T)
            s.d_win.append(d)
            ref = min(s.d_win)
            j = (d - ref) * 1000.0
            self.jit.append(j)
            self.jit_all.append(j)
            self.sec_min_d = d if self.sec_min_d is None else min(self.sec_min_d, d)

        # ---- gaps / duplicates / reordering
        if idx > s.hi + 1:
            gap = idx - s.hi - 1
            for b in range(s.hi + 1, idx):
                s.lost_set.add(b)
            self.c["lost_blocks"] += gap
            self.c["seq_gaps"] += 1
        elif idx <= s.hi:
            if idx in s.seen and idx not in s.lost_set:
                self.c["duplicates"] += 1
            else:
                self.c["reordered"] += 1

        # ---- blocks, newest first
        body = memoryview(data)[20:]
        bsz = frames * 4
        for k in range(blocks):
            b = idx - k
            blk = bytes(body[k * bsz:(k + 1) * bsz])
            if b < 0:
                if any(blk) and s.first == 0:
                    self.c["start_blocks_not_zero"] += 1
                    self.err("block %d before stream start is not zero" % b)
                continue
            prev = s.seen.get(b)
            if prev is not None:
                if prev != blk:
                    self.c["redundancy_mismatch"] += 1
                    self.err("block %d differs between packets (k=%d)" % (b, k))
                if k == 0 and b in s.lost_set:        # direct copy of a block counted lost
                    s.lost_set.discard(b)
                    self.c["lost_blocks"] -= 1
                continue
            s.seen[b] = blk
            while len(s.seen) > 8:
                s.seen.popitem(last=False)
            late = self.due(b) < t
            if k == 0 and b in s.lost_set:
                s.lost_set.discard(b)
                self.c["lost_blocks"] -= 1
            if late:
                if k == 0:
                    self.c["late_blocks"] += 1
                continue
            if b < s.next_play:
                continue
            s.store[b] = blk
            if k > 0 and b in s.lost_set:
                self.c["recovered_blocks"] += 1
        if idx > s.hi:
            s.hi = idx
        self.c["packets"] += 1
        s.lost_set = {b for b in s.lost_set if b > s.hi - 6 or b >= s.next_play}
        self.buf_levels.append((s.hi + 1 - s.next_play) * s.T * 1000.0)

    # --------------------------------------------------------------- control
    def on_control(self, data):
        self.c["control_msgs"] += 1
        try:
            msg = json.loads(data[8:].decode("utf-8"))
            assert isinstance(msg, dict)
        except Exception as e:  # noqa: BLE001
            self.err("bad CONTROL JSON: %s" % e)
            return
        for key, val in msg.items():
            if key == "buffer_ms" and isinstance(val, (int, float)) and not isinstance(val, bool):
                if 0 < val <= 1000:
                    if self.st:
                        self.st.play_t0 += (val - self.buffer_ms) / 1000.0
                    self.buffer_ms = float(val)
                else:
                    self.err("buffer_ms out of range: %r" % val)
            elif key == "volume_db" and isinstance(val, (int, float)) and not isinstance(val, bool):
                if -60 <= val <= 0:
                    self.volume_db = float(val)
                else:
                    self.err("volume_db out of range: %r" % val)
            elif key == "mute" and isinstance(val, bool):
                self.mute = val
            else:
                self.err("unknown/invalid CONTROL key %r=%r" % (key, val))

    # ----------------------------------------------------------------- stats
    def send_stats(self, now):
        j = sorted(self.jit)
        bl = self.buf_levels
        # drift: slope of the per-second minimum of (arrival - ideal), in ppm
        if self.sec_min_d is not None:
            self.min_d_hist.append((now, self.sec_min_d))
            self.sec_min_d = None
            if len(self.min_d_hist) >= 3:
                (ta, da), (tb, db) = self.min_d_hist[0], self.min_d_hist[-1]
                if tb > ta:
                    self.drift_ppm = (db - da) / (tb - ta) * 1e6
        st = {
            "rssi": -50, "channel": 1,
            "packets": self.c["packets"],
            "lost_blocks": self.c["lost_blocks"],
            "recovered_blocks": self.c["recovered_blocks"],
            "concealed_blocks": self.c["concealed_blocks"],
            "late_blocks": self.c["late_blocks"],
            "jitter_ms_p50": round(pct(j, 0.50), 3),
            "jitter_ms_p99": round(pct(j, 0.99), 3),
            "jitter_ms_max": round(j[-1], 3) if j else 0.0,
            "buffer_ms_target": self.buffer_ms,
            "buffer_ms_min": round(min(bl), 2) if bl else 0.0,
            "buffer_ms_avg": round(sum(bl) / len(bl), 2) if bl else 0.0,
            "underruns": self.c["underruns"],
            "drift_ppm": round(self.drift_ppm, 1),
            "volume_db": self.volume_db, "mute": self.mute,   # extra keys are allowed
        }
        self.jit = []
        self.buf_levels = []
        if self.last_audio_src:
            pkt = HDR.pack(MAGIC, 1, T_STATS, 0) + json.dumps(st, separators=(",", ":")).encode()
            self.sock.sendto(pkt, self.last_audio_src)
            self.c["stats_sent"] += 1
        if not self.a.quiet:
            print("rx t=%5.1fs pk=%d lost=%d rec=%d conc=%d late=%d jit p50/p99/max=%.2f/%.2f/%.2f ms "
                  "buf=%.1f/%.1f/%.1f und=%d drift=%.0fppm"
                  % (now - self.t_start, st["packets"], st["lost_blocks"], st["recovered_blocks"],
                     st["concealed_blocks"], st["late_blocks"], st["jitter_ms_p50"], st["jitter_ms_p99"],
                     st["jitter_ms_max"], st["buffer_ms_target"], st["buffer_ms_min"], st["buffer_ms_avg"],
                     st["underruns"], st["drift_ppm"]), flush=True)

    # ------------------------------------------------------------------ loop
    def run(self):
        a = self.a
        self.t_start = time.perf_counter()
        signal.signal(signal.SIGINT, lambda *_: setattr(self, "stop", True))
        signal.signal(signal.SIGTERM, lambda *_: setattr(self, "stop", True))
        print("fake receiver listening on %s:%d (buffer %.1f ms, drop %.0f%%)"
              % (a.bind, a.port, a.buffer_ms, a.drop * 100), flush=True)
        while not self.stop:
            now = time.perf_counter()
            if a.duration and now - self.t_start > a.duration:
                break
            if a.idle_exit and self.last_audio_t and now - self.last_audio_t > a.idle_exit:
                break
            try:
                data, anc, _flags, src = self.sock.recvmsg(2048, 64)
                t = time.perf_counter()
            except socket.timeout:
                data = None
                t = time.perf_counter()
            if data is not None:
                tos = -1
                for lvl, typ, val in anc:
                    if lvl == socket.IPPROTO_IP and typ == socket.IP_TOS:
                        tos = val[0]
                if len(data) < 8:
                    self.err("short datagram")
                else:
                    magic, ver, typ, res = HDR.unpack_from(data)
                    if magic != MAGIC or ver != 1:
                        self.err("bad magic/version %08x/%d" % (magic, ver))
                    elif typ == T_PING:
                        if len(data) == 20:
                            self.sock.sendto(HDR.pack(MAGIC, 1, T_PONG, 0) + data[8:], src)
                            self.c["pings"] += 1
                        else:
                            self.err("bad PING length %d" % len(data))
                    elif typ == T_AUDIO:
                        if res:
                            self.err("reserved field not 0")
                        self.on_audio(data, t, src, tos)
                    elif typ == T_CONTROL:
                        self.on_control(data)
                    else:
                        self.err("unexpected type %d" % typ)
            now = time.perf_counter()
            self.advance(now)
            if now - self.last_stats >= 1.0:
                self.last_stats += 1.0
                self.send_stats(now)
        self.finish()

    def finish(self):
        a = self.a
        j = sorted(self.jit_all)
        self.advance(time.perf_counter() + 1.0)
        rep = dict(self.c)
        rep.update({
            "jitter_all_p50_ms": round(pct(j, 0.5), 3), "jitter_all_p99_ms": round(pct(j, 0.99), 3),
            "jitter_all_max_ms": round(j[-1], 3) if j else 0.0,
            "tos_seen": {str(k): v for k, v in self.tos_seen.items()},
            "volume_db": self.volume_db, "mute": self.mute, "buffer_ms": self.buffer_ms,
            "frames": self.st.frames if self.st else None, "blocks": self.st.blocks if self.st else None,
            "errors_list": self.errors,
        })
        if self.first_audio_t and self.last_audio_t and self.c["packets"] > 1:
            rep["audio_seconds"] = round(self.last_audio_t - self.first_audio_t, 3)
        if a.wav:
            with wave.open(a.wav, "wb") as w:
                w.setnchannels(2)
                w.setsampwidth(2)
                w.setframerate(RATE)
                w.writeframes(bytes(self.wav))
            rep["wav_frames"] = len(self.wav) // 4
        if a.report:
            with open(a.report, "w") as f:
                json.dump(rep, f, indent=1)
        print("summary:", json.dumps({k: v for k, v in rep.items() if k != "errors_list"}), flush=True)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--bind", default="0.0.0.0")
    p.add_argument("--port", type=int, default=5005)
    p.add_argument("--buffer-ms", type=float, default=8.0, help="initial jitter-buffer target")
    p.add_argument("--drop", type=float, default=0.0, help="probability of dropping an AUDIO packet (0..1)")
    p.add_argument("--seed", type=int, default=1)
    p.add_argument("--wav", help="write played-out audio (concealed blocks as silence) to this WAV file")
    p.add_argument("--report", help="write a JSON summary here at exit")
    p.add_argument("--duration", type=float, help="exit after this many seconds")
    p.add_argument("--idle-exit", type=float, help="exit this many seconds after the last AUDIO packet")
    p.add_argument("--quiet", action="store_true", help="no per-second line")
    Receiver(p.parse_args()).run()


if __name__ == "__main__":
    main()
