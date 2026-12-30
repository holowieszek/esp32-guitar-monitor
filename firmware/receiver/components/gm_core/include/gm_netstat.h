/* Packet arrival jitter over one interval, and the STATS JSON. No ESP dependencies. */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "gm_engine.h"

#define GM_JIT_MAX 3200u  /* 16-frame blocks: 3000 packets/s */
#define GM_JIT_BINS 2048u /* 50 us each */

typedef struct {
    uint32_t n;
    uint32_t stream_id;
    uint32_t seq0;
    int64_t t0_us;
    int16_t dev[GM_JIT_MAX]; /* 20 us */
    uint16_t bin[GM_JIT_BINS];
} gm_jitter_t;

typedef struct {
    float p50_ms, p99_ms, max_ms;
} gm_jitter_result_t;

void gm_jitter_add(gm_jitter_t *j, const gm_audio_t *a, int64_t t_us, float drift_ppm);
/* Ideal schedule = the packet of this interval with the least delay, plus seq * frames / fs. All values are
 * therefore >= 0: "how much later than the fastest packet". Starts a new interval. */
gm_jitter_result_t gm_jitter_finish(gm_jitter_t *j);

typedef struct {
    int rssi, channel;
    uint32_t bad_packets;   /* failed validation */
    uint32_t rx_ring_drops; /* audio task did not take packets in time */
    uint32_t dma_underruns;
    uint32_t render_us_max;
    int knob_mv, battery_mv; /* battery about 0 = not fitted or switched off */
} gm_sys_stats_t;

/* Returns the length, 0 if it does not fit. */
size_t gm_stats_json(char *buf, size_t cap, const gm_engine_stats_t *e, const gm_jitter_result_t *j,
                     const gm_sys_stats_t *s);
