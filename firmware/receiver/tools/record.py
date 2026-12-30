#!/usr/bin/env python3
"""Record the samples that go to the DAC (firmware built with sdkconfig.record): record.py PORT OUT.wav SECONDS

Prints ARMED, then waits for the first sample that is not zero. Start the playback after ARMED. The DAC stays muted.
Opening the port restarts the receiver, so its counters start from zero.
"""
import sys
import time
import wave
import zlib

import serial

port = serial.Serial()
port.port, port.baudrate, port.timeout = sys.argv[1], 115200, 0.2
port.dtr = port.rts = False
port.open()
time.sleep(float(sys.argv[4]) if len(sys.argv) > 4 else 5)
port.reset_input_buffer()
port.write(b"record " + sys.argv[3].encode() + b"\r")
buf, end = b"", time.monotonic() + 220
while True:
    buf += port.read(4096)
    i = buf.rfind(b"GMREC|")
    line = buf[i:].split(b"\n")[0] if i >= 0 and b"\n" in buf[i:] else b""
    if b"ARMED" in line and b"\0" not in line:
        print("ARMED", flush=True)
        buf = buf[i + len(line):]
    elif line:
        frames, crc = int(line.split(b"|")[1]), int(line.split(b"|")[2], 16)
        buf = buf[i + len(line) + 1:]
        break
    if time.monotonic() > end:
        sys.exit(f"no recording: {buf[-300:]!r}")
want, t0, last = frames * 8, time.monotonic(), time.monotonic()
while len(buf) < want and time.monotonic() - last < 3:
    data = port.read(port.in_waiting or 1)
    if data:
        buf, last = buf + data, time.monotonic()
buf = buf[:want]
print(f"{frames} frames, {len(buf)}/{want} bytes in {time.monotonic() - t0:.1f} s, CRC {'ok' if zlib.crc32(buf) == crc else 'WRONG'}")
if len(buf) != want or zlib.crc32(buf) != crc:
    sys.exit(1)
with wave.open(sys.argv[2], "wb") as w:
    w.setnchannels(2)
    w.setsampwidth(4)
    w.setframerate(48000)
    w.writeframes(buf)
time.sleep(0.5)
port.write(b"status\r")
time.sleep(1)
print(port.read(4000).decode(errors="replace"))
