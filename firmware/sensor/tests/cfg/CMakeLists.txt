# SPDX-License-Identifier: MIT
#
# Modultests für cfg: Startwerte, Prüfung, Teil-Konfiguration, Settings.
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nilm_cfg_test)

set(SENSOR_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../..)

target_include_directories(app PRIVATE
	${SENSOR_DIR}/include
	${SENSOR_DIR}/src/adc
	${SENSOR_DIR}/src/cfg
	${SENSOR_DIR}/src/det
	${SENSOR_DIR}/../lib/ads131m08
)
target_sources(app PRIVATE src/main.c ${SENSOR_DIR}/src/cfg/cfg.c ${SENSOR_DIR}/src/cfg/cfg_core.c)
