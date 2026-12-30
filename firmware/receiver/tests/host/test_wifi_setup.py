"""wifi_setup.py against a simulated console on a pseudo terminal. The credentials are test values."""
import os
import pty
import sys
import threading
import tty

SSID, PASSWORD = "Test net |x", 'pa"ss \\word 1'
tool = os.path.join(os.path.dirname(os.path.abspath(__file__)), "../../tools/wifi_setup.py")
master, slave = pty.openpty()
tty.setraw(slave)
got = []


def device():
    def line():
        b = b""
        while not b.endswith(b"\r"):
            b += os.read(master, 1)
        return b[:-1].decode()
    line()
    os.write(master, b"\r\ngm> ")
    got.append(line())
    os.write(master, b"wifi set\r\nGMWIFI|SSID (not echoed):\r\n")
    got.append(line())
    os.write(master, b"GMWIFI|PASSWORD (not echoed):\r\n")
    got.append(line())
    os.write(master, b"GMWIFI|SAVED\r\nW (1) wifi: noise\r\nGMWIFI|CONNECTED 192.0.2.7\r\n")


threading.Thread(target=device, daemon=True).start()
pid, fd = pty.fork()
if pid == 0:
    os.execv(sys.executable, [sys.executable, tool, os.ttyname(slave)])
out = b""
for prompt, answer in ((b"GHz): ", SSID), (b"network): ", PASSWORD), (None, None)):
    while prompt is None or not out.endswith(prompt):
        try:
            out += os.read(fd, 100)
        except OSError:
            break
    if answer:
        os.write(fd, answer.encode() + b"\n")
status = os.waitstatus_to_exitcode(os.waitpid(pid, 0)[1])
assert status == 0, (status, out)
assert got == ["wifi set", SSID, PASSWORD], got
assert b"Connected, IP 192.0.2.7" in out and PASSWORD.encode() not in out
print("wifi_setup PASS")
