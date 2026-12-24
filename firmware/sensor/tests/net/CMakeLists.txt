# SPDX-License-Identifier: MIT
#
# Modultest des Ablaufs in net.c mit nachgebildetem OpenThread, Pi, store und
# cfg. Sendeplanung, Paketformate und Zeitabgleich laufen echt mit.
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nilm_net_test)

if(NOT ZEPHYR_OPENTHREAD_MODULE_DIR)
	message(FATAL_ERROR "Modul openthread fehlt (Teil des NCS); der Test braucht dessen Header")
endif()

set(S ${CMAKE_CURRENT_SOURCE_DIR}/../../src)

# Nur die Header von OpenThread; die Funktionen bildet main.c nach.
target_include_directories(app PRIVATE ${S}/../include ${S}/cfg ${S}/diag ${S}/net ${S}/store
	${S}/tsync ${ZEPHYR_OPENTHREAD_MODULE_DIR}/include
	${ZEPHYR_BASE}/modules/openthread/include)
# In der Firmware kommen diese Symbole aus Kconfig und setzen CONFIG_OPENTHREAD voraus.
target_compile_definitions(app PRIVATE CONFIG_NILM_NET=1 CONFIG_NILM_NET_TX_POWER_DBM=8
	CONFIG_NILM_SERVER_ADDR="" CONFIG_OPENTHREAD_NETWORKKEY="")
target_sources(app PRIVATE
	src/main.c
	${S}/net/net.c
	${S}/net/net_plan.c
	${S}/net/nilm_proto.c
	${S}/net/nilm_proto_cfg.c
	${S}/tsync/tsync.c
)
