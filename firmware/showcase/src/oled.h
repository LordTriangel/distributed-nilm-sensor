/*
 * OLED SSD1306 über I2C, eigene kleine Ansteuerung wie in der Hauptfirmware:
 * Der Lastschalter nimmt dem Baustein die Versorgung, danach braucht er die
 * volle Startsequenz. Nur aus dem Thread der Anzeige aufrufen.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef SHOW_OLED_H
#define SHOW_OLED_H

#include <stdint.h>

#include "gfx.h"

/**
 * @brief OLED versorgen und einrichten. Es bleibt dunkel bis zum ersten oled_draw().
 *
 * @param[in] contrast Helligkeitsstufe 0 bis 2
 * @return 0 oder Fehler, wenn es nicht antwortet; dann ist es wieder abgeschaltet
 */
int oled_on(uint8_t contrast);

/**
 * @brief Anzeige und Versorgung abschalten. Schadet nicht, wenn sie schon aus sind.
 */
void oled_off(void);

/**
 * @brief Helligkeit einstellen.
 *
 * @param[in] contrast Stufe 0 bis 2
 */
void oled_contrast(uint8_t contrast);

/**
 * @brief Geänderte Teile eines Bilds übertragen.
 *
 * @param[in] fb Bildspeicher
 * @return 0, auch wenn das OLED aus ist, oder Fehler des I2C-Treibers
 */
int oled_draw(const struct gfx_fb *fb);

/**
 * @brief Ergebnis des letzten Einschaltens, für die Zustandsausgabe.
 *
 * @return 0 = OLED hat geantwortet, -EIO = keine Antwort an 0x3C
 */
int oled_error(void);

#endif /* SHOW_OLED_H */
