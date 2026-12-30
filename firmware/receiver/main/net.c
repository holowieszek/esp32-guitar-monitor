/* UDP: receive audio with the lowest possible delay, answer PING at once, send STATS once per second. */
#include <errno.h>

#include "app.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

static const char *TAG = "net";
static gm_jitter_t s_jitter; /* net task only */
static uint8_t s_msg[GM_MAX_PAYLOAD];
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static gm_jitter_result_t s_last_jitter;
static uint32_t s_bad;

static int open_socket(void)
{
    const int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) {
        return -1;
    }
    const struct sockaddr_in me = {.sin_family = AF_INET, .sin_port = htons(GM_PORT),
                                   .sin_addr.s_addr = htonl(INADDR_ANY)};
    const struct timeval tv = {.tv_usec = 50000};
    const int tos = 0xC0; /* CS6 -> WMM voice queue for PONG and STATS */
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, IPPROTO_IP, IP_TOS, &tos, sizeof(tos));
    if (bind(fd, (const struct sockaddr *)&me, sizeof(me)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void send_stats(int fd, const struct sockaddr_in *to, const audio_stats_t *a)
{
    const gm_jitter_result_t j = gm_jitter_finish(&s_jitter);
    portENTER_CRITICAL(&s_mux);
    s_last_jitter = j;
    portEXIT_CRITICAL(&s_mux);
    if (to->sin_port == 0) {
        return; /* no audio packet yet */
    }
    wifi_info_t w;
    wifi_get_info(&w);
    panel_info_t p;
    panel_get(&p);
    const gm_sys_stats_t sys = {.rssi = w.rssi, .channel = w.channel, .bad_packets = s_bad,
                                .rx_ring_drops = a->rx_ring_drops, .dma_underruns = a->dma_underruns,
                                .render_us_max = a->render_us_max, .knob_mv = p.knob_mv, .battery_mv = p.battery_mv};
    gm_proto_header(s_msg, GM_TYPE_STATS);
    const size_t n = gm_stats_json((char *)s_msg + GM_HDR_LEN, sizeof(s_msg) - GM_HDR_LEN, &a->e, &j, &sys);
    if (n > 0 && w.connected) {
        sendto(fd, s_msg, GM_HDR_LEN + n, 0, (const struct sockaddr *)to, sizeof(*to));
    }
}

static void net_task(void *arg)
{
    int fd;
    while ((fd = open_socket()) < 0) {
        ESP_LOGE(TAG, "socket: errno %d", errno);
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    ESP_LOGI(TAG, "listening on UDP port %d", GM_PORT);
    struct sockaddr_in peer = {0};
    uint32_t stats_no = 0;
    float drift = 0;
    for (;;) {
        uint8_t *buf = audio_rx_buffer();
        struct sockaddr_in from;
        socklen_t from_len = sizeof(from);
        const int n = recvfrom(fd, buf, RX_BUF_SIZE, 0, (struct sockaddr *)&from, &from_len);
        const int64_t t = esp_timer_get_time();
        if (n >= 0) {
            gm_audio_t a;
            gm_control_t c;
            uint8_t pong[GM_PING_LEN];
            if (gm_proto_audio(buf, (size_t)n, &a)) {
                audio_rx_commit(&a, t);
                gm_jitter_add(&s_jitter, &a, t, drift);
                peer = from;
            } else if (gm_proto_pong(buf, (size_t)n, pong)) {
                sendto(fd, pong, sizeof(pong), 0, (struct sockaddr *)&from, from_len);
            } else if (gm_proto_control(buf, (size_t)n, &c)) {
                if (c.ota) {
                    ota_request();
                }
                if (c.has_buffer_ms) {
                    audio_cmd(CMD_BUFFER_MS, c.buffer_ms);
                }
                if (c.has_volume_db) {
                    panel_remote_volume(c.volume_db);
                }
                if (c.has_mute) {
                    audio_cmd(CMD_MUTE, c.mute);
                }
            } else {
                s_bad++;
            }
        } else if (errno != EAGAIN && errno != EWOULDBLOCK) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        audio_stats_t st;
        const uint32_t no = audio_stats(&st);
        if (no != stats_no) {
            stats_no = no;
            drift = st.e.drift_ppm;
            send_stats(fd, &peer, &st);
        }
    }
}

esp_err_t net_start(void)
{
    /* below the Wi-Fi (23) and TCP/IP (18) tasks of the same core, above everything else that is not system */
    return xTaskCreatePinnedToCore(net_task, "net", 5120, NULL, 17, NULL, 0) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

void net_stats(gm_jitter_result_t *jitter, uint32_t *bad_packets)
{
    portENTER_CRITICAL(&s_mux);
    *jitter = s_last_jitter;
    portEXIT_CRITICAL(&s_mux);
    *bad_packets = s_bad;
}
