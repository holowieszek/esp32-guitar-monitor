/* Protocol v2, serial side: framing of the byte stream between PC and transmitter. No ESP dependencies. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "gm_proto.h"

/* A5 5A | u8 type | u8 0 | u16 length | payload | u32 CRC-32 (zlib) of type .. payload */
#define GM_FRAME_HEAD 6u
#define GM_FRAME_OVERHEAD 10u
#define GM_SER_FRAMES 64u         /* frames per audio block, fixed */
#define GM_SER_AUDIO_HDR 12u      /* u32 seq, u32 stream_id, u8 frames, u8 channels, u16 0 */
#define GM_SER_CONTROL_MAX 240u
#define GM_SER_IN_MAX (GM_FRAME_OVERHEAD + GM_SER_AUDIO_HDR + GM_SER_FRAMES * 4u) /* longest frame from the PC */

typedef struct {
    uint32_t seq, stream_id;
    uint8_t channels;
    const uint8_t *pcm;
} gm_ser_audio_t;

typedef void (*gm_frame_cb_t)(void *ctx, uint8_t type, const uint8_t *payload, size_t len);

typedef struct {
    uint8_t buf[GM_SER_IN_MAX];
    size_t n;
    uint32_t frames, crc_errors, garbage_bytes; /* garbage: bytes that belong to no valid frame */
} gm_frame_rx_t;

uint32_t gm_crc32(const uint8_t *p, size_t len);
/* Takes any number of bytes and calls cb for every valid frame. A frame is delivered with its last byte. */
void gm_frame_feed(gm_frame_rx_t *r, const uint8_t *d, size_t len, gm_frame_cb_t cb, void *ctx);
/* Adds head and CRC around a payload that is already at out + GM_FRAME_HEAD. Returns the total length. */
size_t gm_frame_seal(uint8_t *out, uint8_t type, size_t payload_len);
bool gm_ser_audio(const uint8_t *payload, size_t len, gm_ser_audio_t *out);
