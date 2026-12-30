idf_component_register(SRCS "main.c" PRIV_REQUIRES gm_core esp_wifi esp_netif esp_event esp_timer esp_driver_gpio
                       esp_driver_usb_serial_jtag nvs_flash)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Werror -Wno-unused-parameter)
