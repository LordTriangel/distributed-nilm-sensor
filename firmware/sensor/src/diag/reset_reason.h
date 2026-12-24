/*
 * Neustartgrund für die Statusmeldung (FORMAT.md 6) aus den Bits von hwinfo
 * und der Marke des Task-Watchdogs. Nur Rechnung, ohne eigenen Zustand;
 * Aufrufer ist diag_init().
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_RESET_REASON_H
#define NILM_RESET_REASON_H

#include <stdbool.h>
#include <stdint.h>

/** Neustartgrund. Werte wie das Feld reset_reason in FORMAT.md 6 */
enum reset_reason {
	RST_UNKNOWN = 0,  /**< unbekannt */
	RST_POWER_ON,     /**< Einschalten */
	RST_PIN,          /**< Reset-Pin */
	RST_WATCHDOG,     /**< Watchdog, Task oder Hardware */
	RST_SOFTWARE,     /**< verlangter Neustart */
	RST_BROWNOUT,     /**< Unterspannung */
	RST_CPU_FAULT,    /**< CPU-Fehler */
	RST_SYSTEM_OFF,   /**< Wecken aus System OFF */
};

/**
 * @brief Neustartgrund bestimmen.
 *
 * Der Task-Watchdog startet per Software neu; ohne die Marke wäre er von einem verlangten Neustart
 * nicht zu unterscheiden. Sie zählt deshalb nur zusammen mit RESET_SOFTWARE.
 *
 * @param[in] cause ODER der RESET_*-Bits aus hwinfo_get_reset_cause()
 * @param[in] wdt_mark true = vor dem Neustart ist der Task-Watchdog abgelaufen
 * @return Neustartgrund; bei mehreren Bits der aussagekräftigste
 */
enum reset_reason reset_reason_map(uint32_t cause, bool wdt_mark);

#endif /* NILM_RESET_REASON_H */
