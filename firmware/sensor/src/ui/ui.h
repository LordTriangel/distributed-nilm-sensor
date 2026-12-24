/*
 * Modul ui: Taster und OLED (Softwareplan 4.10). Eigener Thread mit Priorität
 * 8, hinter det, rec und net: Die Anzeige darf keinen davon aufhalten.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_UI_H
#define NILM_UI_H

/**
 * @brief Thread für Taster und OLED starten. Einmal beim Start; ohne I2C bleibt die Anzeige aus.
 */
void ui_start(void);

#endif /* NILM_UI_H */
