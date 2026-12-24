/*
 * Umsetzung zu persist.h; dort steht die Beschreibung der öffentlichen Funktionen.
 *
 * SPDX-License-Identifier: MIT
 */

#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>

#include "meter.h"
#include "persist.h"

LOG_MODULE_REGISTER(persist, LOG_LEVEL_WRN);

/**
 * @brief Rückruf der Settings: Eintrag lesen, wenn die Länge passt.
 *
 * @param[in] key Rest des Schlüssels hinter "show/"
 * @param[in] len gespeicherte Länge
 * @param[in] read_cb Lesefunktion
 * @param[in] arg Argument dafür
 * @param[out] param Ziel, struct persist
 * @return immer 0
 */
static int load_cb(const char *key, size_t len, settings_read_cb read_cb, void *arg, void *param)
{
	if (key != NULL && strcmp(key, "state") == 0 && len == sizeof(struct persist)) {
		(void)read_cb(arg, param, len);
	}
	return 0;
}

void persist_load(struct persist *p)
{
	int err = settings_subsys_init();

	memset(p, 0, sizeof(*p));
	if (!err) {
		err = settings_load_subtree_direct("show", load_cb, p);
	}
	if (err) {
		LOG_ERR("Einstellungen nicht lesbar (%d)", err);
	}
	if (p->ver != PERSIST_VER || p->ch >= MET_CH) {
		memset(p, 0, sizeof(*p));
		p->ch = CONFIG_SHOW_CHANNEL;
		p->contrast = 1;
	}
	for (uint32_t i = 0; i < SIG_DEVS; i++) {
		/* Laufzeit zählt nur seit dem Einschalten */
		p->dev[i].on = false;
		p->dev[i].count = 0;
		p->dev[i].on_s = 0;
		p->dev[i].since_s = 0;
	}
}

int persist_save(struct persist *p)
{
	int err;

	p->ver = PERSIST_VER;
	err = settings_save_one("show/state", p, sizeof(*p));
	if (err) {
		LOG_ERR("Speichern fehlgeschlagen (%d)", err);
	}
	return err;
}
