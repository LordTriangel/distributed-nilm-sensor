/*
 * Inhalte der Bildschirme, aufgerufen nur von app.c. Alle Funktionen zeichnen
 * in ein vorher gelöschtes Bild.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef SHOW_PAGES_H
#define SHOW_PAGES_H

#include "app.h"

/**
 * @brief Hinweis auf die Wirkung der OK-Taste.
 *
 * @param[in] page Seite, enum app_page
 * @return Text, höchstens 25 Zeichen
 */
const char *page_hint(uint8_t page);

/**
 * @brief Eine Seite mit Kopfzeile zeichnen.
 *
 * @param[in,out] fb Bildspeicher
 * @param[in,out] a Zustand der Bedienung
 * @param[in] page Seite, enum app_page
 * @param[in] sys Werte des Geräts
 * @param[in] now Zeit in ms
 */
void page_draw(struct gfx_fb *fb, struct app *a, uint8_t page, const struct app_sys *sys,
	       uint32_t now);

/**
 * @brief Startbild: Zange um einen Leiter, dahinter läuft ein Sinus ein.
 *
 * @param[in,out] fb Bildspeicher
 * @param[in] t ms seit dem Start
 * @param[in] sys Werte des Geräts
 */
void page_splash(struct gfx_fb *fb, uint32_t t, const struct app_sys *sys);

/**
 * @brief Namensliste zum Lernen eines Geräts.
 *
 * @param[in,out] fb Bildspeicher
 * @param[in] a Zustand der Bedienung
 */
void page_pick(struct gfx_fb *fb, const struct app *a);

/**
 * @brief Meldung eines neuen Ereignisses über die Seite legen.
 *
 * @param[in,out] fb Bildspeicher
 * @param[in] a Zustand der Bedienung
 * @param[in] t ms seit dem Ereignis
 */
void page_popup(struct gfx_fb *fb, const struct app *a, uint32_t t);

/**
 * @brief Kurze Meldung am unteren Rand.
 *
 * @param[in,out] fb Bildspeicher
 * @param[in] s Text
 */
void page_toast(struct gfx_fb *fb, const char *s);

/**
 * @brief Fortschritt beim Ausschalten.
 *
 * @param[in,out] fb Bildspeicher
 * @param[in] pct 0 bis 100
 */
void page_power(struct gfx_fb *fb, uint8_t pct);

/**
 * @brief Überraschung: beide Tasten kurz zusammen.
 *
 * @param[in,out] fb Bildspeicher
 * @param[in] a Zustand der Bedienung
 * @param[in] now Zeit in ms
 */
void page_egg(struct gfx_fb *fb, const struct app *a, uint32_t now);

#endif /* SHOW_PAGES_H */
