# SPDX-License-Identifier: MIT
#
# Modultests für store (Flash-Ringe auf dem Flash-Simulator).
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nilm_store_test)

set(SENSOR_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../..)

target_include_directories(app PRIVATE ${SENSOR_DIR}/include ${SENSOR_DIR}/src/store)
target_sources(app PRIVATE
	src/main.c
	${SENSOR_DIR}/src/store/ring.c
	${SENSOR_DIR}/src/store/store.c
)
