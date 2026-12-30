# guitar-monitor-tx

JACK client in C. It takes two input ports and sends them to the transmitter on USB (`--serial PORT`). Works with JACK and with PipeWire
through `pw-jack`. Step by step: [`docs/HOWTO.md`](../docs/HOWTO.md). Protocol: [`docs/PROTOCOL.md`](../docs/PROTOCOL.md).

## Build

    sudo apt install build-essential libjack-jackd2-dev
    make            # ./guitar-monitor-tx
    make test       # about 2.5 min; own dummy JACK server and a simulated transmitter, needs jackd2, python3-numpy

## Run

    pw-jack -p 64 ./guitar-monitor-tx --serial /dev/serial/by-id/usb-Espressif_...-if00 --stereo --buffer-ms 14 --connect

| Option | Meaning |
|---|---|
| `--serial PORT` | the transmitter; use the by-id path, it stays the same after unplugging |
| `--stereo` | both channels (default: mono mix) |
| `--buffer-ms X` | buffer of the receiver, 2..60 ms (default 10) |
| `--volume-db X`, `--mute` | -60..0 dB (default -20); ignored while the receiver's knob is on |
| `--connect[=REGEX]` | connect matching output ports by itself, default `gx_head_fx:out_` (Guitarix); retried every second |
| `--pacing paced\|burst` | paced (default) spreads the blocks of a long period evenly |
| `--csv FILE` | statistics once per second; without it they go to `measurements/live/` |
| `--rt-prio N` | real-time priority of the sending thread (default 70, 0 = off) |
| `--name NAME`, `--dither` | name of the JACK client; dither when converting to 16 bit |

`GM_NO_LOG=1` switches the automatic log off. The sample rate has to be 48000 Hz.

## Output

    tx ch 8 blocks 3810 | serial crc 0 gaps 0 | queue 1 drops 0 no-ack 0 | ack 0.6/1.4 ms | usb rtt 0.1 ms, PC late 0.1 ms (max)
    rx playing rssi -48 | lost 0 rec 0 conc 0 late 0 undr 0 | jitter 0.31/1.2/1.9 | buffer 6.1/8.4 of 10.0 ms | drift -12 ppm | -20.0 dB
    pc sent 3810 stale 0 full 0 | period 256 paced | gap 1.27/1.38 ms | xrun 0 ovr 0

- `conc`: blocks that were missing in the headphones. This is the number that matters.
- `drops`, `no-ack`, `ack`: radio. `crc`, `gaps`: USB or computer. `xrun`: the computer is too slow for the period.
- `rssi`: signal at the receiver in dBm.

## Behaviour

- The JACK callback only converts and copies into a lock-free ring. A separate thread writes to the port and never blocks: a block that
  does not fit is dropped, not queued, so the delay cannot grow.
- The board can be unplugged and plugged in again while it runs. Old sound is thrown away, settings are sent again.
- Delay: one JACK period, so a small period is worth it (64 = 1.33 ms, 256 = 5.33 ms).

## Without the transmitter: UDP through a router

    pw-jack ./guitar-monitor-tx --host guitar-monitor.local --connect

The receiver has to be set to `source wifi`. This was the first version. It crackled here (4-18 % of the sound missing with a 10 ms buffer), so
the direct link replaced it. Options only for UDP: `--host`, `--port`, `--frames`, `--blocks`. `fake_receiver.py` is a stand-in receiver for tests.
