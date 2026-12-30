# Guitar monitor receiver: ESP32-S3 (ESP-NOW or Wi-Fi/UDP) -> I2S -> PCM5122. ESP-IDF v6.1.1.
cmake_minimum_required(VERSION 3.16)
set(PROJECT_VER "0.3.2")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(guitar_monitor_rx)
