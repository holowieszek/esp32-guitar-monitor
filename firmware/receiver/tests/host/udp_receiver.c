/* Host stand-in for the ESP32: the same core, real UDP, no audio output. For e2e_loopback.py and for trying a
 * sender without hardware.  udp_receiver [port] [seconds] [out.raw]   (raw: s32le stereo 48 kHz) */
#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "gm_netstat.h"

static gm_engine_t E;
static gm_jitter_t J;

static int64_t now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000ll + t.tv_nsec / 1000;
}

int main(int argc, char **argv)
{
    const int port = argc > 1 ? atoi(argv[1]) : GM_PORT;
    const int seconds = argc > 2 ? atoi(argv[2]) : 3600;
    FILE *raw = argc > 3 ? fopen(argv[3], "wb") : NULL;
    const int fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in me = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port),
                             .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    if (bind(fd, (struct sockaddr *)&me, sizeof(me)) != 0) {
        perror("bind");
        return 1;
    }
    gm_engine_init(&E, 48);
    gm_clock_t ck;
    gm_clock_init(&ck, 48);
    gm_sys_stats_t sys = {0};
    struct sockaddr_in peer = {0};
    bool have_peer = false;
    float drift = 0;
    const int64_t t0 = now_us();
    for (int64_t p = 0; p < seconds * 1000ll; p++) {
        const int64_t due = t0 + p * 1000;
        const int64_t wait = due - now_us();
        if (wait > 0) {
            nanosleep(&(struct timespec){.tv_nsec = wait * 1000}, NULL);
        }
        gm_engine_begin(&E, gm_clock_update(&ck, now_us()));
        uint8_t b[2048], pong[GM_PING_LEN];
        struct sockaddr_in from;
        socklen_t fl = sizeof(from);
        ssize_t n;
        while ((n = recvfrom(fd, b, sizeof(b), MSG_DONTWAIT, (struct sockaddr *)&from, &fl)) >= 0) {
            gm_audio_t a;
            gm_control_t c;
            if (gm_proto_audio(b, (size_t)n, &a)) {
                peer = from;
                have_peer = true;
                gm_jitter_add(&J, &a, now_us(), drift);
                gm_engine_packet(&E, &a, now_us());
            } else if (gm_proto_pong(b, (size_t)n, pong)) {
                sendto(fd, pong, sizeof(pong), 0, (struct sockaddr *)&from, fl);
            } else if (gm_proto_control(b, (size_t)n, &c)) {
                if (c.has_buffer_ms) gm_engine_set_buffer_ms(&E, c.buffer_ms);
                if (c.has_volume_db) gm_engine_set_volume_db(&E, c.volume_db);
                if (c.has_mute) gm_engine_set_mute(&E, c.mute);
            } else {
                sys.bad_packets++;
            }
        }
        int32_t out[96];
        gm_engine_render(&E, out);
        if (raw) {
            fwrite(out, sizeof(out), 1, raw);
        }
        if (p % 1000 == 999 && have_peer) {
            uint8_t msg[GM_MAX_PAYLOAD];
            gm_engine_stats_t st;
            gm_engine_stats(&E, &st);
            drift = st.drift_ppm;
            const gm_jitter_result_t j = gm_jitter_finish(&J);
            gm_proto_header(msg, GM_TYPE_STATS);
            const size_t l = gm_stats_json((char *)msg + 8, sizeof(msg) - 8, &st, &j, &sys);
            sendto(fd, msg, 8 + l, 0, (struct sockaddr *)&peer, sizeof(peer));
        }
    }
    if (raw) {
        fclose(raw);
    }
    return 0;
}
