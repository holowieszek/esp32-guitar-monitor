# Tools

Python 3 and pyserial. Only one program can use the transmitter's port at a time, so stop `guitar-monitor-tx` first.

| Tool | What it does |
|---|---|
| `play_serial.py PORT FILE.wav` | plays a 48 kHz WAV file through the link and prints statistics; `--mute`, `--stereo`, `--channel`, `--info SECONDS` |
| `range_test.py PORT FILE.wav` | compares transmit power, data rate, antenna, sending mode and buffer in turn; stores raw data in `measurements/range` |
| `ota_request.py PORT` | puts the receiver into its update mode by radio |
| `latency/latency_probe.c` | measures the delay: plays chirps into the sender and records the receiver's output with a sound card input |
| `latency/analyse_latency.py` | finds the chirps in that recording (needs numpy) |

At its end `range_test.py` sets both boards back to 17 dBm, automatic rate, the **U.FL antenna** and a 10 ms buffer. If you use the
built-in antenna, unplug and plug in the transmitter afterwards.

Measuring the delay: connect the receiver's output to a line or microphone input, start `guitar-monitor-tx`, then

```sh
cd latency
gcc -O2 -Wall -o latency_probe latency_probe.c -ljack -lasound -lm      # needs libasound2-dev
pw-jack -p 64 ./latency_probe hw:1,0 20 run1                            # sound card input, seconds, name
python3 analyse_latency.py run1
```
`arecord -l` lists the sound card inputs. Keep the volume low: a microphone input overloads easily.
