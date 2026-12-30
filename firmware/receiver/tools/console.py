#!/usr/bin/env python3
"""Send console commands to the receiver and print the answers: console.py PORT [--reset] ["command" | wait:SECONDS ...]"""
import sys
import time

import serial

args = sys.argv[2:]
port = serial.Serial()
port.port, port.baudrate, port.timeout = sys.argv[1], 115200, 0.1
port.dtr = port.rts = False
port.open()


def read(seconds):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        sys.stdout.write(port.read(4096).decode("utf-8", "replace"))
    sys.stdout.flush()


if args and args[0] == "--reset":
    args.pop(0)
    port.rts = True
    time.sleep(0.1)
    port.rts = False
    read(4)
for a in args:
    if a.startswith("wait:"):
        read(float(a[5:]))
    else:
        port.write(a.encode() + b"\r")
        read(0.7)
