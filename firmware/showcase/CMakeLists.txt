# SPDX-License-Identifier: MIT
#
# Showcase: die Sensoreinheit als eigenständige Messzange mit OLED und Tasten,
# ohne Funk und Pi. ADC-Treiber, Erfassung (Stufe A) und Detektor kommen
# unverändert aus firmware/sensor, die Board-Definition über zephyr/module.yml.
cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nilm_showcase)

set(S ${CMAKE_CURRENT_SOURCE_DIR}/../sensor)
set(FW_LIB ${CMAKE_CURRENT_SOURCE_DIR}/../lib)

target_include_directories(app PRIVATE
	src
	src/core
	${S}/include
	${S}/src/adc
	${S}/src/acq
	${S}/src/det
	${S}/src/pwr
	${FW_LIB}/ads131m08
)

target_sources(app PRIVATE
	src/main.c
	src/oled.c
	src/mirror.c
	src/power.c
	src/persist.c
	src/core/app.c
	src/core/demo.c
	src/core/fonts.c
	src/core/gfx.c
	src/core/keys.c
	src/core/meter.c
	src/core/pages.c
	src/core/sig.c
	${S}/src/adc/adc.c
	${S}/src/adc/adc_bus_zephyr.c
	${S}/src/acq/acq_stufe_a.c
	${S}/src/acq/acq_time.c
	${S}/src/det/det_core.c
	${S}/src/pwr/pwr_core.c
	${FW_LIB}/ads131m08/ads131m08_ll.c
)
