/*
 * Umsetzung zu gfx.h; dort steht die Beschreibung der öffentlichen Funktionen.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stddef.h>
#include <string.h>

#include "gfx.h"

void gfx_clear(struct gfx_fb *fb)
{
	memset(fb, 0, sizeof(*fb));
}

void gfx_px(struct gfx_fb *fb, int x, int y, enum gfx_col c)
{
	uint8_t bit;

	if (x < 0 || x >= GFX_W || y < 0 || y >= GFX_H) {
		return;
	}
	bit = (uint8_t)(1u << (y % 8));
	if (c == GFX_ON) {
		fb->px[y / 8][x] |= bit;
	} else if (c == GFX_OFF) {
		fb->px[y / 8][x] &= (uint8_t)~bit;
	} else {
		fb->px[y / 8][x] ^= bit;
	}
}

bool gfx_get(const struct gfx_fb *fb, int x, int y)
{
	return x >= 0 && x < GFX_W && y >= 0 && y < GFX_H &&
	       ((fb->px[y / 8][x] >> (y % 8)) & 1u) != 0u;
}

void gfx_fill(struct gfx_fb *fb, int x, int y, int w, int h, enum gfx_col c)
{
	for (int i = 0; i < w; i++) {
		for (int j = 0; j < h; j++) {
			gfx_px(fb, x + i, y + j, c);
		}
	}
}

void gfx_rect(struct gfx_fb *fb, int x, int y, int w, int h, enum gfx_col c)
{
	gfx_fill(fb, x, y, w, 1, c);
	gfx_fill(fb, x, y + h - 1, w, 1, c);
	gfx_fill(fb, x, y + 1, 1, h - 2, c);
	gfx_fill(fb, x + w - 1, y + 1, 1, h - 2, c);
}

/**
 * @brief Betrag einer ganzen Zahl.
 *
 * @param[in] v Zahl
 * @return Betrag
 */
static int iabs(int v)
{
	return v < 0 ? -v : v;
}

void gfx_line(struct gfx_fb *fb, int x0, int y0, int x1, int y1, enum gfx_col c)
{
	int dx = iabs(x1 - x0), dy = -iabs(y1 - y0);
	int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1, err = dx + dy;

	for (;;) {
		int e2 = 2 * err;

		gfx_px(fb, x0, y0, c);
		if (x0 == x1 && y0 == y1) {
			return;
		}
		if (e2 >= dy) {
			err += dy;
			x0 += sx;
		}
		if (e2 <= dx) {
			err += dx;
			y0 += sy;
		}
	}
}

/**
 * @brief Nächstes Zeichen aus UTF-8 lesen (bis 3 Byte, mehr braucht keine Schrift).
 *
 * @param[in,out] s Zeiger in den Text, rückt weiter
 * @return Codepunkt, 0 am Ende
 */
static uint16_t next_cp(const char **s)
{
	const uint8_t *p = (const uint8_t *)*s;

	if (p[0] == 0u) {
		return 0;
	}
	if ((p[0] & 0xE0u) == 0xC0u && p[1] != 0u) {
		*s += 2;
		return (uint16_t)(((p[0] & 0x1Fu) << 6) | (p[1] & 0x3Fu));
	}
	if ((p[0] & 0xF0u) == 0xE0u && p[1] != 0u && p[2] != 0u) {
		*s += 3;
		return (uint16_t)(((p[0] & 0x0Fu) << 12) | ((p[1] & 0x3Fu) << 6) | (p[2] & 0x3Fu));
	}
	*s += 1;
	return p[0];
}

/**
 * @brief Bild eines Zeichens suchen.
 *
 * @param[in] f Schrift
 * @param[in] cp Codepunkt
 * @return Spaltendaten oder NULL
 */
static const uint8_t *glyph(const struct gfx_font *f, uint16_t cp)
{
	uint32_t lo = 0, hi = f->n;

	while (lo < hi) {
		uint32_t mid = (lo + hi) / 2u;

		if (f->cp[mid] == cp) {
			return &f->px[mid * f->w * ((f->h + 7u) / 8u)];
		}
		if (f->cp[mid] < cp) {
			lo = mid + 1u;
		} else {
			hi = mid;
		}
	}
	return NULL;
}

/**
 * @brief Links und rechts abzuschneidende Spalten: Satzzeichen in großen Ziffern sind schmal.
 *
 * @param[in] f Schrift
 * @param[in] cp Codepunkt
 * @return Spalten je Seite
 */
static int trim(const struct gfx_font *f, uint16_t cp)
{
	return f->w >= 12u && (cp == ',' || cp == '.') ? f->w / 4 : 0;
}

/**
 * @brief Zusätzliche freie Spalte hinter Zeichen, die in der kleinen Schrift alle Spalten füllen.
 *
 * @param[in] f Schrift
 * @param[in] cp Codepunkt
 * @return 0 oder 1
 */
static int gap(const struct gfx_font *f, uint16_t cp)
{
	return f == &font_s && (cp == 'm' || cp == 'w') ? 1 : 0;
}

int gfx_text(struct gfx_fb *fb, const struct gfx_font *f, int x, int y, const char *s,
	     enum gfx_col c)
{
	int nb = (f->h + 7) / 8;
	uint16_t cp;

	while ((cp = next_cp(&s)) != 0u) {
		const uint8_t *g = glyph(f, cp);
		int t = trim(f, cp);

		for (int i = t; g != NULL && i < f->w - t; i++) {
			for (int j = 0; j < f->h; j++) {
				if ((g[i * nb + j / 8] >> (j % 8)) & 1u) {
					gfx_px(fb, x + i - t, y + j, c);
				}
			}
		}
		x += f->w - 2 * t + gap(f, cp);
	}
	return x;
}

int gfx_text_w(const struct gfx_font *f, const char *s)
{
	int w = 0;
	uint16_t cp;

	while ((cp = next_cp(&s)) != 0u) {
		w += f->w - 2 * trim(f, cp) + gap(f, cp);
	}
	return w;
}

void gfx_text_r(struct gfx_fb *fb, const struct gfx_font *f, int x, int y, const char *s,
		enum gfx_col c)
{
	(void)gfx_text(fb, f, x - gfx_text_w(f, s), y, s, c);
}

void gfx_text_c(struct gfx_fb *fb, const struct gfx_font *f, int y, const char *s,
		enum gfx_col c)
{
	(void)gfx_text(fb, f, (GFX_W - gfx_text_w(f, s)) / 2, y, s, c);
}
