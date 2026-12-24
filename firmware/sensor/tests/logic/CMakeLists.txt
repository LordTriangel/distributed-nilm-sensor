# SPDX-License-Identifier: MIT
#
# Modultests der Teile ohne Hardwarebezug: Sendeplanung (net_plan),
# Zeitabgleich (tsync), Neustartgrund (reset_reason), Betriebszustände und Ladestand (pwr_core), Tasten und
# Seiten (ui_core), Bündeln der 1-s-Werte (rms_pack).
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nilm_logic_test)

set(S ${CMAKE_CURRENT_SOURCE_DIR}/../../src)

target_include_directories(app PRIVATE ${S}/../include ${S}/net ${S}/tsync ${S}/diag ${S}/pwr ${S}/ui ${S}/store)
target_sources(app PRIVATE
	src/test_net_plan.c
	src/test_tsync.c
	src/test_reset_reason.c
	src/test_pwr.c
	src/test_ui.c
	src/test_rms_pack.c
	${S}/net/net_plan.c
	${S}/net/nilm_proto.c
	${S}/tsync/tsync.c
	${S}/diag/reset_reason.c
	${S}/pwr/pwr_core.c
	${S}/ui/ui_core.c
	${S}/store/rms_pack.c
)
