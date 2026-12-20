# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.20.0)

# Board-Definition und Bindings kommen über zephyr/module.yml
# (board_root/dts_root = firmware/sensor). Nicht doppelt setzen!
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nilm_sensor)

target_include_directories(app PRIVATE
  include
  src/adc
  src/acq
)

target_sources(app PRIVATE
  src/main.c
  src/adc/ads131m08_ll.c
  src/adc/ads131m08.c
  src/acq/acq_time.c
)

target_sources_ifdef(CONFIG_NILM_ACQ_STAGE_A app PRIVATE src/acq/acq_stage_a.c)
target_sources_ifdef(CONFIG_NILM_ACQ_STAGE_B app PRIVATE src/acq/acq_stage_b.c)
