# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(test_acq_time)

target_include_directories(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../../src/acq)
target_sources(app PRIVATE
  src/main.c
  ${CMAKE_CURRENT_LIST_DIR}/../../src/acq/acq_time.c
)
