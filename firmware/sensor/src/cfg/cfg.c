/*
 * Konfiguration in den Settings: je Gruppe ein Schlüssel, damit eine
 * spätere Erweiterung einer Gruppe die Kalibrierung nicht verwirft. Passt
 * die Länge eines Eintrags nicht zur Firmware, gelten dort die Startwerte.
 *
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>

#include "adc_raster.h"
#include "cfg.h"

LOG_MODULE_REGISTER(cfg, LOG_LEVEL_INF);

#define ROOT "nilm"

static K_MUTEX_DEFINE(lock);
static struct cfg cur;
static atomic_t gen = ATOMIC_INIT(1);

/* Speicherort und Länge zu einem Schlüssel; false = unbekannt */
static bool slot(struct cfg *c, const char *key, void **p, size_t *len)
{
	const struct {
		const char *key;
		void *p;
		size_t len;
	} map[] = {
		{ "unit", &c->unit, sizeof(c->unit) }, { "ver", &c->cfg_ver, sizeof(c->cfg_ver) },
		{ "det", &c->det, sizeof(c->det) },    { "raw", &c->raw, sizeof(c->raw) },
		{ "op", &c->op, sizeof(c->op) },
	};

	for (size_t i = 0; i < ARRAY_SIZE(map); i++) {
		if (strcmp(key, map[i].key) == 0) {
			*p = map[i].p;
			*len = map[i].len;
			return true;
		}
	}
	if (strncmp(key, "ch/", 3) == 0 && key[3] >= '0' && key[3] < '0' + (int)NILM_N_CH &&
	    key[4] == '\0') {
		*p = &c->ch[key[3] - '0'];
		*len = sizeof(c->ch[0]);
		return true;
	}
	return false;
}

static int load_cb(const char *key, size_t len, settings_read_cb read_cb, void *arg, void *param)
{
	size_t want;
	void *p;

	if (key == NULL || !slot(param, key, &p, &want)) {
		return 0;
	}
	if (len != want) {
		LOG_WRN("%s/%s: %u statt %u Byte, Startwerte", ROOT, key, (unsigned int)len,
			(unsigned int)want);
		return 0;
	}
	(void)read_cb(arg, p, want);
	return 0;
}

/* Nur geänderte Gruppen schreiben */
static int save(struct cfg *old, struct cfg *new)
{
	static const char *const keys[] = { "unit", "det",  "raw",  "op",   "ch/0", "ch/1", "ch/2",
					    "ch/3", "ch/4", "ch/5", "ch/6", "ch/7", "ver" };
	int err = 0;

	/* ver zuletzt: bricht das Speichern ab, holt die Einheit die Konfiguration erneut */
	for (size_t i = 0; !err && i < ARRAY_SIZE(keys); i++) {
		char path[16];
		void *a, *b;
		size_t len;

		(void)slot(old, keys[i], &a, &len);
		(void)slot(new, keys[i], &b, &len);
		if (memcmp(a, b, len) != 0) {
			(void)snprintf(path, sizeof(path), ROOT "/%s", keys[i]);
			err = settings_save_one(path, b, len);
		}
	}
	return err;
}

int cfg_init(void)
{
	struct cfg c;
	const char *why;
	int err;

	cfg_defaults(&c, ADC_CAL_GAIN_START, ADC_PWR_CODE);
	c.unit.unit_id = CONFIG_NILM_UNIT_ID;
	err = settings_subsys_init();
	if (!err) {
		err = settings_load_subtree_direct(ROOT, load_cb, &c);
	}
	if (err) {
		LOG_ERR("Settings nicht lesbar (%d), Startwerte", err);
	}
	why = cfg_check(&c);
	if (why != NULL) {
		struct cfg_unit unit = c.unit;

		LOG_ERR("gespeicherte Konfiguration ungültig (%s), Startwerte", why);
		cfg_defaults(&c, ADC_CAL_GAIN_START, ADC_PWR_CODE);
		c.unit = unit;
	}
	k_mutex_lock(&lock, K_FOREVER);
	cur = c;
	k_mutex_unlock(&lock);
	atomic_inc(&gen);
	if (cfg_cal_mode_mismatch(&c, ADC_PWR_CODE)) {
		LOG_WRN("Kalibrierung stammt aus einem anderen ADC-Modus, neu kalibrieren (Plan 4.6)");
	}
	LOG_INF("Einheit %u, Konfiguration %u", c.unit.unit_id, c.cfg_ver);
	return err;
}

void cfg_get(struct cfg *c)
{
	k_mutex_lock(&lock, K_FOREVER);
	*c = cur;
	k_mutex_unlock(&lock);
}

uint32_t cfg_gen(void)
{
	return (uint32_t)atomic_get(&gen);
}

int cfg_set(const struct cfg *c, const char **why)
{
	const char *w = cfg_check(c);
	struct cfg next = *c;
	int err;

	if (why != NULL) {
		*why = w;
	}
	if (w != NULL) {
		return -EINVAL;
	}
	k_mutex_lock(&lock, K_FOREVER);
	err = save(&cur, &next);
	cur = next; /* gilt bis zum Neustart auch dann, wenn das Speichern scheiterte */
	k_mutex_unlock(&lock);
	atomic_inc(&gen);
	return err;
}

int cfg_apply_remote(const struct nilm_cfg *m, const char **why)
{
	struct cfg c;

	cfg_get(&c);
	cfg_merge(&c, m, ADC_PWR_CODE);
	return cfg_set(&c, why);
}

bool cfg_cal_mode_mismatch(const struct cfg *c, uint8_t adc_mode)
{
	for (unsigned int i = 0; i < NILM_N_CH; i++) {
		if (c->ch[i].enabled && c->ch[i].cal_mode != adc_mode) {
			return true;
		}
	}
	return false;
}
