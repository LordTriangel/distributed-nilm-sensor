/*
 * Spiegel der Anzeige im seriellen Terminal (115200 Baud) und Bedienung über
 * die Tastatur. So lässt sich die Zange auch ohne OLED und Taster vorführen
 * oder auf den Beamer bringen.
 *
 *   n weiter, b zurück, o OK, l OK lang, x beide Tasten
 *   m Spiegel ein/aus, s ein Bild als Hex-Zeile, i Zustand als Text
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef SHOW_MIRROR_H
#define SHOW_MIRROR_H

#include <stdbool.h>

#include "gfx.h"

/**
 * @brief Eingegebenes Zeichen holen.
 *
 * @return Zeichen oder -1
 */
int mirror_getc(void);

/**
 * @brief Text sofort ausgeben.
 *
 * @param[in] s Text
 */
void mirror_puts(const char *s);

/**
 * @brief Spiegel ein- oder ausschalten.
 *
 * @return true, wenn er jetzt läuft
 */
bool mirror_toggle(void);

/**
 * @brief Geänderte Zeilen des Bilds ins Terminal schreiben, höchstens viermal je Sekunde.
 *
 * Zeichnet 2 x 4 Punkte je Braille-Zeichen, also 64 x 16 Zeichen.
 *
 * @param[in] fb Bildspeicher
 */
void mirror_draw(const struct gfx_fb *fb);

/**
 * @brief Bild als eine Zeile "FB:" + 2048 Hex-Ziffern ausgeben (für Bildschirmfotos).
 *
 * @param[in] fb Bildspeicher
 */
void mirror_dump(const struct gfx_fb *fb);

#endif /* SHOW_MIRROR_H */
