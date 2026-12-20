# SPDX-License-Identifier: MIT
#
# Modultest der Ankerauswertung von T-ACQ-0 (Histogramm, Ausgleichsgerade).
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(acqtest_anchor_stats_test)

set(ACQTEST_SRC ${CMAKE_CURRENT_SOURCE_DIR}/../../src)

target_include_directories(app PRIVATE ${ACQTEST_SRC})
target_sources(app PRIVATE
	src/main.c
	${ACQTEST_SRC}/anchor_stats.c
)
