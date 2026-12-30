# Guitar monitor transmitter

Seeed XIAO ESP32-C6 (4 MB flash): audio frames from the PC over USB-Serial/JTAG -> ESP-NOW -> receiver.
Protocol: [`docs/PROTOCOL.md`](../../docs/PROTOCOL.md), "Protocol v2"; step by step: [`docs/HOWTO.md`](../../docs/HOWTO.md). ESP-IDF v6.1.1.

## Build and flash
```sh
idf.py set-target esp32c6
idf.py menuconfig          # Guitar monitor transmitter: MAC address of the receiver, antenna, channel, power
idf.py build
idf.py -p PORT flash
```
PORT is the `/dev/serial/by-id/...` path of the board. If it does not answer: hold BOOT, press RESET, release BOOT.
The folder needs `../receiver/components/gm_core`, so keep both folders next to each other.
The channel can be changed at run time and is stored: `play_serial.py PORT --info 2 --channel 3`, and on the receiver `source espnow 3`.

## Play a file
```sh
python3 ../../tools/play_serial.py PORT file.wav                       # -20 dB, 10 ms buffer, mono
python3 ../../tools/play_serial.py PORT file.wav --mute                # link test, headphones silent
python3 ../../tools/play_serial.py PORT --info 5                       # statistics only
```
`play_serial.py` is one file and needs only Python 3 and pyserial. Each second it prints a line for the transmitter and one for the
receiver. `gaps`/`crc`: USB or PC. `drops`/`no-ack`/`ack`: radio. `conc`: blocks that were really missing in the headphones.
`PC late`: how late Python was; the jitter buffer has to cover this too.

## Notes
- The port carries binary frames only. All logs are off, also in the boot loader; a crash restarts silently and shows up as
  `reset_reason` and a small `uptime_s` in STATS. Only the boot ROM still prints after a reset; readers skip it.
- **Antenna switch of the XIAO ESP32-C6:** GPIO3 low powers it, GPIO14 low = built-in antenna, high = U.FL (the default here). Without this
  the link is very poor. On other C6 boards remove these lines in `app_main`.
- `CONFIG_ESP_COEX_SW_COEXIST_ENABLE=n` is needed on the C6: otherwise it switches
  `CONFIG_ESP_WIFI_STA_DISCONNECTED_PM_ENABLE` on again, whatever sdkconfig.defaults says.
- Target esp32s3 builds too, only for bench tests.

## Power
Default 17 dBm and tx_mode 1 (confirmed blocks are not sent again). At 20 dBm and 24 Mbit/s 86-88 % of single packets were lost at a strong
signal, between 8 and 18 dBm 3-9 %. The likely cause is that the board distorts its own signal; it may be only this board and antenna.
Compare it on yours with `../../tools/range_test.py`.
