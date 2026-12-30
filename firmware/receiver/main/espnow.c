/*
 * Audio source without a router: ESP-NOW packets from one transmitter. See PROTOCOL.md, "Protocol v2".
 * Audio goes from the Wi-Fi task straight into the ring of the audio task. A small task does everything that may take
 * time: CONTROL messages, and STATS to the transmitter once per second.
 */
#include <stdatomic.h>
#include <string.h>

#include "app.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_now.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

static const char *TAG = "espnow";
#define PEER_TIMEOUT_US 5000000 /* no STATS if nothing valid was received for this time */

typedef struct {
    uint16_t len;
    uint8_t data[GM_HDR_LEN + 240];
} ctl_t;

static cfg_t s_cfg;
static QueueHandle_t s_ctlq;
static uint8_t s_msg[GM_MAX_PAYLOAD];

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED; /* the following */
static gm_jitter_t s_jitter[2]; /* one collects while the other one is evaluated */
static unsigned s_jit;
static float s_drift;
static int32_t s_rssi_sum, s_rssi_n;
static espnow_info_t s_info;
static gm_jitter_result_t s_last_jitter;

/* Wi-Fi task */
static void on_recv(const esp_now_recv_info_t *info, const uint8_t *d, int len)
{
    const int64_t t = esp_timer_get_time();
    if (memcmp(info->src_addr, s_cfg.tx_mac, 6) != 0) {
        portENTER_CRITICAL(&s_mux);
        s_info.foreign++;
        portEXIT_CRITICAL(&s_mux);
        return;
    }
    bool ok = false;
    gm_audio_t a = {0};
    if (len >= (int)GM_HDR_LEN && len <= (int)GM_MAX_PAYLOAD && d[4] == GM_VERSION_RADIO) {
        if (d[5] == GM_TYPE_AUDIO) {
            uint8_t *buf = audio_rx_buffer();
            memcpy(buf, d, (size_t)len);
            ok = gm_proto_audio(buf, (size_t)len, &a);
            if (ok) {
                audio_rx_commit(&a, t);
            }
        } else if (gm_proto_type(d, (size_t)len) == GM_TYPE_CONTROL && len <= (int)sizeof(((ctl_t *)0)->data)) {
            ctl_t c = {.len = (uint16_t)len};
            memcpy(c.data, d, (size_t)len);
            ok = xQueueSend(s_ctlq, &c, 0) == pdTRUE;
        }
    }
    portENTER_CRITICAL(&s_mux);
    if (ok) {
        s_info.t_last_us = t;
        if (a.pcm != NULL) {
            gm_jitter_add(&s_jitter[s_jit], &a, t, s_drift);
        }
    } else {
        s_info.bad++;
    }
    s_info.rssi_last = info->rx_ctrl->rssi;
    s_rssi_sum += info->rx_ctrl->rssi;
    s_rssi_n++;
    portEXIT_CRITICAL(&s_mux);
}

static void send_stats(const audio_stats_t *a)
{
    portENTER_CRITICAL(&s_mux);
    gm_jitter_t *full = &s_jitter[s_jit];
    s_jit ^= 1; /* gm_jitter_finish has left it empty */
    s_drift = a->e.drift_ppm;
    if (s_rssi_n > 0) {
        s_info.rssi = s_rssi_sum / s_rssi_n;
    }
    s_rssi_sum = s_rssi_n = 0;
    const espnow_info_t in = s_info;
    portEXIT_CRITICAL(&s_mux);
    const gm_jitter_result_t j = gm_jitter_finish(full);
    portENTER_CRITICAL(&s_mux);
    s_last_jitter = j;
    portEXIT_CRITICAL(&s_mux);
    if (in.t_last_us == 0 || esp_timer_get_time() - in.t_last_us > PEER_TIMEOUT_US) {
        return;
    }
    panel_info_t p;
    panel_get(&p);
    const gm_sys_stats_t sys = {.rssi = in.rssi, .channel = s_cfg.channel, .bad_packets = in.bad,
                                .rx_ring_drops = a->rx_ring_drops, .dma_underruns = a->dma_underruns,
                                .render_us_max = a->render_us_max, .knob_mv = p.knob_mv, .battery_mv = p.battery_mv};
    gm_radio_header(s_msg, GM_TYPE_STATS);
    const size_t n = gm_stats_json((char *)s_msg + GM_HDR_LEN, sizeof(s_msg) - GM_HDR_LEN, &a->e, &j, &sys);
    if (n > 0) {
        esp_now_send(s_cfg.tx_mac, s_msg, GM_HDR_LEN + n);
    }
}

/* Until the next restart. The receiver sends only acknowledgements and STATS. */
static void set_link(const gm_control_t *c)
{
    if (c->has_power_dbm) {
        esp_wifi_set_max_tx_power((int8_t)(c->power_dbm * 4));
    }
    if (c->has_rate_mbps && c->rate_mbps != 0) {
        const wifi_phy_rate_t r = c->rate_mbps == 6    ? WIFI_PHY_RATE_6M
                                  : c->rate_mbps == 12 ? WIFI_PHY_RATE_12M
                                  : c->rate_mbps == 18 ? WIFI_PHY_RATE_18M
                                                       : WIFI_PHY_RATE_24M;
        esp_now_rate_config_t rc = {.phymode = WIFI_PHY_MODE_11G, .rate = r};
        esp_now_set_peer_rate_config(s_cfg.tx_mac, &rc);
    }
}

static void espnow_task(void *arg)
{
    uint32_t stats_no = 0;
    static ctl_t m;
    for (;;) {
        gm_control_t c;
        if (xQueueReceive(s_ctlq, &m, pdMS_TO_TICKS(20)) == pdTRUE && gm_proto_control(m.data, m.len, &c)) {
            set_link(&c);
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
        }
        audio_stats_t st;
        const uint32_t no = audio_stats(&st);
        if (no != stats_no) {
            stats_no = no;
            send_stats(&st);
        }
    }
}

esp_err_t espnow_start(const cfg_t *cfg)
{
    s_cfg = *cfg;
    s_ctlq = xQueueCreate(6, sizeof(ctl_t));
    ESP_RETURN_ON_FALSE(s_ctlq != NULL, ESP_ERR_NO_MEM, TAG, "queue");
    ESP_RETURN_ON_ERROR(esp_wifi_set_max_tx_power(80), TAG, "power"); /* 20 dBm */
    ESP_RETURN_ON_ERROR(esp_wifi_set_channel(cfg->channel, WIFI_SECOND_CHAN_NONE), TAG, "channel");
    ESP_RETURN_ON_ERROR(esp_now_init(), TAG, "init");
    esp_now_peer_info_t peer = {.ifidx = WIFI_IF_STA};
    memcpy(peer.peer_addr, cfg->tx_mac, 6);
    ESP_RETURN_ON_ERROR(esp_now_add_peer(&peer), TAG, "peer");
    esp_now_rate_config_t rc = {.phymode = WIFI_PHY_MODE_11G, .rate = WIFI_PHY_RATE_24M};
    ESP_RETURN_ON_ERROR(esp_now_set_peer_rate_config(cfg->tx_mac, &rc), TAG, "rate");
    ESP_RETURN_ON_ERROR(esp_now_register_recv_cb(on_recv), TAG, "callback");
    ESP_RETURN_ON_FALSE(xTaskCreatePinnedToCore(espnow_task, "espnow", 5120, NULL, 10, NULL, 0) == pdPASS,
                        ESP_ERR_NO_MEM, TAG, "task");
    ESP_LOGI(TAG, "listening on channel %d for " MACSTR ", not associated with a router", cfg->channel,
             MAC2STR(cfg->tx_mac));
    return ESP_OK;
}

void espnow_get_info(espnow_info_t *info, gm_jitter_result_t *jitter)
{
    portENTER_CRITICAL(&s_mux);
    *info = s_info;
    *jitter = s_last_jitter;
    portEXIT_CRITICAL(&s_mux);
}
