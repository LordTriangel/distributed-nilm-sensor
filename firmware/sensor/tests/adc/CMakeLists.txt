# SPDX-License-Identifier: MIT
#
# Modultests für ads131m08_ll, das Modul adc (gegen einen simulierten
# ADS131M08), die Raster aus adc_raster.h, den Mitschnitt (cap_core) und sein
# Format (capout) und die Zeit der Abtastwerte aus den Blockankern (acq_time).
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nilm_adc_test)

set(SENSOR_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../..)
set(FW_LIB ${SENSOR_DIR}/../lib)

target_include_directories(app PRIVATE src ${SENSOR_DIR}/src/adc ${SENSOR_DIR}/src/acq ${SENSOR_DIR}/src/diag ${FW_LIB}/ads131m08 ${FW_LIB}/capout)
target_sources(app PRIVATE
	src/sim_ads.c
	src/test_ll.c
	src/test_raster.c
	src/test_adc.c
	src/test_cap_core.c
	src/test_capout.c
	src/test_acq_time.c
	${SENSOR_DIR}/src/adc/adc.c
	${SENSOR_DIR}/src/acq/acq_time.c
	${SENSOR_DIR}/src/diag/cap_core.c
	${FW_LIB}/ads131m08/ads131m08_ll.c
	${FW_LIB}/capout/capout.c
)
