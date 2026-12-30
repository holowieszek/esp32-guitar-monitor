#include "app.h"
#include "esp_app_desc.h"
#include "esp_check.h"
#include "esp_log.h"
#include "nvs_flash.h"

void app_main(void)
{
    dac_pins_init();
    ESP_LOGI("main", "guitar monitor receiver %s", esp_app_get_description()->version);
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) { /* never erased here: it holds the Wi-Fi credentials */
        ESP_LOGE("main", "NVS not usable (%s): default settings, no Wi-Fi credentials", esp_err_to_name(err));
    }
    if (ota_take_request()) {
        ota_run();
    }
    cfg_t cfg;
    cfg_load(&cfg);
    ESP_ERROR_CHECK(audio_start()); /* before Wi-Fi: "tone" works without a network */
    ESP_ERROR_CHECK_WITHOUT_ABORT(panel_start(&cfg)); /* sound works without the panel */
    ESP_ERROR_CHECK(wifi_start(cfg.source == SOURCE_WIFI));
    ESP_ERROR_CHECK(cfg.source == SOURCE_WIFI ? net_start() : espnow_start(&cfg));
    ESP_ERROR_CHECK(console_start(&cfg));
    ota_confirm_later();
}
