#!/usr/bin/env python3
"""Send a firmware to the receiver over the home network: ota.py IMAGE [--host H ...] [--wait 60]
The receiver must be in the update mode (console command "ota", or tools/ota_request.py on the transmitter's computer)."""
import argparse, http.client, pathlib, sys, time
ap = argparse.ArgumentParser(description=__doc__); ap.add_argument("image"); ap.add_argument("--host", action="append"); ap.add_argument("--wait", type=int, default=60)
a = ap.parse_args(); img = pathlib.Path(a.image).read_bytes(); hosts = a.host or ["guitar-monitor.local"]
def ask(h, method="GET", path="/", body=None, timeout=3):
    c = http.client.HTTPConnection(h, 80, timeout=timeout); c.request(method, path, body); r = c.getresponse(); t = r.read().decode(errors="replace").strip(); c.close(); return r.status, t
end = time.time() + a.wait; found = None
while found is None and time.time() < end:
    for h in hosts:
        try:
            st, t = ask(h)
            if st == 200 and t.startswith("guitar_monitor_rx "): found = h; print("found:", t, flush=True); break
        except OSError: pass
    else: time.sleep(1)
if found is None: sys.exit("no receiver in update mode")
t0 = time.time(); st, t = ask(found, "POST", "/ota", img, 60); print("%d %s, %d bytes in %.1f s" % (st, t, len(img), time.time() - t0)); sys.exit(st != 200)
