#!/usr/bin/env python3
"""Put the receiver into its update mode through the transmitter (guitar-monitor-tx must not run): ota_request.py PORT"""
import json, sys, time
import play_serial as ps
if len(sys.argv) != 2: sys.exit(__doc__)
link = ps.Link(sys.argv[1])
t = time.monotonic()
while not link.alive and time.monotonic() - t < 5: link.ping(0); time.sleep(.2)
if not link.alive: sys.exit("no answer from the transmitter")
# the transmitter forwards a message only if it also has a setting for the receiver, so the buffer goes with it
link.send(ps.frame(ps.CONTROL, json.dumps({"ota": True, "buffer_ms": 14}).encode())); time.sleep(2); print("request sent")
