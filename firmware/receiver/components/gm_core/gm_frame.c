#include "gm_frame.h"

#include <string.h>

uint32_t gm_crc32(const uint8_t *p, size_t len)
{
    static const uint32_t T[16] = {0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC, 0x76DC4190, 0x6B6B51F4,
                                   0x4DB26158, 0x5005713C, 0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C,
                                   0x9B64C2B0, 0x86D3D2D4, 0xA00AE278, 0xBDBDF21C};
    uint32_t c = 0xFFFFFFFFu;
    while (len--) {
        c ^= *p++;
        c = (c >> 4) ^ T[c & 15];
        c = (c >> 4) ^ T[c & 15];
    }
    return ~c;
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Only lengths that are possible: a false start in garbage must not swallow the following frames. */
static bool legal(uint8_t type, size_t len)
{
    switch (type) {
    case GM_TYPE_AUDIO:
        return len == GM_SER_AUDIO_HDR + GM_SER_FRAMES * 2u || len == GM_SER_AUDIO_HDR + GM_SER_FRAMES * 4u;
    case GM_TYPE_PING: return len == GM_PING_LEN - GM_HDR_LEN;
    case GM_TYPE_CONTROL: return len >= 2 && len <= GM_SER_CONTROL_MAX;
    default: return false;
    }
}

/* Length of the frame at p: 0 = no frame starts here, SIZE_MAX = more bytes needed to decide. */
static size_t check(gm_frame_rx_t *r, const uint8_t *p, size_t n)
{
    static const uint8_t SYNC[2] = {0xA5, 0x5A};
    if (p[0] != SYNC[0] || (n > 1 && p[1] != SYNC[1]) || (n > 3 && p[3] != 0)) {
        return 0;
    }
    if (n < GM_FRAME_HEAD) {
        return SIZE_MAX;
    }
    const size_t len = p[4] | (size_t)p[5] << 8;
    if (!legal(p[2], len)) {
        return 0;
    }
    if (n < len + GM_FRAME_OVERHEAD) {
        return SIZE_MAX;
    }
    if (gm_crc32(p + 2, len + 4) != rd32(p + GM_FRAME_HEAD + len)) {
        r->crc_errors++;
        return 0;
    }
    return len + GM_FRAME_OVERHEAD;
}

void gm_frame_feed(gm_frame_rx_t *r, const uint8_t *d, size_t len, gm_frame_cb_t cb, void *ctx)
{
    while (len > 0) {
        const size_t room = sizeof(r->buf) - r->n, take = len < room ? len : room;
        memcpy(r->buf + r->n, d, take);
        r->n += take;
        d += take;
        len -= take;
        size_t pos = 0;
        while (pos < r->n) {
            const size_t f = check(r, r->buf + pos, r->n - pos);
            if (f == SIZE_MAX) {
                break;
            }
            if (f == 0) {
                r->garbage_bytes++;
                pos++;
                continue;
            }
            r->frames++;
            cb(ctx, r->buf[pos + 2], r->buf + pos + GM_FRAME_HEAD, f - GM_FRAME_OVERHEAD);
            pos += f;
        }
        /* what is left is shorter than the longest frame, so there is always room for more */
        memmove(r->buf, r->buf + pos, r->n - pos);
        r->n -= pos;
    }
}

size_t gm_frame_seal(uint8_t *out, uint8_t type, size_t len)
{
    out[0] = 0xA5;
    out[1] = 0x5A;
    out[2] = type;
    out[3] = 0;
    out[4] = (uint8_t)len;
    out[5] = (uint8_t)(len >> 8);
    const uint32_t c = gm_crc32(out + 2, len + 4);
    for (size_t i = 0; i < 4; i++) {
        out[GM_FRAME_HEAD + len + i] = (uint8_t)(c >> (8 * i));
    }
    return len + GM_FRAME_OVERHEAD;
}

bool gm_ser_audio(const uint8_t *p, size_t len, gm_ser_audio_t *o)
{
    if (len < GM_SER_AUDIO_HDR) {
        return false;
    }
    o->seq = rd32(p);
    o->stream_id = rd32(p + 4);
    o->channels = p[9];
    o->pcm = p + GM_SER_AUDIO_HDR;
    return p[8] == GM_SER_FRAMES && (o->channels == 1 || o->channels == 2) && p[10] == 0 && p[11] == 0 &&
           len == GM_SER_AUDIO_HDR + GM_SER_FRAMES * 2u * o->channels;
}
