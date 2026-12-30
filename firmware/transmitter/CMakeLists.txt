# Guitar monitor transmitter: PC (USB-Serial/JTAG) -> ESP32-C6 -> ESP-NOW -> receiver. ESP-IDF v6.1.1.
cmake_minimum_required(VERSION 3.22)
set(PROJECT_VER "0.2.0")
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../receiver/components/gm_core")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(guitar_monitor_tx)
