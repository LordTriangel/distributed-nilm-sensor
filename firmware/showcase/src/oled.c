/*
 * Umsetzung zu oled.h; dort steht die Beschreibung der öffentlichen Funktionen.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdbool.h>
#include <string.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/drivers/regulator.h>
#include <zephyr/kernel.h>
#include <zephyr/pm/device.h>

#include "oled.h"

#define OLED_ADDR DT_REG_ADDR(DT_NODELABEL(oled))
#define CTRL_CMD  0x00u
#define CTRL_DATA 0x40u
#define OLED_START_MS 100 /* nach 20 ms noch keine Antwort, ab 50 ms immer (Einheit 01, 24.12.) */

static const struct device *const i2c = DEVICE_DT_GET(DT_NODELABEL(i2c22));
static const struct device *const vdd = DEVICE_DT_GET(DT_NODELABEL(oled_vdd));

static struct gfx_fb shown; /* was im Speicher des OLED steht */
static int last_err;        /* Ergebnis des letzten Startversuchs */
static bool powered, fresh; /* fresh: Speicher noch unbekannt, Anzeige noch dunkel */

/**
 * @brief Befehle senden.
 *
 * @param[in] c Befehlsbytes
 * @param[in] n Anzahl
 * @return 0 oder Fehler des I2C-Treibers
 */
static int cmds(const uint8_t *c, size_t n)
{
	return i2c_burst_write(i2c, OLED_ADDR, CTRL_CMD, c, n);
}

/**
 * @brief Registerwert zu einer Helligkeitsstufe.
 *
 * @param[in] contrast Stufe 0 bis 2
 * @return Wert für Befehl 0x81
 */
static uint8_t level(uint8_t contrast)
{
	static const uint8_t v[] = { 0x01, 0x7F, 0xFF };

	return v[MIN(contrast, ARRAY_SIZE(v) - 1u)];
}

int oled_on(uint8_t contrast)
{
	const bool flip = IS_ENABLED(CONFIG_SHOW_OLED_FLIP);
	const uint8_t init[] = {
		0xAE,             /* Anzeige aus */
		0xD5, 0x80,       /* Takt */
		0xA8, 0x3F,       /* 64 Zeilen */
		0xD3, 0x00, 0x40, /* kein Versatz, Startzeile 0 */
		0x8D, 0x14,       /* Ladungspumpe an */
		0x20, 0x02,       /* Seitenadressierung */
		flip ? 0xA0 : 0xA1, flip ? 0xC0 : 0xC8, /* Segmente und Zeilen gespiegelt */
		0xDA, 0x12,
		0x81, level(contrast),
		0xD9, 0x22, 0xDB, 0x20,
		0xA4, 0xA6,       /* Speicherinhalt, nicht invertiert */
	};
	int err;

	if (powered) {
		return 0;
	}
	if (!device_is_ready(i2c) || !device_is_ready(vdd)) {
		return -ENODEV;
	}
	err = regulator_enable(vdd);
	if (err) {
		return err;
	}
	(void)pm_device_action_run(i2c, PM_DEVICE_ACTION_RESUME);
	powered = true;
	fresh = true;
	k_msleep(OLED_START_MS);
	err = cmds(init, sizeof(init));
	last_err = err;
	if (err) {
		oled_off();
	}
	return err;
}

int oled_error(void)
{
	return last_err;
}

void oled_off(void)
{
	static const uint8_t off = 0xAE;

	if (!powered) {
		return;
	}
	(void)cmds(&off, 1);
	/* erst die Bus-Pins loslassen, sonst speist der Pull-up das unversorgte OLED */
	(void)pm_device_action_run(i2c, PM_DEVICE_ACTION_SUSPEND);
	(void)regulator_disable(vdd);
	powered = false;
}

void oled_contrast(uint8_t contrast)
{
	const uint8_t c[] = { 0x81, level(contrast) };

	if (powered) {
		(void)cmds(c, sizeof(c));
	}
}

int oled_draw(const struct gfx_fb *fb)
{
	static const uint8_t on = 0xAF;
	int err = 0;

	if (!powered) {
		return 0;
	}
	for (uint8_t p = 0; !err && p < GFX_PAGES; p++) {
		uint32_t a = 0, b = GFX_W, col;
		uint8_t pos[3];

		if (!fresh) {
			/* nur den geänderten Ausschnitt der Seite: spart Buszeit */
			while (a < b && fb->px[p][a] == shown.px[p][a]) {
				a++;
			}
			while (b > a && fb->px[p][b - 1u] == shown.px[p][b - 1u]) {
				b--;
			}
		}
		if (a == b) {
			continue;
		}
		col = a + CONFIG_SHOW_OLED_COL;
		pos[0] = 0xB0u | p;
		pos[1] = (uint8_t)(col & 0x0Fu);
		pos[2] = (uint8_t)(0x10u | (col >> 4));
		err = cmds(pos, sizeof(pos));
		if (!err) {
			err = i2c_burst_write(i2c, OLED_ADDR, CTRL_DATA, &fb->px[p][a], b - a);
		}
	}
	if (err) {
		fresh = true; /* beim nächsten Mal alles neu */
		return err;
	}
	shown = *fb;
	if (fresh) {
		fresh = false;
		err = cmds(&on, 1); /* erst mit gültigem Inhalt einschalten */
	}
	return err;
}
