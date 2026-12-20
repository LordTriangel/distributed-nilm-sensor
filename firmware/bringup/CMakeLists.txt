# SPDX-License-Identifier: MIT
#
# Bring-Up-Firmware der Sensoreinheit Rev. 1.5 (Plan: docs/bringup/BRINGUP-FIRMWARE-PLAN.md).
# Board-Definition und Bindings kommen aus firmware/sensor, damit die
# Pinbelegung an genau einer Stelle steht.
cmake_minimum_required(VERSION 3.20.0)

# Board und Bindings kommen über zephyr/module.yml (board_root/dts_root =
# firmware/sensor). Ein zusätzliches BOARD_ROOT hier führt beim Bauen aus einem
# zweiten Worktree zu "Board ... defined multiple times" (19.12.2026).

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nilm_bringup)

# ads131m08_ll liegt seit AP1 (Softwareplan 11.1) in firmware/lib/ads131m08 und
# wird mit firmware/sensor und firmware/acqtest geteilt.
set(ADS_LL_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../lib/ads131m08)
target_include_directories(app PRIVATE ${ADS_LL_DIR})

target_sources(app PRIVATE
	src/main.c
	src/bu_pins.c
	src/bu_drdy.c
	${ADS_LL_DIR}/ads131m08_ll.c
	src/bu_ads.c
	src/bu_power.c
	src/bu_clkout.c
	src/bu_selftest.c
	src/bu_cap.c
)
