/* Volume knob, status LED and battery voltage. Low priority on core 0, never touches the audio task directly.
 *
 * IO4  (ADC1 channel 3): wiper of a linear potentiometer between GND and 3V3, 100 nF to GND
 * IO13: LED through 1 k to GND. On = sound arrives; short blink every 2 s = no transmitter; fast blink = battery low
 * IO10 (ADC1 channel 9): cell voltage / 2 (R2 and R3). Not fitted = reads about 0 V and is ignored */
#include <math.h>
#include <stdatomic.h>

#include "app.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_check.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "gm_knob.h"

#define CH_KNOB ADC_CHANNEL_3
#define CH_BAT ADC_CHANNEL_9
#define TICK_MS 20
#define BAT_FITTED_MV 2500
#define BAT_LOW_MV 3300

static const char *TAG = "panel";
static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_cal;
static atomic_int s_mode, s_knob_mv, s_bat_mv;

static int read_mv(adc_channel_t ch)
{
    int sum = 0, n = 0;
    for (int i = 0; i < 16; i++) {
        int mv;
        if (adc_oneshot_get_calibrated_result(s_adc, s_cal, ch, &mv) == ESP_OK) {
            sum += mv;
            n++;
        }
    }
    return n != 0 ? sum / n : -1;
}

static bool led(unsigned tick)
{
    const int bat = atomic_load(&s_bat_mv);
    static audio_stats_t a;
    if (tick % 10 == 0) { /* 5 times per second: the copy is shared with the audio task */
        audio_stats(&a);
    }
    const unsigned ms = tick * TICK_MS;
    if (bat > BAT_FITTED_MV && bat < BAT_LOW_MV) {
        return ms % 300 < 150;
    }
    return a.e.state == GM_RUN || ms % 2000 < 80;
}

static void panel_task(void *arg)
{
    float knob = -1, bat = 0, sent = 1; /* 1 dB is never a valid level: the first reading is always applied */
    int mode = -1;
    for (unsigned tick = 0;; tick++) {
        const int mv = read_mv(CH_KNOB);
        if (mv >= 0) {
            knob = knob < 0 ? mv : knob + 0.25f * (mv - knob);
            atomic_store(&s_knob_mv, (int)lrintf(knob));
        }
        if (tick % 50 == 0) {
            const int b = read_mv(CH_BAT) * 2;
            bat = tick == 0 ? b : bat + 0.2f * (b - bat);
            atomic_store(&s_bat_mv, (int)lrintf(bat));
        }
        const int m = atomic_load(&s_mode);
        if (m != mode) {
            mode = m;
            sent = 1;
        }
        if (m != KNOB_OFF && knob >= 0) {
            const float db = gm_knob_db(knob, m == KNOB_REVERSED);
            if (gm_knob_moved(sent, db)) {
                sent = db;
                audio_cmd(CMD_VOLUME_DB, db);
            }
        }
        gpio_set_level(PIN_LED, led(tick));
        vTaskDelay(pdMS_TO_TICKS(TICK_MS));
    }
}

void panel_set_knob(knob_mode_t m)
{
    atomic_store(&s_mode, m);
}

void panel_get(panel_info_t *o)
{
    *o = (panel_info_t){.knob = (knob_mode_t)atomic_load(&s_mode), .knob_mv = atomic_load(&s_knob_mv), .battery_mv = atomic_load(&s_bat_mv)};
}

void panel_remote_volume(float db)
{
    if (atomic_load(&s_mode) == KNOB_OFF) {
        audio_cmd(CMD_VOLUME_DB, db);
    }
}

esp_err_t panel_start(const cfg_t *cfg)
{
    const gpio_config_t g = {.pin_bit_mask = 1ULL << PIN_LED, .mode = GPIO_MODE_OUTPUT};
    ESP_RETURN_ON_ERROR(gpio_config(&g), TAG, "led");
    const adc_oneshot_unit_init_cfg_t u = {.unit_id = ADC_UNIT_1};
    ESP_RETURN_ON_ERROR(adc_oneshot_new_unit(&u, &s_adc), TAG, "adc");
    const adc_oneshot_chan_cfg_t c = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_12};
    ESP_RETURN_ON_ERROR(adc_oneshot_config_channel(s_adc, CH_KNOB, &c), TAG, "knob");
    ESP_RETURN_ON_ERROR(adc_oneshot_config_channel(s_adc, CH_BAT, &c), TAG, "battery");
    const adc_cali_curve_fitting_config_t k = {.unit_id = ADC_UNIT_1, .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_12};
    ESP_RETURN_ON_ERROR(adc_cali_create_scheme_curve_fitting(&k, &s_cal), TAG, "calibration");
    atomic_store(&s_mode, cfg->knob);
    return xTaskCreatePinnedToCore(panel_task, "panel", 3584, NULL, 2, NULL, 0) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
