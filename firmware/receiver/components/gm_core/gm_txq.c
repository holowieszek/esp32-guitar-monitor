#include "gm_txq.h"

#include <string.h>

static void w32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++) {
        p[i] = (uint8_t)(v >> (8 * i));
    }
}

void gm_txq_init(gm_txq_t *q)
{
    memset(q, 0, sizeof(*q));
    gm_txq_set_buffer_ms(q, GM_BUFFER_MS_DEFAULT);
}

void gm_txq_set_buffer_ms(gm_txq_t *q, float ms)
{
    /* the receiver can wait buffer - F/2 - 1.06 ms for a block; one more because of rounding and jitter */
    const int n = (int)((ms - 1.7f) * (GM_FS_HZ / 1000.0f / GM_SER_FRAMES)) + 1;
    q->max_age = n < GM_TXQ_AGE_MIN ? GM_TXQ_AGE_MIN : n > GM_TXQ_AGE_MAX ? GM_TXQ_AGE_MAX : n;
}

void gm_txq_push(gm_txq_t *q, const gm_ser_audio_t *a)
{
    const int32_t d = (int32_t)(a->seq - q->newest);
    if (!q->active || a->stream_id != q->stream_id || a->channels != q->channels || d <= -(int32_t)GM_TXQ_SLOTS ||
        d >= 48000) {
        q->active = true;
        q->stream_id = a->stream_id;
        q->channels = a->channels;
        q->have = q->open = 0;
    } else if (d <= 0) {
        q->duplicates++;
        return;
    } else {
        q->gaps += (uint32_t)d - 1;
        if (d < 32) {
            q->drops += (uint32_t)__builtin_popcount(q->open >> (32 - d));
            q->have <<= d;
            q->open <<= d;
        } else {
            q->drops += (uint32_t)__builtin_popcount(q->open);
            q->have = q->open = 0;
        }
    }
    q->newest = a->seq;
    q->have |= 1;
    q->open |= 1;
    q->hold = false;
    if ((q->mode & GM_TXQ_FAR) && a->seq % GM_MAX_BLOCKS == 0) {
        q->far_due = true;
        q->far_head = a->seq - GM_TXQ_FAR_AGE;
    }
    q->blocks++;
    memcpy(q->pcm[a->seq % GM_TXQ_SLOTS], a->pcm, GM_SER_FRAMES * 2u * a->channels);
    const uint32_t depth = (uint32_t)__builtin_popcount(q->open);
    q->depth_max = depth > q->depth_max ? depth : q->depth_max;
}

size_t gm_txq_next(gm_txq_t *q, uint8_t *pkt)
{
    if (q->busy || q->hold) {
        return 0;
    }
    const uint32_t stale = q->open & ~((2u << q->max_age) - 1u);
    q->drops += (uint32_t)__builtin_popcount(stale);
    q->open &= ~stale;
    int head;
    bool far = false;
    if (q->open == 0) {
        const uint32_t age = q->newest - q->far_head;
        if (!q->far_due || age + GM_MAX_BLOCKS - 1 > (uint32_t)q->max_age || !(q->have >> age & 1)) {
            return 0;
        }
        q->far_due = false;
        far = true;
        head = (int)age;
    } else {
        head = 31 - __builtin_clz(q->open); /* age of the oldest block that is due */
        for (int i = 0; i < 2 && head > 0 && (q->have >> (head - 1) & 1); i++) {
            head--;
        }
    }
    uint32_t n = 1;
    while (n < GM_MAX_BLOCKS && head + (int)n < (int)GM_TXQ_SLOTS && (q->have >> (head + (int)n) & 1)) {
        n++;
    }
    while ((q->mode & GM_TXQ_LEAN) && !far && n > 1 && !(q->open >> (head + (int)n - 1) & 1)) {
        n--;
    }
    const uint32_t seq = q->newest - (uint32_t)head;
    const size_t bytes = GM_SER_FRAMES * 2u * q->channels;
    gm_radio_header(pkt, GM_TYPE_AUDIO);
    w32(pkt + 8, seq);
    w32(pkt + 12, q->stream_id);
    pkt[16] = GM_SER_FRAMES;
    pkt[17] = 0;
    pkt[18] = q->channels;
    pkt[19] = (uint8_t)n;
    for (uint32_t i = 0; i < n; i++) {
        memcpy(pkt + GM_AUDIO_HDR_LEN + i * bytes, q->pcm[(seq - i) % GM_TXQ_SLOTS], bytes);
    }
    q->fl_head = seq;
    q->fl_blocks = n;
    q->fl_stream = q->stream_id;
    q->busy = true;
    q->hold = true; /* cleared by a new block, or below by success */
    q->packets++;
    return GM_AUDIO_HDR_LEN + n * bytes;
}

void gm_txq_done(gm_txq_t *q, bool acked)
{
    if (!q->busy) {
        return;
    }
    q->busy = false;
    if (!acked) {
        q->ack_fail++;
        return;
    }
    q->hold = false;
    if (q->fl_stream != q->stream_id) {
        return;
    }
    for (uint32_t i = 0; i < q->fl_blocks; i++) {
        const uint32_t age = q->newest - (q->fl_head - i);
        if (age < 32) {
            q->open &= ~(1u << age);
        }
    }
}

uint32_t gm_txq_depth_max(gm_txq_t *q)
{
    const uint32_t d = q->depth_max;
    q->depth_max = (uint32_t)__builtin_popcount(q->open);
    return d;
}
