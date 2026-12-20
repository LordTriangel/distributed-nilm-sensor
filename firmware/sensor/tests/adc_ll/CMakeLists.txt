# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(test_adc_ll)

target_include_directories(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../../src/adc)
target_sources(app PRIVATE
  src/main.c
  ${CMAKE_CURRENT_LIST_DIR}/../../src/adc/ads131m08_ll.c
)
