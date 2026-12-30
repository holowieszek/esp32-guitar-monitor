/*
 * Transmitter: audio frames from the PC arrive on the USB-Serial/JTAG port and leave at once by ESP-NOW.
 * See PROTOCOL.md, "Protocol v2". Framing and the choice of blocks are in gm_core (gm_frame, gm_txq).
 *
 *   Wi-Fi task 23 > radio task 22 (owns esp_now_send) > serial task 21 > statistics task 5
 *
 * The port carries binary frames only: nothing in this program may print.
 */
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/usb_serial_jtag.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_now.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "gm_frame.h"
#include "gm_txq.h"
#include "nvs.h"
#include "nvs_flash.h"

#define CTL_TRIES 20          /* a CONTROL message is repeated until the receiver has confirmed it */
#define CB_TIMEOUT_US 500000  /* the driver always reports the end of a packet; this is only a safety net */
#define RSSI_SLOW (-63) /* dBm at the receiver: below it 12 Mbit/s, back to 24 after 5 s above RSSI_FAST */
#define RSSI_FAST (-58)
#define PC_TIMEOUT_US 3000000 /* no STATS to a PC that is not there */

typedef struct {
    uint8_t len;
    uint8_t json[GM_SER_CONTROL_MAX];
} ctl_t;

static uint8_t s_rx_mac[6];
static const uint8_t BCAST[6] = {255, 255, 255, 255, 255, 255};
static atomic_int s_mode = GM_TXQ_LEAN;
static TaskHandle_t s_radio;
static QueueHandle_t s_ctlq, s_linkq;
static SemaphoreHandle_t s_lock; /* s_q */
static gm_txq_t s_q;
static gm_frame_rx_t s_ser;
static atomic_int s_channel, s_want_channel;
static atomic_int s_rate = 24, s_want_rate; /* Mbit/s; want: 0 = no change */
static atomic_bool s_auto_rate = true;
static atomic_int s_result; /* of the packet in the radio: 0 = none yet, 1 = ACK, 2 = no ACK */
static atomic_uint s_send_err, s_ctl_lost, s_cb_timeouts, s_bad_frames;
static _Atomic int64_t s_t_done, s_t_pc;

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED; /* the following */
static uint32_t s_ack_us_max, s_ack_us_sum, s_ack_n, s_ack_slow;
static char s_peer_json[GM_MAX_PAYLOAD - GM_HDR_LEN + 1];
static size_t s_peer_len;
static int64_t s_t_peer;
static int s_rssi;

/* ------------------------------------------------------------------ radio */

static void on_sent(const esp_now_send_info_t *info, esp_now_send_status_t status)
{
    atomic_store(&s_t_done, esp_timer_get_time());
    atomic_store(&s_result, status == ESP_NOW_SEND_SUCCESS ? 1 : 2);
    xTaskNotifyGive(s_radio);
}

static void on_recv(const esp_now_recv_info_t *info, const uint8_t *d, int len)
{
    uint8_t want[GM_HDR_LEN];
    gm_radio_header(want, GM_TYPE_STATS);
    if (memcmp(info->src_addr, s_rx_mac, 6) != 0 || len < (int)GM_HDR_LEN + 2 || len > (int)GM_MAX_PAYLOAD ||
        memcmp(d, want, GM_HDR_LEN) != 0 || d[GM_HDR_LEN] != '{' || d[len - 1] != '}') {
        return;
    }
    portENTER_CRITICAL(&s_mux);
    s_peer_len = (size_t)len - GM_HDR_LEN;
    memcpy(s_peer_json, d + GM_HDR_LEN, s_peer_len);
    s_t_peer = esp_timer_get_time();
    s_rssi = info->rx_ctrl->rssi;
    portEXIT_CRITICAL(&s_mux);
}

static void set_channel(int ch)
{
    if (esp_wifi_set_channel((uint8_t)ch, WIFI_SECOND_CHAN_NONE) != ESP_OK) {
        return;
    }
    if (ch != atomic_exchange(&s_channel, ch)) {
        nvs_handle_t h;
        if (nvs_open("gm_tx", NVS_READWRITE, &h) == ESP_OK) {
            if (nvs_set_u8(h, "channel", (uint8_t)ch) == ESP_OK) {
                nvs_commit(h);
            }
            nvs_close(h);
        }
    }
}

static void set_rate(int mbps)
{
    const wifi_phy_rate_t r = mbps == 6 ? WIFI_PHY_RATE_6M : mbps == 12 ? WIFI_PHY_RATE_12M
                              : mbps == 18 ? WIFI_PHY_RATE_18M : mbps == 36 ? WIFI_PHY_RATE_36M
                              : mbps == 48 ? WIFI_PHY_RATE_48M : mbps == 54 ? WIFI_PHY_RATE_54M : WIFI_PHY_RATE_24M;
    esp_now_rate_config_t rc = {.phymode = WIFI_PHY_MODE_11G, .rate = r};
    esp_now_set_peer_rate_config(BCAST, &rc);
    if (esp_now_set_peer_rate_config(s_rx_mac, &rc) == ESP_OK) {
        atomic_store(&s_rate, mbps);
    }
}

/* Once per second. 24 Mbit/s needs a good signal; 12 Mbit/s holds about 10 dB longer but occupies the channel twice as long.
 * A busy channel causes delays, not missing ACKs, and does not lower the rate. */
static void auto_rate(int rx_rssi, bool peer, uint32_t ack_fail)
{
    static uint32_t fail_seen;
    static int good;
    const uint32_t fails = ack_fail - fail_seen;
    fail_seen = ack_fail;
    if (!atomic_load(&s_auto_rate)) {
        return;
    }
    if (!peer || rx_rssi < RSSI_SLOW || fails >= 5) {
        good = 0;
        atomic_store(&s_want_rate, 12);
    } else if (rx_rssi > RSSI_FAST && ++good >= 5) {
        atomic_store(&s_want_rate, 24);
    } else if (rx_rssi <= RSSI_FAST) {
        good = 0;
    }
}

/* Settings from a CONTROL message, until the next restart. Called between two packets. */
static void set_link(const gm_control_t *c)
{
#if CONFIG_IDF_TARGET_ESP32C6
    if (c->has_ext_antenna) {
        gpio_set_level(14, c->ext_antenna);
    }
#endif
    if (c->has_power_dbm) {
        esp_wifi_set_max_tx_power((int8_t)(c->power_dbm * 4));
    }
    if (c->has_rate_mbps) {
        atomic_store(&s_auto_rate, c->rate_mbps == 0);
        atomic_store(&s_want_rate, c->rate_mbps);
    }
}

static void radio_task(void *arg)
{
    static uint8_t pkt[GM_TXQ_PACKET_MAX];
    enum { FREE, AUDIO, CONTROL } busy = FREE;
    ctl_t ctl;
    int tries = 0; /* left for ctl; 0 = no message */
    int64_t t_sent = 0, t_ctl = 0;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(busy != FREE ? 100 : tries > 0 ? 5 : 1000));
        int64_t now = esp_timer_get_time();
        if (busy != FREE) {
            int r = atomic_exchange(&s_result, 0);
            if (r == 0) {
                if (now - t_sent < CB_TIMEOUT_US) {
                    continue;
                }
                atomic_fetch_add(&s_cb_timeouts, 1);
                r = 2;
            } else {
                const uint32_t us = (uint32_t)(atomic_load(&s_t_done) - t_sent);
                portENTER_CRITICAL(&s_mux);
                s_ack_us_max = us > s_ack_us_max ? us : s_ack_us_max;
                s_ack_us_sum += us;
                s_ack_n++;
                s_ack_slow += us > 5000;
                portEXIT_CRITICAL(&s_mux);
            }
            if (busy == AUDIO) {
                xSemaphoreTake(s_lock, portMAX_DELAY);
                gm_txq_done(&s_q, r == 1);
                xSemaphoreGive(s_lock);
            } else if (r == 1) {
                tries = 0;
            } else {
                t_ctl = now + 5000;
                if (--tries == 0) {
                    atomic_fetch_add(&s_ctl_lost, 1);
                }
            }
            busy = FREE;
        }
        const int want = atomic_exchange(&s_want_channel, 0);
        if (want != 0) {
            set_channel(want);
        }
        gm_control_t link;
        if (xQueueReceive(s_linkq, &link, 0) == pdTRUE) {
            set_link(&link);
        }
        const int rate = atomic_exchange(&s_want_rate, 0);
        if (rate != 0 && rate != atomic_load(&s_rate)) {
            set_rate(rate);
        }
        if (tries == 0 && xQueueReceive(s_ctlq, &ctl, 0) == pdTRUE) {
            tries = CTL_TRIES;
            t_ctl = 0;
        }
        size_t len;
        if (tries > 0 && now >= t_ctl) {
            gm_radio_header(pkt, GM_TYPE_CONTROL);
            memcpy(pkt + GM_HDR_LEN, ctl.json, ctl.len);
            len = GM_HDR_LEN + ctl.len;
            busy = CONTROL;
        } else {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            len = gm_txq_next(&s_q, pkt);
            xSemaphoreGive(s_lock);
            if (len == 0) {
                continue;
            }
            busy = AUDIO;
        }
        atomic_store(&s_result, 0);
        t_sent = esp_timer_get_time();
        const bool bc = busy == AUDIO && (atomic_load(&s_mode) & GM_TXQ_BCAST);
        if (esp_now_send(bc ? BCAST : s_rx_mac, pkt, len) != ESP_OK) {
            atomic_fetch_add(&s_send_err, 1);
            atomic_store(&s_t_done, t_sent);
            atomic_store(&s_result, 2); /* no callback will come */
            xTaskNotifyGive(s_radio);
        }
    }
}

static esp_err_t radio_init(void)
{
    esp_err_t e;
#define TRY(x)                  \
    if ((e = (x)) != ESP_OK) {  \
        return e;               \
    }
    TRY(esp_netif_init());
    TRY(esp_event_loop_create_default());
    wifi_init_config_t wc = WIFI_INIT_CONFIG_DEFAULT();
    wc.nvs_enable = 0;
    TRY(esp_wifi_init(&wc));
    TRY(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    TRY(esp_wifi_set_mode(WIFI_MODE_STA));
    TRY(esp_wifi_set_country_code("PL", false));
    TRY(esp_wifi_start());
    TRY(esp_wifi_set_ps(WIFI_PS_NONE));
    TRY(esp_wifi_set_max_tx_power(CONFIG_GM_TX_POWER));
    TRY(esp_wifi_set_channel((uint8_t)atomic_load(&s_channel), WIFI_SECOND_CHAN_NONE));
    TRY(esp_now_init());
    esp_now_peer_info_t peer = {.ifidx = WIFI_IF_STA};
    memcpy(peer.peer_addr, s_rx_mac, 6);
    TRY(esp_now_add_peer(&peer));
    esp_now_rate_config_t rc = {.phymode = WIFI_PHY_MODE_11G, .rate = WIFI_PHY_RATE_24M};
    TRY(esp_now_set_peer_rate_config(s_rx_mac, &rc));
    esp_now_peer_info_t all = {.ifidx = WIFI_IF_STA};
    memcpy(all.peer_addr, BCAST, 6);
    TRY(esp_now_add_peer(&all));
    TRY(esp_now_set_peer_rate_config(BCAST, &rc));
    TRY(esp_now_register_send_cb(on_sent));
    return esp_now_register_recv_cb(on_recv);
#undef TRY
}

/* ------------------------------------------------------------------ serial port */

static void on_frame(void *ctx, uint8_t type, const uint8_t *p, size_t len)
{
    atomic_store(&s_t_pc, esp_timer_get_time());
    gm_ser_audio_t a;
    if (type == GM_TYPE_AUDIO && gm_ser_audio(p, len, &a)) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        gm_txq_push(&s_q, &a);
        xSemaphoreGive(s_lock);
        xTaskNotifyGive(s_radio);
    } else if (type == GM_TYPE_PING) {
        uint8_t f[GM_FRAME_OVERHEAD + GM_PING_LEN - GM_HDR_LEN];
        memcpy(f + GM_FRAME_HEAD, p, len);
        usb_serial_jtag_write_bytes(f, gm_frame_seal(f, GM_TYPE_PONG, len), 0);
    } else if (type == GM_TYPE_CONTROL) {
        uint8_t v[GM_HDR_LEN + GM_SER_CONTROL_MAX];
        gm_control_t c;
        gm_radio_header(v, GM_TYPE_CONTROL);
        memcpy(v + GM_HDR_LEN, p, len);
        if (!gm_proto_control(v, GM_HDR_LEN + len, &c)) {
            atomic_fetch_add(&s_bad_frames, 1);
            return;
        }
        if (c.has_buffer_ms) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            gm_txq_set_buffer_ms(&s_q, c.buffer_ms);
            xSemaphoreGive(s_lock);
        }
        if (c.has_tx_mode) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            s_q.mode = c.tx_mode;
            s_q.far_due = false;
            xSemaphoreGive(s_lock);
            atomic_store(&s_mode, c.tx_mode);
        }
        if (c.has_tx_channel) {
            atomic_store(&s_want_channel, c.tx_channel);
        }
        if (c.has_power_dbm || c.has_rate_mbps || c.has_ext_antenna) {
            xQueueSend(s_linkq, &c, 0);
        }
        if (c.has_buffer_ms || c.has_volume_db || c.has_mute || c.has_power_dbm || c.has_rate_mbps) {
            ctl_t m = {.len = (uint8_t)len};
            memcpy(m.json, p, len);
            if (xQueueSend(s_ctlq, &m, 0) != pdTRUE) {
                atomic_fetch_add(&s_ctl_lost, 1);
            }
        }
        xTaskNotifyGive(s_radio);
    } else {
        atomic_fetch_add(&s_bad_frames, 1);
    }
}

static void serial_task(void *arg)
{
    static uint8_t buf[512];
    for (;;) {
        const int n = usb_serial_jtag_read_bytes(buf, sizeof(buf), portMAX_DELAY);
        if (n > 0) {
            gm_frame_feed(&s_ser, buf, (size_t)n, on_frame, NULL);
        }
    }
}

/* ------------------------------------------------------------------ statistics */

static void stats_task(void *arg)
{
    static uint8_t f[GM_FRAME_OVERHEAD + 2 * GM_MAX_PAYLOAD];
    static char peer[sizeof(s_peer_json)];
    TickType_t wake = xTaskGetTickCount();
    for (;;) {
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(1000));
        const int64_t now = esp_timer_get_time();
        const int64_t t_pc = atomic_load(&s_t_pc);
        portENTER_CRITICAL(&s_mux);
        const uint32_t us_max = s_ack_us_max, us_sum = s_ack_us_sum, n = s_ack_n, slow = s_ack_slow;
        s_ack_us_max = s_ack_us_sum = s_ack_n = 0;
        const size_t pl = s_peer_len;
        const int64_t t_peer = s_t_peer;
        const int rssi = s_rssi;
        memcpy(peer, s_peer_json, pl);
        portEXIT_CRITICAL(&s_mux);
        peer[pl] = 0;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        const uint32_t depth = gm_txq_depth_max(&s_q), blocks = s_q.blocks, gaps = s_q.gaps, dup = s_q.duplicates,
                       drops = s_q.drops, packets = s_q.packets, fail = s_q.ack_fail;
        xSemaphoreGive(s_lock);
        if (t_pc == 0 || now - t_pc > PC_TIMEOUT_US) {
            continue;
        }
        const bool fresh = pl > 0 && now - t_peer < 3000000;
        const char *rs = strstr(peer, "\"rssi\":");
        auto_rate(rs != NULL ? atoi(rs + 7) : 0, rs != NULL && now - t_peer < 2200000, fail);
        const int len = snprintf(
            (char *)f + GM_FRAME_HEAD, sizeof(f) - GM_FRAME_OVERHEAD,
            "{\"tx\":{\"channel\":%d,\"uptime_s\":%lu,\"reset_reason\":%d,\"blocks\":%lu,\"serial_crc_errors\":%lu,"
            "\"serial_garbage_bytes\":%lu,\"serial_bad_frames\":%u,\"serial_gaps\":%lu,\"serial_duplicates\":%lu,"
            "\"queue_max\":%lu,\"drops\":%lu,\"packets\":%lu,\"ack_failures\":%lu,\"send_errors\":%u,"
            "\"callback_timeouts\":%u,\"control_lost\":%u,\"ack_ms_avg\":%.2f,\"ack_ms_max\":%.2f,"
            "\"acks_over_5ms\":%lu,\"rssi\":%d,\"rate_mbps\":%d,\"tx_mode\":%d},\"rx_age_ms\":%ld,\"rx\":%s}",
            atomic_load(&s_channel), (unsigned long)(now / 1000000), (int)esp_reset_reason(), (unsigned long)blocks,
            (unsigned long)s_ser.crc_errors, (unsigned long)s_ser.garbage_bytes, atomic_load(&s_bad_frames),
            (unsigned long)gaps, (unsigned long)dup, (unsigned long)depth, (unsigned long)drops,
            (unsigned long)packets, (unsigned long)fail, atomic_load(&s_send_err), atomic_load(&s_cb_timeouts),
            atomic_load(&s_ctl_lost), n ? (double)us_sum / n / 1000 : 0.0, us_max / 1000.0, (unsigned long)slow, rssi,
            atomic_load(&s_rate), atomic_load(&s_mode),
            fresh ? (long)((now - t_peer) / 1000) : -1L, fresh ? peer : "null");
        if (len > 0 && (size_t)len < sizeof(f) - GM_FRAME_OVERHEAD) {
            usb_serial_jtag_write_bytes(f, gm_frame_seal(f, GM_TYPE_STATS, (size_t)len), 0); /* completely or not */
        }
    }
}

/* ------------------------------------------------------------------ start */

static void restart(void)
{
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();
}

void app_main(void)
{
#if CONFIG_IDF_TARGET_ESP32C6 /* XIAO ESP32-C6: GPIO3 low powers the antenna switch, GPIO14 low = built-in antenna, high = U.FL */
    gpio_set_level(3, 0);
    gpio_set_level(14, CONFIG_GM_TX_EXT_ANTENNA);
    const gpio_config_t ant = {.pin_bit_mask = 1ULL << 3 | 1ULL << 14, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&ant);
    vTaskDelay(pdMS_TO_TICKS(100));
#endif
    unsigned m[6];
    if (sscanf(CONFIG_GM_TX_RECEIVER_MAC, "%x:%x:%x:%x:%x:%x", &m[0], &m[1], &m[2], &m[3], &m[4], &m[5]) == 6) {
        for (int i = 0; i < 6; i++) {
            s_rx_mac[i] = (uint8_t)m[i];
        }
    }
    uint8_t ch = CONFIG_GM_TX_CHANNEL;
    if (nvs_flash_init() == ESP_OK) { /* never erased here; without NVS the default channel is used */
        nvs_handle_t h;
        if (nvs_open("gm_tx", NVS_READONLY, &h) == ESP_OK) {
            uint8_t v;
            if (nvs_get_u8(h, "channel", &v) == ESP_OK && v >= 1 && v <= 13) {
                ch = v;
            }
            nvs_close(h);
        }
    }
    atomic_store(&s_channel, ch);
    gm_txq_init(&s_q);
    s_q.mode = GM_TXQ_LEAN;
    s_lock = xSemaphoreCreateMutex();
    s_ctlq = xQueueCreate(4, sizeof(ctl_t));
    s_linkq = xQueueCreate(4, sizeof(gm_control_t));
    /* receive buffer: 27 mono blocks. The task empties it at once; more would only store old audio. */
    usb_serial_jtag_driver_config_t uc = {.rx_buffer_size = 4096, .tx_buffer_size = 6144};
    if (s_lock == NULL || s_ctlq == NULL || s_linkq == NULL || usb_serial_jtag_driver_install(&uc) != ESP_OK ||
        xTaskCreate(radio_task, "radio", 4096, NULL, 22, &s_radio) != pdPASS) {
        restart();
    }
    if (radio_init() != ESP_OK || xTaskCreate(serial_task, "serial", 4096, NULL, 21, NULL) != pdPASS ||
        xTaskCreate(stats_task, "stats", 5120, NULL, 5, NULL) != pdPASS) {
        restart();
    }
}
