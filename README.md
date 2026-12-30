# ESP32 guitar monitor

Wireless headphone monitoring for a guitar played through a computer. Two ESP32 boards replace the headphone cable: one is
plugged into the computer over USB, the other sits in a 3D-printed box on the belt.

![The finished receiver in a hand: rocker switch, LED, volume knob and audio cable on top](docs/images/receiver-in-hand.jpg)

The story behind it, with all measurements: **[A wireless guitar monitor built from workshop junk](https://mateuszholowieszko.com/diy-wireless-guitar-monitor-esp32/)**
on [mateuszholowieszko.com](https://mateuszholowieszko.com/).

**Want to build it? Start with [docs/HOWTO.md](docs/HOWTO.md).**

## How it works

```mermaid
flowchart LR
    X["Guitarix + all computer sound<br/>Linux, JACK or PipeWire"] -->|"guitar-monitor-tx<br/>USB"| C["Transmitter<br/>XIAO ESP32-C6"]
    C -->|"ESP-NOW, 2.4 GHz"| E["Receiver<br/>ESP32-S3"]
    E -->|I2S| D["PCM5122 DAC"]
    D --> H["Headphones"]
```

- 48 kHz, 16 bit, stereo, in blocks of 64 samples (1.33 ms). No router involved.
- The receiver keeps a small buffer, follows the clock of the computer and fills short gaps.
- Volume knob, status LED and firmware updates over Wi-Fi with automatic roll back.

## What is where

| Folder | Content |
|---|---|
| [`firmware/receiver`](firmware/receiver) | ESP32-S3 firmware (ESP-IDF): radio, buffer, gap filling, DAC, knob, LED, updates |
| [`firmware/transmitter`](firmware/transmitter) | ESP32-C6 firmware (ESP-IDF): USB to ESP-NOW |
| [`sender`](sender) | `guitar-monitor-tx`, the program on the computer (C, JACK) |
| [`tools`](tools) | play a WAV file through the link, compare power and range, start an update, measure the delay |
| [`hardware`](hardware) | case: STL, STEP, Bambu Studio projects and the CadQuery scripts |
| [`docs`](docs) | how-to, protocol, pictures |

## Numbers

| | |
|---|---|
| Delay of the wireless link (USB, radio, buffer, DAC) | 10.95 ms measured with an 8 ms buffer, about 17 ms calculated with 14 ms |
| Input of the audio interface to the headphones | about 20 ms with a 14 ms buffer, calculated |
| Missing sound near the desk, 14 ms buffer | 0-0.04 % at a signal above -60 dBm |
| Missing sound at a weak signal, below -70 dBm | 2.1 %, audible as crackling |

All from one flat and one pair of boards. Yours will differ.

## What does not work yet

- **Range:** it crackles in the far corners of the flat.
- **Battery level:** reads 0 V on the finished receiver, cause not found. Without it the low battery warning does not work either.
- **Status LED:** on the finished receiver it stays on even without a signal, instead of blinking. Probably a wiring fault, not checked yet.
- **No headphone amplifier.** The headphones hang on the line output of the DAC, which has 470 ohm in series. Low-impedance
  headphones are quiet.
- **Battery life** has not been measured.
- **Crowded 2.4 GHz band:** on some evenings more sound is missing than during the day, although the signal is strong. The likely cause is
  interference from neighbours' Wi-Fi and other devices. ESP-NOW was also not made for live audio: nothing reserves air time for it.

## Safety

It contains a lithium-ion cell. Use a cell with a protection board, check the polarity with a multimeter before connecting
anything, and do not solder directly to the cell. Details are in the [how-to](docs/HOWTO.md#3-power).
