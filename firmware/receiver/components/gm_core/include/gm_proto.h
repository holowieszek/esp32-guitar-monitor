/* Guitar monitor protocol v1 (UDP) and the radio packets of v2: validation and building. See PROTOCOL.md. No ESP dependencies. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define GM_PORT 5005
#define GM_FS_HZ 48000
#define GM_MAGIC 0x4E4F4D47u
#define GM_VERSION 1
#define GM_VERSION_RADIO 2 /* ESP-NOW: same packets, mono allowed */
#define GM_HDR_LEN 8u
#define GM_AUDIO_HDR_LEN 20u /* common header + audio fields */
#define GM_PING_LEN 20u      /* PING and PONG */
#define GM_MAX_PAYLOAD 1400u
#define GM_MIN_FRAMES 16u
#define GM_MAX_FRAMES 128u
#define GM_MAX_BLOCKS 3u

#define GM_BUFFER_MS_MIN 2.0f
#define GM_BUFFER_MS_MAX 60.0f
#define GM_BUFFER_MS_DEFAULT 10.0f
#define GM_VOLUME_DB_MIN (-60.0f)
#define GM_VOLUME_DB_MAX 0.0f
#define GM_VOLUME_DB_DEFAULT (-20.0f)

enum { GM_TYPE_AUDIO = 1, GM_TYPE_PING = 2, GM_TYPE_PONG = 3, GM_TYPE_STATS = 4, GM_TYPE_CONTROL = 5 };

typedef struct {
    uint32_t seq;
    uint32_t stream_id;
    uint16_t frames;
    uint8_t blocks;
    uint8_t channels; /* 1 only in v2 */
    const uint8_t *pcm; /* blocks * frames * channels * 2 bytes, little-endian, points into the packet */
} gm_audio_t;

typedef struct {
    bool has_buffer_ms, has_volume_db, has_mute, has_tx_channel, has_power_dbm, has_rate_mbps, has_ext_antenna, has_tx_mode;
    float buffer_ms, volume_db; /* already clamped to the legal range */
    bool mute;
    bool ota;           /* restart into the update mode */
    uint8_t tx_channel; /* v2, for the transmitter: Wi-Fi channel 1..13 */
    uint8_t ext_antenna; /* v2, for the transmitter: 0 = built-in antenna, 1 = U.FL connector */
    float power_dbm;    /* v2, both ends: maximum transmit power, clamped to 2..20 dBm */
    uint8_t rate_mbps;  /* v2, both ends: 802.11g rate, 6, 12, 18, 24, 36, 48 or 54 Mbit/s; 0 = automatic */
    uint8_t tx_mode;    /* v2, for the transmitter: GM_TXQ_* bits of gm_txq.h, 0..7 */
} gm_control_t;

/* Packet type if the common header is valid and the type is one the receiver accepts, else 0. */
int gm_proto_type(const uint8_t *p, size_t len);
/* Each parser re-checks the header and requires the exact packet length. */
bool gm_proto_audio(const uint8_t *p, size_t len, gm_audio_t *out);
/* Writes GM_PING_LEN bytes to pong. */
bool gm_proto_pong(const uint8_t *ping, size_t len, uint8_t *pong);
/* Strict parser for one flat JSON object. Unknown keys with scalar values are ignored. Any syntax error, wrong
 * value type or non-finite number rejects the whole packet, so a control packet is applied completely or not. */
bool gm_proto_control(const uint8_t *p, size_t len, gm_control_t *out);
void gm_proto_header(uint8_t *p, uint8_t type);
/* Header of a v2 radio packet. */
void gm_radio_header(uint8_t *p, uint8_t type);
