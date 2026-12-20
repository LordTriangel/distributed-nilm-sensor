# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.20.0)

# Das Anwendungsverzeichnis ist automatisch BOARD_ROOT und DTS_ROOT, daher
# werden boards/hm/sensoreinheit_rev15 und dts/bindings ohne weitere
# Angaben gefunden.
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nilm_sensor)

# Gemeinsame Quellen mit firmware/bringup und firmware/acqtest
set(FW_LIB ${CMAKE_CURRENT_SOURCE_DIR}/../lib)

target_include_directories(app PRIVATE
	include
	src/adc
	src/acq
	src/pwr
	src/diag
	${FW_LIB}/ads131m08
	${FW_LIB}/capout
)

target_sources(app PRIVATE
	src/main.c
	src/adc/adc.c
	src/adc/adc_bus_zephyr.c
	src/acq/acq_stufe_a.c
	src/acq/acq_time.c
	src/pwr/pwr.c
	${FW_LIB}/ads131m08/ads131m08_ll.c
)

# Labor-Build (prj_lab.conf): Shell-Kommandos und Mitschnitt
target_sources_ifdef(CONFIG_NILM_LAB app PRIVATE
	src/adc/adc_shell.c
	src/acq/acq_shell.c
	src/diag/cap.c
	${FW_LIB}/capout/capout.c
)
