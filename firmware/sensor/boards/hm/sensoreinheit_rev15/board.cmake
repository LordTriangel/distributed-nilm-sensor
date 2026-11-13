# SPDX-License-Identifier: Apache-2.0
# Abgeleitet von boards/seeed/xiao_nrf54lm20a/board.cmake (Seeed Technology).
#
# Reihenfolge = Standard-Runner: openocd zuerst, weil das XIAO einen
# Onboard-Debugger (CMSIS-DAP über USB-C) hat. Mit externem J-Link
# (z. B. nRF54L15-DK an den SWD-Pads): west flash -r jlink  bzw.  -r nrfutil
# [prüfen] Ob die OpenOCD-Version im Toolchain-Bundle den nRF54LM20A kennt;
# sonst OpenOCD aus dem Seeed-Wiki oder pyOCD verwenden.

if(CONFIG_SOC_NRF54LM20A_CPUAPP)
  board_runner_args(openocd "--cmd-load=nrf54lm20a-load" -c "targets nrf54lm20a.cpu")
  board_runner_args(jlink "--device=nRF54LM20A_M33" "--speed=4000")
endif()

include(${ZEPHYR_BASE}/boards/common/openocd.board.cmake)
include(${ZEPHYR_BASE}/boards/common/nrfutil.board.cmake)
include(${ZEPHYR_BASE}/boards/common/jlink.board.cmake)
