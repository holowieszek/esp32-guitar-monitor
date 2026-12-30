/* Host tests: packet parser, jitter buffer, resampler and control loop with a simulated network. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gm_engine.h"
#include "gm_netstat.h"

static int s_checks, s_fails;
#define CHECK(c, ...)                                             \
    do {                                                          \
        s_checks++;                                               \
        if (!(c)) {                                               \
            s_fails++;                                            \
            printf("  FAIL %s:%d %s | ", __FILE__, __LINE__, #c); \
            printf(__VA_ARGS__);                                  \
            printf("\n");                                         \
        }                                                         \
    } while (0)

static uint64_t s_rng = 88172645463325252ull;
static uint32_t rnd(void)
{
    s_rng ^= s_rng << 13;
    s_rng ^= s_rng >> 7;
    s_rng ^= s_rng << 17;
    return (uint32_t)(s_rng >> 16);
}
static double rnd01(void)
{
    return rnd() / 4294967296.0;
}

static void w32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++) {
        p[i] = (uint8_t)(v >> (8 * i));
    }
}

static size_t audio_hdr(uint8_t *p, uint32_t seq, uint32_t id, int frames, int blocks)
{
    gm_proto_header(p, GM_TYPE_AUDIO);
    w32(p + 8, seq);
    w32(p + 12, id);
    p[16] = (uint8_t)frames;
    p[17] = (uint8_t)(frames >> 8);
    p[18] = 2;
    p[19] = (uint8_t)blocks;
    return GM_AUDIO_HDR_LEN + (size_t)frames * blocks * 4;
}

/* ------------------------------------------------------------------ parser */

static bool ctl(const char *json, gm_control_t *c)
{
    uint8_t b[512];
    gm_proto_header(b, GM_TYPE_CONTROL);
    memcpy(b + 8, json, strlen(json));
    return gm_proto_control(b, 8 + strlen(json), c);
}

static void test_parser(void)
{
    uint8_t p[2048] = {0};
    gm_audio_t a;
    size_t len = audio_hdr(p, 0xFFFFFFFEu, 0x12345678u, 64, 2);
    CHECK(len == 532 && gm_proto_audio(p, len, &a), "default packet");
    CHECK(a.seq == 0xFFFFFFFEu && a.stream_id == 0x12345678u && a.frames == 64 && a.blocks == 2, "fields");
    for (size_t l = 0; l < sizeof(p); l++) {
        CHECK(gm_proto_audio(p, l, &a) == (l == len), "length %zu", l);
    }
    for (int i = 0; i < 8; i++) { /* every header byte matters */
        p[i] ^= 0x40;
        CHECK(!gm_proto_audio(p, len, &a), "header byte %d", i);
        p[i] ^= 0x40;
    }
    for (int f = 0; f < 400; f++) {
        for (int b = 0; b < 6; b++) {
            len = audio_hdr(p, 1, 1, f, b);
            const bool legal = f >= 16 && f <= 128 && b >= 1 && b <= 3 && len <= 1400;
            CHECK(len > sizeof(p) || gm_proto_audio(p, len, &a) == legal, "frames %d blocks %d", f, b);
        }
    }
    len = audio_hdr(p, 1, 1, 64, 2);
    p[18] = 1;
    CHECK(!gm_proto_audio(p, len, &a), "mono");

    uint8_t ping[21] = {0}, pong[20];
    gm_proto_header(ping, GM_TYPE_PING);
    for (int i = 8; i < 20; i++) {
        ping[i] = (uint8_t)(i * 7);
    }
    CHECK(gm_proto_pong(ping, 20, pong) && pong[5] == 3 && !memcmp(ping + 8, pong + 8, 12), "pong");
    CHECK(!gm_proto_pong(ping, 19, pong) && !gm_proto_pong(ping, 21, pong), "ping length");

    gm_control_t c;
    CHECK(ctl("{\"buffer_ms\": 7.5, \"volume_db\":-3.05e1 , \"mute\":true}", &c) && c.has_buffer_ms && c.has_mute &&
              c.has_volume_db && c.mute && fabsf(c.buffer_ms - 7.5f) < 1e-5f && fabsf(c.volume_db + 30.5f) < 1e-4f, "all keys");
    CHECK(ctl("{}", &c) && !c.has_mute && !c.has_buffer_ms && !c.has_volume_db, "empty object");
    CHECK(ctl("{\"power_dbm\": 17.5, \"rate_mbps\": 12}", &c) && c.has_power_dbm && c.has_rate_mbps && c.power_dbm == 17.5f &&
              c.rate_mbps == 12 && !c.has_mute, "power and rate");
    CHECK(ctl("{\"power_dbm\": 99}", &c) && c.power_dbm == 20.0f && !c.has_rate_mbps, "power clamped");
    CHECK(ctl("{\"ext_antenna\": 1}", &c) && c.has_ext_antenna && c.ext_antenna == 1, "antenna");
    CHECK(!ctl("{\"ext_antenna\": 2}", &c), "bad antenna");
    CHECK(ctl("{\"rate_mbps\": 0}", &c) && c.has_rate_mbps && c.rate_mbps == 0, "automatic rate");
    CHECK(ctl("{\"rate_mbps\": 54, \"tx_mode\": 6}", &c) && c.rate_mbps == 54 && c.has_tx_mode && c.tx_mode == 6, "54 Mbit/s, mode");
    CHECK(!ctl("{\"tx_mode\": 8}", &c) && !ctl("{\"tx_mode\": 1.5}", &c), "bad mode");
    CHECK(!ctl("{\"rate_mbps\": 5}", &c) && !ctl("{\"rate_mbps\": true}", &c), "bad rate");
    CHECK(ctl("{\"volume_db\":40,\"buffer_ms\":0}", &c) && c.volume_db == 0.0f && c.buffer_ms == 2.0f, "clamped");
    CHECK(ctl("{\"x\":\"a\\\"b\",\"y\":null,\"mute\":false}", &c) && c.has_mute && !c.mute, "unknown keys");
    static const char *bad[] = {"", "{", "[]", "{\"mute\":1}", "{\"mute\":true,}", "{\"volume_db\":NaN}",
                                "{\"volume_db\":Infinity}", "{\"volume_db\":1e999}", "{\"volume_db\":\"0\"}",
                                "{\"volume_db\":-}", "{\"buffer_ms\":5} x", "{\"buffer_ms\":5", "{\"a\":{}}",
                                "{\"volume_db\":0,\"mute\":tru}", "{\"a\\", "{\"a"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); i++) {
        CHECK(!ctl(bad[i], &c), "accepted %s", bad[i]);
    }
    /* random and mutated packets, exact-size heap blocks so that ASan sees any over-read */
    static const char frag[] = "{}\",:\\ 0123456789.eE+-truefalsnbuffer_msvolume_dbmute";
    int accepted = 0;
    for (int i = 0; i < 400000; i++) {
        const size_t l = rnd() % 64;
        uint8_t *h = malloc(l ? l : 1);
        for (size_t k = 0; k < l; k++) {
            h[k] = (i & 1) ? (uint8_t)frag[rnd() % (sizeof(frag) - 1)] : (uint8_t)rnd();
        }
        if (l >= 8 && (i % 8)) {
            gm_proto_header(h, (uint8_t)(1 + rnd() % 5));
        }
        accepted += gm_proto_audio(h, l, &a) + gm_proto_control(h, l, &c) + gm_proto_pong(h, l, pong);
        free(h);
    }
    printf("  fuzz: 400000 packets, %d formally valid\n", accepted);
}

/* ------------------------------------------------------------------ network simulator */

typedef struct {
    const char *name;
    int frames, blocks, render_n;
    double ppm, loss, burst_loss;   /* burst_loss: probability that a loss burst of 6 packets starts */
    double jitter_ms, spike_p, spike_ms; /* exponential jitter; rare additional delay */
    double stall_every_s, stall_ms; /* packets of the stall arrive together at its end, in order */
    bool reorder;                   /* false: arrival order is kept, as on one Wi-Fi link */
    double target_ms, seconds, hz;
    uint32_t seq0;
    double pause_at, pause_ms;      /* the sender stops producing, sequence continues afterwards */
    void (*hook)(gm_engine_t *e, double t);
} sim_t;

typedef struct {
    double t;
    uint32_t k;
} arr_t;

typedef struct {
    gm_engine_stats_t st;
    double click, click_settled, rms, snr, delay_ms, lvl_dev_ms;
    gm_jitter_result_t jit;
    int32_t *out;
    int n;
} res_t;

#define BASE_MS 1.5
#define AMP 16000.0
#define STREAM 0xABCD0001u

static int cmp_arr(const void *a, const void *b)
{
    const double x = ((const arr_t *)a)->t, y = ((const arr_t *)b)->t;
    return x < y ? -1 : x > y;
}

static gm_engine_t E;
static gm_jitter_t J;

static res_t simulate(const sim_t *s)
{
    res_t r = {0};
    const double blk = s->frames / (48000.0 * (1 + s->ppm * 1e-6)); /* seconds of ESP time */
    const uint32_t n = (uint32_t)(s->seconds / blk);
    arr_t *ev = malloc(n * sizeof(*ev));
    uint32_t m = 0;
    int burst = 0;
    double last = 0;
    for (uint32_t k = 0; k < n; k++) {
        double t = 0.01 + (k + 1) * blk;
        if (s->pause_at > 0 && t > s->pause_at) {
            t += s->pause_ms * 1e-3;
        }
        t += BASE_MS * 1e-3 - s->jitter_ms * 1e-3 * log(1 - rnd01());
        if (rnd01() < s->spike_p) {
            t += s->spike_ms * 1e-3;
        }
        if (s->stall_every_s > 0) {
            const double ph = fmod(t, s->stall_every_s);
            if (t > 1 && ph < s->stall_ms * 1e-3) {
                t += s->stall_ms * 1e-3 - ph;
            }
        }
        if (!s->reorder && t < last + 20e-6) {
            t = last + 20e-6;
        }
        last = t;
        if (burst == 0 && rnd01() < s->burst_loss) {
            burst = 6;
        }
        if (burst > 0) {
            burst--;
            continue;
        }
        if (rnd01() >= s->loss) {
            ev[m++] = (arr_t){t, k};
        }
    }
    qsort(ev, m, sizeof(*ev), cmp_arr);

    const int N = s->render_n;
    const int periods = (int)((s->seconds - 0.05) * 48000 / N);
    r.out = malloc(sizeof(int32_t) * 2 * N * (size_t)periods);
    r.n = periods * N;
    gm_engine_init(&E, N);
    gm_engine_set_buffer_ms(&E, (float)s->target_ms);
    gm_engine_set_volume_db(&E, 0);
    gm_clock_t ck;
    gm_clock_init(&ck, N);
    J.n = 0;
    const double w = 2 * M_PI * s->hz / 48000;
    uint32_t i = 0;
    for (int p = 0; p < periods; p++) {
        const double t = p * (double)N / 48000;
        const double wake = t + 20e-6 + (rnd() % 50 == 0 ? 300e-6 * rnd01() : 0); /* task wake-up latency */
        gm_engine_begin(&E, gm_clock_update(&ck, (int64_t)(wake * 1e6)));
        if (s->hook) {
            s->hook(&E, t);
        }
        for (; i < m && ev[i].t <= wake; i++) {
            uint8_t pkt[1400];
            const size_t len = audio_hdr(pkt, s->seq0 + ev[i].k, STREAM, s->frames, s->blocks);
            for (int b = 0; b < s->blocks; b++) {
                for (int f = 0; f < s->frames; f++) {
                    const double idx = ((double)ev[i].k - b) * s->frames + f;
                    const int16_t v = idx < 0 ? 0 : (int16_t)lrint(AMP * sin(w * idx));
                    uint8_t *q = pkt + 20 + 4 * (b * s->frames + f);
                    q[0] = q[2] = (uint8_t)v;
                    q[1] = q[3] = (uint8_t)((uint16_t)v >> 8);
                }
            }
            gm_audio_t a;
            CHECK(gm_proto_audio(pkt, len, &a), "sim packet");
            gm_engine_packet(&E, &a, (int64_t)(ev[i].t * 1e6));
            gm_jitter_add(&J, &a, (int64_t)(ev[i].t * 1e6), E.integ_ppm);
        }
        if (p == periods / 2) {
            gm_engine_stats_t tmp;
            gm_engine_stats(&E, &tmp);
        }
        if (p == periods - 48000 / N) {
            J.n = 0; /* jitter of the last second only */
        }
        gm_engine_render(&E, r.out + 2 * N * p);
    }
    r.jit = gm_jitter_finish(&J);
    gm_engine_stats(&E, &r.st);

    /* click metric: a steady sine satisfies x[n] = 2cos(w) x[n-1] - x[n-2]; the residual shows steps and kinks */
    const double c = 2 * cos(w * (1 + s->ppm * 1e-6)), sc = 1 / (65536.0 * AMP);
    for (int k = 2; k < r.n; k++) {
        const double e = fabs((r.out[2 * k] - c * r.out[2 * k - 2] + r.out[2 * k - 4]) * sc);
        r.click = e > r.click ? e : r.click;
        if (k > r.n / 2 && e > r.click_settled) {
            r.click_settled = e;
        }
    }
    /* last second: least squares fit at the exact expected frequency gives SNR and the end-to-end delay */
    const int L = 48000, k0 = r.n - L;
    double ss = 0, cc = 0, scx = 0, ys = 0, yc = 0, yy = 0;
    for (int k = k0; k < r.n; k++) {
        const double ph = w * (1 + s->ppm * 1e-6) * k, y = r.out[2 * k] * sc, S = sin(ph), C = cos(ph);
        ss += S * S; cc += C * C; scx += S * C; ys += y * S; yc += y * C; yy += y * y;
    }
    const double det = ss * cc - scx * scx, A = (ys * cc - yc * scx) / det, B = (yc * ss - ys * scx) / det;
    const double fit = A * ys + B * yc;
    r.rms = sqrt(yy / L);
    r.snr = 10 * log10(fit / fmax(yy - fit, 1e-12));
    /* PC phase at output index k: w(1+ppm)(k/48000 - 0.01)*48000; the output lags it */
    double lag = -atan2(B, A) - w * (1 + s->ppm * 1e-6) * 480;
    lag = fmod(lag, 2 * M_PI);
    r.delay_ms = (lag < 0 ? lag + 2 * M_PI : lag) / w / 48;
    free(ev);
    return r;
}

static void print_res(const sim_t *s, const res_t *r)
{
    printf("  %-26s pk=%-6u lost=%-5u rec=%-5u conc=%-5u late=%-4u undr=%-3u rsy=%u buf %.2f/%.2f/%.2f "
           "ppm=%+7.1f jit99=%.2f click=%.4f snr=%.0f\n",
           s->name, r->st.packets, r->st.lost_blocks, r->st.recovered_blocks, r->st.concealed_blocks,
           r->st.late_blocks, r->st.underruns, r->st.resyncs, r->st.buffer_ms_target, r->st.buffer_ms_min,
           r->st.buffer_ms_avg, r->st.drift_ppm, r->jit.p99_ms, r->click, r->snr);
}

#define SIM(...) ((sim_t){.frames = 64, .blocks = 2, .render_n = 48, .target_ms = 10, .seconds = 30, .hz = 997, \
                          .seq0 = 1000, __VA_ARGS__})

static res_t run(sim_t s)
{
    res_t r = simulate(&s);
    print_res(&s, &r);
    return r;
}

static void test_clean_and_drift(void)
{
    static const double ppm[] = {0, 50, 200, -200};
    for (int i = 0; i < 4; i++) {
        char name[32];
        snprintf(name, sizeof(name), "clean %+.0f ppm", ppm[i]);
        res_t r = run(SIM(.name = name, .ppm = ppm[i], .seconds = 60));
        CHECK(r.st.lost_blocks == 0 && r.st.concealed_blocks == 0 && r.st.underruns == 0 && r.st.resyncs == 0, "clean");
        CHECK(fabs(r.st.drift_ppm - ppm[i]) < 5, "drift %f", r.st.drift_ppm);
        CHECK(fabs(r.st.buffer_ms_avg - 10) < 0.25, "level %f", r.st.buffer_ms_avg);
        CHECK(r.snr > 60, "snr %f", r.snr);
        CHECK(r.click_settled < 0.001, "click %f", r.click_settled);
        free(r.out);
    }
}

static void test_delay(void)
{
    /* PC sample -> render: network + F/2 + target + 3 frames of resampler. 20 Hz: unambiguous up to 50 ms. */
    static const double tgt[] = {2, 5, 10, 30};
    for (int i = 0; i < 4; i++) {
        char name[32];
        snprintf(name, sizeof(name), "delay, target %.0f ms", tgt[i]);
        res_t r = run(SIM(.name = name, .hz = 20, .target_ms = tgt[i], .ppm = 30));
        const double want = BASE_MS + (32 + 3) / 48.0 + tgt[i];
        printf("    measured %.3f ms, expected %.3f ms (simulated network %.1f ms)\n", r.delay_ms, want, BASE_MS);
        CHECK(fabs(r.delay_ms - want) < 0.35, "delay");
        CHECK(r.st.underruns == 0 && r.st.concealed_blocks == 0, "stable");
        free(r.out);
    }
}

static void test_block_sizes(void)
{
    static const int f[] = {16, 25, 32, 49, 65, 97, 128}; /* 25, 49, 97: worst use of the ring */
    for (int i = 0; i < 7; i++) {
        char name[32];
        snprintf(name, sizeof(name), "frames %d", f[i]);
        const int blocks = 20 + f[i] * 12 <= 1400 ? 3 : 2;
        res_t r = run(SIM(.name = name, .frames = f[i], .blocks = blocks, .ppm = -80, .seconds = 20, .target_ms = 60,
                          .render_n = i & 1 ? 32 : 48));
        CHECK(r.st.concealed_blocks == 0 && r.st.resyncs == 0 && r.snr > 55, "frames %d", f[i]);
        free(r.out);
    }
}

static void test_network(void)
{
    res_t r = run(SIM(.name = "1% loss, 2 blocks", .loss = 0.01, .ppm = 40));
    CHECK(r.st.lost_blocks > 100 && r.st.recovered_blocks + r.st.concealed_blocks == r.st.lost_blocks, "accounting");
    CHECK(r.st.concealed_blocks <= r.st.lost_blocks / 20, "recovery");
    CHECK(r.click < 0.2, "click %f", r.click);
    free(r.out);
    r = run(SIM(.name = "5% loss, 3 blocks", .loss = 0.05, .blocks = 3));
    CHECK(r.st.concealed_blocks * 50 < r.st.lost_blocks, "recovery");
    free(r.out);
    r = run(SIM(.name = "burst loss", .burst_loss = 0.001, .ppm = -60));
    CHECK(r.st.concealed_blocks > 0 && r.st.concealed_blocks < r.st.lost_blocks, "burst");
    CHECK(r.click < 0.3 && fabs(r.st.drift_ppm + 60) < 15, "click %f", r.click);
    free(r.out);
    r = run(SIM(.name = "reordering", .jitter_ms = 0.8, .reorder = true, .ppm = 100, .seconds = 60));
    CHECK(r.st.lost_blocks == 0 && r.st.concealed_blocks <= 2, "reordered blocks are not lost");
    CHECK(fabs(r.st.drift_ppm - 100) < 20, "drift %f", r.st.drift_ppm);
    free(r.out);
    r = run(SIM(.name = "sequence wrap", .seq0 = 0xFFFFFFFFu - 5000, .loss = 0.01, .jitter_ms = 0.3, .reorder = true));
    CHECK(r.st.resyncs == 0 && r.st.stream_losses == 0 && r.st.underruns == 0 && r.st.concealed_blocks < 15, "wrap");
    CHECK(r.st.packets + r.st.lost_blocks > 22300, "count %u", r.st.packets);
    free(r.out);
    r = run(SIM(.name = "starts at seq 0", .seq0 = 0, .seconds = 5));
    CHECK(r.st.lost_blocks == 0 && r.st.concealed_blocks == 0, "seq 0");
    free(r.out);
    r = run(SIM(.name = "jitter + spikes, 200 ppm", .jitter_ms = 0.7, .spike_p = 0.002, .spike_ms = 5, .loss = 0.005,
                .ppm = 200, .seconds = 60));
    CHECK(fabs(r.st.drift_ppm - 200) < 25 && r.st.resyncs == 0, "drift %f", r.st.drift_ppm);
    CHECK(r.st.concealed_blocks < 10, "held");
    free(r.out);
    r = run(SIM(.name = "4 ms spikes, 3 ms buffer", .spike_p = 0.002, .spike_ms = 4, .target_ms = 3));
    CHECK(r.st.concealed_blocks > 0 && r.st.late_blocks > 0 && r.st.lost_blocks == 0, "late is not lost");
    CHECK(r.click < 0.3 && fabs(r.st.buffer_ms_avg - 3) < 0.4, "no latency growth %f", r.st.buffer_ms_avg);
    free(r.out);
}

static void test_stall_and_pause(void)
{
    res_t r = run(SIM(.name = "40 ms stall every 2 s", .stall_every_s = 2, .stall_ms = 40, .ppm = 50));
    CHECK(r.st.underruns >= 12 && r.st.underruns <= 16 && r.st.stream_losses == 0, "underruns %u", r.st.underruns);
    CHECK(r.st.lost_blocks == 0 && r.st.late_blocks > 100, "late");
    CHECK(fabs(r.st.buffer_ms_avg - 10) < 0.6 && r.st.resyncs == 0, "latency restored %f", r.st.buffer_ms_avg);
    CHECK(r.click < 0.3, "click %f", r.click);
    free(r.out);
    r = run(SIM(.name = "150 ms stall every 5 s", .stall_every_s = 5, .stall_ms = 150, .frames = 48, .target_ms = 20));
    CHECK(r.st.resyncs == 0 && r.st.stream_losses == 0 && r.st.underruns == 5, "long stall %u", r.st.underruns);
    CHECK(fabs(r.st.buffer_ms_avg - 20) < 1 && r.click < 0.3 && r.st.late_blocks > 500, "level %f", r.st.buffer_ms_avg);
    free(r.out);
    r = run(SIM(.name = "sender pauses 30 ms", .pause_at = 10, .pause_ms = 30));
    CHECK(r.st.resyncs == 1 && r.st.stream_losses == 0 && r.snr > 60, "resync %u", r.st.resyncs);
    CHECK(fabs(r.st.buffer_ms_avg - 10) < 0.4, "level %f", r.st.buffer_ms_avg);
    free(r.out);
    r = run(SIM(.name = "sender pauses 1 s", .pause_at = 10, .pause_ms = 1000));
    CHECK(r.st.stream_losses == 1 && r.st.lost_blocks == 0 && r.snr > 60, "restart");
    int zeros = 0;
    for (int k = 0; k < 24000; k++) {
        zeros += r.out[2 * (48000 * 10 + 14400 + k)] == 0;
    }
    CHECK(zeros == 24000, "silent while the stream is lost (%d)", zeros);
    free(r.out);
}

static void live_hook(gm_engine_t *e, double t)
{
    static const struct { double t; int what; float v; } step[] = {
        {5, 0, 30}, {8, 0, 4}, {11, 1, -30}, {13, 1, 0}, {15, 2, 1}, {17, 2, 0}, {20, 0, 10}};
    for (size_t i = 0; i < sizeof(step) / sizeof(*step); i++) {
        if (fabs(t - step[i].t) < 0.0004) {
            switch (step[i].what) {
            case 0: gm_engine_set_buffer_ms(e, step[i].v); break;
            case 1: gm_engine_set_volume_db(e, step[i].v); break;
            default: gm_engine_set_mute(e, step[i].v > 0); break;
            }
        }
    }
    if (fabs(t - 21) < 0.0004) {
        gm_engine_stats_t drop;
        gm_engine_stats(e, &drop); /* restart min/avg after the last change */
    }
    if (fabs(t - 16) < 0.0004) {
        CHECK(!gm_engine_dac_on(e), "mute pin low");
    }
    if (fabs(t - 18) < 0.0004) {
        CHECK(gm_engine_dac_on(e), "mute pin high");
    }
}

static void test_live_changes(void)
{
    res_t r = run(SIM(.name = "live buffer/volume/mute", .hook = live_hook, .ppm = 20));
    CHECK(r.st.concealed_blocks == 0 && r.st.underruns == 0, "changes lose nothing");
    CHECK(r.click < 0.2, "click %f", r.click);
    CHECK(fabs(r.st.buffer_ms_avg - 10) < 0.25, "level %f", r.st.buffer_ms_avg);
    int nz = 0;
    int32_t pk = 0;
    for (int k = (int)(15.1 * 48000); k < (int)(16.9 * 48000); k++) {
        nz += r.out[2 * k] != 0;
    }
    for (int k = (int)(12 * 48000); k < (int)(12.9 * 48000); k++) {
        pk = abs(r.out[2 * k]) > pk ? abs(r.out[2 * k]) : pk;
    }
    CHECK(nz == 0, "mute is digital silence (%d)", nz);
    CHECK(fabs(20 * log10(pk / (65536.0 * AMP)) + 30) < 0.1, "volume -30 dB");
    free(r.out);
}

/* ------------------------------------------------------------------ hostile and special input */

static void feed(uint32_t seq, uint32_t id, int frames, int blocks, int64_t t, int16_t v)
{
    uint8_t p[GM_AUDIO_HDR_LEN + 128 * 4 * 3]; /* larger than the legal payload on purpose */
    const size_t len = audio_hdr(p, seq, id, frames, blocks);
    for (size_t i = 20; i < len; i += 2) {
        p[i] = (uint8_t)v;
        p[i + 1] = (uint8_t)((uint16_t)v >> 8);
    }
    gm_audio_t a;
    if (gm_proto_audio(p, len, &a)) {
        gm_engine_packet(&E, &a, t);
    }
}

static void test_hostile(void)
{
    int32_t out[2 * 48];
    gm_engine_init(&E, 48);
    CHECK(!gm_engine_dac_on(&E), "starts muted");
    /* random but formally valid packets: any seq, a few streams, any size */
    for (int p = 0; p < 200000; p++) {
        gm_engine_begin(&E, p * 1000ll);
        for (int k = rnd() % 4; k > 0; k--) {
            const uint32_t mode = rnd() % 4;
            feed(mode == 0 ? rnd() : (uint32_t)p + rnd() % 300, (p / 5000) % 3 + (rnd() % 100 == 0), mode == 1 ? 16 + rnd() % 113 : 64,
                 1 + rnd() % 3, p * 1000ll - rnd() % 1000, 1000);
        }
        if (rnd() % 1000 == 0) {
            gm_engine_set_buffer_ms(&E, (float)(rnd() % 80));
        }
        gm_engine_render(&E, out);
        for (int i = 0; i < 96; i++) { /* input is DC 1000 at -20 dB: nothing may come out louder */
            if (abs(out[i]) > 1010 * 65536 / 10) {
                CHECK(false, "output %d at %d", out[i], p);
                return;
            }
        }
    }
    s_checks++;

    /* one packet with a wild sequence number does not disturb a running stream */
    gm_engine_init(&E, 48);
    gm_engine_stats_t st;
    uint32_t seq = 7;
    double tp = 0;
    for (int p = 0; p < 3000; p++) {
        gm_engine_begin(&E, p * 1000ll);
        for (; tp <= p * 1000.0; tp += 64 / 0.048) {
            feed(seq++, 5, 64, 2, (int64_t)tp, 1000);
        }
        if (p == 1500) {
            feed(seq + 0x40000000u, 5, 64, 2, p * 1000ll, 32767);
            feed(seq, 5, 32, 2, p * 1000ll, 32767);
        }
        gm_engine_render(&E, out);
    }
    gm_engine_stats(&E, &st);
    CHECK(st.state == GM_RUN && st.resyncs == 0 && st.concealed_blocks == 0, "outlier ignored");

    /* new stream id: counters and buffer restart, delayed packets of the old stream are ignored */
    for (int p = 3000; p < 6000; p++) {
        gm_engine_begin(&E, p * 1000ll);
        for (; tp <= p * 1000.0; tp += 64 / 0.048) {
            feed(0x80000000u + seq++, 6, 64, 1, (int64_t)tp, 1000);
        }
        if (p == 3200) {
            feed(100, 5, 64, 2, p * 1000ll, 32767);
        }
        gm_engine_render(&E, out);
    }
    gm_engine_stats(&E, &st);
    CHECK(st.stream_id == 6 && st.state == GM_RUN && st.lost_blocks == 0 && st.concealed_blocks == 0 &&
              st.packets > 2200 && st.packets < 2260, "stream change (%u)", st.packets);
    /* outage: the stream comes back 0.5 s later with a higher number, the gap is counted */
    seq += 375;
    tp += 500000;
    for (int p = 6000; p < 8000; p++) {
        gm_engine_begin(&E, p * 1000ll);
        for (; tp <= p * 1000.0; tp += 64 / 0.048) {
            feed(0x80000000u + seq++, 6, 64, 1, (int64_t)tp, 1000);
        }
        gm_engine_render(&E, out);
        CHECK(p != 6400 || !gm_engine_dac_on(&E), "DAC muted on stream loss");
    }
    gm_engine_stats(&E, &st);
    CHECK(st.lost_blocks == 375 && st.stream_losses == 1 && st.state == GM_RUN, "outage lost=%u", st.lost_blocks);
}

static void test_tone(void)
{
    int32_t out[2 * 48], pk[2] = {0};
    gm_engine_init(&E, 48);
    gm_engine_tone(&E, 440, 1, 48000);
    for (int p = 0; p < 2000; p++) {
        gm_engine_begin(&E, p * 1000ll);
        gm_engine_render(&E, out);
        for (int i = 0; i < 96; i++) {
            pk[i & 1] = abs(out[i]) > pk[i & 1] ? abs(out[i]) : pk[i & 1];
        }
        CHECK(p != 500 || gm_engine_dac_on(&E), "DAC on");
    }
    const double db = 20 * log10(pk[0] / 2147483648.0);
    CHECK(fabs(db + 40) < 0.1 && pk[1] == 0, "tone %.2f dBFS, right %d", db, pk[1]);
    CHECK(!gm_engine_dac_on(&E), "DAC muted after the tone");
}

static void test_jitter_stats(void)
{
    gm_audio_t a = {.stream_id = 1, .frames = 64};
    J.n = 0;
    for (uint32_t k = 0; k < 750; k++) {
        a.seq = 0xFFFFFF00u + k;
        const double late = k == 300 ? 7000 : k % 50 == 0 ? 3000 : k % 2 ? 500 : 0;
        gm_jitter_add(&J, &a, (int64_t)(1e9 + k * 64 / 0.048 + late), 0);
    }
    const gm_jitter_result_t r = gm_jitter_finish(&J);
    CHECK(fabsf(r.max_ms - 7) < 0.03f && fabsf(r.p99_ms - 3) < 0.06f && r.p50_ms <= 0.55f, "%f %f %f", r.p50_ms,
          r.p99_ms, r.max_ms);
    char buf[1024];
    gm_engine_stats_t st = {.packets = 4294967295u, .state = GM_ACQUIRE};
    CHECK(gm_stats_json(buf, sizeof(buf), &st, &r, &(gm_sys_stats_t){.rssi = -60, .knob_mv = 1500, .battery_mv = 3987}) > 0, "json fits");
    CHECK(strstr(buf, "\"knob_mv\":1500,\"battery_mv\":3987}") != NULL, "knob and battery in the statistics");
    CHECK(gm_stats_json(buf, 100, &st, &r, &(gm_sys_stats_t){0}) == 0, "json too long");
}

#include "gm_knob.h"
static void test_knob(void)
{
    CHECK(gm_knob_db(0, false) == GM_VOLUME_DB_MIN && gm_knob_db(3300, false) == 0, "ends");
    CHECK(gm_knob_db(0, true) == 0 && gm_knob_db(3300, true) == GM_VOLUME_DB_MIN, "ends reversed");
    float last = gm_knob_db(0, false);
    for (int mv = 1; mv <= 3300; mv++) {
        const float db = gm_knob_db(mv, false);
        CHECK(db >= last && db <= 0 && (mv < 70 || db - last < 0.2f), "monotonic, no jumps");
        last = db;
    }
    const float mid = gm_knob_db(1530, false);
    CHECK(mid > -20 && mid < -15, "middle");
    CHECK(gm_knob_moved(1, -60) && gm_knob_moved(1, 0) && gm_knob_moved(1, -30), "first reading always sent");
    CHECK(!gm_knob_moved(-20, -20.3f) && gm_knob_moved(-20, -20.5f) && gm_knob_moved(-0.2f, 0) && !gm_knob_moved(0, 0), "hysteresis");
    gm_control_t c;
    uint8_t p[64];
    const char *const j[] = {"{\"ota\":true}", "{\"ota\":false}", "{\"ota\":1}", "{\"mute\":true}"};
    const bool ok[] = {true, true, false, true}, on[] = {true, false, false, false};
    for (int i = 0; i < 4; i++) {
        memset(&c, 0, sizeof(c));
        gm_proto_header(p, GM_TYPE_CONTROL);
        memcpy(p + GM_HDR_LEN, j[i], strlen(j[i]));
        const bool r = gm_proto_control(p, GM_HDR_LEN + strlen(j[i]), &c);
        CHECK(r == ok[i] && (!r || c.ota == on[i]), "ota key");
    }
}

/* test_core [group number]: without a number all groups run */
int main(int argc, char **argv)
{
    static const struct { const char *name; void (*f)(void); } t[] = {
        {"parser", test_parser}, {"clean stream and drift", test_clean_and_drift}, {"delay", test_delay},
        {"block sizes", test_block_sizes}, {"loss, jitter, reordering, wrap", test_network},
        {"stalls and pauses", test_stall_and_pause}, {"live changes", test_live_changes},
        {"hostile input", test_hostile}, {"tone", test_tone}, {"jitter statistics", test_jitter_stats}, {"knob and update request", test_knob}};
    for (size_t i = 0; i < sizeof(t) / sizeof(*t); i++) {
        if (argc > 1 && (size_t)atoi(argv[1]) != i) {
            continue;
        }
        const int before = s_fails;
        printf("[%s]\n", t[i].name);
        t[i].f();
        printf("  %s\n", s_fails == before ? "PASS" : "FAIL");
    }
    printf("%d checks, %d failed\n", s_checks, s_fails);
    return s_fails != 0;
}
