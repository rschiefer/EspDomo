# EspDomo's 802.15.4 radio: firmware for the ESP32-C6 on the hub's USB hub.
# Built separately (idf.py -C c6 set-target esp32c6 build); the hub flashes it over USB.
cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(espdomo_c6)
