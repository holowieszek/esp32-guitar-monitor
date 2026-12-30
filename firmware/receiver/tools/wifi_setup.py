#!/usr/bin/env python3
"""Ask for the Wi-Fi name and password and store them in the receiver over its serial console.

  wifi_setup.py [/dev/ttyACM0]

Nothing is written to disk here, and the password is never shown. Close idf.py monitor first. Needs pyserial.
"""
import argparse
import getpass
import sys
import time

import serial


def wait_for(port, seconds, *wanted):
    """Next GMWIFI line that starts with one of `wanted`. Other console output is never printed."""
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        line = port.readline().decode("utf-8", "replace")
        if "GMWIFI|" in line:
            text = line.split("GMWIFI|", 1)[1].strip()
            if text.startswith(wanted):
                return text
            if text.startswith("ERROR"):
                sys.exit(f"receiver: {text}")
    sys.exit(f"no answer from the receiver (expected {' or '.join(wanted)}). Right port? Is the monitor closed?")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("port", nargs="?", default="/dev/ttyACM0")
    a = ap.parse_args()

    port = serial.Serial()
    port.port, port.baudrate, port.timeout = a.port, 115200, 0.5
    port.dtr = port.rts = False  # do not hold the board in reset or in the boot loader
    try:
        port.open()
    except serial.SerialException as e:
        sys.exit(f"cannot open {a.port}: {e.strerror or 'serial error'}")

    ssid = input("Wi-Fi name (SSID, 2.4 GHz): ")
    password = getpass.getpass("Password (empty = open network): ")
    if not 1 <= len(ssid.encode()) <= 32 or not (password == "" or 8 <= len(password.encode()) <= 64):
        sys.exit("The SSID must have 1-32 bytes, the password 8-64 (or none).")
    if any(ord(c) < 32 or ord(c) == 127 for c in ssid + password):
        sys.exit("Control characters are not possible.")

    with port:
        time.sleep(1.5)  # opening the port may have restarted the board
        port.write(b"\r")
        time.sleep(0.3)
        port.reset_input_buffer()
        port.write(b"wifi set\r")
        wait_for(port, 5, "SSID")
        port.write(ssid.encode() + b"\r")
        wait_for(port, 5, "PASSWORD")
        port.write(password.encode() + b"\r")
        wait_for(port, 10, "SAVED")
        print("Stored. Connecting ...")
        result = wait_for(port, 25, "CONNECTED", "NOT_CONNECTED")
        if result.startswith("NOT_CONNECTED"):
            sys.exit(f"Stored, but there is no connection yet ({result}). Reason 15 or 204: usually a wrong password; "
                     "201: network not found (2.4 GHz only).")
        print(f"Connected, IP {result.split()[1]} (guitar-monitor.local)")


if __name__ == "__main__":
    main()
