idf_component_register(SRCS "main.c" "audio.c" "net.c" "wifi.c" "cfg.c" "espnow.c" "console.c" "panel.c" "ota.c" INCLUDE_DIRS "."
    PRIV_REQUIRES gm_core esp_adc esp_driver_i2s esp_driver_gpio esp_driver_uart esp_driver_usb_serial_jtag esp_timer esp_wifi esp_netif esp_event
                  nvs_flash lwip console esp_app_format app_update bootloader_support esp_http_server)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Werror -Wno-unused-parameter)
