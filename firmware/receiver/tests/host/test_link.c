/* Host tests of protocol v2: serial framing, transmit scheduler, mono packets into the engine. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gm_engine.h"
#include "gm_frame.h"
#include "gm_txq.h"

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

static uint32_t rnd(void)
{
    static uint64_t s = 88172645463325252ull;
    s ^= s << 13;
    s ^= s >> 7;
    s ^= s << 17;
    return (uint32_t)(s >> 16);
}

static void w32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++) {
        p[i] = (uint8_t)(v >> (8 * i));
    }
}

static int16_t sample(uint32_t seq, int i)
{
    return (int16_t)(seq * 2654435761u >> 16 ^ (uint32_t)i * 40503u);
}

static size_t audio_frame(uint8_t *f, uint32_t seq, uint32_t id, int ch)
{
    uint8_t *p = f + GM_FRAME_HEAD;
    w32(p, seq);
    w32(p + 4, id);
    p[8] = 64;
    p[9] = (uint8_t)ch;
    p[10] = p[11] = 0;
    for (int i = 0; i < 64 * ch; i++) {
        const uint16_t v = (uint16_t)sample(seq, i);
        p[12 + 2 * i] = (uint8_t)v;
        p[13 + 2 * i] = (uint8_t)(v >> 8);
    }
    return gm_frame_seal(f, GM_TYPE_AUDIO, 12 + 128 * (size_t)ch);
}

/* ------------------------------------------------------------------ framing */

typedef struct {
    uint32_t next, n, wrong;
} sink_t;

static void on_frame(void *ctx, uint8_t type, const uint8_t *p, size_t len)
{
    sink_t *s = ctx;
    gm_ser_audio_t a;
    if (type != GM_TYPE_AUDIO || !gm_ser_audio(p, len, &a) || a.seq < s->next ||
        (int16_t)(a.pcm[126] | a.pcm[127] << 8) != sample(a.seq, 63)) {
        s->wrong++;
        return;
    }
    s->next = a.seq + 1;
    s->n++;
}

static void test_framing(void)
{
    CHECK(gm_crc32((const uint8_t *)"123456789", 9) == 0xCBF43926u, "same CRC as zlib.crc32");
    for (int noise = 0; noise < 2; noise++) {
        static gm_frame_rx_t r;
        memset(&r, 0, sizeof(r));
        sink_t s = {0};
        uint32_t good = 0, stream_n = 0;
        static uint8_t st[8000000];
        for (uint32_t k = 0; k < 20000; k++) {
            uint8_t f[GM_SER_IN_MAX];
            size_t n = audio_frame(f, k, 1, 1 + (int)(rnd() & 1));
            bool ok = true;
            if (noise && rnd() % 10 == 0) {
                switch (rnd() % 3) {
                case 0: f[rnd() % n] ^= (uint8_t)(1u << rnd() % 8); ok = false; break;
                case 1: n = rnd() % n; ok = false; break;
                default: /* false starts before a good frame */
                    for (uint32_t i = rnd() % 200; i > 0; i--) {
                        static const uint8_t bait[] = {0xA5, 0x5A, 1, 0, 0x8C, 0};
                        st[stream_n++] = rnd() & 1 ? (uint8_t)rnd() : bait[i % 6];
                    }
                }
            }
            memcpy(st + stream_n, f, n);
            stream_n += (uint32_t)n;
            good += ok;
        }
        for (uint32_t i = 0; i < stream_n;) { /* pieces of any size; exact heap blocks for ASan */
            uint32_t n = 1 + rnd() % (rnd() % 4 ? 64 : 900);
            n = n < stream_n - i ? n : stream_n - i;
            uint8_t *h = malloc(n);
            memcpy(h, st + i, n);
            gm_frame_feed(&r, h, n, on_frame, &s);
            free(h);
            i += n;
        }
        printf("  %s: %u of %u good frames, crc errors %u, garbage %u bytes\n", noise ? "damaged" : "clean", s.n, good,
               r.crc_errors, r.garbage_bytes);
        CHECK(s.wrong == 0 && s.n == good, "wrong %u, %u of %u", s.wrong, s.n, good);
        CHECK(noise || (r.crc_errors == 0 && r.garbage_bytes == 0), "clean");
    }
}

/* ------------------------------------------------------------------ scheduler */

typedef struct {
    const char *name;
    double busy_every_ms, busy_ms; /* the channel is occupied: the packet in the radio takes this much longer */
    double fail_p;                 /* no ACK: not received (or only the ACK was lost, half of the cases) */
    uint32_t gap_every;            /* serial frame missing */
    float buffer_ms;
    int channels;
} radio_t;

static gm_txq_t Q;
#define N 30000

static double s_free_at, s_next_busy;
static uint8_t s_fly[GM_TXQ_PACKET_MAX];
static size_t s_fly_len;
static int s_result; /* 1 received and ACK, 2 received without ACK, 3 lost */

static void launch(const radio_t *c, double now)
{
    s_fly_len = gm_txq_next(&Q, s_fly);
    if (s_fly_len == 0) {
        return;
    }
    s_result = rnd() % 100000 < c->fail_p * 100000 ? 2 + (int)(rnd() & 1) : 1;
    s_free_at = now + (s_result == 1 ? 0.35 : 3);
    if (c->busy_ms > 0 && s_free_at > s_next_busy) {
        s_free_at += c->busy_ms;
        s_next_busy = s_free_at + c->busy_every_ms;
    }
}

/* Returns the share of blocks that arrive too late for the jitter buffer, or never. */
static double run(const radio_t *c, uint32_t *packets)
{
    static double first[N];
    const uint32_t seq0 = 0xFFFFFFFFu - 1000;
    const double F = 64 / 48.0;
    double oldest = 0;
    uint32_t missing = 0;
    s_fly_len = 0;
    s_next_busy = c->busy_every_ms;
    gm_txq_init(&Q);
    gm_txq_set_buffer_ms(&Q, c->buffer_ms);
    for (int i = 0; i < N; i++) {
        first[i] = 1e9;
    }
    for (uint32_t k = 0; k < N; k++) {
        const double now = k * F;
        while (s_fly_len && s_free_at <= now) {
            gm_audio_t a;
            CHECK(gm_proto_audio(s_fly, s_fly_len, &a), "valid packet");
            for (int b = 0; s_result != 3 && b < a.blocks; b++) {
                const uint32_t i = a.seq - (uint32_t)b - seq0;
                const uint8_t *q = a.pcm + (size_t)b * 128 * a.channels;
                if (i >= N || (c->gap_every && i % c->gap_every == 5) ||
                    (int16_t)(q[0] | q[1] << 8) != sample(a.seq - (uint32_t)b, 0)) {
                    CHECK(false, "wrong block %u", i);
                    return 1;
                }
                const double late = s_free_at - i * F;
                if (late < first[i]) {
                    first[i] = late;
                    oldest = late > oldest ? late : oldest;
                }
            }
            gm_txq_done(&Q, s_result == 1);
            launch(c, s_free_at);
        }
        if (c->gap_every && k % c->gap_every == 5) {
            missing++;
            continue;
        }
        uint8_t f[GM_SER_IN_MAX];
        const size_t n = audio_frame(f, seq0 + k, 9, c->channels);
        gm_ser_audio_t a;
        CHECK(gm_ser_audio(f + GM_FRAME_HEAD, n - GM_FRAME_OVERHEAD, &a), "serial audio");
        gm_txq_push(&Q, &a);
        if (!s_fly_len) {
            launch(c, now);
        }
    }
    uint32_t late = 0;
    for (uint32_t i = 0; i < N - 50; i++) {
        late += first[i] > c->buffer_ms - 1.7 && !(c->gap_every && i % c->gap_every == 5);
    }
    *packets = Q.packets;
    printf("  %-30s packets %-6u drops %-5u no ACK %-5u gaps %-4u late or lost %.3f %%, oldest arrival %.1f ms\n", c->name,
           Q.packets, Q.drops, Q.ack_fail, Q.gaps, 100.0 * late / N, oldest);
    CHECK(Q.gaps == missing, "gaps %u, expected %u", Q.gaps, missing);
    return (double)late / N;
}

static void test_scheduler(void)
{
    uint32_t p;
    double l = run(&(radio_t){.name = "free channel", .buffer_ms = 10, .channels = 1}, &p);
    CHECK(l == 0 && Q.drops == 0 && p == N, "one packet per block");
    l = run(&(radio_t){.name = "6 ms busy every 50 ms", .busy_every_ms = 50, .busy_ms = 6, .buffer_ms = 10, .channels = 2}, &p);
    CHECK(l == 0 && Q.drops == 0 && p < N, "a backlog of 4 blocks still arrives in time (%f)", l);
    l = run(&(radio_t){.name = "20 ms busy, 10 ms buffer", .busy_every_ms = 200, .busy_ms = 20, .buffer_ms = 10, .channels = 1}, &p);
    CHECK(l > 0 && l < 0.07 && Q.drops > 0, "stale blocks are dropped (%f)", l);
    l = run(&(radio_t){.name = "20 ms busy, 30 ms buffer", .busy_every_ms = 200, .busy_ms = 20, .buffer_ms = 30, .channels = 1}, &p);
    CHECK(l == 0 && Q.drops == 0, "a larger buffer keeps them (%f)", l);
    l = run(&(radio_t){.name = "5 % without ACK", .fail_p = 0.05, .buffer_ms = 10, .channels = 1}, &p);
    CHECK(l < 0.001, "sent again (%f)", l);
    l = run(&(radio_t){.name = "serial gaps", .gap_every = 100, .buffer_ms = 10, .channels = 1}, &p);
    CHECK(l == 0, "missing blocks are never sent (%f)", l);

    /* receiver switched off: one attempt per new block, nothing is kept */
    gm_txq_init(&Q);
    uint8_t f[GM_SER_IN_MAX], pkt[GM_TXQ_PACKET_MAX];
    gm_ser_audio_t a;
    for (uint32_t k = 0; k < 1000; k++) {
        gm_ser_audio(f + GM_FRAME_HEAD, audio_frame(f, k, 3, 1) - GM_FRAME_OVERHEAD, &a);
        gm_txq_push(&Q, &a);
        CHECK(gm_txq_next(&Q, pkt) > 0 && gm_txq_next(&Q, pkt) == 0, "one packet in the radio");
        gm_txq_done(&Q, false);
        CHECK(gm_txq_next(&Q, pkt) == 0, "no repetition without a new block");
    }
    CHECK(gm_txq_depth_max(&Q) <= 9 && Q.drops > 980, "no backlog: %u drops", Q.drops);
    /* a new stream while a packet of the old one is in the radio */
    gm_txq_push(&Q, &a);
    gm_ser_audio(f + GM_FRAME_HEAD, audio_frame(f, 999, 3, 1) - GM_FRAME_OVERHEAD, &a);
    gm_ser_audio(f + GM_FRAME_HEAD, audio_frame(f, 1000, 3, 1) - GM_FRAME_OVERHEAD, &a);
    gm_txq_push(&Q, &a);
    gm_txq_next(&Q, pkt);
    gm_ser_audio(f + GM_FRAME_HEAD, audio_frame(f, 1000, 4, 1) - GM_FRAME_OVERHEAD, &a);
    gm_txq_push(&Q, &a);
    gm_txq_done(&Q, true);
    gm_audio_t r;
    const size_t n = gm_txq_next(&Q, pkt);
    CHECK(n > 0 && gm_proto_audio(pkt, n, &r) && r.stream_id == 4 && r.blocks == 1, "new stream is not confirmed by the old packet");

    /* lean: confirmed blocks are not sent again, a backlog still goes out three at a time */
    gm_txq_init(&Q);
    Q.mode = GM_TXQ_LEAN;
    size_t len = 0;
    for (uint32_t k = 0; k < 20; k++) {
        gm_ser_audio(f + GM_FRAME_HEAD, audio_frame(f, k, 7, 1) - GM_FRAME_OVERHEAD, &a);
        gm_txq_push(&Q, &a);
        len = gm_txq_next(&Q, pkt);
        CHECK(gm_proto_audio(pkt, len, &r) && r.blocks == 1 && r.seq == k, "lean: one block");
        gm_txq_done(&Q, true);
        CHECK(gm_txq_next(&Q, pkt) == 0, "lean: nothing left");
    }
    for (uint32_t k = 20; k < 24; k++) {
        gm_ser_audio(f + GM_FRAME_HEAD, audio_frame(f, k, 7, 1) - GM_FRAME_OVERHEAD, &a);
        gm_txq_push(&Q, &a);
    }
    len = gm_txq_next(&Q, pkt);
    CHECK(gm_proto_audio(pkt, len, &r) && r.blocks == 3 && r.seq == 22, "lean: backlog, seq %u", r.seq);
    gm_txq_done(&Q, true);
    len = gm_txq_next(&Q, pkt);
    CHECK(gm_proto_audio(pkt, len, &r) && r.blocks == 1 && r.seq == 23, "lean: the last one");
    gm_txq_done(&Q, true);

    /* far copies: every block goes out four times, the last time 4 to 6 blocks after the first */
    gm_txq_init(&Q);
    Q.mode = GM_TXQ_BCAST | GM_TXQ_FAR;
    uint32_t times[64] = {0}, last[64] = {0};
    for (uint32_t k = 0; k < 60; k++) {
        gm_ser_audio(f + GM_FRAME_HEAD, audio_frame(f, k, 8, 1) - GM_FRAME_OVERHEAD, &a);
        gm_txq_push(&Q, &a);
        while ((len = gm_txq_next(&Q, pkt)) > 0) {
            CHECK(gm_proto_audio(pkt, len, &r), "far: valid packet");
            for (uint32_t i = 0; i < r.blocks; i++) {
                times[r.seq - i]++;
                last[r.seq - i] = k - (r.seq - i);
            }
            gm_txq_done(&Q, true);
        }
    }
    bool four = true, spread = true;
    for (uint32_t k = 3; k < 50; k++) {
        four &= times[k] == 4;
        spread &= last[k] >= 4 && last[k] <= 6;
    }
    CHECK(four && spread, "far copies (%u times, %u blocks later)", times[20], last[20]);
}

/* ------------------------------------------------------------------ mono */

static void test_mono(void)
{
    static gm_engine_t e;
    gm_engine_init(&e, 48);
    gm_engine_set_volume_db(&e, 0);
    gm_txq_init(&Q);
    int32_t out[96], pk = 0;
    bool same = true;
    uint32_t k = 0;
    double ph = 0;
    for (int p = 0; p < 2000; p++) {
        gm_engine_begin(&e, p * 1000ll);
        for (; k * 64 / 48.0 <= p; k++) {
            uint8_t pcm[128], pkt[GM_TXQ_PACKET_MAX];
            for (int i = 0; i < 64; i++) {
                const int v = (int)lrint(8000 * sin(ph += 2 * M_PI * 330 / 48000));
                pcm[2 * i] = (uint8_t)v;
                pcm[2 * i + 1] = (uint8_t)(v >> 8);
            }
            const gm_ser_audio_t a = {.seq = k, .stream_id = 5, .channels = 1, .pcm = pcm};
            gm_txq_push(&Q, &a);
            const size_t n = gm_txq_next(&Q, pkt);
            gm_txq_done(&Q, true);
            gm_audio_t r;
            CHECK(gm_proto_audio(pkt, n, &r) && r.channels == 1, "mono packet");
            pkt[4] = GM_VERSION;
            CHECK(!gm_proto_audio(pkt, n, &r), "no mono in v1");
            pkt[4] = GM_VERSION_RADIO;
            gm_proto_audio(pkt, n, &r);
            gm_engine_packet(&e, &r, (int64_t)(k * 64 / 0.048));
        }
        gm_engine_render(&e, out);
        for (int i = 0; i < 48; i++) {
            same &= out[2 * i] == out[2 * i + 1];
            pk = p > 1000 && out[2 * i] > pk ? out[2 * i] : pk;
        }
    }
    CHECK(same && abs(pk - 8000 * 65536) < 100000, "both sides, right level (%d)", pk / 65536);
}

int main(void)
{
    printf("[framing]\n");
    test_framing();
    printf("[transmit scheduler]\n");
    test_scheduler();
    printf("[mono]\n");
    test_mono();
    printf("%d checks, %d failed\n", s_checks, s_fails);
    return s_fails != 0;
}
