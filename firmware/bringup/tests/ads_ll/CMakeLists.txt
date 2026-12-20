# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(ads_ll_test)

# Gemeinsame Quelle firmware/lib/ads131m08 (seit AP1)
set(ADS_LL_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../../../lib/ads131m08)
target_include_directories(app PRIVATE ${ADS_LL_DIR})
target_sources(app PRIVATE src/main.c ${ADS_LL_DIR}/ads131m08_ll.c)
