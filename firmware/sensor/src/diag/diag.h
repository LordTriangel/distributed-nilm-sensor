/*
 * Diagnose (Softwareplan 4.9, 4.11): Zeitbasis, Neustartgrund, Watchdog,
 * Prüfeingang für die Zeitkette.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_DIAG_H
#define NILM_DIAG_H

#include <stdint.h>
#include <zephyr/kernel.h>

/* Kennung des Prüfeingangs im Feld det eines Events (FORMAT.md 3) */
#define DIAG_DET_TRIGGER 255u

enum diag_wdt { DIAG_WDT_DET = 0, DIAG_WDT_NET, DIAG_WDT_COUNT };

/* Einheitenzeit in us: k_cycle_get_64() löst am GRTC 1 us auf (Plan 4.11) */
static inline uint64_t diag_now_us(void)
{
	return k_cyc_to_us_floor64(k_cycle_get_64());
}

/* Neustartgrund lesen und Watchdog starten */
void diag_init(void);
/* Zufallszahl dieses Starts */
uint32_t diag_boot_id(void);
/* Tabelle reset_reason in FORMAT.md 6 */
uint8_t diag_reset_reason(void);
const char *diag_reset_str(uint8_t reason);

/*
 * Lebenszeichen eines Threads. Das erste schaltet dessen Überwachung ein,
 * diag_wdt_suspend() wieder aus: ohne Analogteil kommen keine Blöcke, und
 * ein Watchdog-Neustart würde daran nichts ändern (F-SE-09).
 */
void diag_alive(enum diag_wdt ch);
void diag_wdt_suspend(enum diag_wdt ch);

/* Prüfeingang D0 (CONFIG_NILM_DIAG_TRIGGER), sonst ohne Wirkung */
int diag_trigger_init(void);

#endif /* NILM_DIAG_H */
