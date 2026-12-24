/*
 * Versorgung der Showcase: Akku und USB am nPM1300, Ernte-Signal, RGB-LED,
 * Startversuche des Analogteils, Ausschalten. Ersetzt das Modul pwr der
 * Hauptfirmware und stellt acq dessen pwr_report_analog() bereit.
 *
 * Die langsamen Arbeiten laufen in einer eigenen Workqueue mit niedriger
 * Priorität.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef SHOW_POWER_H
#define SHOW_POWER_H

#include <stdbool.h>
#include <stdint.h>

#include "app.h"

/** Farben der RGB-LED, als Bitmaske mischbar. */
#define LED_RED   1u
#define LED_GREEN 2u
#define LED_BLUE  4u

/**
 * @brief Messung des Akkus und Startversuche des Analogteils beginnen.
 */
void power_start(void);

/**
 * @brief Aktuelle Werte in die Anzeigedaten eintragen.
 *
 * @param[in,out] sys Analogteil, Akku, USB, Ernte und Temperatur werden gesetzt
 */
void power_get(struct app_sys *sys);

/**
 * @brief RGB-LED für kurze Zeit einschalten.
 *
 * @param[in] color LED_RED, LED_GREEN, LED_BLUE oder deren Summe
 * @param[in] ms Dauer
 */
void power_led(uint8_t color, uint32_t ms);

/**
 * @brief Alles abschalten und in System OFF gehen; Taste OK weckt. Kehrt nicht zurück.
 *
 * Das OLED muss der Aufrufer vorher abschalten.
 */
void power_off(void);

#endif /* SHOW_POWER_H */
