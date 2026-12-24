/*
 * Umsetzung zu reset_reason.h; dort steht die Beschreibung der öffentlichen Funktionen.
 *
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/drivers/hwinfo.h>
#include <zephyr/sys/util.h>

#include "reset_reason.h"

enum reset_reason reset_reason_map(uint32_t cause, bool wdt_mark)
{
	/* Reihenfolge: das Aussagekräftigste zuerst, die Bits sammeln sich an */
	static const struct {
		uint32_t bit;
		enum reset_reason reason;
	} map[] = {
		{ RESET_WATCHDOG, RST_WATCHDOG },
		{ RESET_CPU_LOCKUP, RST_CPU_FAULT },
		{ RESET_LOW_POWER_WAKE, RST_SYSTEM_OFF },
		{ RESET_BROWNOUT, RST_BROWNOUT },
		{ RESET_SOFTWARE, RST_SOFTWARE },
		{ RESET_PIN, RST_PIN },
		{ RESET_POR, RST_POWER_ON }, /* steht beim nRF54L für das Wecken durch VBUS */
	};

	if (wdt_mark && (cause & RESET_SOFTWARE)) {
		return RST_WATCHDOG;
	}
	for (size_t i = 0; i < ARRAY_SIZE(map); i++) {
		if (cause & map[i].bit) {
			return map[i].reason;
		}
	}
	/* Der nRF54L meldet beim Einschalten kein Bit [prüfen am Gerät] */
	return cause == 0u ? RST_POWER_ON : RST_UNKNOWN;
}
