# SPDX-License-Identifier: MIT
#
# Modultest des Threads det (det.c) mit nachgebildeten Nachbarn acq, cfg, rec
# und diag. Den Rechenkern det_core prüft tools/detector gegen die Referenz.
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nilm_det_test)

set(S ${CMAKE_CURRENT_SOURCE_DIR}/../../src)
set(FW_LIB ${S}/../../lib)

target_include_directories(app PRIVATE ${S}/../include ${S}/acq ${S}/adc ${S}/cfg ${S}/det
	${S}/diag ${S}/store ${FW_LIB}/ads131m08)
target_sources(app PRIVATE
	src/main.c
	${S}/det/det.c
	${S}/det/det_core.c
	${S}/acq/acq_time.c
	${FW_LIB}/ads131m08/ads131m08_ll.c
)
