/*
 * I2S output and the audio task. PCM5122 in hardware mode: slave, no MCLK, PLL from BCK = 64 fs, so 2 x 32-bit slots.
 * BCK runs from start-up on, therefore the DAC is locked before the first unmute.
 *
 * The task waits for "a DMA buffer has been sent", renders exactly one buffer and writes it. The samples are taken
 * from the jitter buffer as late as possible; they play (DMA_DESC - 1) buffers later.
 */
#include <stdatomic.h>
#include <string.h>

#include "app.h"
#include "driver/i2s_std.h"
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

static const char *TAG = "audio";

#define N CONFIG_GM_DMA_FRAMES
#define RX_SLOTS 16u /* power of two; emptied every period, Wi-Fi delivers < 10 packets per ms */

typedef struct {
    gm_audio_t a; /* a.pcm points into data */
    int64_t t_us;
    uint8_t data[(RX_BUF_SIZE + 3) & ~3];
} rx_slot_t;

typedef struct {
    audio_cmd_t cmd;
    float value, seconds;
    uint8_t channels;
} msg_t;

static gm_engine_t s_eng; /* audio task only */
static rx_slot_t s_rx[RX_SLOTS];
static atomic_uint s_rx_w, s_rx_r; /* single producer (net task), single consumer (audio task) */
static atomic_uint s_rx_drops;
static uint8_t s_scratch[RX_BUF_SIZE];
static int32_t s_out[N * 2];
static i2s_chan_handle_t s_tx;
static TaskHandle_t s_task;
static QueueHandle_t s_cmdq;
static DRAM_ATTR volatile uint32_t s_ovf;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static audio_stats_t s_stats;
static uint32_t s_stats_no;

void dac_pins_init(void)
{
    /* level first, then output enable: no pulse */
    gpio_set_level(PIN_DAC_UNMUTE, 0);
    gpio_set_level(PIN_DAC_ATT1, 0);
    gpio_set_level(PIN_DAC_ATT2, 0);
    const gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << PIN_DAC_UNMUTE | 1ULL << PIN_DAC_ATT1 | 1ULL << PIN_DAC_ATT2,
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_ERROR_CHECK(gpio_config(&cfg));
}

/* ------------------------------------------------------------------ packet ring */

uint8_t *audio_rx_buffer(void)
{
    const unsigned w = atomic_load_explicit(&s_rx_w, memory_order_relaxed);
    const unsigned r = atomic_load_explicit(&s_rx_r, memory_order_acquire);
    return w - r < RX_SLOTS ? s_rx[w % RX_SLOTS].data : s_scratch;
}

void audio_rx_commit(const gm_audio_t *a, int64_t t_us)
{
    const unsigned w = atomic_load_explicit(&s_rx_w, memory_order_relaxed);
    rx_slot_t *s = &s_rx[w % RX_SLOTS];
    if (a->pcm != s->data + GM_AUDIO_HDR_LEN) { /* it was received into the scratch buffer: ring full */
        atomic_fetch_add_explicit(&s_rx_drops, 1, memory_order_relaxed);
        return;
    }
    s->a = *a;
    s->t_us = t_us;
    atomic_store_explicit(&s_rx_w, w + 1, memory_order_release);
}

/* ------------------------------------------------------------------ I2S */

static bool IRAM_ATTR on_sent(i2s_chan_handle_t h, i2s_event_data_t *e, void *ctx)
{
    BaseType_t woken = pdFALSE;
    vTaskNotifyGiveFromISR(s_task, &woken);
    return woken == pdTRUE;
}

static bool IRAM_ATTR on_send_q_ovf(i2s_chan_handle_t h, i2s_event_data_t *e, void *ctx)
{
    s_ovf++; /* the task missed a buffer: the driver has sent zeros */
    return false;
}

static esp_err_t i2s_init(void)
{
    i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    cc.dma_desc_num = CONFIG_GM_DMA_DESC;
    cc.dma_frame_num = N;
    cc.auto_clear_after_cb = true;
    ESP_RETURN_ON_ERROR(i2s_new_channel(&cc, &s_tx, NULL), TAG, "channel");
    i2s_std_config_t sc = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(GM_FS_HZ),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {.mclk = I2S_GPIO_UNUSED, .bclk = PIN_I2S_BCK, .ws = PIN_I2S_LRCK, .dout = PIN_I2S_DOUT,
                     .din = I2S_GPIO_UNUSED},
    };
    sc.clk_cfg.clk_src = I2S_CLK_SRC_PLL_160M;
    sc.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256; /* internal only: BCK = 256 / 4 = 64 fs */
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(s_tx, &sc), TAG, "std mode");
    const i2s_event_callbacks_t cb = {.on_sent = on_sent, .on_send_q_ovf = on_send_q_ovf};
    ESP_RETURN_ON_ERROR(i2s_channel_register_event_callback(s_tx, &cb, NULL), TAG, "callbacks");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(s_tx), TAG, "enable");
    i2s_chan_info_t info;
    ESP_RETURN_ON_ERROR(i2s_channel_get_info(s_tx, &info), TAG, "info");
    ESP_LOGI(TAG, "I2S: BCK %u Hz, DMA %d x %d frames, output delay %u us", (unsigned)info.bclk_hz,
             CONFIG_GM_DMA_DESC, N, (unsigned)((CONFIG_GM_DMA_DESC - 1) * N * 1000000ull / GM_FS_HZ));
    return ESP_OK;
}

/* ------------------------------------------------------------------ recording */

#if CONFIG_GM_RECORD
static int32_t *s_rec;
static uint32_t s_rec_cap;
static atomic_uint s_rec_n;
static atomic_bool s_rec_on, s_rec_busy;

esp_err_t audio_record_start(int32_t *buf, uint32_t frames)
{
    if (atomic_load(&s_rec_on)) {
        return ESP_ERR_INVALID_STATE;
    }
    s_rec = buf;
    s_rec_cap = frames - frames % N;
    atomic_store(&s_rec_n, 0);
    atomic_store(&s_rec_on, true);
    return ESP_OK;
}

uint32_t audio_record_frames(void)
{
    return atomic_load(&s_rec_n);
}

void audio_record_stop(void)
{
    atomic_store(&s_rec_on, false);
    while (atomic_load(&s_rec_busy)) {
        vTaskDelay(1);
    }
}

static void record(void)
{
    atomic_store(&s_rec_busy, true);
    const uint32_t n = atomic_load(&s_rec_n);
    if (atomic_load(&s_rec_on) && n < s_rec_cap) {
        bool sound = n > 0;
        for (int i = 0; i < N * 2 && !sound; i++) {
            sound = s_out[i] != 0;
        }
        if (sound) {
            memcpy(s_rec + n * 2, s_out, sizeof(s_out));
            atomic_store(&s_rec_n, n + N);
        }
    }
    atomic_store(&s_rec_busy, false);
}
#endif

/* ------------------------------------------------------------------ task */

static void apply(const msg_t *m)
{
    switch (m->cmd) {
    case CMD_BUFFER_MS: gm_engine_set_buffer_ms(&s_eng, m->value); break;
    case CMD_VOLUME_DB: gm_engine_set_volume_db(&s_eng, m->value); break;
    case CMD_MUTE: gm_engine_set_mute(&s_eng, m->value != 0); break;
    case CMD_TONE: gm_engine_tone(&s_eng, m->value, m->channels, (uint32_t)(m->seconds * GM_FS_HZ)); break;
    }
}

static void audio_task(void *arg)
{
    /* here and not in audio_start: the I2S interrupt is then served by this core */
    ESP_ERROR_CHECK(i2s_init());
    gm_clock_t clock;
    gm_clock_init(&clock, N);
    bool dac_on = false;
    uint32_t ovf_seen = 0, dma_underruns = 0, periods = 0, us_max = 0;

    for (;;) {
        ulTaskNotifyTake(pdFALSE, portMAX_DELAY);
        const int64_t t0 = esp_timer_get_time();
        const uint32_t ovf = s_ovf;
        if (ovf != ovf_seen) { /* these buffers are gone: drop their notifications too, or the delay would grow */
            for (uint32_t i = ovf - ovf_seen; i > 0; i--) {
                ulTaskNotifyTake(pdFALSE, 0);
            }
            dma_underruns += ovf - ovf_seen;
            ovf_seen = ovf;
        }

        msg_t m;
        while (xQueueReceive(s_cmdq, &m, 0) == pdTRUE) {
            apply(&m);
        }
        gm_engine_begin(&s_eng, gm_clock_update(&clock, t0));
        unsigned r = atomic_load_explicit(&s_rx_r, memory_order_relaxed);
        const unsigned w = atomic_load_explicit(&s_rx_w, memory_order_acquire);
        for (; r != w; r++) {
            gm_engine_packet(&s_eng, &s_rx[r % RX_SLOTS].a, s_rx[r % RX_SLOTS].t_us);
            atomic_store_explicit(&s_rx_r, r + 1, memory_order_release);
        }
        gm_engine_render(&s_eng, s_out);
        size_t done = 0;
        i2s_channel_write(s_tx, s_out, sizeof(s_out), &done, 10); /* a buffer is free: does not block */

        bool want_on = gm_engine_dac_on(&s_eng);
#if CONFIG_GM_RECORD
        record();
        want_on = want_on && !atomic_load(&s_rec_on);
#endif
        if (want_on != dac_on) {
            dac_on = want_on;
            gpio_set_level(PIN_DAC_UNMUTE, dac_on);
        }
        const uint32_t us = (uint32_t)(esp_timer_get_time() - t0);
        us_max = us > us_max ? us : us_max;
        if (++periods >= GM_FS_HZ / N) {
            audio_stats_t st = {.rx_ring_drops = atomic_load(&s_rx_drops), .dma_underruns = dma_underruns,
                                .render_us_max = us_max};
            gm_engine_stats(&s_eng, &st.e);
            portENTER_CRITICAL(&s_mux);
            s_stats = st;
            s_stats_no++;
            portEXIT_CRITICAL(&s_mux);
            periods = 0;
            us_max = 0;
        }
    }
}

esp_err_t audio_start(void)
{
    gm_engine_init(&s_eng, N);
    s_cmdq = xQueueCreate(8, sizeof(msg_t));
    ESP_RETURN_ON_FALSE(s_cmdq != NULL, ESP_ERR_NO_MEM, TAG, "queue");
    ESP_RETURN_ON_FALSE(xTaskCreatePinnedToCore(audio_task, "audio", 5120, NULL, 22, &s_task, 1) == pdPASS,
                        ESP_ERR_NO_MEM, TAG, "task");
    return ESP_OK;
}

void audio_cmd(audio_cmd_t cmd, float value)
{
    const msg_t m = {.cmd = cmd, .value = value};
    xQueueSend(s_cmdq, &m, pdMS_TO_TICKS(20));
}

void audio_tone(float hz, uint8_t channels, float seconds)
{
    const msg_t m = {.cmd = CMD_TONE, .value = hz, .channels = channels, .seconds = seconds};
    xQueueSend(s_cmdq, &m, pdMS_TO_TICKS(20));
}

uint32_t audio_stats(audio_stats_t *out)
{
    portENTER_CRITICAL(&s_mux);
    *out = s_stats;
    const uint32_t no = s_stats_no;
    portEXIT_CRITICAL(&s_mux);
    return no;
}
