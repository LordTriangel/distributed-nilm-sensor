# SPDX-License-Identifier: MIT
#
# T-ACQ-0: Minimalprogramm für die Erfassungskette Stufe B
# (Softwareplan 4.4/4.5, Arbeitspaket AP4 in 11.1). Eigene Zephyr-Anwendung,
# Board-Definition und Bindings kommen wie bei firmware/bringup über
# zephyr/module.yml aus firmware/sensor.
cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nilm_acqtest)

set(FW_LIB ${CMAKE_CURRENT_SOURCE_DIR}/../lib)
set(SENSOR_ADC ${CMAKE_CURRENT_SOURCE_DIR}/../sensor/src/adc)

target_include_directories(app PRIVATE
	src
	${SENSOR_ADC}
	${FW_LIB}/ads131m08
	${FW_LIB}/capout
)

target_sources(app PRIVATE
	src/main.c
	src/hal_bus.c
	src/chain.c
	src/anchor_stats.c
	src/acq_shell.c
	${SENSOR_ADC}/adc.c
	${FW_LIB}/ads131m08/ads131m08_ll.c
	${FW_LIB}/capout/capout.c
)
