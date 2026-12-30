/* Settings that survive a restart. Own NVS namespace: the Wi-Fi credentials (gm_wifi) are never touched here. */
#include <string.h>

#include "app.h"
#include "nvs.h"

#define NVS_NS "gm_cfg"

void cfg_load(cfg_t *c)
{
    /* tx_mac is a placeholder: set your transmitter with the console command txmac, see docs/HOWTO.md */
    *c = (cfg_t){.source = SOURCE_ESPNOW, .channel = 8, .tx_mac = {0x02, 0, 0, 0, 0, 0x01}, .knob = KNOB_ON};
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    uint8_t v, mac[6];
    size_t n = sizeof(mac);
    if (nvs_get_u8(h, "source", &v) == ESP_OK && v <= SOURCE_WIFI) {
        c->source = (source_t)v;
    }
    if (nvs_get_u8(h, "channel", &v) == ESP_OK && v >= 1 && v <= 13) {
        c->channel = v;
    }
    if (nvs_get_blob(h, "tx_mac", mac, &n) == ESP_OK && n == sizeof(mac)) {
        memcpy(c->tx_mac, mac, sizeof(mac));
    }
    if (nvs_get_u8(h, "knob", &v) == ESP_OK && v <= KNOB_REVERSED) {
        c->knob = (knob_mode_t)v;
    }
    nvs_close(h);
}

esp_err_t cfg_save(const cfg_t *c)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_u8(h, "source", (uint8_t)c->source);
    err = err != ESP_OK ? err : nvs_set_u8(h, "channel", c->channel);
    err = err != ESP_OK ? err : nvs_set_blob(h, "tx_mac", c->tx_mac, sizeof(c->tx_mac));
    err = err != ESP_OK ? err : nvs_set_u8(h, "knob", (uint8_t)c->knob);
    err = err != ESP_OK ? err : nvs_commit(h);
    nvs_close(h);
    return err;
}
