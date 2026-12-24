# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.20.0)

# Das Anwendungsverzeichnis ist automatisch BOARD_ROOT und DTS_ROOT, daher
# werden boards/hm/sensoreinheit_rev15 und dts/bindings ohne weitere
# Angaben gefunden.
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nilm_sensor)

# Gemeinsame Quellen mit firmware/bringup und firmware/acqtest
set(FW_LIB ${CMAKE_CURRENT_SOURCE_DIR}/../lib)

target_include_directories(app PRIVATE
	include
	src/adc
	src/acq
	src/cfg
	src/det
	src/diag
	src/net
	src/pwr
	src/store
	src/tsync
	src/ui
	${FW_LIB}/ads131m08
	${FW_LIB}/capout
)

target_sources(app PRIVATE
	src/main.c
	src/adc/adc.c
	src/adc/adc_bus_zephyr.c
	src/acq/acq_stufe_a.c
	src/acq/acq_time.c
	src/cfg/cfg.c
	src/cfg/cfg_core.c
	src/det/det.c
	src/det/det_core.c
	src/diag/diag.c
	src/diag/reset_reason.c
	src/net/nilm_proto.c
	src/net/nilm_proto_cfg.c
	src/pwr/pwr.c
	src/pwr/pwr_core.c
	src/store/rec.c
	src/store/ring.c
	src/store/rms_pack.c
	src/store/store.c
	src/ui/ui.c
	src/ui/ui_core.c
	${FW_LIB}/ads131m08/ads131m08_ll.c
)

target_sources_ifdef(CONFIG_NILM_NET app PRIVATE
	src/net/net.c
	src/net/net_plan.c
	src/net/status.c
	src/tsync/tsync.c
)

# Labor-Build (prj_lab.conf): Shell-Kommandos und Mitschnitt
target_sources_ifdef(CONFIG_NILM_LAB app PRIVATE
	src/adc/adc_shell.c
	src/acq/acq_shell.c
	src/diag/cap.c
	src/diag/cap_core.c
	src/diag/shell.c
	${FW_LIB}/capout/capout.c
)
