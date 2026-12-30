# Guitar monitor protocol v1

Contract between the PC sender and the ESP32-S3 receiver. Do not change it on one side only; if you find a
flaw, report it.

UDP, the receiver listens on port 5005, all fields little-endian.

Common 8-byte header: u32 magic = 0x4E4F4D47 (bytes "GMON"), u8 version = 1, u8 type, u16 reserved = 0.

- type 1 AUDIO, PC -> ESP. After the header: u32 seq (block number, +1 per block, wraps), u32 stream_id (random
  per sender start; a change means reset the receiver state), u16 frames (per block, 16..128, constant within a
  stream), u8 channels = 2, u8 blocks (1..3), then `blocks` blocks of interleaved signed 16-bit stereo at
  48000 Hz. The first block is block `seq`, the second is seq-1, the third seq-2 (redundancy against loss). At
  stream start the older blocks are zeros. The UDP payload must stay <= 1400 bytes. Default: frames = 64,
  blocks = 2.
- type 2 PING, PC -> ESP: u32 id, u64 pc_time_ns. The ESP answers at once to the source address with type 3 PONG
  with the same id and pc_time_ns.
- type 4 STATS, ESP -> PC, once per second to the source address of the last AUDIO packet: UTF-8 JSON after the
  header with at least: rssi, channel, packets, lost_blocks (not received directly), recovered_blocks (rescued by
  redundancy), concealed_blocks (not rescued in time), late_blocks, jitter_ms_p50, jitter_ms_p99, jitter_ms_max
  (packet arrival deviation from the ideal schedule during the last second), buffer_ms_target, buffer_ms_min,
  buffer_ms_avg, underruns, drift_ppm.
- type 5 CONTROL, PC -> ESP: UTF-8 JSON, optional keys buffer_ms (float, target jitter buffer), volume_db (float,
  -60..0), mute (bool).

# Protocol v2: PC -> USB -> transmitter -> ESP-NOW -> receiver

Used without a router. v1 above stays valid for UDP. All fields little-endian. Audio is always 48000 Hz, signed 16 bit,
64 frames per block. Code: `receiver/components/gm_core` (`gm_frame`, `gm_txq`, `gm_proto`), `tools/play_serial.py`.

## Serial side (USB-Serial/JTAG, the baud rate has no meaning)
Frame: bytes A5 5A, u8 type, u8 0, u16 length of the payload, payload, u32 CRC-32 (as zlib.crc32) over type .. payload.
Resynchronisation: if sync, type, length or CRC is wrong, go on searching one byte after the start of the bad frame.
The transmitter accepts only the lengths below, so that garbage cannot swallow good frames. Text of the boot ROM after a
reset is garbage in this sense. The type numbers are those of v1.

- 1 AUDIO, PC -> transmitter: u32 seq (+1 per block, wraps), u32 stream_id (random per start), u8 frames = 64, u8 channels
  (1 or 2), u16 0, then 128 bytes per channel, interleaved. No redundancy here. Send every block when it is due, not
  earlier. 150 bytes per frame in mono, 278 in stereo.
- 2 PING, PC -> transmitter: u32 id, u64 pc_time_ns. The transmitter itself answers at once with 3 PONG, same payload.
- 5 CONTROL, PC -> transmitter: JSON as in v1, 2..240 bytes. It is passed on to the receiver and repeated until confirmed
  (at most 20 times). Additional optional key tx_channel (1..13): Wi-Fi channel of the transmitter, kept in its NVS. The
  receiver does not follow; change it there with the console command `source espnow <channel>`.
  Optional keys for both ends, valid until the next restart: power_dbm (2..20, default 17 at the transmitter, 20 at the receiver) and rate_mbps (6, 12, 18, 24, 36, 48, 54,
  or 0 = automatic, the default: the transmitter uses 24, and 12 while the receiver reports a weak signal, does not
  confirm packets or sends no STATS). For the transmitter only: ext_antenna (0 = built-in, 1 = U.FL connector) and
  tx_mode, bits (default 1): 1 = lean, confirmed blocks are not sent again; 2 = broadcast without ACK, every block in three packets; 4 = with 2, one
  more copy of every block 4 to 6 blocks later. `tx` in STATS contains the present rate_mbps.
- 4 STATS, transmitter -> PC, once per second while the PC has sent something valid within 3 s:
  `{"tx": {...}, "rx_age_ms": n, "rx": {...}}`. `rx` is the STATS object of v1, or null (rx_age_ms = -1) if nothing came from
  the receiver for 3 s. `tx`, counters since its start:
  channel, uptime_s, reset_reason (esp_reset_reason_t), blocks (received from the PC), serial_crc_errors,
  serial_garbage_bytes, serial_bad_frames (valid CRC, wrong content), serial_gaps (missing blocks), serial_duplicates,
  drops (blocks never confirmed before they were too old), packets (audio), ack_failures, send_errors,
  callback_timeouts, control_lost, acks_over_5ms, rssi (of the receiver's last STATS); during the last second: queue_max
  (most blocks that waited), ack_ms_avg and ack_ms_max (hand-over to the radio until ACK).

## Radio side (ESP-NOW v2, unicast with ACK, 802.11g 24 or 12 Mbit/s, 17 dBm, channel 8 by default)
Packets are those of v1 with version = 2 in the header. The receiver accepts them only from the configured MAC address.
- 1 AUDIO: as v1, with channels = 1 or 2, frames = 64 and blocks = 1..3 (404 bytes for mono with 3 blocks). The older
  blocks are always real ones: fewer than 3 are sent at the stream start and after a gap on the serial side.
- 5 CONTROL to the receiver, 4 STATS to the transmitter: as v1.

Transmit rule: one packet is in the radio at a time. Normally each new block leaves at once, alone (tx_mode 1) or together with
the two before it (tx_mode 0). Blocks that arrive meanwhile wait; then packets of up to three blocks go out, the oldest unconfirmed block first.
Blocks older than the receiver can use (buffer_ms - 1.7 ms + 1 block; 7 blocks for 10 ms) are dropped. After a missing
ACK nothing is sent before there is a new block.
