/* Interfaces between the ESP-IDF parts of the receiver. The audio logic is in components/gm_core. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "driver/gpio.h"
#include "esp_err.h"
#include "gm_engine.h"
#include "gm_netstat.h"

/* Never use IO3, IO45, IO46 (straps) and IO35-37 (octal PSRAM). */
#define PIN_I2S_BCK GPIO_NUM_5
#define PIN_I2S_LRCK GPIO_NUM_6
#define PIN_I2S_DOUT GPIO_NUM_7
#define PIN_DAC_UNMUTE GPIO_NUM_21 /* XSMT: low = muted; external 1 k to GND */
#define PIN_DAC_ATT2 GPIO_NUM_1    /* gain straps, low = 0 dB (ATT0 is a jumper to GND on the DAC board) */
#define PIN_DAC_ATT1 GPIO_NUM_2
#define PIN_LED GPIO_NUM_13        /* IO4 (knob) and IO10 (battery) are ADC inputs, see panel.c */

/* ---- audio.c: core 1, owns the engine */
#define RX_BUF_SIZE (GM_MAX_PAYLOAD + 1) /* one more byte, so that a too long datagram is noticed */

typedef enum { CMD_BUFFER_MS, CMD_VOLUME_DB, CMD_MUTE, CMD_TONE } audio_cmd_t;

void dac_pins_init(void); /* first call in app_main: DAC muted */
esp_err_t audio_start(void);
/* Zero-copy hand-over from the network task: receive into rx_buffer, then commit if it was valid audio. */
uint8_t *audio_rx_buffer(void);
void audio_rx_commit(const gm_audio_t *a, int64_t t_us);
void audio_cmd(audio_cmd_t cmd, float value);
void audio_tone(float hz, uint8_t channels, float seconds);
typedef struct {
    gm_engine_stats_t e;
    uint32_t rx_ring_drops, dma_underruns, render_us_max;
} audio_stats_t;
#if CONFIG_GM_RECORD
/* Copies the next frames sent to I2S (left, right), from the first sample that is not zero on. The DAC stays muted. */
esp_err_t audio_record_start(int32_t *buf, uint32_t frames);
uint32_t audio_record_frames(void); /* recorded so far */
void audio_record_stop(void);       /* buf is free again after this */
#endif
/* Updated once per second. Returns the number of the update. */
uint32_t audio_stats(audio_stats_t *out);

/* ---- cfg.c */
typedef enum { SOURCE_ESPNOW = 0, SOURCE_WIFI = 1 } source_t;
typedef enum { KNOB_OFF = 0, KNOB_ON = 1, KNOB_REVERSED = 2 } knob_mode_t;
typedef struct {
    source_t source;
    uint8_t channel;   /* ESP-NOW only */
    uint8_t tx_mac[6]; /* the only transmitter that is accepted */
    knob_mode_t knob;  /* not off: the knob sets the volume, volume_db of the sender is ignored */
} cfg_t;
void cfg_load(cfg_t *c); /* defaults for everything that is not stored */
esp_err_t cfg_save(const cfg_t *c);

/* ---- espnow.c: core 0 */
typedef struct {
    int64_t t_last_us; /* last valid packet, 0 = none yet */
    uint32_t bad, foreign; /* invalid packets of the transmitter; packets of other devices */
    int rssi, rssi_last;   /* mean of the last second; last packet */
} espnow_info_t;
esp_err_t espnow_start(const cfg_t *cfg); /* after wifi_start(false) */
void espnow_get_info(espnow_info_t *info, gm_jitter_result_t *jitter);

/* ---- net.c: core 0 */
esp_err_t net_start(void);
void net_stats(gm_jitter_result_t *jitter, uint32_t *bad_packets);

/* ---- wifi.c */
/* associate = false: radio only, no router; the stored credentials are not even read. */
esp_err_t wifi_start(bool associate);
/* Stores the credentials in NVS and connects (if the source is Wi-Fi). */
esp_err_t wifi_set_credentials(const char *ssid, const char *password);
esp_err_t wifi_forget(void);
typedef struct {
    bool configured, connected;
    int rssi, channel;
    uint32_t disconnects;
    int last_reason;
    char ip[16];
} wifi_info_t;
void wifi_get_info(wifi_info_t *out);

/* ---- panel.c: knob, LED, battery */
typedef struct {
    knob_mode_t knob;
    int knob_mv, battery_mv; /* battery about 0 = not fitted */
} panel_info_t;
esp_err_t panel_start(const cfg_t *cfg);
void panel_set_knob(knob_mode_t m);
void panel_get(panel_info_t *out);
void panel_remote_volume(float db); /* volume_db from the sender; ignored while the knob is in use */

/* ---- ota.c */
void ota_request(void);      /* restarts into the update mode */
bool ota_take_request(void); /* true once after ota_request */
void ota_run(void);          /* does not return */
void ota_confirm_later(void);

/* ---- console.c */
esp_err_t console_start(const cfg_t *cfg);
