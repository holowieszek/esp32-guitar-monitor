# Guitar monitor receiver

ESP32-S3-DevKitC-1 N16R8: audio by ESP-NOW (default) or UDP -> jitter buffer -> resampler -> I2S -> PCM5122 (Adafruit 6421).
Protocol: [`docs/PROTOCOL.md`](../../docs/PROTOCOL.md); transmitter: [`../transmitter`](../transmitter); step by step:
[`docs/HOWTO.md`](../../docs/HOWTO.md). ESP-IDF v6.1.1. Version 0.3.2.

## Audio source
`source espnow [channel]` (default, channel 8): packets from one transmitter, no router, nothing to set up.
`source wifi`: joins the router and listens for UDP as described below. Both are stored in NVS and restart the receiver; the
Wi-Fi credentials stay stored in either case. `txmac aa:bb:cc:dd:ee:ff` sets the only accepted transmitter
(stored; the default is a placeholder, so set it once). In espnow mode "packets of other devices ignored" counts all other ESP-NOW senders, and `bad`
counts packets of the transmitter that are not protocol v2, for example those of the link test.

## Wiring
| ESP32-S3 | DAC board | Note |
|---|---|---|
| IO5 / IO6 / IO7 | BCK / WSEL / DIN | BCK 3.072 MHz (64 fs), no MCLK |
| IO21 | MUTE (XSMT) | low = muted; 1 k to GND |
| IO1, IO2 | SDA, SCL | driven low: gain straps. Wiring SDA and SCL straight to GND is equivalent |
| GND | ATT0 | jumper; if open, the gain is +3 dB |
| 3V3, GND | VIN, GND | 3.3 V, not 5 V |

The DAC board has 470 ohm in series with its outputs: it is a line output. With 32 ohm headphones the level drops by
about 24 dB (computed). Use a headphone amplifier.

## Build, flash, set up
```sh
idf.py build
idf.py -p PORT flash                    # native USB port, which is also the console
python3 tools/console.py PORT wait:3 "txmac aa:bb:cc:dd:ee:ff"
idf.py -p PORT monitor                  # console, Ctrl-] ends it
# only for the router variant (source wifi):
python3 tools/wifi_setup.py PORT        # asks for SSID and password; close the monitor first
python3 tools/test_sender.py guitar-monitor.local --seconds 60
```
`test_sender.py` needs `source wifi`. The Wi-Fi credentials are also used by the update mode.
Check of the DAC without radio, **audible**: `tone 440 5 left`, then `tone 440 5 right`.
Credentials are stored unencrypted in the NVS flash partition. `wifi forget` erases them.
The country is PL (channels 1-13); change it in `idf.py menuconfig` -> Guitar monitor receiver.

## Console
`status`, `source`, `txmac`, `buffer <2..60 ms>`, `volume <-60..0 dB>`, `mute on|off`, `tone [Hz] [s] [left|right|both]`, `tone off`,
`wifi`, `wifi set`, `wifi forget`, `knob on|reversed|off`, `ota`. `source`, `txmac`, `knob` and the Wi-Fi credentials are kept over a
restart. The buffer always starts at 10 ms, the volume at the knob's position (-20 dB with `knob off`), not muted. Opening the port
can restart the board.

## Behaviour
- The DAC is muted (pin and digital gain) until a stream has been received for 100 ms, and 200 ms after it stops.
- `buffer_ms` = mean time a sample waits in the jitter buffer. It cannot be below F/2 + 1.06 ms (F = block length):
  1.7 ms for 64 frames, 2.4 ms for 128. A smaller request is raised; STATS shows the value in effect.
- A packet may be about `buffer - F/2 - 1.06 ms` later than the fastest ones before it is heard: 8.3 ms by default. A
  block that has to be rescued by redundancy needs F (1.33 ms) more per step.
- On an underrun the read position keeps moving: late audio is dropped and the latency does not grow. The gap is filled
  by waveform extrapolation (`gm_plc.c`): the best match for the last 2.7 ms is searched up to 25 ms back and continued from
  there, 4 ms at full level, then fading to silence at 16 ms; then a 1 ms (5 ms after silence) crossfade back.
  The search takes extra time once per gap. Rendering has to finish within the 1 ms reserve of the DMA buffers: watch
  `render_us_max` and `dma_underruns`.
- Clock drift: PI loop (0.3 rad/s) on the depth of the least-delayed packets, 6-point Lagrange resampler. If the offset
  stays above half the target (1..3 ms), it jumps with a crossfade: `resyncs`.

## STATS
Counters are cumulative since the current `stream_id`; `bad_packets`, `rx_ring_drops` and `dma_underruns` since boot.
Jitter, `buffer_ms_min/avg` and `render_us_max` cover the last second.
- jitter: lateness relative to the least-delayed packet of that second (always >= 0; resolution 0.05 ms).
- `lost_blocks`: no own packet up to 50 ms after it was due. `late_blocks`: came after its play time. Late blocks are
  counted as concealed, not as lost.
- `drift_ppm`: PC audio clock relative to the ESP clock, positive = PC faster.
- extra keys: state, volume_db, mute, resyncs, stream_losses, bad_packets, rx_ring_drops, dma_underruns, render_us_max.

## Fixed delay of the receiver (computed, not measured)
| Part | Default |
|---|---|
| I2S DMA: (3 - 1) buffers x 24 frames | 1.00 ms |
| Resampler: 2..3 frames | 0.04..0.06 ms |
| PCM5122 "normal" filter, 20/fs (datasheet) | 0.42 ms |
| **Sum, in addition to `buffer_ms`** | **about 1.5 ms** |

Not included: I2S FIFO, task and Wi-Fi stack time. The sender adds the block length, F/2 of it in the mean on top of
`buffer_ms`, plus JACK and the network. Ways to go lower:
- `CONFIG_GM_DMA_DESC=2`: -0.5 ms, but the audio task may then be late by at most 0.5 ms. Not tested. Watch `dma_underruns`.
- FILT pin of the DAC to 3V3: low-latency filter, 3.5/fs = 0.07 ms instead of 0.42 ms.
- `sdkconfig.noampdu`: no receive aggregation, so no reorder window. Whether it helps is to be measured:
  `idf.py -B build-noampdu -D SDKCONFIG=build-noampdu/sdkconfig -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.noampdu" build`
- The sender should set DSCP EF, so that a WMM router uses the voice/video queue (test_sender.py does).

### Whole chain with ESP-NOW (computed; mean over a block)
| Part | Delay |
|---|---|
| Collecting a block of 64 frames: F/2 in the mean | 0.67 ms |
| USB: 150 bytes, driver, parser (half of the measured ping time) | 0.3 ms |
| Radio: 404 bytes at 24 Mbit/s = 0.17 ms, channel access, tasks | 0.3 ms on a free channel |
| Jitter buffer | 10.0 ms (`buffer`) |
| Resampler, DMA, DAC (table above) | 1.5 ms |
| **Sum** | **about 12.8 ms**; 2.8 ms of it do not depend on `buffer` |

Measured with `tools/latency` at the repository's root: 12.8 ms with a 10 ms buffer, 10.95 ms with 8 ms.
The audio input and the software of the PC come on top.

## Structure and tests
`components/gm_core`: plain C, no ESP dependencies (parser, jitter buffer, engine, concealment, statistics; for the
transmitter: serial framing, transmit scheduler). `main`: I2S and audio
task (core 1, priority 22), ESP-NOW (audio directly from the Wi-Fi task), UDP task (core 0, priority 17), Wi-Fi, console. The UDP task hands packets over through a
lock-free ring; the engine is owned by the audio task alone.
```sh
cd tests/host
make -j4 -O test   # simulated network and fuzzing, with address and undefined-behaviour sanitizers
make link plc      # part of "test": protocol v2 and scheduler; concealment before/after with guitar_demo.wav
make e2e           # test_sender.py -> loopback UDP -> the same core
make setup         # wifi_setup.py against a simulated console
```
`tests/host/build/udp_receiver [port] [seconds] [out.raw]` is a stand-in for the ESP on loopback.

Concealment, signal-to-error ratio inside a gap of one block, mirrored fade -> extrapolation: demo clean -0.9 -> 6.5 dB,
demo distorted -0.7 -> 10.9 dB, synthetic six-note chord with stiff strings 0.5 -> 13.8 dB. The whole stream with 0.2 % of the
blocks missing: 23.8 -> 31.2, 24.0 -> 35.5 and 26.1 -> 39.3 dB. All signals are synthetic; a real guitar may do worse.

## Knob, LED, battery and updates over Wi-Fi

- `main/panel.c`: a linear potentiometer on IO4 sets the volume from silent to 0 dB (middle about -18 dB). While the knob is on, the
  sender's `volume_db` is ignored. LED on IO13 through 1 k: on = sound arrives, short blink every 2 s = no transmitter, fast blink = cell
  below 3.3 V, very fast = update mode. The battery divider on IO10 (two equal resistors) is optional.
  `knob_mv` and `battery_mv` are part of STATS. **The battery reading has not worked on the finished receiver yet (0 mV).**
- `main/ota.c`: update mode over the home network, entered by the console command `ota` or by `tools/ota_request.py` on the
  transmitter's computer; then `tools/ota.py build/guitar_monitor_rx.bin` within 5 minutes. Only an image of this project is
  accepted; one that does not run for 20 s is rolled back. Opening the USB console during these 20 s restarts the board and
  therefore also brings back the old image. There is no password: anyone in the network could send a firmware during the 5 minutes.
- Two images in `partitions.csv`. The first installation needs USB. Both ways of entering the update mode were tested.
