/*
 * Diagnose (Softwareplan 4.9, 4.11): Zeitbasis, Neustartgrund, Watchdog,
 * Prüfeingang für die Zeitkette. Ohne eigenen Thread; main ruft diag_init()
 * und diag_trigger_init(), det und net melden sich mit diag_alive().
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_DIAG_H
#define NILM_DIAG_H

#include <stdint.h>
#include <zephyr/kernel.h>

/** Kennung des Prüfeingangs im Feld det eines Events (FORMAT.md 3) */
#define DIAG_DET_TRIGGER 255u

/** Überwachte Threads: det und net. */
enum diag_wdt { DIAG_WDT_DET = 0, DIAG_WDT_NET, DIAG_WDT_COUNT };

/**
 * @brief Einheitenzeit lesen: k_cycle_get_64() löst am GRTC 1 us auf (Plan 4.11).
 *
 * @return Zeit seit dem Start in us
 */
static inline uint64_t diag_now_us(void)
{
	return k_cyc_to_us_floor64(k_cycle_get_64());
}

/**
 * @brief Neustartgrund lesen, boot_id würfeln und Watchdog starten. Als Erstes in main() aufrufen.
 */
void diag_init(void);

/**
 * @brief Kennung dieses Starts lesen.
 *
 * @return Zufallszahl ungleich 0, bei jedem Start neu
 */
uint32_t diag_boot_id(void);

/**
 * @brief Grund des letzten Neustarts lesen.
 *
 * @return Kode laut Tabelle reset_reason in FORMAT.md 6
 */
uint8_t diag_reset_reason(void);

/**
 * @brief Neustartgrund als Text.
 *
 * @param[in] reason Kode aus diag_reset_reason()
 * @return Text, "?" bei unbekanntem Kode
 */
const char *diag_reset_str(uint8_t reason);

/**
 * @brief Lebenszeichen eines Threads an den Watchdog.
 *
 * Das erste schaltet dessen Überwachung ein. Bleibt es danach zu lange aus, startet die Einheit
 * neu.
 *
 * @param[in] ch Kennung des Threads
 */
void diag_alive(enum diag_wdt ch);

/**
 * @brief Watchdog-Überwachung eines Threads ausschalten, bis zum nächsten diag_alive().
 *
 * Ohne Analogteil kommen keine Blöcke, und ein Watchdog-Neustart würde daran nichts ändern
 * (F-SE-09).
 *
 * @param[in] ch Kennung des Threads
 */
void diag_wdt_suspend(enum diag_wdt ch);

/**
 * @brief Prüfeingang D0 einrichten (CONFIG_NILM_DIAG_TRIGGER), sonst ohne Wirkung.
 *
 * @return 0 oder Fehler des GPIO-Treibers
 */
int diag_trigger_init(void);

#endif /* NILM_DIAG_H */
