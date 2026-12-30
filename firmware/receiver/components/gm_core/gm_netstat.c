#include "gm_netstat.h"

#include <stdio.h>
#include <string.h>

void gm_jitter_add(gm_jitter_t *j, const gm_audio_t *a, int64_t t_us, float drift_ppm)
{
    if (j->n > 0 && a->stream_id != j->stream_id) {
        j->n = 0;
    }
    if (j->n == 0) {
        j->stream_id = a->stream_id;
        j->seq0 = a->seq;
        j->t0_us = t_us;
    }
    if (j->n >= GM_JIT_MAX) {
        return;
    }
    const int32_t dseq = (int32_t)(a->seq - j->seq0);
    if (dseq > 100000 || dseq < -100000) {
        return; /* not the same schedule any more */
    }
    const float ideal_us = (float)dseq * a->frames * (1e6f / GM_FS_HZ) * (1.0f - drift_ppm * 1e-6f);
    const float d = ((float)(t_us - j->t0_us) - ideal_us) / 20.0f;
    j->dev[j->n++] = (int16_t)(d > 16000.0f ? 16000.0f : d < -16000.0f ? -16000.0f : d); /* +-320 ms */
}

gm_jitter_result_t gm_jitter_finish(gm_jitter_t *j)
{
    gm_jitter_result_t r = {0};
    const uint32_t n = j->n;
    j->n = 0;
    if (n == 0) {
        return r;
    }
    int32_t lo = j->dev[0], hi = lo;
    for (uint32_t i = 1; i < n; i++) {
        lo = j->dev[i] < lo ? j->dev[i] : lo;
        hi = j->dev[i] > hi ? j->dev[i] : hi;
    }
    memset(j->bin, 0, sizeof(j->bin));
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t b = (uint32_t)(j->dev[i] - lo) * 20u / 50u;
        j->bin[b < GM_JIT_BINS ? b : GM_JIT_BINS - 1]++;
    }
    r.max_ms = (float)(hi - lo) * 0.02f;
    const uint32_t want50 = (n + 1) / 2, want99 = n - n / 100;
    uint32_t sum = 0;
    for (uint32_t b = 0; b < GM_JIT_BINS; b++) {
        const uint32_t before = sum;
        const float ms = ((float)b + 0.5f) * 0.05f;
        sum += j->bin[b];
        if (before < want50 && sum >= want50) {
            r.p50_ms = ms;
        }
        if (before < want99 && sum >= want99) {
            r.p99_ms = ms;
            break;
        }
    }
    r.p50_ms = r.p50_ms > r.max_ms ? r.max_ms : r.p50_ms;
    r.p99_ms = r.p99_ms > r.max_ms ? r.max_ms : r.p99_ms;
    return r;
}

size_t gm_stats_json(char *buf, size_t cap, const gm_engine_stats_t *e, const gm_jitter_result_t *j,
                     const gm_sys_stats_t *s)
{
    const int n = snprintf(
        buf, cap,
        "{\"rssi\":%d,\"channel\":%d,\"packets\":%lu,\"lost_blocks\":%lu,\"recovered_blocks\":%lu,"
        "\"concealed_blocks\":%lu,\"late_blocks\":%lu,\"jitter_ms_p50\":%.2f,\"jitter_ms_p99\":%.2f,"
        "\"jitter_ms_max\":%.2f,\"buffer_ms_target\":%.2f,\"buffer_ms_min\":%.2f,\"buffer_ms_avg\":%.2f,"
        "\"underruns\":%lu,\"drift_ppm\":%.1f,\"state\":\"%s\",\"volume_db\":%.1f,\"mute\":%s,\"resyncs\":%lu,"
        "\"stream_losses\":%lu,\"bad_packets\":%lu,\"rx_ring_drops\":%lu,\"dma_underruns\":%lu,"
        "\"render_us_max\":%lu,\"knob_mv\":%d,\"battery_mv\":%d}",
        s->rssi, s->channel, (unsigned long)e->packets, (unsigned long)e->lost_blocks,
        (unsigned long)e->recovered_blocks, (unsigned long)e->concealed_blocks, (unsigned long)e->late_blocks,
        (double)j->p50_ms, (double)j->p99_ms, (double)j->max_ms, (double)e->buffer_ms_target,
        (double)e->buffer_ms_min, (double)e->buffer_ms_avg, (unsigned long)e->underruns, (double)e->drift_ppm,
        gm_state_name(e->state), (double)e->volume_db, e->mute ? "true" : "false", (unsigned long)e->resyncs,
        (unsigned long)e->stream_losses, (unsigned long)s->bad_packets, (unsigned long)s->rx_ring_drops,
        (unsigned long)s->dma_underruns, (unsigned long)s->render_us_max,
        s->knob_mv, s->battery_mv);
    return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}
