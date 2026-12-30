"""test_sender.py -> real UDP on loopback -> the receiver core in real time. Checks protocol agreement and STATS."""
import json
import os
import subprocess
import sys

here = os.path.dirname(os.path.abspath(__file__))
sender = os.path.join(here, "../../tools/test_sender.py")
PORT = "15005"
REQUIRED = ("rssi channel packets lost_blocks recovered_blocks concealed_blocks late_blocks jitter_ms_p50 jitter_ms_p99 "
            "jitter_ms_max buffer_ms_target buffer_ms_min buffer_ms_avg underruns drift_ppm").split()

rx = subprocess.Popen([os.path.join(here, "build/udp_receiver"), PORT, "14"])
try:
    out = subprocess.run([sys.executable, sender, "127.0.0.1", "--port", PORT, "--seconds", "12", "--loss", "2",
                          "--start-seq", "0xFFFFF000", "--buffer-ms", "15", "--volume-db", "-25", "--json"],
                         capture_output=True, text=True, timeout=40, check=True).stdout
finally:
    rx.wait(timeout=20)
stats = [json.loads(line) for line in out.splitlines()]
last = stats[-1]
print(json.dumps(last, indent=1))
assert len(stats) >= 9, len(stats)
assert all(k in last for k in REQUIRED), [k for k in REQUIRED if k not in last]
assert last["state"] == "run" and last["buffer_ms_target"] == 15 and last["volume_db"] == -25
assert last["bad_packets"] == 0 and last["packets"] > 7000
assert last["recovered_blocks"] > 50 and last["recovered_blocks"] >= 0.8 * last["lost_blocks"]
print("e2e PASS")
