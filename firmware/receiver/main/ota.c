/* Update over the home network. The receiver normally has no network (ESP-NOW only), so an update is a separate mode:
 * CONTROL {"ota":true} through the transmitter or the console command "ota" stores a flag and restarts. The next start connects
 * with the stored Wi-Fi credentials and waits 5 minutes for POST /ota (tools/ota.py); no audio, DAC muted, LED blinks fast.
 * The flag is erased first, so every other restart is a normal one. A new image that does not run for 20 s is rolled back. */
#include <string.h>

#include "app.h"
#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_check.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

#define NVS_NS "gm_cfg"
#define WINDOW_S 300
#define DESC_OFFSET (sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t))
#define DESC_END (DESC_OFFSET + sizeof(esp_app_desc_t))

static const char *TAG = "ota";
static volatile bool s_busy, s_done;

static esp_err_t flag(bool set)
{
    nvs_handle_t h;
    ESP_RETURN_ON_ERROR(nvs_open(NVS_NS, NVS_READWRITE, &h), TAG, "nvs");
    esp_err_t err = set ? nvs_set_u8(h, "ota", 1) : nvs_erase_key(h, "ota");
    err = err != ESP_OK ? err : nvs_commit(h);
    nvs_close(h);
    return err;
}

void ota_request(void)
{
    if (flag(true) == ESP_OK) {
        esp_restart();
    }
}

bool ota_take_request(void)
{
    return flag(false) == ESP_OK; /* erase fails if there is no flag */
}

static esp_err_t get_info(httpd_req_t *r)
{
    char s[96];
    const esp_app_desc_t *d = esp_app_get_description();
    snprintf(s, sizeof(s), "%s %s %s\n", d->project_name, d->version, esp_ota_get_running_partition()->label);
    return httpd_resp_sendstr(r, s);
}

static esp_err_t fail(httpd_req_t *r, const char *why)
{
    ESP_LOGE(TAG, "%s", why);
    return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, why);
}

/* The first bytes must be an image of this project for this chip. */
static bool ours(const uint8_t *p)
{
    const esp_image_header_t *h = (const void *)p;
    esp_app_desc_t d;
    memcpy(&d, p + DESC_OFFSET, sizeof(d));
    return h->magic == ESP_IMAGE_HEADER_MAGIC && h->chip_id == ESP_CHIP_ID_ESP32S3 && d.magic_word == ESP_APP_DESC_MAGIC_WORD &&
           strncmp(d.project_name, esp_app_get_description()->project_name, sizeof(d.project_name)) == 0;
}

static esp_err_t post_ota(httpd_req_t *r)
{
    static uint8_t buf[4096];
    const esp_partition_t *to = esp_ota_get_next_update_partition(NULL);
    if (to == NULL || r->content_len < DESC_END || r->content_len > to->size) {
        return fail(r, "wrong size");
    }
    s_busy = true;
    esp_ota_handle_t h = 0;
    esp_err_t err = ESP_OK;
    const char *why = NULL;
    size_t have = 0, total = 0;
    int timeouts = 0;
    while (total < r->content_len && why == NULL) {
        const size_t left = r->content_len - total - have;
        const size_t room = sizeof(buf) - have;
        const int n = left == 0 ? 0 : httpd_req_recv(r, (char *)buf + have, left < room ? left : room);
        if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 4) {
            continue;
        }
        if (n < 0 || (n == 0 && left != 0)) {
            why = "connection lost";
            break;
        }
        have += (size_t)n;
        if (have < sizeof(buf) && total + have < r->content_len) {
            continue;
        }
        if (h == 0) {
            if (!ours(buf)) {
                why = "not a receiver image";
                break;
            }
            err = esp_ota_begin(to, OTA_WITH_SEQUENTIAL_WRITES, &h);
        }
        err = err != ESP_OK ? err : esp_ota_write(h, buf, have);
        why = err != ESP_OK ? "flash write failed" : NULL;
        total += have;
        have = 0;
    }
    if (why != NULL) {
        if (h != 0) {
            esp_ota_abort(h);
        }
        s_busy = false;
        return fail(r, why);
    }
    if (esp_ota_end(h) != ESP_OK || esp_ota_set_boot_partition(to) != ESP_OK) { /* checks the SHA-256 of the image */
        s_busy = false;
        return fail(r, "image damaged");
    }
    httpd_resp_sendstr(r, "ok, restarting\n");
    s_done = true;
    return ESP_OK;
}

void ota_run(void)
{
    ESP_LOGW(TAG, "update mode for %d s", WINDOW_S);
    httpd_handle_t srv = NULL;
    httpd_config_t c = HTTPD_DEFAULT_CONFIG();
    c.stack_size = 6144;
    c.recv_wait_timeout = 10;
    esp_err_t err = wifi_start(true);
    err = err != ESP_OK ? err : httpd_start(&srv, &c);
    if (err == ESP_OK) {
        httpd_register_uri_handler(srv, &(httpd_uri_t){.uri = "/", .method = HTTP_GET, .handler = get_info});
        httpd_register_uri_handler(srv, &(httpd_uri_t){.uri = "/ota", .method = HTTP_POST, .handler = post_ota});
    }
    gpio_set_direction(PIN_LED, GPIO_MODE_OUTPUT);
    for (int t = 0; err == ESP_OK && !s_done && (t < WINDOW_S * 10 || s_busy); t++) {
        gpio_set_level(PIN_LED, t & 1);
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();
}

static void confirm_task(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(20000));
    esp_ota_mark_app_valid_cancel_rollback();
    ESP_LOGI(TAG, "new firmware confirmed");
    vTaskDelete(NULL);
}

void ota_confirm_later(void)
{
    esp_ota_img_states_t st;
    if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY) {
        xTaskCreatePinnedToCore(confirm_task, "ota_ok", 3072, NULL, 1, NULL, 0);
    }
}
