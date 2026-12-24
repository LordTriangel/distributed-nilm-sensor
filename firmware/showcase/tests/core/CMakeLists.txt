# SPDX-License-Identifier: MIT
#
# Modultests des Rechenkerns und der Bedienung (src/core), gespeist aus den
# nachgebildeten Lasten in demo.c.
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nilm_showcase_test)

set(C ${CMAKE_CURRENT_SOURCE_DIR}/../../src/core)
set(S ${CMAKE_CURRENT_SOURCE_DIR}/../../../sensor)

target_include_directories(app PRIVATE ${C} ${S}/include ${S}/src/det ${S}/src/acq)
target_sources(app PRIVATE
	src/test_app.c
	src/test_meter.c
	${C}/app.c
	${C}/demo.c
	${C}/fonts.c
	${C}/gfx.c
	${C}/keys.c
	${C}/meter.c
	${C}/pages.c
	${C}/sig.c
	${S}/src/det/det_core.c
	${S}/src/acq/acq_time.c
)
