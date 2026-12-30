/* Wi-Fi station. Credentials live in NVS only; neither the SSID nor the password is ever logged. */
#include <stdio.h>
#include <string.h>

#include "app.h"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mdns.h"
#include "nvs.h"

static const char *TAG = "wifi";
#define NVS_NS "gm_wifi"
#define HOSTNAME "guitar-monitor"

static esp_timer_handle_t s_retry;
static volatile bool s_configured, s_connected;
static bool s_associate;
static volatile uint32_t s_disconnects, s_attempt;
static volatile int s_reason;
static volatile uint32_t s_ip;

static void connect(void *arg)
{
    /* an error here means "busy" or "not started": there will be no event, so try again */
    if (s_configured && esp_wifi_connect() != ESP_OK) {
        esp_timer_start_once(s_retry, 1000000);
    }
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *d = data;
        if (s_connected) {
            s_disconnects++;
        }
        s_connected = false;
        s_ip = 0;
        s_reason = d->reason;
        /* at once after a loss, then every 0.5 .. 4 s */
        const uint32_t n = s_attempt++;
        const uint64_t ms = n == 0 ? 10 : n > 4 ? 4000 : 250u << n;
        if (n < 5 || n % 15 == 0) {
            ESP_LOGW(TAG, "not connected (reason %d)%s", d->reason, s_configured ? ", retrying" : "");
        }
        if (s_configured) {
            esp_timer_stop(s_retry);
            esp_timer_start_once(s_retry, ms * 1000);
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *g = data;
        s_ip = g->ip_info.ip.addr;
        s_attempt = 0;
        s_connected = true;
        ESP_LOGI(TAG, "connected, IP " IPSTR ", " HOSTNAME ".local", IP2STR(&g->ip_info.ip));
    }
}

static esp_err_t apply(const char *ssid, const char *password)
{
    wifi_config_t c = {0};
    /* a 32-byte SSID has no terminator, as the driver expects */
    memcpy(c.sta.ssid, ssid, strnlen(ssid, sizeof(c.sta.ssid)));
    memcpy(c.sta.password, password, strnlen(password, sizeof(c.sta.password)));
    c.sta.scan_method = WIFI_ALL_CHANNEL_SCAN; /* strongest access point, not the first one */
    c.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    c.sta.threshold.authmode = password[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    c.sta.pmf_cfg.capable = true;
    c.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    const esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &c);
    memset(&c, 0, sizeof(c));
    return err;
}

static bool load(char ssid[33], char password[65])
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    size_t sl = 33, pl = 65;
    const bool ok = nvs_get_str(h, "ssid", ssid, &sl) == ESP_OK && nvs_get_str(h, "pass", password, &pl) == ESP_OK;
    nvs_close(h);
    return ok && ssid[0] != 0;
}

static esp_err_t mdns_begin(void)
{
    ESP_RETURN_ON_ERROR(mdns_init(), TAG, "mdns");
    ESP_RETURN_ON_ERROR(mdns_hostname_set(HOSTNAME), TAG, "mdns name");
    return mdns_service_add(NULL, "_guitar-monitor", "_udp", GM_PORT, NULL, 0);
}

esp_err_t wifi_start(bool associate)
{
    s_associate = associate;
    /* the driver prints the SSID at info level */
    esp_log_level_set("wifi", ESP_LOG_WARN);
    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "netif");
    ESP_RETURN_ON_ERROR(esp_event_loop_create_default(), TAG, "event loop");
    esp_netif_t *netif = esp_netif_create_default_wifi_sta();
    ESP_RETURN_ON_FALSE(netif != NULL, ESP_FAIL, TAG, "netif");
    esp_netif_set_hostname(netif, HOSTNAME);
    const wifi_init_config_t ic = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&ic), TAG, "init");
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), TAG, "storage"); /* no flash writes at run time */
    const esp_timer_create_args_t ta = {.callback = connect, .name = "wifi_retry"};
    ESP_RETURN_ON_ERROR(esp_timer_create(&ta, &s_retry), TAG, "timer");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL), TAG, "events");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL), TAG, "events");
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "mode");

    char ssid[33] = {0}, password[65] = {0};
    s_configured = associate && load(ssid, password);
    if (s_configured) {
        const esp_err_t err = apply(ssid, password);
        memset(password, 0, sizeof(password));
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "stored credentials rejected (%s)", esp_err_to_name(err));
            s_configured = false;
        }
    } else if (associate) {
        ESP_LOGW(TAG, "no credentials: run tools/wifi_setup.py or the console command \"wifi set\"");
    }
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "start");
    ESP_RETURN_ON_ERROR(esp_wifi_set_ps(WIFI_PS_NONE), TAG, "power save");
    ESP_RETURN_ON_ERROR(esp_wifi_set_bandwidth(WIFI_IF_STA, WIFI_BW20), TAG, "bandwidth");
    if (esp_wifi_set_country_code(CONFIG_GM_WIFI_COUNTRY, true) != ESP_OK) {
        ESP_LOGE(TAG, "invalid country code " CONFIG_GM_WIFI_COUNTRY);
    }
    if (!associate) {
        return ESP_OK;
    }
    if (mdns_begin() != ESP_OK) {
        ESP_LOGE(TAG, "mDNS not available, use the IP address");
    }
    connect(NULL); /* only now: all radio settings are in place */
    return ESP_OK;
}

esp_err_t wifi_set_credentials(const char *ssid, const char *password)
{
    const size_t pl = strlen(password);
    if (ssid[0] == 0 || strlen(ssid) > 32 || pl > 64 || (pl > 0 && pl < 8)) {
        return ESP_ERR_INVALID_ARG;
    }
    nvs_handle_t h;
    ESP_RETURN_ON_ERROR(nvs_open(NVS_NS, NVS_READWRITE, &h), TAG, "nvs");
    esp_err_t err = nvs_set_str(h, "ssid", ssid);
    err = err != ESP_OK ? err : nvs_set_str(h, "pass", password);
    err = err != ESP_OK ? err : nvs_commit(h);
    nvs_close(h);
    ESP_RETURN_ON_ERROR(err, TAG, "nvs");
    if (!s_associate) {
        return ESP_OK;
    }
    esp_timer_stop(s_retry);
    s_configured = false; /* no automatic reconnect with half-changed settings */
    esp_wifi_disconnect();
    vTaskDelay(pdMS_TO_TICKS(100));
    ESP_RETURN_ON_ERROR(apply(ssid, password), TAG, "config");
    s_configured = true;
    s_attempt = 0;
    connect(NULL);
    return ESP_OK;
}

esp_err_t wifi_forget(void)
{
    s_configured = false;
    esp_timer_stop(s_retry);
    esp_wifi_disconnect();
    wifi_config_t c = {0};
    esp_wifi_set_config(WIFI_IF_STA, &c);
    nvs_handle_t h;
    ESP_RETURN_ON_ERROR(nvs_open(NVS_NS, NVS_READWRITE, &h), TAG, "nvs");
    esp_err_t err = nvs_erase_all(h);
    err = err != ESP_OK ? err : nvs_commit(h);
    nvs_close(h);
    return err;
}

void wifi_get_info(wifi_info_t *o)
{
    *o = (wifi_info_t){.configured = s_configured, .connected = s_connected, .disconnects = s_disconnects,
                       .last_reason = s_reason};
    const esp_ip4_addr_t ip = {.addr = s_ip};
    snprintf(o->ip, sizeof(o->ip), IPSTR, IP2STR(&ip));
    wifi_ap_record_t ap;
    if (s_connected && esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        o->rssi = ap.rssi;
        o->channel = ap.primary;
    }
}
