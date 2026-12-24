/*
 * Zeichnen in einen Bildspeicher im Format des SSD1306 (128 x 64 Punkte,
 * 1 Bit je Punkt, 8 Zeilen je Byte). Reines C ohne Zephyr, läuft auch im
 * Simulator (sim/). Alles außerhalb des Bilds wird abgeschnitten.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef SHOW_GFX_H
#define SHOW_GFX_H

#include <stdbool.h>
#include <stdint.h>

#define GFX_W     128 /**< Breite in Punkten */
#define GFX_H     64  /**< Höhe in Punkten */
#define GFX_PAGES 8   /**< Seiten zu 8 Zeilen */

/** Bildspeicher, px[Seite][Spalte], Bit 0 = oberste Zeile der Seite. */
struct gfx_fb {
	uint8_t px[GFX_PAGES][GFX_W];
};

/** Wie Punkte gesetzt werden. */
enum gfx_col { GFX_OFF = 0, GFX_ON, GFX_INV };

/** Schrift mit fester Zeichenbreite. */
struct gfx_font {
	uint8_t w, h;       /**< Zelle in Punkten */
	uint16_t n;         /**< Zahl der Zeichen */
	const uint16_t *cp; /**< Codepunkte, aufsteigend */
	const uint8_t *px;  /**< je Zeichen w Spalten zu (h + 7) / 8 Byte */
};

extern const struct gfx_font font_s;  /**< 5 x 7, ASCII, Umlaute, Pfeile */
extern const struct gfx_font font_m;  /**< 8 x 16, ASCII, Umlaute */
extern const struct gfx_font font_l;  /**< 12 x 24, Ziffern und Einheiten */
extern const struct gfx_font font_xl; /**< 16 x 32, nur Ziffern */

/**
 * @brief Bild löschen.
 *
 * @param[out] fb Bildspeicher
 */
void gfx_clear(struct gfx_fb *fb);

/**
 * @brief Einen Punkt setzen.
 *
 * @param[in,out] fb Bildspeicher
 * @param[in] x Spalte
 * @param[in] y Zeile
 * @param[in] c Farbe
 */
void gfx_px(struct gfx_fb *fb, int x, int y, enum gfx_col c);

/**
 * @brief Punkt lesen.
 *
 * @param[in] fb Bildspeicher
 * @param[in] x Spalte
 * @param[in] y Zeile
 * @return true, wenn der Punkt leuchtet; außerhalb false
 */
bool gfx_get(const struct gfx_fb *fb, int x, int y);

/**
 * @brief Rechteck füllen.
 *
 * @param[in,out] fb Bildspeicher
 * @param[in] x linke Spalte
 * @param[in] y oberste Zeile
 * @param[in] w Breite, auch 0 oder negativ (dann geschieht nichts)
 * @param[in] h Höhe, wie w
 * @param[in] c Farbe
 */
void gfx_fill(struct gfx_fb *fb, int x, int y, int w, int h, enum gfx_col c);

/**
 * @brief Rahmen eines Rechtecks zeichnen.
 *
 * @param[in,out] fb Bildspeicher
 * @param[in] x linke Spalte
 * @param[in] y oberste Zeile
 * @param[in] w Breite
 * @param[in] h Höhe
 * @param[in] c Farbe
 */
void gfx_rect(struct gfx_fb *fb, int x, int y, int w, int h, enum gfx_col c);

/**
 * @brief Linie zwischen zwei Punkten zeichnen.
 *
 * @param[in,out] fb Bildspeicher
 * @param[in] x0 Anfang, Spalte
 * @param[in] y0 Anfang, Zeile
 * @param[in] x1 Ende, Spalte
 * @param[in] y1 Ende, Zeile
 * @param[in] c Farbe
 */
void gfx_line(struct gfx_fb *fb, int x0, int y0, int x1, int y1, enum gfx_col c);

/**
 * @brief Text zeichnen (UTF-8). Komma und Punkt sind in den großen Schriften schmaler.
 *
 * @param[in,out] fb Bildspeicher
 * @param[in] f Schrift; unbekannte Zeichen bleiben leer
 * @param[in] x linke Spalte
 * @param[in] y oberste Zeile
 * @param[in] s Text
 * @param[in] c Farbe
 * @return Spalte hinter dem letzten Zeichen
 */
int gfx_text(struct gfx_fb *fb, const struct gfx_font *f, int x, int y, const char *s,
	     enum gfx_col c);

/**
 * @brief Breite eines Texts bestimmen.
 *
 * @param[in] f Schrift
 * @param[in] s Text (UTF-8)
 * @return Breite in Punkten
 */
int gfx_text_w(const struct gfx_font *f, const char *s);

/**
 * @brief Text rechtsbündig zeichnen.
 *
 * @param[in,out] fb Bildspeicher
 * @param[in] f Schrift
 * @param[in] x Spalte hinter dem letzten Zeichen
 * @param[in] y oberste Zeile
 * @param[in] s Text (UTF-8)
 * @param[in] c Farbe
 */
void gfx_text_r(struct gfx_fb *fb, const struct gfx_font *f, int x, int y, const char *s,
		enum gfx_col c);

/**
 * @brief Text in der Bildmitte zeichnen.
 *
 * @param[in,out] fb Bildspeicher
 * @param[in] f Schrift
 * @param[in] y oberste Zeile
 * @param[in] s Text (UTF-8)
 * @param[in] c Farbe
 */
void gfx_text_c(struct gfx_fb *fb, const struct gfx_font *f, int y, const char *s,
		enum gfx_col c);

#endif /* SHOW_GFX_H */
