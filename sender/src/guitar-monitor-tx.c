/*
 * guitar-monitor-tx - JACK client that streams two input ports either to the
 * ESP32-S3 receiver by UDP ("guitar-monitor protocol v1") or, with --serial,
 * to the ESP32-C6 transmitter on USB serial ("protocol v2"); see PROTOCOL.md.
 *
 * Design
 *  - The JACK process callback only converts float -> int16 (clip, optional
 *    TPDF dither), writes into a lock-free SPSC ring buffer, stores a
 *    timestamp and posts a semaphore. No allocation, no locks, no syscalls
 *    except the (wait-free in practice) futex wake inside sem_post().
 *  - A SCHED_FIFO sender thread is woken by the semaphore, cuts the ring
 *    into blocks of `frames` samples and sends one UDP packet per block with
 *    the `blocks` newest blocks (redundancy). The socket is non-blocking: a
 *    full send queue drops the packet instead of building up latency.
 *  - The main thread sends PING (10 Hz) and CONTROL, receives PONG / STATS,
 *    prints one status line per second and optionally writes a CSV.
 *
 * Serial mode (--serial PORT, protocol v2)
 *  - The callback additionally records, per period, the ring position and the
 *    period start time (jack_get_cycle_times, mapped to CLOCK_MONOTONIC).
 *  - The sender thread cuts 64-frame blocks (mono mix by default) and writes
 *    one frame per block to the non-blocking tty. With pacing (default) block j
 *    of a period is written at period_start + j * period / (period/64), i.e.
 *    one block every 1.33 ms, instead of all blocks of a long period at once.
 *    It is the only thread that writes to the port (PING/CONTROL come through
 *    a small lock-free mailbox from the main thread).
 *  - The main thread owns open/close of the port: raw termios, DTR+RTS on,
 *    reads PONG/STATS, prints the transmitter STATS, reconnects after unplug.
 *    While the port is down, or the transmitter has not answered a PING yet,
 *    the sender throws the audio away: old audio is never queued.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <jack/jack.h>
#include <math.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/ip.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define GM_MAGIC 0x4E4F4D47u
#define GM_VERSION 1
#define T_AUDIO 1
#define T_PING 2
#define T_PONG 3
#define T_STATS 4
#define T_CONTROL 5
#define HDR_LEN 8
#define AUDIO_FIXED_LEN (HDR_LEN + 12)
#define MAX_PAYLOAD 1400
#define RATE 48000
#define RING_FRAMES 16384u /* power of two, ~340 ms */
#define RING_MASK (RING_FRAMES - 1u)

/* ---------------------------------------------------------------- config */
static struct {
    const char *host;
    const char *port;
    unsigned frames, blocks;
    int connect_ports;
    const char *connect_regex;
    int have_buffer, have_volume, mute;
    double buffer_ms, volume_db;
    const char *csv_path;
    int dither;
    int rt_prio;
    const char *client_name;
    const char *serial_path; /* serial mode when set */
    int stereo, pacing, udp_opts;
} cfg = {"guitar-monitor.local", "5005", 64, 2, 0, "gx_head_fx:out_", 0, 0, 0, 0, 0, NULL, 0, 70,
         "guitar-monitor-tx", NULL, 0, 1, 0};

/* ----------------------------------------------------------------- state */
static jack_client_t *client;
static jack_port_t *in_port[2];
static int sock = -1;

static int16_t *ring; /* interleaved stereo */
static _Atomic uint64_t wpos, rpos;
static sem_t wake_sem;
static _Atomic uint64_t cb_ns; /* time of last process callback */
static _Atomic unsigned long overruns, xruns, tx_packets, tx_errors, tx_wake_max_us;
static _Atomic unsigned cur_period;
static volatile sig_atomic_t running = 1;
static volatile sig_atomic_t jack_gone = 0;
static _Atomic int tx_stop;
static uint32_t stream_id;
static uint32_t dither_state = 0x12345678u; /* touched only by the callback */

/* Serial mode: one record per JACK period, written by the callback, read by the
 * sender thread (seqlock-like: the slot is checked for being overwritten). */
#define NPER 16u
static struct {
    _Atomic uint64_t w0;  /* ring position of the first frame of the period */
    _Atomic uint64_t t0;  /* period start, CLOCK_MONOTONIC ns */
    _Atomic uint64_t pns; /* period length in ns (JACK's estimate) */
    _Atomic uint32_t n;   /* frames */
} per[NPER];
static _Atomic uint64_t per_count;
static _Atomic unsigned long clk_fallbacks;

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void p16(uint8_t *p, uint16_t v) { p[0] = v & 0xff; p[1] = v >> 8; }
static void p32(uint8_t *p, uint32_t v) { p16(p, v & 0xffff); p16(p + 2, v >> 16); }
static void p64(uint8_t *p, uint64_t v) { p32(p, (uint32_t)v); p32(p + 4, (uint32_t)(v >> 32)); }
static uint32_t g32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t g64(const uint8_t *p) { return g32(p) | (uint64_t)g32(p + 4) << 32; }

static void put_header(uint8_t *p, uint8_t type)
{
    p32(p, GM_MAGIC);
    p[4] = GM_VERSION;
    p[5] = type;
    p16(p + 6, 0);
}

/* ------------------------------------------------------- JACK callbacks */
static inline uint32_t xorshift(uint32_t *s)
{
    uint32_t x = *s;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return *s = x;
}

static inline int16_t f2s16(float x, int dither)
{
    float v = x * 32767.0f;
    if (v != v) v = 0.0f; /* NaN */
    if (dither) { /* TPDF, +-1 LSB peak */
        float a = (float)(xorshift(&dither_state) >> 8) * (1.0f / 16777216.0f);
        float b = (float)(xorshift(&dither_state) >> 8) * (1.0f / 16777216.0f);
        v += a - b;
    }
    if (v > 32767.0f) v = 32767.0f;
    if (v < -32768.0f) v = -32768.0f;
    return (int16_t)(v >= 0.0f ? v + 0.5f : v - 0.5f);
}

/* Serial mode, called from the process callback: no locks, no allocation. */
static void note_period(uint64_t w, jack_nframes_t n)
{
    const uint64_t now = now_ns();
    const uint64_t nominal = (uint64_t)n * 1000000000ull / RATE;
    uint64_t t0 = 0, pns = nominal;
    jack_nframes_t cf;
    jack_time_t cu, nu;
    float pu;
    if (jack_get_cycle_times(client, &cf, &cu, &nu, &pu) == 0) {
        jack_time_t jt = jack_get_time(); /* same clock as cu: map cu to CLOCK_MONOTONIC */
        if (jt >= cu && (jt - cu) * 1000u <= nominal + 5000000u && (jt - cu) * 1000u < now) t0 = now - (jt - cu) * 1000u;
        if (nu > cu) {
            uint64_t d = (nu - cu) * 1000u;
            if (d > nominal / 2 && d < nominal * 2) pns = d;
        }
    }
    if (!t0) {
        atomic_fetch_add_explicit(&clk_fallbacks, 1, memory_order_relaxed);
        uint64_t s = (uint64_t)jack_frames_since_cycle_start(client) * 1000000000ull / RATE;
        t0 = s < now ? now - s : now;
    }
    uint64_t c = atomic_load_explicit(&per_count, memory_order_relaxed);
    unsigned i = (unsigned)(c % NPER);
    atomic_thread_fence(memory_order_release); /* readers that see the new fields also see the old count */
    atomic_store_explicit(&per[i].w0, w, memory_order_relaxed);
    atomic_store_explicit(&per[i].t0, t0, memory_order_relaxed);
    atomic_store_explicit(&per[i].pns, pns, memory_order_relaxed);
    atomic_store_explicit(&per[i].n, n, memory_order_relaxed);
    atomic_store_explicit(&per_count, c + 1, memory_order_release);
}

static int process_cb(jack_nframes_t n, void *arg)
{
    (void)arg;
    const float *l = jack_port_get_buffer(in_port[0], n);
    const float *r = jack_port_get_buffer(in_port[1], n);
    uint64_t w = atomic_load_explicit(&wpos, memory_order_relaxed);
    uint64_t rd = atomic_load_explicit(&rpos, memory_order_acquire);
    if (!l || !r || w - rd + n > RING_FRAMES) { /* sender stalled: drop whole period */
        atomic_fetch_add_explicit(&overruns, 1, memory_order_relaxed);
        return 0;
    }
    const int d = cfg.dither;
    for (jack_nframes_t i = 0; i < n; i++) {
        size_t idx = (size_t)((w + i) & RING_MASK) * 2;
        ring[idx] = f2s16(l[i], d);
        ring[idx + 1] = f2s16(r[i], d);
    }
    atomic_store_explicit(&cb_ns, now_ns(), memory_order_relaxed);
    if (cfg.serial_path) note_period(w, n);
    atomic_store_explicit(&wpos, w + n, memory_order_release);
    sem_post(&wake_sem);
    return 0;
}

static int xrun_cb(void *arg)
{
    (void)arg;
    atomic_fetch_add_explicit(&xruns, 1, memory_order_relaxed);
    return 0;
}

static int bufsize_cb(jack_nframes_t n, void *arg)
{
    (void)arg;
    atomic_store(&cur_period, n);
    return 0;
}

static void shutdown_cb(void *arg)
{
    (void)arg;
    jack_gone = 1;
    running = 0;
}

/* --------------------------------------------------------- sender thread */
static void *tx_thread(void *arg)
{
    (void)arg;
    uint8_t pkt[1500];
    int16_t hist[3][128 * 2];
    memset(hist, 0, sizeof hist);
    uint64_t n = 0; /* block counter, seq = (uint32_t)n */
    const unsigned F = cfg.frames, B = cfg.blocks;
    const size_t blk_bytes = (size_t)F * 4;

    for (;;) {
        sem_wait(&wake_sem);
        if (atomic_load(&tx_stop)) break;
        uint64_t wake = now_ns();
        int first = 1;
        for (;;) {
            uint64_t w = atomic_load_explicit(&wpos, memory_order_acquire);
            uint64_t r = atomic_load_explicit(&rpos, memory_order_relaxed);
            if (w - r < F) break;
            int16_t *cur = hist[n % 3];
            for (unsigned i = 0; i < F; i++) {
                size_t idx = (size_t)((r + i) & RING_MASK) * 2;
                cur[2 * i] = ring[idx];
                cur[2 * i + 1] = ring[idx + 1];
            }
            atomic_store_explicit(&rpos, r + F, memory_order_release);

            put_header(pkt, T_AUDIO);
            p32(pkt + 8, (uint32_t)n);
            p32(pkt + 12, stream_id);
            p16(pkt + 16, (uint16_t)F);
            pkt[18] = 2;
            pkt[19] = (uint8_t)B;
            uint8_t *o = pkt + AUDIO_FIXED_LEN;
            for (unsigned k = 0; k < B; k++) {
                /* block seq-k; before the stream start these are zeros */
                const int16_t *src = hist[(n + 3 - k) % 3];
                int have = n >= k;
                for (unsigned i = 0; i < F * 2; i++) {
                    uint16_t v = have ? (uint16_t)src[i] : 0;
                    o[2 * i] = v & 0xff;
                    o[2 * i + 1] = v >> 8;
                }
                o += blk_bytes;
            }
            ssize_t s = send(sock, pkt, (size_t)(o - pkt), MSG_DONTWAIT);
            if (s < 0) atomic_fetch_add_explicit(&tx_errors, 1, memory_order_relaxed);
            else atomic_fetch_add_explicit(&tx_packets, 1, memory_order_relaxed);
            if (first) { /* callback -> packet on the wire delay of the first block */
                uint64_t cb = atomic_load_explicit(&cb_ns, memory_order_relaxed);
                uint64_t t = now_ns();
                (void)wake;
                unsigned long us = t > cb ? (unsigned long)((t - cb) / 1000) : 0;
                unsigned long m = atomic_load_explicit(&tx_wake_max_us, memory_order_relaxed);
                while (us > m && !atomic_compare_exchange_weak(&tx_wake_max_us, &m, us)) {}
                first = 0;
            }
            n++;
        }
    }
    return NULL;
}

/* ------------------------------------------------------------ small JSON */
static int jnum(const char *json, const char *key, double *out)
{
    char pat[64];
    snprintf(pat, sizeof pat, "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) return 0;
    p += strlen(pat);
    while (*p == ' ' || *p == ':') p++;
    char *end;
    double v = strtod(p, &end);
    if (end == p) return 0;
    *out = v;
    return 1;
}

static const char *const STAT_KEYS[] = {
    "rssi", "channel", "packets", "lost_blocks", "recovered_blocks", "concealed_blocks",
    "late_blocks", "jitter_ms_p50", "jitter_ms_p99", "jitter_ms_max", "buffer_ms_target",
    "buffer_ms_min", "buffer_ms_avg", "underruns", "drift_ppm"};
#define NSTAT (sizeof STAT_KEYS / sizeof STAT_KEYS[0])

static int cmp_d(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

/* nearest-rank percentile of sorted array */
static double pct(const double *s, int n, double p)
{
    int i = (int)ceil(p * n) - 1;
    if (i < 0) i = 0;
    if (i >= n) i = n - 1;
    return s[i];
}

/* ------------------------------------------------------------- utilities */
static void usage(const char *a0)
{
    printf("Usage: %s [options]\n"
           "  --host NAME       receiver host (default %s)\n"
           "  --port N          receiver UDP port (default 5005)\n"
           "  --frames N        frames per block 16..128 (default 64)\n"
           "  --blocks N        blocks per packet 1..3 (default 2)\n"
           "  --connect[=REGEX] auto-connect output ports matching REGEX (default gx_head_fx:out_,\n"
           "                    i.e. Guitarix) to our inputs; retried every second. Off by default\n"
           "  --buffer-ms X     send CONTROL buffer_ms (receiver jitter buffer target)\n"
           "  --volume-db X     send CONTROL volume_db (-60..0)\n"
           "  --mute            send CONTROL mute=true\n"
           "  --csv FILE        append per-second statistics to FILE\n"
           "                    (--serial without --csv: automatic measurements/live/DATE_TIME.csv + .json\n"
           "                    next to the executable; GM_NO_LOG=1 turns that off)\n"
           "  --dither          TPDF dither when converting to 16 bit (default off)\n"
           "  --rt-prio N       SCHED_FIFO priority of the sender thread (default 70, 0 = off)\n"
           "  --name NAME       JACK client name (default guitar-monitor-tx)\n"
           "Serial mode (ESP32-C6 transmitter on USB, protocol v2):\n"
           "  --serial PORT     send to PORT (e.g. /dev/serial/by-id/usb-Espressif_...-if00) instead of UDP;\n"
           "                    64-frame blocks, one per frame; reconnects after unplug\n"
           "  --stereo          send both channels (default: mono mix (L+R)/2)\n"
           "  --pacing MODE     paced (default): blocks of a long JACK period evenly spaced, one every\n"
           "                    1.33 ms; burst: all blocks of a period at once\n"
           "  --buffer-ms/--volume-db/--mute are always sent in serial mode (defaults 10 ms, -20 dB, off);\n"
           "  --connect, --csv, --dither, --rt-prio and --name work as above\n",
           a0, cfg.host);
}

static void on_signal(int s) { (void)s; running = 0; }

static int send_ctl(void)
{
    char buf[HDR_LEN + 128];
    put_header((uint8_t *)buf, T_CONTROL);
    char *j = buf + HDR_LEN;
    int n = snprintf(j, 120, "{");
    int first = 1;
    if (cfg.have_buffer) { n += snprintf(j + n, 120 - n, "%s\"buffer_ms\":%.3f", first ? "" : ",", cfg.buffer_ms); first = 0; }
    if (cfg.have_volume) { n += snprintf(j + n, 120 - n, "%s\"volume_db\":%.3f", first ? "" : ",", cfg.volume_db); first = 0; }
    if (cfg.mute) { n += snprintf(j + n, 120 - n, "%s\"mute\":true", first ? "" : ","); first = 0; }
    n += snprintf(j + n, 120 - n, "}");
    return (int)send(sock, buf, HDR_LEN + n, MSG_DONTWAIT);
}

/* Connect matching output ports (e.g. Guitarix) to our inputs. Returns 1 when done. */
static int try_connect(void)
{
    const char **ports = jack_get_ports(client, cfg.connect_regex, JACK_DEFAULT_AUDIO_TYPE, JackPortIsOutput);
    if (!ports) return 0;
    const char *sel[2] = {NULL, NULL};
    int cnt = 0;
    for (int i = 0; ports[i] && cnt < 2; i++) {
        if (strncmp(ports[i], cfg.client_name, strlen(cfg.client_name)) == 0) continue;
        sel[cnt++] = ports[i];
    }
    int ok = 0;
    if (cnt >= 1) {
        const char *src_l = sel[0], *src_r = cnt > 1 ? sel[1] : sel[0];
        int e1 = jack_connect(client, src_l, jack_port_name(in_port[0]));
        int e2 = jack_connect(client, src_r, jack_port_name(in_port[1]));
        if ((e1 == 0 || e1 == EEXIST) && (e2 == 0 || e2 == EEXIST)) {
            fprintf(stderr, "connected %s -> in_L, %s -> in_R%s\n", src_l, src_r, cnt < 2 ? " (mono source)" : "");
            ok = 1;
        }
    }
    jack_free(ports);
    return ok;
}

/* ===================================================== serial (protocol v2) */
#define SER_FRAMES 64u
#define SER_FRAME_MAX (10 + 12 + SER_FRAMES * 2 * 2) /* stereo audio frame, 288 bytes */
#define MB_N 8u
#define MB_DATA 256

static uint32_t crc_tab[256];
static void crc_init(void)
{
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        crc_tab[i] = c;
    }
}
static uint32_t crc32z(const uint8_t *p, size_t n) /* same as zlib.crc32 */
{
    uint32_t c = 0xFFFFFFFFu;
    while (n--) c = crc_tab[(c ^ *p++) & 0xff] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

/* A5 5A, type, 0, u16 length, payload (already at out + 6), CRC-32 over type..payload */
static size_t ser_frame(uint8_t *out, uint8_t type, size_t len)
{
    out[0] = 0xA5; out[1] = 0x5A; out[2] = type; out[3] = 0;
    p16(out + 4, (uint16_t)len);
    p32(out + 6 + len, crc32z(out + 2, 4 + len));
    return 10 + len;
}

/* link state shared by the main thread (owner of the fd) and the sender thread (only writer) */
static _Atomic int link_fd = -1;
static _Atomic int tx_busy;        /* sender is inside write(): the fd must not be closed */
static _Atomic int link_streaming; /* transmitter answered and got CONTROL: audio may flow */
static _Atomic unsigned link_gen;  /* +1 per (re)connect */
static _Atomic int link_err;       /* errno of a failed write, picked up by the main thread */
static _Atomic unsigned long s_sent, s_stale, s_full, s_discard, s_late_max_us, s_gap_max_us;
static _Atomic unsigned long s_gap_min_us = ~0ul;

/* mailbox main -> sender for PING and CONTROL (single producer, single consumer) */
static struct { uint8_t type; uint16_t len; uint8_t data[MB_DATA]; } mbox[MB_N];
static _Atomic unsigned mb_head, mb_tail;

static int mb_put(uint8_t type, const void *data, size_t len)
{
    unsigned h = atomic_load_explicit(&mb_head, memory_order_relaxed);
    if (h - atomic_load_explicit(&mb_tail, memory_order_acquire) >= MB_N || len > MB_DATA) return -1;
    mbox[h % MB_N].type = type;
    mbox[h % MB_N].len = (uint16_t)len;
    memcpy(mbox[h % MB_N].data, data, len);
    atomic_store_explicit(&mb_head, h + 1, memory_order_release);
    sem_post(&wake_sem);
    return 0;
}

static void max_store(_Atomic unsigned long *a, unsigned long v)
{
    unsigned long m = atomic_load_explicit(a, memory_order_relaxed);
    while (v > m && !atomic_compare_exchange_weak(a, &m, v)) {}
}
static void min_store(_Atomic unsigned long *a, unsigned long v)
{
    unsigned long m = atomic_load_explicit(a, memory_order_relaxed);
    while (v < m && !atomic_compare_exchange_weak(a, &m, v)) {}
}

/* Sender thread only. Writes one whole frame without blocking. A frame cut by a
 * short write is completed first, before anything else goes out. Returns 1 when
 * written, 0 when dropped (port full), -1 when the link is down. */
static uint8_t pend[SER_FRAME_MAX + MB_DATA];
static size_t pend_off, pend_len;
static unsigned pend_gen;

static int ser_write(const uint8_t *b, size_t n)
{
    int ret = 1;
    atomic_store(&tx_busy, 1); /* seq_cst: pairs with the exchange in ser_close() */
    int fd = atomic_load(&link_fd);
    unsigned g = atomic_load(&link_gen);
    if (g != pend_gen) { pend_gen = g; pend_len = 0; } /* remainder belonged to the old connection */
    if (fd < 0) { ret = -1; goto out; }
    while (pend_len) {
        ssize_t k = write(fd, pend + pend_off, pend_len);
        if (k > 0) { pend_off += (size_t)k; pend_len -= (size_t)k; continue; }
        if (k < 0 && errno == EINTR) continue;
        if (k < 0 && errno != EAGAIN) { atomic_store(&link_err, errno); ret = -1; goto out; }
        ret = 0; /* still clogged: drop the new frame */
        goto out;
    }
    for (;;) {
        ssize_t k = write(fd, b, n);
        if (k == (ssize_t)n) break;
        if (k >= 0) { /* short write: keep the rest, frames must stay whole */
            memcpy(pend, b + k, n - (size_t)k);
            pend_off = 0;
            pend_len = n - (size_t)k;
            break;
        }
        if (errno == EINTR) continue;
        if (errno == EAGAIN) ret = 0;
        else { atomic_store(&link_err, errno); ret = -1; }
        break;
    }
out:
    atomic_store(&tx_busy, 0);
    return ret;
}

/* Due time of the block that ends at ring position e: the blocks of a period are
 * spread evenly over the period, the first one is due at the period start.
 * Returns 0 if the period is no longer known (the block is old). */
static uint64_t block_due(uint64_t e)
{
    uint64_t c = atomic_load_explicit(&per_count, memory_order_acquire);
    for (uint64_t idx = c; idx-- > 0 && c - idx < NPER;) {
        unsigned i = (unsigned)(idx % NPER);
        uint64_t w0 = atomic_load_explicit(&per[i].w0, memory_order_relaxed);
        uint64_t t0 = atomic_load_explicit(&per[i].t0, memory_order_relaxed);
        uint64_t pns = atomic_load_explicit(&per[i].pns, memory_order_relaxed);
        uint32_t n = atomic_load_explicit(&per[i].n, memory_order_relaxed);
        atomic_thread_fence(memory_order_acquire);
        if (atomic_load_explicit(&per_count, memory_order_relaxed) - idx >= NPER) return 0; /* overwritten */
        if (e <= w0) continue;
        if (e > w0 + n || !n) return 0;
        int64_t off = (int64_t)(e - w0) - (int64_t)SER_FRAMES; /* < 0: block began in an earlier period */
        return (uint64_t)((int64_t)t0 + off * (int64_t)pns / (int64_t)n);
    }
    return 0;
}

static uint32_t new_stream_id(void)
{
    uint32_t v = 0;
    if (getrandom(&v, sizeof v, GRND_NONBLOCK) != sizeof v) v = (uint32_t)(now_ns() * 2654435761u);
    return v ? v : 1;
}

static void *serial_thread(void *arg)
{
    (void)arg;
    const unsigned ch = cfg.stereo ? 2 : 1;
    const size_t plen = 12 + (size_t)SER_FRAMES * 2 * ch;
    double st_ms = cfg.buffer_ms > 5.0 ? cfg.buffer_ms : 5.0; /* older blocks cannot be played in time */
    const uint64_t stale_ns = (uint64_t)(st_ms * 1e6);
    uint8_t fr[SER_FRAME_MAX + MB_DATA];
    unsigned gen = atomic_load(&link_gen);
    uint32_t seq = 0, sid = new_stream_id();
    uint64_t last_tx = 0;

    for (;;) {
        if (atomic_load(&tx_stop)) break;
        unsigned g = atomic_load(&link_gen);
        if (g != gen) { gen = g; seq = 0; sid = new_stream_id(); last_tx = 0; } /* new connection: new stream */

        /* PING / CONTROL from the main thread */
        unsigned t = atomic_load_explicit(&mb_tail, memory_order_relaxed);
        while (t != atomic_load_explicit(&mb_head, memory_order_acquire)) {
            size_t len = mbox[t % MB_N].len;
            memcpy(fr + 6, mbox[t % MB_N].data, len);
            if (mbox[t % MB_N].type == T_PING && len == 12) p64(fr + 10, now_ns()); /* stamp at sending */
            uint8_t type = mbox[t % MB_N].type;
            atomic_store_explicit(&mb_tail, ++t, memory_order_release);
            ser_write(fr, ser_frame(fr, type, len));
        }

        uint64_t w = atomic_load_explicit(&wpos, memory_order_acquire);
        uint64_t r = atomic_load_explicit(&rpos, memory_order_relaxed);
        if (w - r < SER_FRAMES) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += 100000000;
            if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
            sem_timedwait(&wake_sem, &ts);
            continue;
        }
        if (!atomic_load(&link_streaming)) { /* no link: throw the audio away, never queue it */
            uint64_t k = (w - r) / SER_FRAMES;
            atomic_store_explicit(&rpos, r + k * SER_FRAMES, memory_order_release);
            atomic_fetch_add_explicit(&s_discard, k, memory_order_relaxed);
            continue;
        }
        const uint64_t e = r + SER_FRAMES;
        uint64_t due = block_due(e);
        uint64_t now = now_ns();
        if (due > now + 100000000ull) due = now; /* implausible clock mapping: do not wait for it */
        if (due + stale_ns < now) { /* too old: skip it, the gap in seq tells the transmitter */
            atomic_store_explicit(&rpos, e, memory_order_release);
            atomic_fetch_add_explicit(&s_stale, 1, memory_order_relaxed);
            seq++;
            continue;
        }
        if (cfg.pacing && due > now + 20000) { /* not due yet: wait, then look again */
            struct timespec ts = {(time_t)(due / 1000000000ull), (long)(due % 1000000000ull)};
            clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
            continue;
        }

        uint8_t *p = fr + 6;
        p32(p, seq);
        p32(p + 4, sid);
        p[8] = (uint8_t)SER_FRAMES;
        p[9] = (uint8_t)ch;
        p16(p + 10, 0);
        uint8_t *o = p + 12;
        for (unsigned i = 0; i < SER_FRAMES; i++) {
            size_t idx = (size_t)((r + i) & RING_MASK) * 2;
            int l = ring[idx], rr = ring[idx + 1];
            if (ch == 2) { p16(o, (uint16_t)l); p16(o + 2, (uint16_t)rr); o += 4; }
            else { p16(o, (uint16_t)(int16_t)((l + rr) >> 1)); o += 2; } /* as play_serial.py: (L+R)>>1 */
        }
        atomic_store_explicit(&rpos, e, memory_order_release);
        int res = ser_write(fr, ser_frame(fr, T_AUDIO, plen));
        now = now_ns();
        if (res > 0) {
            atomic_fetch_add_explicit(&s_sent, 1, memory_order_relaxed);
            if (now > due) max_store(&s_late_max_us, (unsigned long)((now - due) / 1000));
            if (last_tx) {
                unsigned long gap = (unsigned long)((now - last_tx) / 1000);
                max_store(&s_gap_max_us, gap);
                min_store(&s_gap_min_us, gap);
            }
            last_tx = now;
        } else if (res == 0) {
            atomic_fetch_add_explicit(&s_full, 1, memory_order_relaxed);
        }
        seq++;
    }
    return NULL;
}

/* ---- tiny JSON reader for the STATS object (no allocation, no recursion limits needed) */
static const char *jskip_str(const char *p, const char *e) /* p at opening quote -> after closing quote */
{
    for (p++; p < e; p++) {
        if (*p == '\\') { p++; continue; }
        if (*p == '"') return p + 1;
    }
    return e;
}

static const char *jvalue_end(const char *p, const char *e)
{
    if (p >= e) return e;
    if (*p == '"') return jskip_str(p, e);
    if (*p == '{' || *p == '[') {
        int d = 0;
        while (p < e) {
            if (*p == '"') { p = jskip_str(p, e); continue; }
            if (*p == '{' || *p == '[') d++;
            else if ((*p == '}' || *p == ']') && --d == 0) return p + 1;
            p++;
        }
        return e;
    }
    while (p < e && *p != ',' && *p != '}' && *p != ']' && *p != ' ' && *p != '\n' && *p != '\r' && *p != '\t') p++;
    return p;
}

/* Value of "key" directly inside the object [s, e); sets *ve. NULL if absent. */
static const char *jget(const char *s, const char *e, const char *key, const char **ve)
{
    const size_t kl = strlen(key);
    int d = 0;
    for (const char *p = s; p < e;) {
        if (*p == '"') {
            const char *q = jskip_str(p, e);
            if (d == 1) {
                const char *c = q;
                while (c < e && (*c == ' ' || *c == '\t' || *c == '\n' || *c == '\r')) c++;
                if (c < e && *c == ':') {
                    if ((size_t)(q - p) == kl + 2 && memcmp(p + 1, key, kl) == 0) {
                        c++;
                        while (c < e && (*c == ' ' || *c == '\t' || *c == '\n' || *c == '\r')) c++;
                        *ve = jvalue_end(c, e);
                        return c;
                    }
                    p = jvalue_end(c + 1 + strspn(c + 1, " \t\r\n"), e); /* skip the value */
                    continue;
                }
            }
            p = q;
            continue;
        }
        if (*p == '{' || *p == '[') d++;
        else if (*p == '}' || *p == ']') d--;
        p++;
    }
    return NULL;
}

/* Token text of obj.key as printed by Python (strings without quotes); "?" if absent. */
static const char *jtok(const char *s, const char *e, const char *key, char *buf, size_t bl)
{
    const char *ve, *v = s ? jget(s, e, key, &ve) : NULL;
    if (!v) { snprintf(buf, bl, "?"); return buf; }
    if (*v == '"' && ve - v >= 2) { v++; ve--; }
    if (*v == 't' && ve - v == 4) { snprintf(buf, bl, "True"); return buf; }   /* Python's spelling */
    if (*v == 'f' && ve - v == 5) { snprintf(buf, bl, "False"); return buf; }
    if (*v == 'n' && ve - v == 4) { snprintf(buf, bl, "None"); return buf; }
    snprintf(buf, bl, "%.*s", (int)(ve - v), v);
    return buf;
}

static const char *const TX_KEYS[] = {
    "channel", "uptime_s", "reset_reason", "blocks", "serial_crc_errors", "serial_garbage_bytes",
    "serial_bad_frames", "serial_gaps", "serial_duplicates", "drops", "packets", "ack_failures", "send_errors",
    "callback_timeouts", "control_lost", "acks_over_5ms", "rssi", "queue_max", "ack_ms_avg", "ack_ms_max"};
#define NTX (sizeof TX_KEYS / sizeof TX_KEYS[0])

static FILE *ser_csv;
static uint64_t ser_t0;
static int g_argc;
static char **g_argv;

static double epoch_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void json_str(FILE *f, const char *s)
{
    fputc('"', f);
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') fprintf(f, "\\%c", c);
        else if (c < 0x20) fprintf(f, "\\u%04x", c);
        else fputc(c, f);
    }
    fputc('"', f);
}

/* Automatic live log: <exe dir>/measurements/live/YYYY-MM-DD_HHMMSS.{csv,json}. Called once from the main
 * thread after JACK is up; any failure is one warning and the audio goes on without a CSV. */
static FILE *auto_log_open(double start_epoch, unsigned rate, unsigned period)
{
    const char *off = getenv("GM_NO_LOG");
    if (off && *off && strcmp(off, "0")) return NULL;
    char exe[4096], dir[4352], base[4480], path[4600];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n <= 0) { fprintf(stderr, "warning: live log disabled: cannot find the executable (%s)\n", strerror(errno)); return NULL; }
    exe[n] = 0;
    char *sl = strrchr(exe, '/');
    if (sl) *sl = 0;
    snprintf(dir, sizeof dir, "%s/measurements", exe);
    if (mkdir(dir, 0775) && errno != EEXIST) goto fail;
    snprintf(dir, sizeof dir, "%s/measurements/live", exe);
    if (mkdir(dir, 0775) && errno != EEXIST) goto fail;
    time_t tt = (time_t)start_epoch;
    struct tm tm;
    localtime_r(&tt, &tm);
    char stamp[32];
    strftime(stamp, sizeof stamp, "%Y-%m-%d_%H%M%S", &tm);
    snprintf(base, sizeof base, "%s/%s", dir, stamp);
    snprintf(path, sizeof path, "%s.csv", base);
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0664);
    if (fd < 0) goto fail;
    FILE *f = fdopen(fd, "w");
    if (!f) { close(fd); goto fail; }
    char jpath[4600];
    snprintf(jpath, sizeof jpath, "%s.json", base);
    FILE *j = fopen(jpath, "w");
    if (j) {
        fprintf(j, "{\n  \"start_epoch\": %.3f,\n  \"args\": [", start_epoch);
        for (int i = 0; i < g_argc; i++) { fputs(i ? ", " : "", j); json_str(j, g_argv[i]); }
        fprintf(j, "],\n  \"jack_sample_rate\": %u,\n  \"jack_period\": %u\n}\n", rate, period);
        if (fclose(j)) fprintf(stderr, "warning: cannot write %s (%s)\n", jpath, strerror(errno));
    } else fprintf(stderr, "warning: cannot write %s (%s)\n", jpath, strerror(errno));
    printf("live log: %s\n", path);
    fflush(stdout);
    return f;
fail:
    fprintf(stderr, "warning: live log disabled: cannot create %s (%s)\n", dir, strerror(errno));
    return NULL;
}

/* Prints the STATS of the transmitter like tools/play_serial.py, plus one line of sender counters.
 * Returns 1 if the receiver part is present, 0 if it is null/absent. */
static double rx_buffer_ms = -1; /* buffer that the receiver reports, -1 = unknown */

static int show_stats(const char *js, size_t n, double rtt_max)
{
    const char *e = js + n, *txe, *rxe;
    const char *tx = jget(js, e, "tx", &txe);
    const char *rx = jget(js, e, "rx", &rxe);
    if (tx && *tx != '{') tx = NULL;
    if (rx && *rx != '{') rx = NULL;
    char b[24][48];
    const char *bt = rx ? jtok(rx, rxe, "buffer_ms_target", b[0], 48) : "?";
    rx_buffer_ms = *bt >= '0' && *bt <= '9' ? atof(bt) : -1;
    unsigned long late = atomic_exchange(&s_late_max_us, 0);
    unsigned long gmax = atomic_exchange(&s_gap_max_us, 0), gmin = atomic_exchange(&s_gap_min_us, ~0ul);
    unsigned long sent = atomic_load(&s_sent), stale = atomic_load(&s_stale), full = atomic_load(&s_full);
    unsigned long xr = atomic_load(&xruns), ovr = atomic_load(&overruns);
    unsigned per_n = atomic_load(&cur_period);

    printf("tx ch %s blocks %s | serial crc %s gaps %s | queue %s drops %s no-ack %s | ack %s/%s ms | "
           "usb rtt %.1f ms, PC late %.1f ms (max)\n",
           jtok(tx, txe, "channel", b[0], 48), jtok(tx, txe, "blocks", b[1], 48),
           jtok(tx, txe, "serial_crc_errors", b[2], 48), jtok(tx, txe, "serial_gaps", b[3], 48),
           jtok(tx, txe, "queue_max", b[4], 48), jtok(tx, txe, "drops", b[5], 48),
           jtok(tx, txe, "ack_failures", b[6], 48), jtok(tx, txe, "ack_ms_avg", b[7], 48),
           jtok(tx, txe, "ack_ms_max", b[8], 48), rtt_max, late / 1000.0);
    if (!rx) printf("rx no answer from the receiver\n");
    else {
        int muted = strcmp(jtok(rx, rxe, "mute", b[20], 48), "True") == 0;
        printf("rx %s rssi %s | lost %s rec %s conc %s late %s undr %s | jitter %s/%s/%s | buffer %s/%s of "
               "%s ms | drift %s ppm | %s dB%s\n",
               jtok(rx, rxe, "state", b[0], 48), jtok(rx, rxe, "rssi", b[1], 48),
               jtok(rx, rxe, "lost_blocks", b[2], 48), jtok(rx, rxe, "recovered_blocks", b[3], 48),
               jtok(rx, rxe, "concealed_blocks", b[4], 48), jtok(rx, rxe, "late_blocks", b[5], 48),
               jtok(rx, rxe, "underruns", b[6], 48), jtok(rx, rxe, "jitter_ms_p50", b[7], 48),
               jtok(rx, rxe, "jitter_ms_p99", b[8], 48), jtok(rx, rxe, "jitter_ms_max", b[9], 48),
               jtok(rx, rxe, "buffer_ms_min", b[10], 48), jtok(rx, rxe, "buffer_ms_avg", b[11], 48),
               jtok(rx, rxe, "buffer_ms_target", b[12], 48), jtok(rx, rxe, "drift_ppm", b[13], 48),
               jtok(rx, rxe, "volume_db", b[14], 48), muted ? " MUTED" : "");
    }
    printf("pc sent %lu stale %lu full %lu | period %u %s | gap %.2f/%.2f ms | xrun %lu ovr %lu\n", sent, stale, full,
           per_n, cfg.pacing ? "paced" : "burst", gmin == ~0ul ? 0.0 : gmin / 1000.0, gmax / 1000.0, xr, ovr);
    fflush(stdout);

    if (ser_csv) {
        fprintf(ser_csv, "%.2f,%.1f,%lu,%lu,%lu,%lu,%.3f,%.3f,%.3f,%.3f,%u,%lu,%lu", epoch_now(), (now_ns() - ser_t0) / 1e9, sent, stale,
                full, atomic_load(&s_discard), late / 1000.0, gmin == ~0ul ? 0.0 : gmin / 1000.0, gmax / 1000.0, rtt_max,
                per_n, xr, ovr);
        for (unsigned i = 0; i < NTX; i++) {
            const char *t = jtok(tx, txe, TX_KEYS[i], b[0], 48);
            fprintf(ser_csv, ",%s", strcmp(t, "?") && strcmp(t, "None") ? t : "");
        }
        const char *t = jtok(js, e, "rx_age_ms", b[0], 48);
        fprintf(ser_csv, ",%s", strcmp(t, "?") && strcmp(t, "None") ? t : "");
        for (unsigned i = 0; i < NSTAT; i++) {
            t = jtok(rx, rxe, STAT_KEYS[i], b[0], 48);
            fprintf(ser_csv, ",%s", rx && strcmp(t, "?") && strcmp(t, "None") ? t : "");
        }
        fprintf(ser_csv, "\n");
        fflush(ser_csv);
    }
    return rx != NULL;
}

/* Opens the port without resetting the board: raw 8N1, no flow control, DTR and RTS
 * both asserted (the open itself raises both at once; B0 is never set, it would drop DTR). */
static int ser_open(const char *path, char *err, size_t el)
{
    int fd = open(path, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) { snprintf(err, el, "%s", strerror(errno)); return -1; }
    if (flock(fd, LOCK_EX | LOCK_NB) < 0) {
        snprintf(err, el, "in use by another program (locked)");
        close(fd);
        return -1;
    }
    struct termios t;
    if (tcgetattr(fd, &t) < 0) { snprintf(err, el, "not a serial port: %s", strerror(errno)); close(fd); return -1; }
    cfmakeraw(&t);
    t.c_cflag |= CLOCAL | CREAD;
    t.c_cflag &= ~(tcflag_t)CRTSCTS;
    t.c_iflag &= ~(tcflag_t)(IXON | IXOFF | IXANY);
    t.c_cc[VMIN] = 0;
    t.c_cc[VTIME] = 0;
    cfsetispeed(&t, B115200); /* the rate has no meaning on USB */
    cfsetospeed(&t, B115200);
    if (tcsetattr(fd, TCSANOW, &t) < 0) { snprintf(err, el, "tcsetattr: %s", strerror(errno)); close(fd); return -1; }
    int bits = TIOCM_DTR | TIOCM_RTS;
    if (ioctl(fd, TIOCMBIS, &bits) < 0) {
        static int noted;
        if (errno != ENOTTY && errno != EINVAL) { snprintf(err, el, "TIOCMBIS: %s", strerror(errno)); close(fd); return -1; }
        if (!noted++) fprintf(stderr, "serial: note: no modem lines on %s (pseudo-terminal?)\n", path);
    }
    tcflush(fd, TCIFLUSH); /* whatever was received before is old */
    return fd;
}

static void ser_close(int fd)
{
    atomic_store(&link_streaming, 0);
    atomic_exchange(&link_fd, -1); /* seq_cst: after this the sender cannot pick up fd any more ... */
    while (atomic_load(&tx_busy)) { /* ... and here it leaves a write() that already had it */
        struct timespec ts = {0, 50000};
        nanosleep(&ts, NULL);
    }
    close(fd);
}

static void ser_send_control(void)
{
    char j[MB_DATA];
    int n = snprintf(j, sizeof j, "{\"buffer_ms\": %.2f, \"volume_db\": %.2f, \"mute\": %s}", cfg.buffer_ms,
                     cfg.volume_db, cfg.mute ? "true" : "false");
    if (mb_put(T_CONTROL, j, (size_t)n) == 0) fprintf(stderr, "serial: CONTROL %s\n", j);
}

static void serial_loop(void)
{
    const uint64_t S = 1000000000ull;
    int fd = -1, alive = 0, rx_present = -1, warned_noanswer = 0;
    uint8_t rb[8192];
    size_t rl = 0;
    uint64_t now = now_ns(), next_open = now, next_ping = now, conn_t = 0, last_stats = 0, next_nostats = 0;
    uint64_t next_conn = now, next_fix = now;
    int connected = !cfg.connect_ports;
    uint32_t ping_id = 0;
    double rtt_max = 0;
    char lasterr[160] = "";
    unsigned shown_period = atomic_load(&cur_period);
    ser_t0 = now;

#define DISCONNECT(...) do { \
        ser_close(fd); fd = -1; alive = 0; rl = 0; rx_present = -1; \
        fprintf(stderr, "serial: lost %s (", cfg.serial_path); fprintf(stderr, __VA_ARGS__); \
        fprintf(stderr, "); audio is dropped until it is back\n"); \
        snprintf(lasterr, sizeof lasterr, "lost"); next_open = now_ns() + S / 2; } while (0)

    while (running) {
        now = now_ns();
        uint64_t nxt = now + S / 4;
        if (fd < 0 && next_open < nxt) nxt = next_open;
        if (fd >= 0 && next_ping < nxt) nxt = next_ping;
        if (!connected && next_conn < nxt) nxt = next_conn;
        struct timespec to = {0, 0};
        if (nxt > now) { to.tv_sec = (time_t)((nxt - now) / S); to.tv_nsec = (long)((nxt - now) % S); }
        struct pollfd pfd = {fd, POLLIN, 0};
        ppoll(&pfd, fd >= 0 ? 1 : 0, &to, NULL);
        if (!running) break;

        if (fd >= 0) {
            int gone = 0;
            for (;;) {
                if (rl == sizeof rb) { memmove(rb, rb + 4096, rl - 4096); rl -= 4096; } /* only garbage gets this long */
                ssize_t k = read(fd, rb + rl, sizeof rb - rl);
                if (k > 0) { rl += (size_t)k; continue; }
                if (k == 0) { if (pfd.revents & (POLLHUP | POLLERR)) gone = EIO; break; }
                if (errno == EINTR) continue;
                if (errno != EAGAIN) gone = errno;
                break;
            }
            /* frames from the transmitter; anything else (boot text, garbage) is skipped */
            size_t i = 0;
            while (rl - i >= 6) {
                if (rb[i] != 0xA5 || rb[i + 1] != 0x5A) { i++; continue; }
                unsigned type = rb[i + 2], zero = rb[i + 3], len = rb[i + 4] | rb[i + 5] << 8;
                if (zero || len > 3000 || (type != T_PONG && type != T_STATS)) { i++; continue; }
                if (rl - i < len + 10u) break;
                if (crc32z(rb + i + 2, 4 + len) != g32(rb + i + 6 + len)) { i++; continue; }
                const uint8_t *p = rb + i + 6;
                uint64_t t = now_ns();
                if (type == T_PONG && len == 12) {
                    uint64_t sent = g64(p + 4);
                    double rtt = t >= sent ? (double)(t - sent) / 1e6 : 0;
                    if (rtt > rtt_max) rtt_max = rtt;
                    if (!alive) {
                        alive = 1;
                        fprintf(stderr, "serial: transmitter answers (usb rtt %.1f ms)%s\n", rtt,
                                warned_noanswer ? " at last" : "");
                        ser_send_control();
                        atomic_store(&link_streaming, 1);
                        last_stats = t;
                    }
                } else if (type == T_STATS) {
                    int rxp = show_stats((const char *)p, len, rtt_max);
                    rtt_max = 0;
                    last_stats = t;
                    if (rxp && rx_present == 0 && alive) {
                        fprintf(stderr, "serial: receiver is back, sending the settings again\n");
                        ser_send_control();
                        next_fix = t + 3 * S;
                    } else if (rxp && alive && rx_buffer_ms > 0 && fabs(rx_buffer_ms - cfg.buffer_ms) > 0.1 && t >= next_fix) {
                        /* a quick restart of the receiver is not visible above, and one CONTROL can be lost */
                        fprintf(stderr, "serial: receiver uses a %.2f ms buffer, sending the settings again\n", rx_buffer_ms);
                        ser_send_control();
                        next_fix = t + 3 * S;
                    }
                    rx_present = rxp;
                }
                i += len + 10u;
            }
            if (i) { memmove(rb, rb + i, rl - i); rl -= i; }
            if (!gone && (pfd.revents & (POLLHUP | POLLERR | POLLNVAL))) gone = EIO;
            int we = atomic_exchange(&link_err, 0);
            if (!gone && we) gone = we;
            if (gone) DISCONNECT("%s", strerror(gone));
        }

        now = now_ns();
        if (fd < 0 && now >= next_open) {
            char err[128];
            int nfd = ser_open(cfg.serial_path, err, sizeof err);
            if (nfd >= 0) {
                fd = nfd;
                atomic_fetch_add(&link_gen, 1); /* before publishing the fd: the sender resets its stream */
                atomic_exchange(&link_err, 0);
                atomic_store(&link_fd, fd);
                conn_t = now;
                warned_noanswer = 0;
                next_ping = now;
                lasterr[0] = 0;
                fprintf(stderr, "serial: opened %s\n", cfg.serial_path);
            } else {
                if (strcmp(err, lasterr)) fprintf(stderr, "serial: waiting for %s (%s)\n", cfg.serial_path, err);
                snprintf(lasterr, sizeof lasterr, "%s", err);
                next_open = now + S / 2;
            }
        }
        if (fd >= 0 && now >= next_ping) {
            uint8_t pg[12];
            p32(pg, ping_id++);
            p64(pg + 4, now); /* the sender thread stamps it again when it writes */
            mb_put(T_PING, pg, sizeof pg);
            next_ping = now + (alive ? S / 4 : S / 10);
        }
        if (fd >= 0 && !alive && !warned_noanswer && now - conn_t > 8 * S) {
            fprintf(stderr, "serial: no answer from the transmitter for 8 s (wrong port or firmware?); still trying\n");
            warned_noanswer = 1;
        }
        if (fd >= 0 && alive && now - last_stats > 3 * S && now >= next_nostats) {
            fprintf(stderr, "serial: no STATS from the transmitter for %.0f s\n", (double)(now - last_stats) / S);
            next_nostats = now + 5 * S;
        }
        if (!connected && now >= next_conn) {
            connected = try_connect();
            next_conn = now + S;
        }
        unsigned cp = atomic_load(&cur_period);
        if (cp != shown_period) {
            fprintf(stderr, "note: JACK period changed to %u frames (%.2f ms)\n", cp, 1000.0 * cp / RATE);
            shown_period = cp;
        }
    }
#undef DISCONNECT
    if (fd >= 0) ser_close(fd);
}

/* ------------------------------------------------------------------ main */
int main(int argc, char **argv)
{
    g_argc = argc;
    g_argv = argv;
    static const struct option opts[] = {
        {"host", 1, 0, 'H'}, {"port", 1, 0, 'p'}, {"frames", 1, 0, 'f'}, {"blocks", 1, 0, 'b'},
        {"connect", 2, 0, 'c'}, {"buffer-ms", 1, 0, 'B'}, {"volume-db", 1, 0, 'V'},
        {"mute", 0, 0, 'm'}, {"csv", 1, 0, 'C'}, {"dither", 0, 0, 'd'}, {"rt-prio", 1, 0, 'r'},
        {"name", 1, 0, 'n'}, {"serial", 1, 0, 'S'}, {"stereo", 0, 0, 's'}, {"pacing", 1, 0, 'P'},
        {"help", 0, 0, 'h'}, {0, 0, 0, 0}};
    int c;
    while ((c = getopt_long(argc, argv, "h", opts, NULL)) != -1) {
        switch (c) {
        case 'H': cfg.host = optarg; cfg.udp_opts = 1; break;
        case 'p': cfg.port = optarg; cfg.udp_opts = 1; break;
        case 'f': cfg.frames = (unsigned)atoi(optarg); cfg.udp_opts = 1; break;
        case 'b': cfg.blocks = (unsigned)atoi(optarg); cfg.udp_opts = 1; break;
        case 'S': cfg.serial_path = optarg; break;
        case 's': cfg.stereo = 1; break;
        case 'P':
            if (!strcmp(optarg, "paced")) cfg.pacing = 1;
            else if (!strcmp(optarg, "burst")) cfg.pacing = 0;
            else { fprintf(stderr, "error: --pacing must be paced or burst\n"); return 2; }
            break;
        case 'c': cfg.connect_ports = 1; if (optarg) cfg.connect_regex = optarg; break;
        case 'B': cfg.have_buffer = 1; cfg.buffer_ms = atof(optarg); break;
        case 'V': cfg.have_volume = 1; cfg.volume_db = atof(optarg); break;
        case 'm': cfg.mute = 1; break;
        case 'C': cfg.csv_path = optarg; break;
        case 'd': cfg.dither = 1; break;
        case 'r': cfg.rt_prio = atoi(optarg); break;
        case 'n': cfg.client_name = optarg; break;
        default: usage(argv[0]); return c == 'h' ? 0 : 2;
        }
    }
    if (optind < argc) { fprintf(stderr, "error: unexpected argument '%s'\n", argv[optind]); return 2; }
    if (cfg.rt_prio < 0 || cfg.rt_prio > 99) { fprintf(stderr, "error: --rt-prio must be 0..99\n"); return 2; }
    unsigned payload = 0;
    if (cfg.serial_path) {
        if (cfg.udp_opts) { fprintf(stderr, "error: --host, --port, --frames and --blocks are for UDP; --serial always sends 64-frame blocks, one per frame\n"); return 2; }
        if (!cfg.have_buffer) cfg.buffer_ms = 10.0;
        if (!cfg.have_volume) cfg.volume_db = -20.0;
        if (!(cfg.buffer_ms >= 2.0 && cfg.buffer_ms <= 60.0)) { fprintf(stderr, "error: --buffer-ms must be 2..60\n"); return 2; }
        if (!(cfg.volume_db >= -60.0 && cfg.volume_db <= 0.0)) { fprintf(stderr, "error: --volume-db must be -60..0\n"); return 2; }
        crc_init();
        fprintf(stderr, "serial: %s, protocol v2, 64 frames per block, %s, pacing %s, buffer %.1f ms, volume %.1f dB%s\n",
                cfg.serial_path, cfg.stereo ? "stereo" : "mono mix", cfg.pacing ? "paced" : "burst", cfg.buffer_ms,
                cfg.volume_db, cfg.mute ? ", MUTE" : "");
        goto jack_setup;
    }
    if (cfg.stereo || !cfg.pacing) { fprintf(stderr, "error: --stereo and --pacing need --serial\n"); return 2; }
    if (cfg.frames < 16 || cfg.frames > 128) { fprintf(stderr, "error: --frames must be 16..128\n"); return 2; }
    if (cfg.blocks < 1 || cfg.blocks > 3) { fprintf(stderr, "error: --blocks must be 1..3\n"); return 2; }
    payload = AUDIO_FIXED_LEN + cfg.blocks * cfg.frames * 4;
    if (payload > MAX_PAYLOAD) {
        fprintf(stderr, "error: frames=%u blocks=%u gives a %u byte payload (> %d); lower --frames or --blocks\n",
                cfg.frames, cfg.blocks, payload, MAX_PAYLOAD);
        return 2;
    }
    if (cfg.have_volume && (cfg.volume_db < -60.0 || cfg.volume_db > 0.0)) { fprintf(stderr, "error: --volume-db must be -60..0\n"); return 2; }
    if (cfg.have_buffer && (cfg.buffer_ms <= 0.0 || cfg.buffer_ms > 1000.0)) { fprintf(stderr, "error: --buffer-ms must be 0..1000\n"); return 2; }

    /* --- resolve + socket ------------------------------------------------ */
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_DGRAM}, *res = NULL;
    int gai = getaddrinfo(cfg.host, cfg.port, &hints, &res);
    if (gai != 0 || !res) {
        fprintf(stderr, "error: cannot resolve '%s': %s\n"
                        "       (.local names need mDNS/nss-mdns; try --host <IP address>)\n",
                cfg.host, gai_strerror(gai));
        return 1;
    }
    sock = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK, 0);
    if (sock < 0) { perror("socket"); return 1; }
    int tos = 46 << 2; /* DSCP EF */
    int prio = 6;
    if (setsockopt(sock, IPPROTO_IP, IP_TOS, &tos, sizeof tos) < 0) perror("warning: IP_TOS");
    if (setsockopt(sock, SOL_SOCKET, SO_PRIORITY, &prio, sizeof prio) < 0) perror("warning: SO_PRIORITY");
    if (connect(sock, res->ai_addr, res->ai_addrlen) < 0) { perror("connect"); return 1; }
    {
        int t2 = -1, p2 = -1;
        socklen_t l = sizeof t2;
        getsockopt(sock, IPPROTO_IP, IP_TOS, &t2, &l);
        l = sizeof p2;
        getsockopt(sock, SOL_SOCKET, SO_PRIORITY, &p2, &l);
        char ip[64];
        inet_ntop(AF_INET, &((struct sockaddr_in *)res->ai_addr)->sin_addr, ip, sizeof ip);
        fprintf(stderr, "sending to %s (%s):%s  IP_TOS=0x%02x (DSCP %d)  SO_PRIORITY=%d  frames=%u blocks=%u payload=%u B\n",
                cfg.host, ip, cfg.port, t2, t2 >> 2, p2, cfg.frames, cfg.blocks, payload);
    }
    freeaddrinfo(res);

    /* --- JACK ------------------------------------------------------------ */
jack_setup:;
    jack_status_t st;
    client = jack_client_open(cfg.client_name, JackNoStartServer, &st);
    if (!client) {
        fprintf(stderr, "error: cannot connect to a JACK server (status 0x%x). Start JACK, or run via 'pw-jack'.\n", st);
        return 1;
    }
    jack_nframes_t rate = jack_get_sample_rate(client);
    if (rate != RATE) {
        fprintf(stderr, "error: JACK sample rate is %u Hz; the protocol requires %d Hz. "
                        "Set the audio server to %d Hz and start again.\n", rate, RATE, RATE);
        jack_client_close(client);
        return 2;
    }
    atomic_store(&cur_period, jack_get_buffer_size(client));
    fprintf(stderr, "JACK client '%s', %u Hz, period %u frames (%.2f ms)\n", jack_get_client_name(client),
            rate, jack_get_buffer_size(client), 1000.0 * jack_get_buffer_size(client) / rate);

    ring = calloc(RING_FRAMES * 2, sizeof(int16_t)); /* calloc + touch: no page faults later */
    if (!ring) { fprintf(stderr, "out of memory\n"); return 1; }
    memset(ring, 0, RING_FRAMES * 2 * sizeof(int16_t));
    sem_init(&wake_sem, 0, 0);
    if (getrandom(&stream_id, sizeof stream_id, 0) != sizeof stream_id) stream_id = (uint32_t)now_ns();
    if (!stream_id) stream_id = 1;

    in_port[0] = jack_port_register(client, "in_L", JACK_DEFAULT_AUDIO_TYPE, JackPortIsInput, 0);
    in_port[1] = jack_port_register(client, "in_R", JACK_DEFAULT_AUDIO_TYPE, JackPortIsInput, 0);
    if (!in_port[0] || !in_port[1]) { fprintf(stderr, "error: cannot register JACK ports\n"); return 1; }
    jack_set_process_callback(client, process_cb, NULL);
    jack_set_xrun_callback(client, xrun_cb, NULL);
    jack_set_buffer_size_callback(client, bufsize_cb, NULL);
    jack_on_shutdown(client, shutdown_cb, NULL);

    pthread_t th;
    void *(*thread_fn)(void *) = cfg.serial_path ? serial_thread : tx_thread;
    {
        pthread_attr_t at;
        pthread_attr_init(&at);
        int started = -1;
        if (cfg.rt_prio > 0) {
            struct sched_param sp = {.sched_priority = cfg.rt_prio};
            pthread_attr_setinheritsched(&at, PTHREAD_EXPLICIT_SCHED);
            pthread_attr_setschedpolicy(&at, SCHED_FIFO);
            pthread_attr_setschedparam(&at, &sp);
            started = pthread_create(&th, &at, thread_fn, NULL);
            if (started) fprintf(stderr, "warning: SCHED_FIFO %d refused (%s); sender thread runs at normal priority\n",
                                 cfg.rt_prio, strerror(started));
            else fprintf(stderr, "sender thread: SCHED_FIFO priority %d\n", cfg.rt_prio);
        }
        if (started) {
            pthread_attr_destroy(&at);
            pthread_attr_init(&at);
            if (pthread_create(&th, &at, thread_fn, NULL)) { perror("pthread_create"); return 1; }
        }
        pthread_attr_destroy(&at);
    }

    struct sigaction sa = {.sa_handler = on_signal};
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    if (jack_activate(client)) { fprintf(stderr, "error: cannot activate JACK client\n"); return 1; }

    if (cfg.serial_path) {
        if (cfg.csv_path) {
            ser_csv = fopen(cfg.csv_path, "a");
            if (!ser_csv) { perror("csv"); return 1; }
        } else ser_csv = auto_log_open(epoch_now(), rate, jack_get_buffer_size(client));
        if (ser_csv) {
            if (ftell(ser_csv) == 0) {
                fprintf(ser_csv, "epoch,t_s,sent,stale,full,discarded,late_max_ms,gap_min_ms,gap_max_ms,usb_rtt_max_ms,period,xruns,overruns");
                for (unsigned i = 0; i < NTX; i++) fprintf(ser_csv, ",tx_%s", TX_KEYS[i]);
                fprintf(ser_csv, ",rx_age_ms");
                for (unsigned i = 0; i < NSTAT; i++) fprintf(ser_csv, ",rx_%s", STAT_KEYS[i]);
                fprintf(ser_csv, "\n");
            }
        }
        serial_loop();
        if (!jack_gone) jack_client_close(client);
        atomic_store(&tx_stop, 1);
        sem_post(&wake_sem);
        pthread_join(th, NULL);
        fprintf(stderr, "%sstopped: %lu blocks sent, %lu stale, %lu port full, %lu thrown away while not connected, "
                        "%lu ring overruns, %lu xruns, %lu clock fallbacks\n",
                jack_gone ? "JACK server went away; " : "", atomic_load(&s_sent), atomic_load(&s_stale),
                atomic_load(&s_full), atomic_load(&s_discard), atomic_load(&overruns), atomic_load(&xruns),
                atomic_load(&clk_fallbacks));
        if (ser_csv) fclose(ser_csv);
        return 0;
    }

    /* --- CSV ------------------------------------------------------------- */
    FILE *csv = NULL;
    if (cfg.csv_path) {
        csv = fopen(cfg.csv_path, "a");
        if (!csv) { perror("csv"); return 1; }
        if (ftell(csv) == 0) {
            fprintf(csv, "t_s,rtt_n,rtt_p50_ms,rtt_p99_ms,rtt_max_ms,tx_packets,tx_errors,overruns,xruns,wake_max_us");
            for (unsigned i = 0; i < NSTAT; i++) fprintf(csv, ",%s", STAT_KEYS[i]);
            fprintf(csv, "\n");
        }
    }

    /* --- main loop ------------------------------------------------------- */
    const uint64_t t0 = now_ns();
    uint64_t next_ping = t0, next_sec = t0 + 1000000000ull, next_ctl = t0, next_conn = t0;
    int have_ctl = cfg.have_buffer || cfg.have_volume || cfg.mute;
    int connected = !cfg.connect_ports;
    uint32_t ping_id = 0;
    double rtts[64];
    int nrtt = 0;
    char stats_json[1024] = "";
    uint64_t stats_ns = 0;
    unsigned shown_period = atomic_load(&cur_period);
    unsigned long last_tx_err = 0;

    while (running) {
        uint64_t now = now_ns();
        uint64_t nxt = next_ping < next_sec ? next_ping : next_sec;
        if (have_ctl && next_ctl < nxt) nxt = next_ctl;
        if (!connected && next_conn < nxt) nxt = next_conn;
        struct timespec to = {0, 0};
        if (nxt > now) { to.tv_sec = (nxt - now) / 1000000000ull; to.tv_nsec = (nxt - now) % 1000000000ull; }
        struct pollfd pfd = {sock, POLLIN, 0};
        ppoll(&pfd, 1, &to, NULL);

        for (;;) { /* drain the socket */
            uint8_t buf[2048];
            ssize_t n = recv(sock, buf, sizeof buf - 1, 0);
            if (n < 0) { if (errno == ECONNREFUSED || errno == EINTR) continue; break; }
            uint64_t t = now_ns();
            if (n < HDR_LEN || g32(buf) != GM_MAGIC || buf[4] != GM_VERSION) continue;
            if (buf[5] == T_PONG && n >= HDR_LEN + 12) {
                uint64_t sent = g64(buf + 12);
                if (nrtt < 64 && t >= sent) rtts[nrtt++] = (double)(t - sent) / 1e6;
            } else if (buf[5] == T_STATS) {
                size_t l = (size_t)n - HDR_LEN;
                if (l >= sizeof stats_json) l = sizeof stats_json - 1;
                memcpy(stats_json, buf + HDR_LEN, l);
                stats_json[l] = 0;
                stats_ns = t;
            }
        }

        now = now_ns();
        if (now >= next_ping) {
            uint8_t pg[HDR_LEN + 12];
            put_header(pg, T_PING);
            p32(pg + 8, ping_id++);
            p64(pg + 12, now);
            send(sock, pg, sizeof pg, MSG_DONTWAIT);
            next_ping += 100000000ull;
            if (next_ping < now) next_ping = now + 100000000ull;
        }
        if (have_ctl && now >= next_ctl) {
            send_ctl();
            next_ctl = now + 2000000000ull; /* UDP is lossy: repeat, the settings are idempotent */
        }
        if (!connected && now >= next_conn) {
            connected = try_connect();
            next_conn = now + 1000000000ull;
        }
        if (now >= next_sec) {
            next_sec += 1000000000ull;
            if (next_sec < now) next_sec = now + 1000000000ull;
            double p50 = NAN, p99 = NAN, mx = NAN;
            int n = nrtt;
            if (n) {
                qsort(rtts, n, sizeof(double), cmp_d);
                p50 = pct(rtts, n, 0.50); p99 = pct(rtts, n, 0.99); mx = rtts[n - 1];
            }
            nrtt = 0;
            double sv[NSTAT];
            int have_stats = stats_ns && now - stats_ns < 3000000000ull;
            for (unsigned i = 0; i < NSTAT; i++)
                if (!have_stats || !jnum(stats_json, STAT_KEYS[i], &sv[i])) sv[i] = NAN;
            unsigned long txp = atomic_load(&tx_packets), txe = atomic_load(&tx_errors);
            unsigned long ovr = atomic_load(&overruns), xr = atomic_load(&xruns);
            unsigned long wk = atomic_exchange(&tx_wake_max_us, 0);
            double ts = (double)(now - t0) / 1e9;

            printf("[%4.0fs] ", ts);
            if (n) printf("RTT p50 %.2f p99 %.2f max %.2f ms (n=%d)", p50, p99, mx, n);
            else printf("RTT no reply");
            if (have_stats)
                printf(" | rx: rssi %.0f ch %.0f pk %.0f lost %.0f rec %.0f conc %.0f late %.0f"
                       " jit %.1f/%.1f/%.1f ms buf %.1f/%.1f/%.1f ms und %.0f drift %.0f ppm",
                       sv[0], sv[1], sv[2], sv[3], sv[4], sv[5], sv[6], sv[7], sv[8], sv[9], sv[10], sv[11], sv[12], sv[13], sv[14]);
            else printf(" | rx: no STATS");
            printf(" | tx %lu pk err %lu ovr %lu xrun %lu wake<=%luus\n", txp, txe, ovr, xr, wk);
            fflush(stdout);
            if (txe != last_tx_err && txe > 0 && last_tx_err == 0)
                fprintf(stderr, "note: send() errors (receiver down / unreachable?) - counted in 'err'\n");
            last_tx_err = txe;

            if (csv) {
                fprintf(csv, "%.1f,%d,", ts, n);
                if (n) fprintf(csv, "%.3f,%.3f,%.3f", p50, p99, mx); else fprintf(csv, ",,");
                fprintf(csv, ",%lu,%lu,%lu,%lu,%lu", txp, txe, ovr, xr, wk);
                for (unsigned i = 0; i < NSTAT; i++) {
                    if (isnan(sv[i])) fprintf(csv, ","); else fprintf(csv, ",%g", sv[i]);
                }
                fprintf(csv, "\n");
                fflush(csv);
            }
            unsigned cp = atomic_load(&cur_period);
            if (cp != shown_period) {
                fprintf(stderr, "note: JACK period changed to %u frames (%.2f ms)\n", cp, 1000.0 * cp / RATE);
                shown_period = cp;
            }
        }
    }

    /* --- shutdown -------------------------------------------------------- */
    if (!jack_gone) jack_client_close(client);
    atomic_store(&tx_stop, 1);
    sem_post(&wake_sem);
    pthread_join(th, NULL);
    fprintf(stderr, "%sstopped: %lu packets sent, %lu send errors, %lu ring overruns, %lu xruns\n",
            jack_gone ? "JACK server went away; " : "", atomic_load(&tx_packets), atomic_load(&tx_errors),
            atomic_load(&overruns), atomic_load(&xruns));
    if (csv) fclose(csv);
    close(sock);
    return 0;
}
