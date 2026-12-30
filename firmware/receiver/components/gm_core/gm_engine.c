#include "gm_engine.h"

#include <math.h>
#include <string.h>

#define FRAMES_PER_US (GM_FS_HZ * 1e-6f)
#define WINDOW_FRAMES 4800u   /* control loop period: 100 ms */
#define FINALIZE_FRAMES 2400  /* a block is accounted for 50 ms after it was due, so late != lost */
#define XF_SHORT 48u          /* 1 ms crossfade back to real audio */
#define XF_LONG 240u          /* 5 ms fade-in after silence */
#define GAIN_RAMP 960u        /* 20 ms */
#define DAC_OFF_HOLD 960u     /* zeros for 20 ms (covers the DMA queue) before the mute pin goes low */
#define TONE_AMPL 3276.8f     /* -20 dBFS */
/* PI loop on the buffer depth: critically damped, 0.3 rad/s. A 200 ppm step moves the buffer by < 0.3 ms. */
#define LOOP_W 0.3f
#define KP_PPM (2.0f * LOOP_W / GM_FS_HZ * 1e6f)
#define KI_PPM (LOOP_W * LOOP_W / GM_FS_HZ * 1e6f)
#define ERR_LPF 0.2f
#define INTEG_MAX_PPM 500.0f
#define CORR_MAX_PPM 1000.0f

static float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

/* ------------------------------------------------------------------ positions */

static void pos_add(gm_pos_t *p, int32_t n, int32_t frames)
{
    p->off += n;
    int32_t q = p->off / frames;
    if (p->off % frames < 0) {
        q--;
    }
    p->off -= q * frames;
    p->u += q;
}

/* frames from the read position to the end of block u */
static int32_t frames_to_end(const gm_engine_t *e, int64_t u)
{
    return (int32_t)(u + 1 - e->rd.u) * e->jb.frames - e->rd.off;
}

/* ------------------------------------------------------------------ statistics */

static void finalize(gm_engine_t *e, int64_t end)
{
    if (end > e->jb.newest + 1) {
        end = e->jb.newest + 1;
    }
    for (; e->fin_u < end; e->fin_u++) {
        const uint8_t f = gm_jb_flags(&e->jb, e->fin_u);
        if (!(f & GM_F_DIRECT)) {
            e->lost++;
            if ((f & GM_F_VALID) && !(f & GM_F_CONCEALED)) {
                e->recovered++;
            }
        }
        if (f & GM_F_CONCEALED) {
            e->concealed++;
        }
    }
}

/* ------------------------------------------------------------------ concealment */

static void begin_gap(gm_engine_t *e)
{
    e->gap = true;
    gm_plc_begin(&e->plc);
}

static const int16_t *fetch(gm_engine_t *e)
{
    if (e->state != GM_RUN || e->rd.u < e->first_u) {
        return NULL;
    }
    const int16_t *b = gm_jb_get(&e->jb, e->rd.u);
    if (b != NULL) {
        e->starved = false;
        return b + 2 * e->rd.off;
    }
    gm_jb_mark_concealed(&e->jb, e->rd.u);
    if (e->rd.u > e->jb.newest && !e->starved) {
        e->starved = true;
        e->underruns++;
    }
    return NULL;
}

/* Next input frame for the resampler, always continuous. */
static void pull(gm_engine_t *e)
{
    float o[2];
    const int16_t *s = fetch(e);
    if (e->state != GM_IDLE && ++e->rd.off >= e->jb.frames) {
        e->rd.off = 0;
        e->rd.u++;
    }
    if (s == NULL) {
        if (!e->gap) {
            begin_gap(e);
        }
        gm_plc_next(&e->plc, o);
    } else {
        if (e->gap) {
            e->gap = false;
            e->xf_pos = 0;
            e->xf_len = gm_plc_silent(&e->plc) ? XF_LONG : XF_SHORT;
        }
        o[0] = s[0];
        o[1] = s[1];
        if (e->xf_pos < e->xf_len) {
            const float w = (float)++e->xf_pos / (float)(e->xf_len + 1);
            float c[2];
            gm_plc_next(&e->plc, c);
            o[0] = o[0] * w + c[0] * (1.0f - w);
            o[1] = o[1] * w + c[1] * (1.0f - w);
        }
    }
    gm_plc_push(&e->plc, o);
    memmove(e->taps[0], e->taps[1], sizeof(e->taps) - sizeof(e->taps[0]));
    e->taps[GM_RS_TAPS - 1][0] = o[0];
    e->taps[GM_RS_TAPS - 1][1] = o[1];
}

/* ------------------------------------------------------------------ resampler */

static void resample(gm_engine_t *e, float o[2])
{
    int64_t m = (int64_t)e->mu + e->step;
    int k = 1;
    if (m < 0) {
        m += (int64_t)1 << 32;
        k = 0;
    } else if (m >= (int64_t)1 << 32) {
        m -= (int64_t)1 << 32;
        k = 2;
    }
    e->mu = (uint32_t)m;
    while (k-- > 0) {
        pull(e);
    }
    const float t = (float)e->mu * (1.0f / 4294967296.0f);
    const float a = t + 2, b = t + 1, c = t - 1, d = t - 2, f = t - 3;
    const float ab = a * b, cd = c * d, tcd = t * cd, abt = ab * t;
    const float w[GM_RS_TAPS] = {
        -b * tcd * f * (1.0f / 120), a * tcd * f * (1.0f / 24), -ab * cd * f * (1.0f / 12),
        abt * d * f * (1.0f / 12),   -abt * c * f * (1.0f / 24), abt * cd * (1.0f / 120),
    };
    o[0] = o[1] = 0.0f;
    for (int i = 0; i < GM_RS_TAPS; i++) {
        o[0] += w[i] * e->taps[i][0];
        o[1] += w[i] * e->taps[i][1];
    }
}

/* ------------------------------------------------------------------ buffer control */

static void window_reset(gm_engine_t *e)
{
    e->win_n = 0;
    e->win_frames = 0;
    e->win_max = -1e9f;
}

/* Less than this can never work: half a block of sawtooth plus one render period plus the rounding of a pull. */
static int32_t target_frames(const gm_engine_t *e)
{
    const int32_t want = (int32_t)lroundf(e->target_ms * (GM_FS_HZ / 1000.0f));
    const int32_t least = e->has_stream ? e->jb.frames / 2 + e->render_n + 3 : 0;
    return want > least ? want : least;
}

static void jump(gm_engine_t *e, int32_t n)
{
    pos_add(&e->rd, n, e->jb.frames);
    if (e->state == GM_RUN && !e->gap) {
        begin_gap(e); /* the next good frame starts a crossfade */
    }
    e->err_f = 0;
    e->jump_votes = 0;
    window_reset(e);
}

static void control(gm_engine_t *e)
{
    const uint32_t expected = WINDOW_FRAMES / e->jb.frames;
    const bool enough = e->win_n >= expected / 4 && e->win_n > 0;
    const float depth = e->win_max;
    const float err = depth - 0.5f * e->jb.frames - (float)e->target;
    window_reset(e);
    if (!enough) {
        return; /* stall: hold the ratio */
    }
    if (e->state == GM_ACQUIRE) {
        pos_add(&e->rd, (int32_t)lroundf(err), e->jb.frames);
        e->state = GM_RUN;
        e->starved = false;
        return;
    }
    /* Large offset (sender paused, long-lasting change of the network delay): move at once. */
    const float limit = clampf(0.5f * (float)e->target, 48.0f, 144.0f);
    if (fabsf(err) > limit) {
        e->jump_votes = err > 0 ? (e->jump_votes > 0 ? 2 : 1) : (e->jump_votes < 0 ? -2 : -1);
        const bool all_late = depth < (float)(e->jb.frames + e->render_n);
        if (e->jump_votes == 2 || e->jump_votes == -2 || all_late) {
            e->resyncs++;
            jump(e, (int32_t)lroundf(err));
        }
        return;
    }
    e->jump_votes = 0;
    e->err_f += (err - e->err_f) * ERR_LPF;
    e->integ_ppm = clampf(e->integ_ppm + KI_PPM * e->err_f * ((float)WINDOW_FRAMES / GM_FS_HZ), -INTEG_MAX_PPM,
                          INTEG_MAX_PPM);
    const float ppm = clampf(e->integ_ppm + KP_PPM * e->err_f, -CORR_MAX_PPM, CORR_MAX_PPM);
    e->step = (int32_t)(ppm * 4294.967296f);
}

static void stream_start(gm_engine_t *e, const gm_audio_t *a)
{
    if (!e->gap) {
        begin_gap(e); /* fade out what is playing now */
    }
    gm_jb_reset(&e->jb, a->frames, a->seq);
    e->first_u = e->fin_u = e->jb.newest;
    e->target = target_frames(e);
    e->rd.u = e->jb.newest + 1;
    e->rd.off = 0;
    pos_add(&e->rd, -(e->target + a->frames / 2), a->frames);
    e->state = GM_ACQUIRE;
    e->outside = 0;
    e->err_f = e->integ_ppm = 0;
    e->step = 0;
    e->jump_votes = 0;
    window_reset(e);
}

/* ------------------------------------------------------------------ API */

void gm_engine_init(gm_engine_t *e, int render_n)
{
    memset(e, 0, sizeof(*e));
    e->render_n = render_n;
    e->jb.frames = GM_MIN_FRAMES;
    e->jb.nslots = GM_JB_MAX_SLOTS;
    e->gap = true;
    gm_plc_init(&e->plc);
    e->lvl_min = 1e9f;
    e->target_ms = GM_BUFFER_MS_DEFAULT;
    e->target = target_frames(e);
    gm_engine_set_volume_db(e, GM_VOLUME_DB_DEFAULT);
}

void gm_engine_begin(gm_engine_t *e, int64_t t_us)
{
    e->t_now_us = t_us;
}

void gm_engine_packet(gm_engine_t *e, const gm_audio_t *a, int64_t t_arr)
{
    if (e->has_prev && a->stream_id == e->prev_id && t_arr - e->t_switch_us < 1000000) {
        return; /* delayed packet of the previous stream */
    }
    if (!e->has_stream || a->stream_id != e->stream_id) {
        e->has_prev = e->has_stream;
        e->prev_id = e->stream_id;
        e->t_switch_us = t_arr;
        e->has_stream = true;
        e->stream_id = a->stream_id;
        e->packets = e->lost = e->recovered = e->concealed = e->late = 0;
        e->underruns = e->resyncs = e->stream_losses = 0;
        stream_start(e, a);
    } else if (a->frames != e->jb.frames) {
        return; /* must be constant within a stream */
    } else if (e->state == GM_IDLE) {
        const int64_t missed = gm_jb_unwrap(&e->jb, a->seq) - e->jb.newest - 1;
        if (missed > 0 && missed < (int64_t)600 * GM_FS_HZ / a->frames) {
            e->lost += (uint32_t)missed;
            e->concealed += (uint32_t)missed;
        }
        stream_start(e, a);
    }

    const int64_t u0 = gm_jb_unwrap(&e->jb, a->seq);
    /* ahead: blocks that are not accounted for yet must not be overwritten.
     * behind: the burst after a stall is old but legitimate; a longer stall is a stream loss anyway. */
    const int64_t ahead = (int64_t)e->jb.nslots - FINALIZE_FRAMES / e->jb.frames - 2;
    const int64_t behind = GM_FS_HZ / 2 / e->jb.frames;
    if (u0 > e->rd.u + ahead || u0 < e->rd.u - behind) {
        if (++e->outside < 16) {
            return;
        }
        e->resyncs++; /* the sequence really moved */
        stream_start(e, a);
        gm_engine_packet(e, a, t_arr);
        return;
    }
    e->outside = 0;
    e->packets++;
    e->blocks = a->blocks;
    e->t_last_rx_us = t_arr;

    for (int i = 0; i < a->blocks; i++) {
        const int64_t u = u0 - i;
        if (u < e->first_u) {
            break;
        }
        const gm_put_t r = gm_jb_put(&e->jb, u, a->pcm + (size_t)i * a->frames * 2u * a->channels, a->channels, i == 0);
        if (r == GM_PUT_LATE || (r == GM_PUT_OLD && i == 0)) {
            e->late++;
        }
    }

    const float depth = (float)frames_to_end(e, u0) - (float)e->mu * (1.0f / 4294967296.0f) +
                        (float)(e->t_now_us - t_arr) * FRAMES_PER_US;
    if (depth > e->win_max) {
        e->win_max = depth;
    }
    e->win_n++;
}

static void output_policy(gm_engine_t *e)
{
    const bool want = !e->mute && (e->state == GM_RUN || e->tone_left > 0 || e->tone_env > 0);
    const float to = want ? e->vol_lin : 0.0f;
    if (to != e->gain_to) {
        e->gain_to = to;
        e->gain_left = GAIN_RAMP;
        e->gain_inc = (to - e->gain) / GAIN_RAMP;
    }
    if (want) {
        e->dac_on = true;
        e->off_hold = DAC_OFF_HOLD;
    } else if (e->gain == 0.0f && e->dac_on) {
        e->off_hold -= e->off_hold < (uint32_t)e->render_n ? e->off_hold : (uint32_t)e->render_n;
        e->dac_on = e->off_hold > 0;
    }
}

static int32_t to_q31(float v)
{
    v *= 65536.0f;
    return v >= 2147483520.0f ? 2147483520 : v <= -2147483520.0f ? -2147483520 : (int32_t)v;
}

void gm_engine_render(gm_engine_t *e, int32_t *out)
{
    const int n = e->render_n;
    if (e->state != GM_IDLE && e->t_now_us - e->t_last_rx_us > GM_STREAM_TIMEOUT_US) {
        finalize(e, e->jb.newest + 1);
        e->state = GM_IDLE;
        e->stream_losses++;
    }
    if (e->state == GM_RUN) {
        const int32_t lvl = frames_to_end(e, e->jb.newest);
        const float l = lvl > 0 ? (float)lvl : 0.0f;
        e->lvl_min = l < e->lvl_min ? l : e->lvl_min;
        e->lvl_sum += l;
        e->lvl_n++;
    }
    output_policy(e);

    for (int i = 0; i < n; i++) {
        float o[2];
        resample(e, o);
        if (e->tone_left > 0 || e->tone_env > 0) {
            e->tone_env = clampf(e->tone_env + (e->tone_left > 0 ? 1.0f : -1.0f) / 480.0f, 0.0f, 1.0f);
            const float s = sinf(e->tone_ph) * TONE_AMPL * e->tone_env;
            e->tone_ph += e->tone_w;
            if (e->tone_ph > 6.2831853f) {
                e->tone_ph -= 6.2831853f;
            }
            o[0] = o[0] * (1.0f - e->tone_env) + ((e->tone_ch & 1) ? s : 0.0f);
            o[1] = o[1] * (1.0f - e->tone_env) + ((e->tone_ch & 2) ? s : 0.0f);
            e->tone_left -= e->tone_left > 0;
        }
        if (e->gain_left > 0) {
            e->gain = --e->gain_left > 0 ? e->gain + e->gain_inc : e->gain_to;
        }
        out[2 * i] = to_q31(o[0] * e->gain);
        out[2 * i + 1] = to_q31(o[1] * e->gain);
    }

    if (e->state == GM_IDLE) {
        return;
    }
    finalize(e, e->rd.u - FINALIZE_FRAMES / e->jb.frames);
    e->win_frames += (uint32_t)n;
    if (e->win_frames >= WINDOW_FRAMES) {
        control(e);
    }
}

void gm_engine_set_buffer_ms(gm_engine_t *e, float ms)
{
    if (!isfinite(ms)) {
        return;
    }
    e->target_ms = clampf(ms, GM_BUFFER_MS_MIN, GM_BUFFER_MS_MAX);
    const int32_t old = e->target;
    e->target = target_frames(e);
    if (e->state != GM_IDLE && e->target != old) {
        jump(e, old - e->target);
    }
}

void gm_engine_set_volume_db(gm_engine_t *e, float db)
{
    if (!isfinite(db)) {
        return;
    }
    e->volume_db = clampf(db, GM_VOLUME_DB_MIN, GM_VOLUME_DB_MAX);
    e->vol_lin = powf(10.0f, e->volume_db / 20.0f);
}

void gm_engine_set_mute(gm_engine_t *e, bool mute)
{
    e->mute = mute;
}

void gm_engine_tone(gm_engine_t *e, float hz, uint8_t channels, uint32_t frames)
{
    if (!isfinite(hz)) {
        return;
    }
    e->tone_w = clampf(hz, 20.0f, 5000.0f) * (6.2831853f / GM_FS_HZ);
    e->tone_ch = frames > 0 ? channels : e->tone_ch;
    e->tone_left = frames;
}

bool gm_engine_dac_on(const gm_engine_t *e)
{
    return e->dac_on;
}

const char *gm_state_name(gm_state_t s)
{
    return s == GM_RUN ? "run" : s == GM_ACQUIRE ? "acquire" : "idle";
}

void gm_engine_stats(gm_engine_t *e, gm_engine_stats_t *o)
{
    const float ms = 1000.0f / GM_FS_HZ;
    *o = (gm_engine_stats_t){
        .state = e->state, .stream_id = e->stream_id, .frames = e->jb.frames, .blocks = e->blocks,
        .packets = e->packets, .lost_blocks = e->lost, .recovered_blocks = e->recovered,
        .concealed_blocks = e->concealed, .late_blocks = e->late, .underruns = e->underruns,
        .resyncs = e->resyncs, .stream_losses = e->stream_losses,
        .buffer_ms_target = (float)e->target * ms,
        .buffer_ms_min = e->lvl_n ? e->lvl_min * ms : 0.0f,
        .buffer_ms_avg = e->lvl_n ? e->lvl_sum / (float)e->lvl_n * ms : 0.0f,
        .drift_ppm = e->integ_ppm, .volume_db = e->volume_db, .mute = e->mute, .dac_on = e->dac_on,
    };
    e->lvl_min = 1e9f;
    e->lvl_sum = 0;
    e->lvl_n = 0;
}

/* ------------------------------------------------------------------ period clock */

void gm_clock_init(gm_clock_t *c, int render_n)
{
    c->period_ns = (int32_t)((int64_t)render_n * 1000000000 / GM_FS_HZ);
    c->nom_ns = 0;
    c->late_min_ns = INT64_MAX;
    c->n = 0;
}

int64_t gm_clock_update(gm_clock_t *c, int64_t t_us)
{
    const int64_t t = t_us * 1000;
    c->nom_ns += c->period_ns;
    int64_t late = t - c->nom_ns;
    if (late < 0 || late > 20000000) {
        c->nom_ns = t;
        late = 0;
    }
    if (late < c->late_min_ns) {
        c->late_min_ns = late;
    }
    if (++c->n >= 64) { /* follow slow drift, and steps after lost DMA periods */
        c->nom_ns += c->late_min_ns;
        c->late_min_ns = INT64_MAX;
        c->n = 0;
    }
    return c->nom_ns / 1000;
}
