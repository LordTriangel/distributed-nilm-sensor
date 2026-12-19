# SPDX-License-Identifier: MIT
#
# Bring-Up-Firmware der Sensoreinheit Rev. 1.5 (Plan: docs/bringup/BRINGUP-FIRMWARE-PLAN.md).
# Board-Definition und Bindings kommen aus firmware/sensor, damit die
# Pinbelegung an genau einer Stelle steht.
cmake_minimum_required(VERSION 3.20.0)

list(APPEND BOARD_ROOT ${CMAKE_CURRENT_LIST_DIR}/../sensor)
list(APPEND DTS_ROOT   ${CMAKE_CURRENT_LIST_DIR}/../sensor)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nilm_bringup)

target_sources(app PRIVATE
	src/main.c
	src/bu_pins.c
	src/bu_drdy.c
	src/ads131m08_ll.c
	src/bu_ads.c
	src/bu_power.c
	src/bu_clkout.c
	src/bu_selftest.c
	src/bu_cap.c
)
