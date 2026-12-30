/* Commands on the console port: native USB (USB-Serial/JTAG) by default, UART0 as an option. Lines that start with "GMWIFI|" are read by tools/wifi_setup.py. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "app.h"
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
#include "driver/usb_serial_jtag.h"
#else
#include "driver/uart.h"
#endif
#include "esp_check.h"
#include "esp_console.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_rom_crc.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "console";

static cfg_t s_cfg;

static bool number(const char *s, float lo, float hi, float *out)
{
    char *end;
    *out = strtof(s, &end);
    if (end == s || *end != 0 || !isfinite(*out) || *out < lo || *out > hi) {
        printf("expected a number from %g to %g\n", (double)lo, (double)hi);
        return false;
    }
    return true;
}

static int cmd_status(int argc, char **argv)
{
    audio_stats_t a;
    gm_jitter_result_t j;
    wifi_info_t w;
    uint32_t bad;
    audio_stats(&a);
    const gm_engine_stats_t *e = &a.e;
    if (s_cfg.source == SOURCE_ESPNOW) {
        espnow_info_t n;
        espnow_get_info(&n, &j);
        bad = n.bad;
        char age[32] = "never";
        if (n.t_last_us != 0) {
            snprintf(age, sizeof(age), "%.1f s ago", (double)(esp_timer_get_time() - n.t_last_us) / 1e6);
        }
        printf("source   espnow, channel %d, transmitter " MACSTR ", rssi %d dBm, last valid packet %s\n", s_cfg.channel,
               MAC2STR(s_cfg.tx_mac), n.rssi_last, age);
        printf("radio    %lu packets of other devices ignored\n", (unsigned long)n.foreign);
    } else {
        net_stats(&j, &bad);
        wifi_get_info(&w);
        printf("source   wifi, %s, ip %s, rssi %d dBm, channel %d, disconnects %lu\n",
               w.connected ? "connected" : w.configured ? "connecting" : "not configured", w.ip, w.rssi, w.channel,
               (unsigned long)w.disconnects);
    }
    printf("stream   %s, %u frames x %u blocks, packets %lu, bad %lu, stream losses %lu\n", gm_state_name(e->state),
           e->frames, e->blocks, (unsigned long)e->packets, (unsigned long)bad, (unsigned long)e->stream_losses);
    printf("blocks   lost %lu = recovered %lu + not rescued; concealed %lu, late %lu\n",
           (unsigned long)e->lost_blocks, (unsigned long)e->recovered_blocks, (unsigned long)e->concealed_blocks,
           (unsigned long)e->late_blocks);
    printf("jitter   p50 %.2f, p99 %.2f, max %.2f ms (last second)\n", (double)j.p50_ms, (double)j.p99_ms,
           (double)j.max_ms);
    printf("buffer   target %.2f, min %.2f, avg %.2f ms, underruns %lu, resyncs %lu, drift %+.1f ppm\n",
           (double)e->buffer_ms_target, (double)e->buffer_ms_min, (double)e->buffer_ms_avg,
           (unsigned long)e->underruns, (unsigned long)e->resyncs, (double)e->drift_ppm);
    printf("output   volume %.1f dB, mute %s, DAC %s, render max %lu us, DMA underruns %lu, ring drops %lu\n",
           (double)e->volume_db, e->mute ? "on" : "off", e->dac_on ? "on" : "muted",
           (unsigned long)a.render_us_max, (unsigned long)a.dma_underruns, (unsigned long)a.rx_ring_drops);
    panel_info_t p;
    panel_get(&p);
    printf("panel    knob %s, %d mV; battery %d mV%s\n", p.knob == KNOB_OFF ? "off" : p.knob == KNOB_ON ? "on" : "reversed",
           p.knob_mv, p.battery_mv, p.battery_mv < 2500 ? " (not fitted)" : "");
    printf("memory   free %u, lowest %u bytes\n", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    return 0;
}

static int cmd_buffer(int argc, char **argv)
{
    float v;
    if (argc != 2 || !number(argv[1], GM_BUFFER_MS_MIN, GM_BUFFER_MS_MAX, &v)) {
        return 1;
    }
    audio_cmd(CMD_BUFFER_MS, v);
    return 0;
}

static int cmd_volume(int argc, char **argv)
{
    float v;
    if (argc != 2 || !number(argv[1], GM_VOLUME_DB_MIN, GM_VOLUME_DB_MAX, &v)) {
        return 1;
    }
    if (s_cfg.knob != KNOB_OFF) {
        printf("the knob sets the volume; use \"knob off\" first\n");
        return 1;
    }
    audio_cmd(CMD_VOLUME_DB, v);
    return 0;
}

static int cmd_ota(int argc, char **argv)
{
    printf("restarting into the update mode\n");
    vTaskDelay(pdMS_TO_TICKS(100));
    ota_request();
    return 1;
}

static int cmd_knob(int argc, char **argv)
{
    static const char *const name[] = {"off", "on", "reversed"};
    for (int i = 0; argc == 2 && i < 3; i++) {
        if (strcmp(argv[1], name[i]) == 0) {
            s_cfg.knob = (knob_mode_t)i;
            panel_set_knob(s_cfg.knob);
            const esp_err_t err = cfg_save(&s_cfg);
            printf("knob %s, %s\n", name[i], err == ESP_OK ? "stored" : esp_err_to_name(err));
            return err != ESP_OK;
        }
    }
    printf("knob on | knob reversed | knob off\n");
    return 1;
}

static int cmd_mute(int argc, char **argv)
{
    if (argc != 2 || (strcmp(argv[1], "on") != 0 && strcmp(argv[1], "off") != 0)) {
        printf("mute on | mute off\n");
        return 1;
    }
    audio_cmd(CMD_MUTE, strcmp(argv[1], "on") == 0);
    return 0;
}

static int cmd_tone(int argc, char **argv)
{
    float hz = 440, seconds = 5;
    uint8_t ch = 3;
    if (argc > 1 && strcmp(argv[1], "off") == 0) {
        audio_tone(440, 0, 0);
        return 0;
    }
    if ((argc > 1 && !number(argv[1], 20, 5000, &hz)) || (argc > 2 && !number(argv[2], 0.1f, 60, &seconds))) {
        return 1;
    }
    if (argc > 3) {
        ch = strcmp(argv[3], "left") == 0 ? 1 : strcmp(argv[3], "right") == 0 ? 2 : 3;
    }
    printf("tone %.0f Hz, %.1f s, %s, -20 dBFS before the volume control\n", (double)hz, (double)seconds,
           ch == 1 ? "left" : ch == 2 ? "right" : "both");
    audio_tone(hz, ch, seconds);
    return 0;
}

static int save_and_restart(void)
{
    const esp_err_t err = cfg_save(&s_cfg);
    if (err != ESP_OK) {
        printf("not stored: %s\n", esp_err_to_name(err));
        return 1;
    }
    printf("stored, restarting\n");
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(200));
    esp_restart();
    return 0;
}

static int cmd_source(int argc, char **argv)
{
    if (argc == 1) {
        printf("%s, espnow channel %d\n", s_cfg.source == SOURCE_ESPNOW ? "espnow" : "wifi", s_cfg.channel);
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "wifi") == 0) {
        s_cfg.source = SOURCE_WIFI;
        return save_and_restart();
    }
    if (argc <= 3 && strcmp(argv[1], "espnow") == 0) {
        float ch = s_cfg.channel;
        if (argc == 3 && (!number(argv[2], 1, 13, &ch) || ch != floorf(ch))) {
            return 1;
        }
        s_cfg.channel = (uint8_t)ch;
        s_cfg.source = SOURCE_ESPNOW;
        return save_and_restart();
    }
    printf("source | source espnow [channel 1..13] | source wifi\n");
    return 1;
}

static int cmd_txmac(int argc, char **argv)
{
    unsigned m[6];
    char end;
    if (argc == 1) {
        printf(MACSTR "\n", MAC2STR(s_cfg.tx_mac));
        return 0;
    }
    bool ok = argc == 2 && strlen(argv[1]) == 17 &&
              sscanf(argv[1], "%2x:%2x:%2x:%2x:%2x:%2x%c", &m[0], &m[1], &m[2], &m[3], &m[4], &m[5], &end) == 6;
    if (!ok || (m[0] & 1)) {
        printf("txmac | txmac aa:bb:cc:dd:ee:ff (address of one device)\n");
        return 1;
    }
    for (int i = 0; i < 6; i++) {
        s_cfg.tx_mac[i] = (uint8_t)m[i];
    }
    return save_and_restart();
}

static int read_byte(uint8_t *c)
{
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    return usb_serial_jtag_read_bytes(c, 1, pdMS_TO_TICKS(200));
#else
    return uart_read_bytes(CONFIG_ESP_CONSOLE_UART_NUM, c, 1, pdMS_TO_TICKS(200));
#endif
}

/* Reads one line directly from the driver: no echo, not in the command history. */
static bool read_secret_line(char *buf, size_t cap)
{
    const int64_t start = esp_timer_get_time();
    size_t n = 0;
    while (esp_timer_get_time() - start < 60000000) {
        uint8_t c;
        if (read_byte(&c) != 1) {
            continue;
        }
        if (c == '\r' || c == '\n') {
            if (n == 0 && c == '\n' && esp_timer_get_time() - start < 50000) {
                continue; /* second half of CR LF of the previous line */
            }
            buf[n] = 0;
            return true;
        }
        if (c == 3) { /* Ctrl-C */
            return false;
        }
        if (c == 8 || c == 127) {
            n -= n > 0;
        } else if (n + 1 < cap) {
            buf[n++] = (char)c;
        } else {
            return false;
        }
    }
    return false;
}

static int wifi_set(void)
{
    char ssid[34] = {0}, password[66] = {0};
    esp_err_t err = ESP_ERR_TIMEOUT;
    printf("GMWIFI|SSID (not echoed):\n");
    fflush(stdout);
    if (read_secret_line(ssid, sizeof(ssid))) {
        printf("GMWIFI|PASSWORD (not echoed, empty = open network):\n");
        fflush(stdout);
        if (read_secret_line(password, sizeof(password))) {
            err = wifi_set_credentials(ssid, password);
        }
    }
    memset(password, 0, sizeof(password));
    memset(ssid, 0, sizeof(ssid));
    if (err != ESP_OK) {
        printf("GMWIFI|ERROR %s\n", err == ESP_ERR_INVALID_ARG ? "SSID 1-32, password 8-64 characters or empty"
                                                                 : esp_err_to_name(err));
        return 1;
    }
    printf("GMWIFI|SAVED\n");
    if (s_cfg.source != SOURCE_WIFI) {
        printf("GMWIFI|NOT_CONNECTED source is espnow, use: source wifi\n");
        return 0;
    }
    for (int i = 0; i < 200; i++) {
        wifi_info_t w;
        wifi_get_info(&w);
        if (w.connected) {
            printf("GMWIFI|CONNECTED %s\n", w.ip);
            return 0;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    wifi_info_t w;
    wifi_get_info(&w);
    printf("GMWIFI|NOT_CONNECTED reason %d\n", w.last_reason);
    return 1;
}

#if CONFIG_GM_RECORD
/* The console driver has a TX buffer of 256 bytes and refuses longer pieces. */
static void usb_write(const void *data, size_t n)
{
    const uint8_t *p = data;
    while (n > 0) {
        const int k = usb_serial_jtag_write_bytes(p, n > 128 ? 128 : n, pdMS_TO_TICKS(1000));
        if (k <= 0) {
            return; /* nobody reads */
        }
        p += k;
        n -= (size_t)k;
    }
}

/* Answer: "GMREC|<frames>|<crc32>\n", then the raw samples: int32 left, right. Read by tools/record.py. */
static int cmd_record(int argc, char **argv)
{
    float seconds;
    if (argc != 2 || !number(argv[1], 0.1f, 18, &seconds)) {
        printf("record <seconds 0.1..18>\n");
        return 1;
    }
    const uint32_t frames = (uint32_t)(seconds * GM_FS_HZ);
    int32_t *buf = heap_caps_malloc(frames * 8, MALLOC_CAP_SPIRAM);
    if (buf == NULL || audio_record_start(buf, frames) != ESP_OK) {
        printf("no memory\n");
        heap_caps_free(buf);
        return 1;
    }
    printf("GMREC|ARMED\n");
    const int64_t limit = esp_timer_get_time() + 180000000;
    while (audio_record_frames() + CONFIG_GM_DMA_FRAMES <= frames && esp_timer_get_time() < limit) {
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    audio_record_stop();
    const uint32_t n = audio_record_frames();
    esp_log_level_set("*", ESP_LOG_NONE);
    printf("GMREC|%lu|%08lx\n", (unsigned long)n, (unsigned long)esp_rom_crc32_le(0, (const uint8_t *)buf, n * 8));
    fflush(stdout);
    fsync(fileno(stdout));
    usb_write(buf, n * 8);
    esp_log_level_set("*", ESP_LOG_INFO);
    heap_caps_free(buf);
    return 0;
}
#endif

static int cmd_wifi(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "set") == 0) {
        return wifi_set();
    }
    if (argc == 2 && strcmp(argv[1], "forget") == 0) {
        const esp_err_t err = wifi_forget();
        printf("%s\n", err == ESP_OK ? "credentials erased" : esp_err_to_name(err));
        return err != ESP_OK;
    }
    if (argc != 1) {
        printf("wifi | wifi set | wifi forget\n");
        return 1;
    }
    wifi_info_t w;
    wifi_get_info(&w);
    printf("%s, ip %s, rssi %d dBm, channel %d, disconnects %lu, last reason %d\n",
           w.connected ? "connected" : w.configured ? "connecting" : "not configured", w.ip, w.rssi, w.channel,
           (unsigned long)w.disconnects, w.last_reason);
    return 0;
}

esp_err_t console_start(const cfg_t *cfg)
{
    s_cfg = *cfg;
    static const esp_console_cmd_t cmds[] = {
        {.command = "status", .help = "Network, stream, buffer and output state", .func = cmd_status},
        {.command = "buffer", .help = "Jitter buffer target", .hint = "<ms 2..60>", .func = cmd_buffer},
        {.command = "volume", .help = "Output level", .hint = "<dB -60..0>", .func = cmd_volume},
        {.command = "knob", .help = "Volume knob on IO4; stored", .hint = "on|reversed|off", .func = cmd_knob},
        {.command = "ota", .help = "Restart and wait 5 min for a firmware over Wi-Fi (tools/ota.py)", .func = cmd_ota},
        {.command = "mute", .help = "Mute the output", .hint = "on|off", .func = cmd_mute},
        {.command = "tone", .help = "Quiet sine without Wi-Fi", .hint = "[Hz] [seconds] [left|right|both] | off",
         .func = cmd_tone},
        {.command = "source", .help = "Where the audio comes from; stored, restarts the receiver",
         .hint = "[espnow [channel] | wifi]", .func = cmd_source},
        {.command = "txmac", .help = "The only ESP-NOW transmitter that is accepted; stored, restarts the receiver",
         .hint = "[aa:bb:cc:dd:ee:ff]", .func = cmd_txmac},
        {.command = "wifi", .help = "Show state; set = enter credentials; forget = erase them",
         .hint = "[set|forget]", .func = cmd_wifi},
#if CONFIG_GM_RECORD
        {.command = "record", .help = "Record the output, then send it as binary; the DAC stays muted",
         .hint = "<seconds>", .func = cmd_record},
#endif
    };
    esp_console_repl_config_t rc = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    rc.prompt = "gm>";
    rc.task_stack_size = 5120;
    rc.task_core_id = 0;
    esp_console_repl_t *repl;
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    const esp_console_dev_usb_serial_jtag_config_t uc = ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_console_new_repl_usb_serial_jtag(&uc, &rc, &repl), TAG, "repl");
#else
    const esp_console_dev_uart_config_t uc = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_console_new_repl_uart(&uc, &rc, &repl), TAG, "repl");
#endif
    for (size_t i = 0; i < sizeof(cmds) / sizeof(*cmds); i++) {
        ESP_RETURN_ON_ERROR(esp_console_cmd_register(&cmds[i]), TAG, "register");
    }
    return esp_console_start_repl(repl);
}
