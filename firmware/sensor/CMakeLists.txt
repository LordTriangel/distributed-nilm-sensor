# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.20.0)

# Das Anwendungsverzeichnis ist automatisch BOARD_ROOT und DTS_ROOT, daher
# werden boards/hm/sensoreinheit_rev15 und dts/bindings ohne weitere
# Angaben gefunden.
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nilm_sensor)

target_include_directories(app PRIVATE include)
target_sources(app PRIVATE src/main.c)
