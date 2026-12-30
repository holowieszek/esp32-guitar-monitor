# How to build and use it

1. [Parts](#1-parts) · 2. [Printing](#2-printing) · 3. [Power](#3-power) · 4. [Carrier board and wiring](#4-carrier-board-and-wiring) ·
5. [Firmware](#5-firmware) · 6. [Program on the computer](#6-program-on-the-computer) · 7. [Everyday use](#7-everyday-use) ·
8. [Settings](#8-settings) · 9. [Update over Wi-Fi](#9-update-over-wi-fi) · 10. [Problems](#10-problems)

You can do steps 5 and 6 first with the receiver on a breadboard, powered over USB. That way you know the radio works at your
place before you print and solder anything.

## 1. Parts

**Transmitter**

| Part | Note |
|---|---|
| Seeed Studio XIAO ESP32-C6 | other C6 boards: see the antenna note in [the transmitter's README](../firmware/transmitter/README.md) |
| 2.4 GHz antenna with U.FL plug | optional; the built-in antenna works too, but set it in step 5 |
| USB cable or extension | puts the board away from the computer, near where you play |

**Receiver**

| Part | Note |
|---|---|
| ESP32-S3-DevKitC-1 type board, N16R8 | 16 MB flash, 2 x 22 pins, rows 25.4 mm apart |
| Adafruit PCM5122 DAC (product 6421) | with the 3.5 mm jack; pin headers may be soldered on the lower side |
| 18650 cell and a 1S protection board (BMS) | the wrapped cell may be at most 19.0 mm thick |
| TP4056 charger module, USB-C | 17 x 28 mm |
| MT3608 step-up module with USB-C | board 29.8 x 16.6 mm |
| Potentiometer, 10 k to 500 k linear | 17 mm body; of a dual one use one row of three lugs |
| Rocker switch KCD1, LED 5 mm | |
| Resistors: 2 x 1 k; 2 x 100 k (battery level, optional) | the two 100 k only have to be equal, 47 k to 220 k is fine |
| Capacitor 100 nF | from the potentiometer's middle lug to GND |
| Single-sided prototype board, 2.54 mm grid, separate round pads | cut to 38.1 x 63.5 mm (15 x 25 holes) |
| 2 pin sockets with 22 pins, 4 screw terminals with 3 poles (5.08 mm) | |
| Screws: 4 x M3x8 countersunk, 3 x M3x8 pan head, 5 x M2.5x6 | screwed directly into the plastic; heads at most 6 mm |

## 2. Printing

Everything is in [`hardware`](../hardware). Material PLA, 0.2 mm layers, 0.4 mm nozzle, no supports.

1. Print [`switch_gauge.stl`](../hardware/stl/switch_gauge.stl) first (a few minutes) and see which opening your switch fits.
2. Print `receiver_case_print.3mf` (all four parts on one plate, about 3 h, 90 g), or the STL files one by one.
3. Print `pcb_template_print.3mf` (46 min). It has the outline and all holes of the carrier board.
4. Optional: print `transmitter_case_print.3mf` (27 min), a small box for the transmitter with a magnet in the bottom.

With a Bambu Lab printer open the 3MF files in Bambu Studio and choose your printer. For any other printer use the STL files;
they are already turned the right way. Settings that matter are in [`hardware/README.md`](../hardware/README.md).

![Exploded view of the case](images/exploded-view.png)

## 3. Power

> **Careful.** A lithium-ion cell can burn. Do not solder to the cell itself, use spot-welded strips or a cell with tags.
> Insulate the protection board and every bare joint. If the cell's wrap is damaged, wrap it again before going on.

```
cell + / -          -> BMS B+ / B-
BMS P+ / P-         -> TP4056 B+ / B-
TP4056 OUT+         -> switch -> MT3608 VIN+
TP4056 OUT-         -> MT3608 VIN-
MT3608 OUT+ / OUT-  -> terminal 2 / terminal 1 of the carrier board
```

1. Pull the wires of the switch through its opening in the case before you solder them. It only goes in from outside.
2. **Set the MT3608 to 5.0 V with a multimeter before you connect the ESP32.** From the factory it can give far more.
3. Charge only through the TP4056. Do not use the USB-C socket of the MT3608: it is probably connected to its input, which
   would put 5 V on the cell's side.
4. Switch the receiver off while it is charging. The TP4056 cannot tell a full cell properly while something draws current.

The switch can also go between MT3608 OUT+ and terminal 2. Then the MT3608 keeps drawing a little current when switched off, and
you should leave out the battery level wire (terminal 4), because it would feed the unpowered ESP32.

## 4. Carrier board and wiring

Cut the board with the printed template, drill 1.0 mm for the sockets, 1.3 mm for the terminals and 2.7 mm for the two screws.
Try the sockets, terminals and the ESP32 in the template before you solder.

![Component side of the carrier board](images/carrier-board-component-side.png)

![Copper side of the carrier board](images/carrier-board-copper-side.png)

- Solder R1 and R3 first, they lie below the ESP32.
- Cut the three pins marked with a red X flush. The case supports the board there.
- **Terminals 1 (GND) and 2 (+5 V) must not touch.** The insulated wire from 1 to 5 only passes by.

| Terminal | ESP32-S3 pin | Goes to |
|---|---|---|
| 1 | GND | MT3608 OUT- |
| 2 | 5Vin | MT3608 OUT+ (5.0 V) |
| 3 | IO13 | 1 k, then the longer leg of the LED |
| 4 | IO10 | 100 k (R2), then MT3608 VIN+ (battery level, optional) |
| 5 | GND | potentiometer left lug, shorter leg of the LED |
| 6 | GND | DAC GND |
| 7 | IO21 | DAC MUTE |
| 8 | IO7 | DAC DIN |
| 9 | IO6 | DAC WSEL |
| 10 | IO5 | DAC BCK |
| 11 | IO4 | potentiometer middle lug |
| 12 | 3V3 | DAC VIN, potentiometer right lug |

"Left" and "right" on the potentiometer: seen from the knob, lugs pointing down. If it works the wrong way round, do not resolder it,
use `knob reversed` in step 5.

**On the DAC itself:** connect SDA, SCL and ATT0 together and to its GND. Otherwise the gain can be 3 dB higher. AGN is *not* ground,
leave it open. The other pins stay open too.

**Check with a multimeter before you plug in the ESP32:** no connection between terminals 1 and 2 or between 1 and 12; terminals 1, 5
and 6 connected. Then switch on: 5.0 V between 2 and 1.

## 5. Firmware

Install [ESP-IDF](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/get-started/) (built with v6.1.1) and `pip install pyserial`.

### Find both addresses

Each board only talks to the other one, so each has to know the other's MAC address. Plug them in one after the other, always into the
native USB port, and look:

```sh
ls /dev/serial/by-id/
# usb-Espressif_USB_JTAG_serial_debug_unit_AA:BB:CC:DD:EE:FF-if00
```

The part before `-if00` is the MAC address. The full path is the PORT used below. It stays the same, `/dev/ttyACM0` does not.

### Receiver (ESP32-S3)

```sh
cd firmware/receiver
idf.py build
idf.py -p PORT flash
python3 tools/console.py PORT wait:3 "txmac aa:bb:cc:dd:ee:ff"     # address of the TRANSMITTER
```

Test the DAC without any radio. **This is audible, so turn the knob down first:**

```sh
python3 tools/console.py PORT wait:3 "tone 440 3 left" wait:3 "tone 440 3 right" wait:3
```

No knob connected, for example on a breadboard? Then use `knob off`; the volume is set by the computer.
If the board does not start flashing: hold BOOT, press RESET, release BOOT.

### Transmitter (XIAO ESP32-C6)

```sh
cd firmware/transmitter
idf.py set-target esp32c6
idf.py menuconfig        # "Guitar monitor transmitter": MAC address of the RECEIVER; antenna: 0 = built-in, 1 = U.FL
idf.py build
idf.py -p PORT flash
```

**With the U.FL setting and no antenna connected there is almost no signal.** Leave the power at 17 dBm. More makes it
worse on this board, see [Problems](#10-problems).

### Test the link

```sh
python3 tools/play_serial.py PORT firmware/receiver/tests/host/guitar_demo.wav --volume-db -20
```

PORT is the transmitter. `conc` in the output counts blocks that were missing in the headphones. `null` for the receiver means that
the two boards do not see each other: check both addresses and the channel.

## 6. Program on the computer

Linux with JACK, or PipeWire with its JACK support. On Debian, Ubuntu and Mint:

```sh
sudo apt install build-essential libjack-jackd2-dev pipewire-jack
sudo usermod -aG dialout $USER      # access to the USB port; log in again afterwards
cd sender && make
```

Start Guitarix and the sender with the same small period:

```sh
pw-jack -p 64 guitarix &
pw-jack -p 64 ./guitar-monitor-tx --serial PORT --stereo --buffer-ms 14 --connect
```

`--connect` connects Guitarix by itself and keeps trying until it is there. With a real JACK server leave out `pw-jack -p 64`.

**Everything else the computer plays** (metronome, backing track): connect the monitor of your output to the sender as well.

```sh
pw-link -o | grep monitor            # find the name of your output
pw-link "NAME:monitor_FL" guitar-monitor-tx:in_L
pw-link "NAME:monitor_FR" guitar-monitor-tx:in_R
```

If Guitarix plays to that same output, it is already in the monitor. Then leave out `--connect`, or you hear the guitar twice.

## 7. Everyday use

1. Plug in the transmitter, start Guitarix and the sender.
2. Turn the volume down, switch on the receiver, plug in the headphones.
3. Turn the volume up.

| LED | Meaning |
|---|---|
| on | sound arrives |
| short blink every 2 s | no signal from the computer |
| fast blink | battery low (only with the battery level wire) |
| very fast blink | waiting for an update |

Wear the receiver on the side facing the transmitter. The body blocks a lot of 2.4 GHz.

## 8. Settings

| Setting | How | Note |
|---|---|---|
| Buffer | `--buffer-ms 14` | smaller = less delay, more crackling; 8 to 14 is a sensible range |
| Period | `pw-jack -p 64` | 64 worked here, 32 gave errors; use 128 if you hear errors |
| Volume | the knob | `--volume-db` only counts after `knob off` |
| Channel | see below | both boards need the same one, 1 to 13, default 8 |

Delay of the link: about the buffer plus 3 ms.

To change the channel, for example to 3:

```sh
python3 tools/play_serial.py TRANSMITTER_PORT --info 2 --channel 3
python3 firmware/receiver/tools/console.py RECEIVER_PORT wait:3 "source espnow 3"
```

To compare channels let each of them run for hours. A test of one minute said very little here. All console commands are in the
[receiver's README](../firmware/receiver/README.md#console).

## 9. Update over Wi-Fi

The receiver normally does not use your home network. It joins it only for an update, so tell it the network once, over USB:

```sh
cd firmware/receiver
python3 tools/wifi_setup.py PORT      # asks for name and password; "source is espnow" at the end is fine
```

Then, without opening the case:

```sh
# 1. stop guitar-monitor-tx, then on the computer with the transmitter:
python3 tools/ota_request.py TRANSMITTER_PORT
# 2. within 5 minutes, on any computer in the same network:
python3 firmware/receiver/tools/ota.py firmware/receiver/build/guitar_monitor_rx.bin
```

Add `--host ADDRESS` to `ota.py` if `guitar-monitor.local` is not found. A version that does not run for 20 s is rolled back.
There is no password: during these 5 minutes anyone in your network could send a firmware.

## 10. Problems

| Problem | Try |
|---|---|
| Crackling although the signal is strong | lower the transmit power (menuconfig, `Maximum transmit power`). On this XIAO ESP32-C6 86-88 % of single packets were lost at 20 dBm, 3-9 % at 8 to 18 dBm |
| Crackling everywhere | bigger buffer, for example `--buffer-ms 20` |
| Crackling far away | transmitter higher and closer; the buffer does not help here |
| No sound, LED blinks every 2 s | sender not running, wrong MAC address on one side, or different channels |
| No sound, LED on | knob at zero, wire of MUTE, DAC wiring; test with `tone` |
| Volume jumps | the 100 nF capacitor, long wires to the potentiometer near the MT3608 |
| Knob works backwards | `knob reversed` |
| Very quiet | the DAC is a line output; use headphones with a higher impedance or a headphone amplifier |
| Receiver restarts when you open its console | normal, opening the USB port can reset the board |

To compare settings at your place, muted and with the raw data stored:

```sh
python3 tools/range_test.py PORT firmware/receiver/tests/host/guitar_demo.wav --mute --rounds 4 --settings 17:24,12:24
```
