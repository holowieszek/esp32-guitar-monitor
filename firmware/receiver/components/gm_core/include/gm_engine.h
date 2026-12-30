/*
 * Receiver engine: jitter buffer policy, clock drift control, resampler, concealment, gain. No ESP dependencies.
 * Everything here is owned by ONE thread (the audio task); there is no locking inside.
 *
 * Terms (all in frames at 48 kHz):
 *   read position  next frame the resampler takes from the jitter buffer
 *   depth          end of a block minus the read position at the moment that block arrived
 *   target         mean time a sample waits in the buffer. For the least-delayed packets depth = target + F/2.
 * The read position never stops on an underrun: late audio is dropped, so a Wi-Fi stall does not add latency.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "gm_jitterbuf.h"
#include "gm_plc.h"
#include "gm_proto.h"

#define GM_RENDER_MAX 128
#define GM_RS_TAPS 6 /* Lagrange, 5th order: output lags the newest input frame by 2..3 frames */
#define GM_STREAM_TIMEOUT_US 200000

typedef enum { GM_IDLE = 0, GM_ACQUIRE, GM_RUN } gm_state_t;

typedef struct {
    int64_t u;   /* block */
    int32_t off; /* frame inside the block */
} gm_pos_t;

typedef struct {
    gm_state_t state;
    uint32_t stream_id;
    uint16_t frames;
    uint8_t blocks;
    /* counters since the start of the current stream_id */
    uint32_t packets, lost_blocks, recovered_blocks, concealed_blocks, late_blocks;
    uint32_t underruns, resyncs, stream_losses;
    float buffer_ms_target; /* in effect: at least the minimum that works for this block size */
    float buffer_ms_min, buffer_ms_avg; /* since the previous snapshot */
    float drift_ppm; /* PC audio clock relative to the ESP clock, positive = PC faster */
    float volume_db;
    bool mute, dac_on;
} gm_engine_stats_t;

typedef struct {
    gm_jb_t jb;
    gm_state_t state;
    bool has_stream, has_prev;
    uint32_t stream_id, prev_id;
    int64_t t_switch_us, t_last_rx_us, t_now_us;
    int64_t first_u, fin_u; /* first block of this run; next block to account for */
    uint8_t blocks;
    uint32_t outside; /* consecutive packets outside the window */
    gm_pos_t rd;

    /* control loop */
    float target_ms;
    int32_t target;
    int32_t render_n;
    float win_max, err_f, integ_ppm;
    uint32_t win_n, win_frames;
    int jump_votes;

    /* resampler */
    float taps[GM_RS_TAPS][2];
    uint32_t mu;  /* fraction, 2^-32 frames */
    int32_t step; /* ratio - 1, 2^-32 */

    /* concealment */
    gm_plc_t plc;
    bool gap, starved;
    uint32_t xf_pos, xf_len;

    /* output */
    float gain, gain_to, gain_inc, vol_lin, volume_db;
    uint32_t gain_left, off_hold;
    bool mute, dac_on;
    uint32_t tone_left;
    uint8_t tone_ch;
    float tone_env, tone_ph, tone_w;

    /* statistics */
    uint32_t packets, lost, recovered, concealed, late, underruns, resyncs, stream_losses;
    float lvl_min, lvl_sum;
    uint32_t lvl_n;
} gm_engine_t;

/* render_n: frames per gm_engine_render call, fixed. */
void gm_engine_init(gm_engine_t *e, int render_n);

/* Per audio period: begin, then packet for each queued packet, then render. t_us = start of this period. */
void gm_engine_begin(gm_engine_t *e, int64_t t_us);
void gm_engine_packet(gm_engine_t *e, const gm_audio_t *a, int64_t t_arrival_us);
/* Interleaved stereo, 32-bit left-justified. */
void gm_engine_render(gm_engine_t *e, int32_t *out);

void gm_engine_set_buffer_ms(gm_engine_t *e, float ms);
void gm_engine_set_volume_db(gm_engine_t *e, float db);
void gm_engine_set_mute(gm_engine_t *e, bool mute);
/* channels: bit 0 left, bit 1 right. -20 dBFS before the volume control. frames = 0 stops. */
void gm_engine_tone(gm_engine_t *e, float hz, uint8_t channels, uint32_t frames);
/* Desired state of the DAC mute pin. Goes low only after the digital gain has reached zero. */
bool gm_engine_dac_on(const gm_engine_t *e);
void gm_engine_stats(gm_engine_t *e, gm_engine_stats_t *out);
const char *gm_state_name(gm_state_t s);

/* Turns task wake-up times (which are only ever late) into the regular period of the I2S clock. */
typedef struct {
    int64_t nom_ns, late_min_ns;
    int32_t period_ns;
    uint32_t n;
} gm_clock_t;
void gm_clock_init(gm_clock_t *c, int render_n);
int64_t gm_clock_update(gm_clock_t *c, int64_t t_us);
