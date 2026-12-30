#!/usr/bin/env python3
"""Automatic test of guitar-monitor-tx against fake_receiver.py on localhost.

Every case starts a PRIVATE dummy JACK server (own server name, no audio hardware), a tone generator
(1000 Hz left, 1500 Hz right), fake_receiver.py and the sender. The running audio server of the
machine (PipeWire / jackdbus) is never touched: JACK_DEFAULT_SERVER selects the private server and
JACK_NO_START_SERVER=1 forbids any autostart.

Serial mode (--serial, protocol v2) is tested against tests/fake_c6.py, a stand-in transmitter on a
pseudo-terminal (no real serial port is ever opened): framing, CRC, sequence, CONTROL before audio,
pacing, STATS display, unplug/replug, a locked/missing port and the audio itself.

Usage: python3 tests/run_tests.py [--seconds 5] [--only NAME] [--pw-jack]
  --pw-jack  additionally run one smoke test through 'pw-jack' against the real PipeWire graph
             (the client is only registered, nothing is connected to it).
"""
import argparse
import csv
import json
import os
import re
import signal
import subprocess
import sys
import time
import wave

import numpy as np

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TX = os.path.join(ROOT, "guitar-monitor-tx")
TONE = os.path.join(ROOT, "tests", "tone_src")
RX = os.path.join(ROOT, "fake_receiver.py")
FAKE_C6 = os.path.join(ROOT, "tests", "fake_c6.py")
OUT = os.path.join(ROOT, "tests", "out")
RATE = 48000

results = []
os.environ["GM_NO_LOG"] = "1"  # tests must not litter measurements/live (only auto_log_case enables it, in a temp dir)


def check(name, cond, detail=""):
    results.append((name, bool(cond), detail))
    print("   [%s] %s %s" % ("PASS" if cond else "FAIL", name, detail), flush=True)
    return cond


def jack_env(server):
    e = dict(os.environ)
    e["JACK_DEFAULT_SERVER"] = server
    e["JACK_NO_START_SERVER"] = "1"
    return e


class Jackd:
    def __init__(self, period, rate=RATE):
        self.name = "gm_test_%d" % os.getpid()
        self.p = subprocess.Popen(
            ["jackd", "-n", self.name, "-d", "dummy", "-r", str(rate), "-p", str(period)],
            env=jack_env(self.name), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        for _ in range(100):  # wait until the server answers
            r = subprocess.run(["jack_lsp"], env=jack_env(self.name),
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            if r.returncode == 0:
                return
            time.sleep(0.1)
        raise RuntimeError("private jackd did not start")

    def stop(self):
        self.p.terminate()
        try:
            self.p.wait(5)
        except subprocess.TimeoutExpired:
            self.p.kill()


def stop(p, sig=signal.SIGINT, wait=5):
    if p.poll() is None:
        p.send_signal(sig)
        try:
            p.wait(wait)
        except subprocess.TimeoutExpired:
            p.kill()
            p.wait()


def analyze_wav(path, label, strict=True, tol=3.5):
    with wave.open(path) as w:
        n = w.getnframes()
        x = np.frombuffer(w.readframes(n), dtype="<i2").reshape(-1, 2).astype(np.float64)
    skip = int(0.5 * RATE)
    if len(x) < skip + RATE:
        check(label + " wav long enough", False, "frames=%d" % len(x))
        return
    x = x[skip:-int(0.1 * RATE)]
    for ch, f in ((0, 1000.0), (1, 1500.0)):
        y = x[:, ch]
        spec = np.abs(np.fft.rfft(y * np.hanning(len(y))))
        peak = np.argmax(spec) * RATE / len(y)
        amp = np.max(np.abs(y))
        check("%s ch%d frequency %.0f Hz" % (label, ch, f), abs(peak - f) < 3, "peak %.1f Hz" % peak)
        check("%s ch%d amplitude" % (label, ch), abs(amp - 0.5 * 32767) < 40, "max %.0f" % amp)
        if strict:
            # a pure sine obeys y[n+1] + y[n-1] = 2 cos(w) y[n]; a lost or repeated sample breaks it
            c = 2 * np.cos(2 * np.pi * f / RATE)
            res = np.abs(y[2:] + y[:-2] - c * y[1:-1])
            check("%s ch%d continuity (no lost/duplicated samples)" % (label, ch), res.max() <= tol,
                  "max residual %.2f LSB" % res.max())


def run_case(name, period, frames, blocks, seconds, drop=0.0, extra=(), port=15005, strict=True, host="127.0.0.1"):
    print("== %s: JACK period %d, frames %d, blocks %d, drop %.0f%%" % (name, period, frames, blocks, drop * 100),
          flush=True)
    os.makedirs(OUT, exist_ok=True)
    wav = os.path.join(OUT, name + ".wav")
    rep = os.path.join(OUT, name + ".json")
    csvp = os.path.join(OUT, name + ".csv")
    for f in (wav, rep, csvp):
        if os.path.exists(f):
            os.remove(f)
    jd = Jackd(period)
    env = jack_env(jd.name)
    procs = []
    try:
        tone = subprocess.Popen([TONE], env=env, stderr=subprocess.PIPE)
        procs.append(tone)
        rx = subprocess.Popen([sys.executable, RX, "--port", str(port), "--wav", wav, "--report", rep,
                               "--idle-exit", "1.5", "--drop", str(drop), "--quiet"],
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        procs.append(rx)
        time.sleep(0.5)
        tx = subprocess.Popen([TX, "--host", host, "--port", str(port), "--frames", str(frames),
                               "--blocks", str(blocks), "--connect=tone_src", "--csv", csvp, *extra],
                              env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        procs.append(tx)
        time.sleep(seconds)
        stop(tx)
        tx_out, tx_err = tx.communicate()
        rx_out, rx_err = rx.communicate(timeout=15)
        stop(tone, signal.SIGTERM)
    finally:
        for p in procs:
            stop(p, signal.SIGTERM, 2)
        jd.stop()

    check("sender exits 0 on SIGINT", tx.returncode == 0, "rc=%s" % tx.returncode)
    check("sender: DSCP EF + SO_PRIORITY 6 set", "IP_TOS=0xb8 (DSCP 46)" in tx_err and "SO_PRIORITY=6" in tx_err)
    check("sender: auto-connected to tone_src", "connected tone_src:out_L" in tx_err)
    check("sender: period reported", ("period %d frames" % period) in tx_err)
    rp = json.load(open(rep))
    exp = seconds * RATE / frames
    check("receiver: packets about as expected", rp.get("datagrams_audio", 0) > 0.9 * exp,
          "got %d, expected ~%d" % (rp.get("datagrams_audio", 0), exp))
    check("receiver: no protocol errors", rp.get("errors", 0) == 0, str(rp.get("errors_list")))
    check("receiver: redundancy consistent", rp.get("redundancy_mismatch", 0) == 0 and rp.get("start_blocks_not_zero", 0) == 0)
    check("receiver: DSCP EF seen on the wire", set(rp.get("tos_seen", {})) == {"184"}, str(rp.get("tos_seen")))
    check("receiver: frames/blocks as sent", rp.get("frames") == frames and rp.get("blocks") == blocks)
    check("receiver: PINGs answered (~10/s)", rp.get("pings", 0) >= 0.8 * seconds * 10, "pings=%s" % rp.get("pings"))
    rows = [l for l in tx_out.splitlines() if l.startswith("[")]
    check("sender printed >= seconds-1 status lines", len(rows) >= seconds - 1, "%d lines" % len(rows))
    last = rows[-1] if rows else ""
    check("sender line has RTT and receiver STATS", "RTT p50" in last and "rx: rssi" in last and "jit" in last, last)
    rtt = re.search(r"RTT p50 ([\d.]+) p99 ([\d.]+) max ([\d.]+)", last)
    check("sender: loopback RTT < 20 ms", bool(rtt) and float(rtt.group(3)) < 20, rtt.group(0) if rtt else "")
    with open(csvp) as f:
        crows = list(csv.DictReader(f))
    check("csv has rows and STATS columns", len(crows) >= seconds - 1 and crows[-1]["recovered_blocks"] != "",
          "%d rows" % len(crows))
    if drop == 0.0:
        check("receiver: no gaps / loss", rp.get("seq_gaps", 0) == 0 and rp.get("lost_blocks", 0) == 0)
        check("receiver: concealed+late <= 1% of blocks", rp.get("concealed_blocks", 0) + rp.get("late_blocks", 0) <= 0.01 * exp,
              "concealed %s late %s" % (rp.get("concealed_blocks", 0), rp.get("late_blocks", 0)))
        analyze_wav(wav, name, strict, tol=9.0 if "--dither" in extra else 3.5)  # TPDF dither adds +-1 LSB noise
    else:
        lost = rp.get("lost_blocks", 0)
        rec = rp.get("recovered_blocks", 0)
        conc = rp.get("concealed_blocks", 0)
        check("drop test: packets were really lost", rp.get("dropped_on_purpose", 0) > 0.05 * exp,
              "dropped %s of %d" % (rp.get("dropped_on_purpose"), exp))
        check("drop test: redundancy recovered most lost blocks", lost > 0 and rec >= 0.8 * lost,
              "lost %d recovered %d concealed %d" % (lost, rec, conc))
        check("drop test: lost == recovered + concealed (+-3)", abs(lost - rec - conc) <= 3)
    return rp


def run_refusals():
    print("== refusals / argument checks (no audio server needed)")
    r = subprocess.run([TX, "--frames", "128", "--blocks", "3", "--host", "127.0.0.1"], capture_output=True, text=True)
    check("128 frames x 3 blocks refused (payload > 1400)", r.returncode == 2 and "1400" in r.stderr, r.stderr.strip())
    r = subprocess.run([TX, "--frames", "8", "--host", "127.0.0.1"], capture_output=True, text=True)
    check("frames < 16 refused", r.returncode == 2, r.stderr.strip())
    r = subprocess.run([TX, "--host", "no-such-host.invalid"], capture_output=True, text=True,
                       env=dict(os.environ, JACK_NO_START_SERVER="1"))
    check("unresolvable host: clear message", r.returncode == 1 and "cannot resolve" in r.stderr, r.stderr.strip().splitlines()[0] if r.stderr else "")
    jd = Jackd(64, rate=44100)
    try:
        r = subprocess.run([TX, "--host", "127.0.0.1", "--port", "15099"], env=jack_env(jd.name), capture_output=True,
                           text=True, timeout=10)
    finally:
        jd.stop()
    check("44100 Hz JACK refused with clear message", r.returncode == 2 and "48000" in r.stderr and "44100" in r.stderr,
          r.stderr.strip().splitlines()[-1] if r.stderr else "")
    r = subprocess.run([TX, "--host", "127.0.0.1"], env=dict(os.environ, JACK_DEFAULT_SERVER="gm_nonexistent",
                                                              JACK_NO_START_SERVER="1"), capture_output=True, text=True, timeout=10)
    check("no JACK server: clear message, no autostart", r.returncode == 1 and "cannot connect to a JACK server" in r.stderr)


# ------------------------------------------------------------------------------------- serial mode
def analyze_mono_mix(path, label, tol=20.0):
    """Mono mix of 1000 Hz + 1500 Hz (each 0.25 FS): both peaks, and no lost/repeated sample (4th-order recurrence)."""
    with wave.open(path) as w:
        y = np.frombuffer(w.readframes(w.getnframes()), dtype="<i2").astype(np.float64)
    if len(y) < RATE:
        check(label + " wav long enough", False, "frames=%d" % len(y))
        return
    y = y[int(0.1 * RATE):]
    spec = np.abs(np.fft.rfft(y * np.hanning(len(y))))
    bins = np.fft.rfftfreq(len(y), 1 / RATE)
    top = sorted(bins[np.argsort(spec)[-2:]])
    check(label + " mono mix has 1000 and 1500 Hz", abs(top[0] - 1000) < 3 and abs(top[1] - 1500) < 3,
          "peaks %.1f/%.1f Hz" % tuple(top))
    amp = np.max(np.abs(y))
    n = np.arange(96)  # tone_src starts both phases at 0; the sum repeats every 2 ms = 96 samples
    exp = 0.25 * 32767 * np.max(np.abs(np.sin(2 * np.pi * n / 48) + np.sin(2 * np.pi * n / 32)))
    check(label + " mono mix amplitude (L+R)/2", abs(amp - exp) < 60, "max %.0f, expected %.0f" % (amp, exp))
    c1, c2 = (2 * np.cos(2 * np.pi * f / RATE) for f in (1000.0, 1500.0))
    res = np.abs(y[4:] - (c1 + c2) * (y[3:-1] + y[1:-3]) + (2 + c1 * c2) * y[2:-2] + y[:-4])
    check(label + " continuity (no lost/duplicated samples)", res.max() <= tol, "max residual %.1f LSB" % res.max())


TX_LINE = re.compile(r"^tx ch 8 blocks \d+ \| serial crc 0 gaps 0 \| queue 1 drops 0 no-ack 0 \| ack 0\.6/1\.4 ms \| "
                     r"usb rtt [\d.]+ ms, PC late [\d.]+ ms \(max\)$")
RX_LINE = re.compile(r"^rx playing rssi -48 \| lost 0 rec 0 conc 0 late 0 undr 0 \| jitter 0\.31/1\.2/1\.9 \| "
                     r"buffer 6\.1/8\.4 of ([\d.]+) ms \| drift -12 ppm \| (-?[\d.]+) dB( MUTED)?$")


def run_serial(name, period, seconds, extra=(), fake=(), unplug_at=0.0, unplug_for=1.5, lock_for=0.0,
               start_after=0.0, channels=1, pacing="paced", expect_audio=True, control=(10.0, -20.0, False)):
    print("== %s: JACK period %d, serial (fake C6 on a pty), %s, %s" % (name, period, pacing, " ".join(extra)),
          flush=True)
    os.makedirs(OUT, exist_ok=True)
    wav, rep, csvp = (os.path.join(OUT, name + x) for x in (".wav", ".json", ".csv"))
    link = os.path.join(OUT, name + ".usb-Espressif_fake_C6-if00")  # stands for /dev/serial/by-id/...
    for f in (wav, rep, csvp, link):
        if os.path.lexists(f):
            os.remove(f)
    jd = Jackd(period)
    env = jack_env(jd.name)
    procs, alive_in_gap = [], None
    fake_args = list(fake)
    if unplug_at:
        fake_args += ["--unplug-at", str(unplug_at), "--unplug-for", str(unplug_for)]
    if start_after:
        fake_args += ["--start-after", str(start_after)]
    if lock_for:  # somebody else holds the port: the sender must wait, not share it
        fake_args += ["--lock-for", str(lock_for)]
    try:
        tone = subprocess.Popen([TONE], env=env, stderr=subprocess.DEVNULL)
        procs.append(tone)
        fk = subprocess.Popen([sys.executable, FAKE_C6, "--link", link, "--report", rep, "--wav", wav, *fake_args],
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        procs.append(fk)
        t_fake = time.monotonic()
        time.sleep(0.3)
        tx = subprocess.Popen([TX, "--serial", link, "--connect=tone_src", "--csv", csvp, *extra],
                              env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        procs.append(tx)
        if unplug_at:  # in the middle of the unplugged time: sender and its JACK ports must still be there
            time.sleep(max(0.0, t_fake + unplug_at + unplug_for / 2 - time.monotonic()))
            lsp = subprocess.run(["jack_lsp"], env=env, capture_output=True, text=True).stdout
            alive_in_gap = tx.poll() is None and "guitar-monitor-tx:in_L" in lsp
        time.sleep(max(0.0, t_fake + seconds - time.monotonic()))
        stop(tx)
        tx_out, tx_err = tx.communicate()
        stop(fk, signal.SIGTERM)
        fk.communicate(timeout=10)
        stop(tone, signal.SIGTERM)
    finally:
        for p in procs:
            stop(p, signal.SIGTERM, 2)
        jd.stop()
        if os.path.lexists(link):
            os.remove(link)

    rp = json.load(open(rep))
    streams = rp["streams"]
    check("sender exits 0 on SIGINT", tx.returncode == 0, "rc=%s" % tx.returncode)
    check("serial: port set up raw, DTR/RTS attempted (pty has no modem lines)", "no modem lines" in tx_err)
    check("serial: no CRC errors / garbage / bad frames at the transmitter",
          rp["crc_errors"] == 0 and rp["garbage_bytes"] == 0 and rp["bad_frames"] == 0 and rp["wrong_header"] == 0,
          "crc %d garbage %d bad %d header %d" % (rp["crc_errors"], rp["garbage_bytes"], rp["bad_frames"],
                                                 rp["wrong_header"]))
    check("serial: PINGs answered path used", rp["pings"] >= 3, "pings %d" % rp["pings"])
    if not expect_audio:
        return rp, tx_out, tx_err
    check("serial: audio arrived", rp["audio_frames"] > 0 and streams, "frames %d" % rp["audio_frames"])
    conns = len(rp["connections"])
    first, first_ab = {}, {}
    for c in rp["controls"]:
        first.setdefault(c["conn"], c["json"])
        first_ab.setdefault(c["conn"], c["audio_before"])
    check("serial: CONTROL before any audio on every connection",
          rp["audio_before_control"] == 0 and all(n == 0 for n in first_ab.values()), str(first_ab))
    check("serial: settings sent after each connect", len(first) == conns, "%d of %d connections" % (len(first), conns))
    b, v, m = control
    check("serial: CONTROL values buffer %.1f volume %.1f mute %s" % control,
          all(j.get("buffer_ms") == b and j.get("volume_db") == v and j.get("mute") is m for j in first.values()),
          str(list(first.values())))
    check("serial: one stream per connection, seq from 0, new stream_id",
          len(streams) == conns and all(s["first_seq"] == 0 for s in streams) and
          len({s["sid"] for s in streams}) == len(streams), "%d streams, %d connections" % (len(streams), conns))
    check("serial: sequence continuous (no gaps, no duplicates)", all(s["gaps"] == 0 and s["dups"] == 0 for s in streams),
          str([(s["gaps"], s["dups"]) for s in streams]))
    check("serial: 64 frames, %d channel(s) per frame" % channels,
          all(s["channels"] == channels and s["channel_changes"] == 0 for s in streams))
    k = max(1, period // 64)
    check("serial: no old audio queued (blocks <= elapsed time, no catch-up burst)",
          all(s["blocks_vs_time"] <= 3 and s["max_blocks_in_100ms"] <= 76 + k for s in streams),
          str([(round(s["blocks_vs_time"], 1), s["max_blocks_in_100ms"]) for s in streams]))
    total_time = sum(s["t_last"] - s["t_first"] for s in streams)
    exp_time = seconds - 0.3 - start_after - lock_for - (unplug_for if unplug_at else 0) - 1.6 * (1 + bool(unplug_at))
    check("serial: audio during most of the time", total_time >= exp_time, "%.1f s streamed" % total_time)
    gp = [round(s.get("gap_p50_ms", 0), 3) for s in streams]
    sf = [round(s.get("short_gap_fraction", 1), 3) for s in streams]
    if pacing == "paced":
        check("serial: paced: block spacing p50 1.33 ms", all(1.2 <= g <= 1.47 for g in gp), "p50 %s ms" % gp)
        check("serial: paced: < 5%% of blocks closer than 0.4 ms", all(f < 0.05 for f in sf), "fraction %s" % sf)
    else:
        check("serial: burst: most blocks of a period back to back", all(f > 0.5 for f in sf), "fraction %s" % sf)
    print("   (info) spacing p50/p99/max ms: %s" % [(round(s.get("gap_p50_ms", 0), 2), round(s.get("gap_p99_ms", 0), 2),
                                                    round(s.get("gap_max_ms", 0), 2)) for s in streams])
    lines = tx_out.splitlines()
    txl = [l for l in lines if l.startswith("tx ch")]
    rxl = [l for l in lines if l.startswith("rx ")]
    pcl = [l for l in lines if l.startswith("pc sent")]
    check("serial: every STATS shown (garbage around them is skipped)", len(txl) >= rp["stats_sent"] - 1 and txl,
          "%d shown, %d sent" % (len(txl), rp["stats_sent"]))
    check("serial: tx line in play_serial.py style", all(TX_LINE.match(l) for l in txl), txl[-1] if txl else "")
    good_rx = [l for l in rxl if RX_LINE.match(l) or l == "rx no answer from the receiver"]
    check("serial: rx line in play_serial.py style", rxl and len(good_rx) == len(rxl), rxl[-1] if rxl else "")
    check("serial: sender counters line", len(pcl) == len(txl) and all(" %s |" % pacing in l for l in pcl),
          pcl[-1] if pcl else "")
    late = [float(x) for x in re.findall(r"PC late ([\d.]+) ms", tx_out)]
    gapl = re.findall(r"gap ([\d.]+)/([\d.]+) ms", tx_out)
    print("   (info) sender: PC late max %.2f ms; gap min/max per second (last): %s; %s" %
          (max(late, default=0), gapl[-1] if gapl else "", tx_err.strip().splitlines()[-1]))
    with open(csvp) as f:
        crows = list(csv.DictReader(f))
    check("serial: csv rows with tx and rx columns", len(crows) >= len(txl) - 1 and crows and
          crows[-1]["tx_blocks"] != "" and "rx_buffer_ms_target" in crows[-1], "%d rows" % len(crows))
    if unplug_at:
        check("serial: unplug noticed and port reopened by the same path",
              "serial: lost" in tx_err and tx_err.count("serial: opened") == 2, "")
        check("serial: sender and JACK ports alive while unplugged", alive_in_gap is True)
        check("serial: audio thrown away while unplugged (not queued)",
              re.search(r"(\d+) thrown away", tx_err) and int(re.search(r"(\d+) thrown away", tx_err).group(1)) > 0)
        t_back = rp["connections"][1]["plug"]
        check("serial: audio again within 1.5 s after replug",
              len(streams) == 2 and streams[1]["t_first"] - t_back < 1.5,
              "after %.2f s" % (streams[1]["t_first"] - t_back if len(streams) == 2 else -1))
    if channels == 1:
        analyze_mono_mix(wav, name)
    else:
        analyze_wav(wav, name, True, tol=3.5)
    return rp, tx_out, tx_err


def serial_ctl_case(s):
    rp, out, err = run_serial("serial_p64_stereo_ctl", 64, max(s, 6),
                              extra=("--stereo", "--buffer-ms", "12.5", "--volume-db", "-6", "--mute"),
                              fake=("--rx-after", "2.5"), channels=2, control=(12.5, -6.0, True))
    check("serial: 'rx no answer' while the receiver is silent", "rx no answer from the receiver" in out)
    rx = [RX_LINE.match(l) for l in out.splitlines() if l.startswith("rx playing")]
    check("serial: receiver shows buffer 12.5, -6.0 dB, MUTED",
          rx and all(m and m.group(1) == "12.5" and m.group(2) == "-6.0" and m.group(3) for m in rx),
          [l for l in out.splitlines() if l.startswith("rx playing")][-1:])
    check("serial: settings sent again when the receiver appears",
          len(rp["controls"]) >= 2 and "receiver is back" in err, "%d CONTROL" % len(rp["controls"]))


def serial_wait_case(s):
    rp, out, err = run_serial("serial_p32_absent_locked", 32, max(s, 6), start_after=1.0, lock_for=1.5)
    check("serial: waits for a missing port", "No such file or directory" in err)
    check("serial: waits while another program holds the port", "in use by another program" in err)


def serial_nopong_case(s):
    rp, out, err = run_serial("serial_no_pong", 64, 3, fake=("--no-pong",), expect_audio=False)
    check("serial: no audio and no CONTROL until the transmitter answers",
          rp["audio_frames"] == 0 and not rp["controls"] and rp["pings"] >= 15,
          "audio %d control %d pings %d" % (rp["audio_frames"], len(rp["controls"]), rp["pings"]))
    m = re.search(r"(\d+) thrown away", err)
    check("serial: audio thrown away meanwhile", m and int(m.group(1)) > 1000, m.group(0) if m else err[-200:])


def serial_refusals():
    print("== serial refusals / argument checks")
    for args, what in ((["--serial", "/nonexistent", "--host", "1.2.3.4"], "--host with --serial refused"),
                       (["--serial", "/nonexistent", "--frames", "32"], "--frames with --serial refused"),
                       (["--serial", "/nonexistent", "--buffer-ms", "100"], "--buffer-ms > 60 refused"),
                       (["--serial", "/nonexistent", "--volume-db", "3"], "--volume-db > 0 refused"),
                       (["--serial", "/nonexistent", "--pacing", "fast"], "bad --pacing refused"),
                       (["--stereo", "--host", "127.0.0.1"], "--stereo without --serial refused")):
        r = subprocess.run([TX, *args], capture_output=True, text=True, env=dict(os.environ, JACK_NO_START_SERVER="1",
                                                                                 JACK_DEFAULT_SERVER="gm_nonexistent"))
        check(what, r.returncode == 2 and "error:" in r.stderr, r.stderr.strip())


def run_pwjack(seconds):
    print("== pw-jack smoke test against the REAL PipeWire graph (client registered, nothing connected)")
    if subprocess.run(["which", "pw-jack"], capture_output=True).returncode:
        check("pw-jack available", False)
        return
    os.makedirs(OUT, exist_ok=True)
    rx = subprocess.Popen([sys.executable, RX, "--port", "15006", "--duration", str(seconds + 1), "--quiet",
                           "--report", os.path.join(OUT, "pw.json")], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(0.4)
    env = {k: v for k, v in os.environ.items() if k not in ("JACK_DEFAULT_SERVER", "JACK_NO_START_SERVER")}
    tx = subprocess.Popen(["pw-jack", TX, "--host", "127.0.0.1", "--port", "15006"], env=env,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    time.sleep(seconds)
    stop(tx)
    out, err = tx.communicate()
    stop(rx, signal.SIGTERM)
    check("pw-jack: client opened at 48000 Hz", "48000 Hz" in err, err.strip().splitlines()[1] if err.count("\n") > 1 else err)
    check("pw-jack: clean exit", tx.returncode == 0, "rc=%s" % tx.returncode)
    print("   (info) sender output:\n   " + "\n   ".join((err + out).strip().splitlines()[-6:]))


def auto_log_case(s):
    """--serial without --csv: automatic measurements/live/*.csv + .json next to a copy of the executable."""
    import shutil
    import tempfile
    print("== auto_log: serial without --csv writes measurements/live/DATE_TIME.{csv,json}", flush=True)
    os.makedirs(OUT, exist_ok=True)
    tmp = tempfile.mkdtemp(prefix="gm_autolog_")
    exe = os.path.join(tmp, "guitar-monitor-tx")
    shutil.copy2(TX, exe)
    link = os.path.join(OUT, "auto_log.usb-Espressif_fake_C6-if00")
    if os.path.lexists(link):
        os.remove(link)
    jd = Jackd(128)
    procs = []
    outs = {}
    try:
        for tag, noenv in (("on", False), ("off", True)):
            env = jack_env(jd.name)
            env.pop("GM_NO_LOG", None)
            if noenv:
                env["GM_NO_LOG"] = "1"
                shutil.rmtree(os.path.join(tmp, "measurements"), ignore_errors=True)
            tone = subprocess.Popen([TONE], env=env, stderr=subprocess.DEVNULL)
            fk = subprocess.Popen([sys.executable, FAKE_C6, "--link", link,
                                   "--report", os.path.join(OUT, "auto_log.json"), "--wav", os.path.join(OUT, "auto_log.wav")],
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            procs += [tone, fk]
            time.sleep(0.3)
            t0 = time.time()
            tx = subprocess.Popen([exe, "--serial", link, "--connect=tone_src"], env=env,
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            procs.append(tx)
            time.sleep(max(3, s - 1))
            stop(tx)
            outs[tag] = (tx.communicate(), tx.returncode, t0)
            stop(fk, signal.SIGTERM)
            fk.communicate(timeout=10)
            stop(tone, signal.SIGTERM)
            if os.path.lexists(link):
                os.remove(link)
            if tag == "on":
                live = os.path.join(tmp, "measurements", "live")
                files = sorted(os.listdir(live)) if os.path.isdir(live) else []
                outs["files"] = files
                outs["live"] = live
                outs["data"] = {f: open(os.path.join(live, f)).read() for f in files}
            else:
                outs["off_exists"] = os.path.exists(os.path.join(tmp, "measurements", "live"))
    finally:
        for p in procs:
            stop(p, signal.SIGTERM, 2)
        jd.stop()
        shutil.rmtree(tmp, ignore_errors=True)
    (o, e), rc, t0 = outs["on"]
    files = outs["files"]
    csvs = [f for f in files if f.endswith(".csv")]
    jss = [f for f in files if f.endswith(".json")]
    check("auto_log: one csv and one json with the same timestamp name",
          len(csvs) == 1 and len(jss) == 1 and csvs[0][:-4] == jss[0][:-5] and
          re.fullmatch(r"\d{4}-\d\d-\d\d_\d{6}\.csv", csvs[0]), str(files))
    check("auto_log: sender exits 0 and prints the csv path", rc == 0 and "live log: " in o and
          o.split("live log: ")[1].split("\n")[0].endswith("/measurements/live/" + (csvs[0] if csvs else "?")), o[:200])
    if csvs and jss:
        meta = json.loads(outs["data"][jss[0]])
        check("auto_log: json has start epoch, args, JACK rate and period",
              abs(meta["start_epoch"] - t0) < 5 and meta["args"][1:3] == ["--serial", meta["args"][2]] and
              meta["jack_sample_rate"] == RATE and meta["jack_period"] == 128, str(meta))
        rows = list(csv.DictReader(outs["data"][csvs[0]].splitlines()))
        check("auto_log: csv has epoch column first and rows with tx data",
              len(rows) >= 2 and list(rows[0])[:2] == ["epoch", "t_s"] and
              abs(float(rows[-1]["epoch"]) - time.time()) < 60 and rows[-1]["tx_blocks"] != "",
              "%d rows" % len(rows))
    (o, e), rc, _ = outs["off"]
    check("auto_log: GM_NO_LOG=1 writes nothing", rc == 0 and not outs["off_exists"] and "live log" not in o)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seconds", type=int, default=5)
    ap.add_argument("--only")
    ap.add_argument("--pw-jack", action="store_true")
    a = ap.parse_args()
    for f in (TX, TONE, FAKE_C6):
        if not os.path.exists(f):
            sys.exit("build first: make")
    s = a.seconds
    cases = {
        "default_p64_f64_b2": lambda: run_case("default_p64_f64_b2", 64, 64, 2, s, port=15010),
        "period_smaller_p32_f64": lambda: run_case("period_smaller_p32_f64", 32, 64, 2, s, port=15011),
        "period_larger_p256_f64": lambda: run_case("period_larger_p256_f64", 256, 64, 2, s, port=15012),
        "odd_p128_f48_b3": lambda: run_case("odd_p128_f48_b3", 128, 48, 3, s, port=15013),
        "frames16_p64_b3": lambda: run_case("frames16_p64_b3", 64, 16, 3, s, port=15014),
        "loss10pct_p64_f64_b2": lambda: run_case("loss10pct_p64_f64_b2", 64, 64, 2, s, drop=0.10, port=15015),
        "control_msgs": lambda: control_case(s),
        "refusals": run_refusals,
        "serial_p256_paced_replug": lambda: run_serial("serial_p256_paced_replug", 256, max(s, 8), unplug_at=3.0,
                                                       fake=("--garbage",)),
        "serial_p256_burst": lambda: run_serial("serial_p256_burst", 256, s, extra=("--pacing", "burst"),
                                                pacing="burst"),
        "serial_p128_paced": lambda: run_serial("serial_p128_paced", 128, s),
        "serial_p64_stereo_ctl": lambda: serial_ctl_case(s),
        "serial_p32_absent_locked": lambda: serial_wait_case(s),
        "serial_no_pong": lambda: serial_nopong_case(s),
        "serial_refusals": serial_refusals,
        "auto_log": lambda: auto_log_case(s),
    }
    for k, fn in cases.items():
        if a.only and a.only != k:
            continue
        fn()
    if a.pw_jack:
        run_pwjack(s)
    bad = [r for r in results if not r[1]]
    print("\n%d checks, %d passed, %d FAILED" % (len(results), len(results) - len(bad), len(bad)))
    for n, _, d in bad:
        print("  FAILED:", n, d)
    sys.exit(1 if bad else 0)


def control_case(s):
    rp = run_case("control_msgs", 64, 64, 2, s, port=15016,
                  extra=("--buffer-ms", "12.5", "--volume-db", "-6", "--mute", "--dither"))
    check("CONTROL applied (buffer 12.5, volume -6, mute)",
          rp.get("buffer_ms") == 12.5 and rp.get("volume_db") == -6.0 and rp.get("mute") is True,
          "buffer=%s vol=%s mute=%s" % (rp.get("buffer_ms"), rp.get("volume_db"), rp.get("mute")))
    check("CONTROL accepted without errors", rp.get("control_msgs", 0) >= 1)


if __name__ == "__main__":
    main()
