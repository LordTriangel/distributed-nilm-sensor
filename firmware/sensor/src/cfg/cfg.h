/*
 * Konfiguration und Kalibrierung (Softwareplan 4.6): Parameter in den
 * Settings (interner RRAM), Teil-Konfiguration über die Ressource c,
 * Änderungen im Labor über die Shell.
 *
 * Verbraucher holen eine Kopie mit cfg_get() und prüfen mit cfg_gen(), ob
 * sich seit ihrer letzten Kopie etwas geändert hat. So gibt es keine
 * Rückrufe in fremde Threads.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_CFG_H
#define NILM_CFG_H

#include <stdbool.h>
#include <stdint.h>

#include "proto/nilm_proto.h"

struct cfg_unit {
	uint16_t unit_id;    /* 0 = nicht vergeben, dann sendet net nichts */
	uint8_t server[16];  /* Mesh-Local-Adresse des Pi; alles 0 = CONFIG_NILM_SERVER_ADDR */
};

struct cfg_ch {
	float cal_gain;
	int32_t cal_offset;       /* LSB; Startwert, falls die Offset-Kurzmessung fehlt */
	uint16_t thr_abs_ma;
	uint16_t thr_rel_permille;
	uint8_t enabled;
	uint8_t raw_enabled;
	uint8_t pga;
	uint8_t cal_mode;         /* ADC-Modus der Kalibrierung (0 VLP, 1 LP, 2 HR) */
};

struct cfg_det {
	uint16_t rest_ma, rest_permille, max_trans_ms;
	uint8_t w_half, gap_half;
};

struct cfg_raw {
	uint16_t pre_samples, post_samples, max_per_hour;
};

struct cfg_op {
	uint32_t poll_idle_ms;
	uint16_t rms_interval_ms, sync_interval_s, poll_active_ms, bundle_ms, status_interval_s,
		max_payload;
};

struct cfg {
	struct cfg_unit unit;
	uint16_t cfg_ver;     /* 0 = Werkseinstellung */
	struct cfg_ch ch[NILM_N_CH];
	struct cfg_det det;
	struct cfg_raw raw;
	struct cfg_op op;
};

/* --- cfg_core.c: ohne Zephyr --- */
void cfg_defaults(struct cfg *c, float cal_gain, uint8_t adc_mode);
/* NULL = gültig, sonst Klartext, was nicht passt */
const char *cfg_check(const struct cfg *c);
/* Teil-Konfiguration der Zentrale übernehmen; Kalibrierwerte bekommen adc_mode */
void cfg_merge(struct cfg *c, const struct nilm_cfg *m, uint8_t adc_mode);

/* --- cfg.c --- */
int cfg_init(void);
void cfg_get(struct cfg *c);
uint32_t cfg_gen(void);
/* Prüfen, speichern, gültig machen. -EINVAL: *why (darf NULL sein) nennt den Grund */
int cfg_set(const struct cfg *c, const char **why);
int cfg_apply_remote(const struct nilm_cfg *m, const char **why);
/* true, wenn ein freigegebener Kanal in einem anderen ADC-Modus kalibriert wurde */
bool cfg_cal_mode_mismatch(const struct cfg *c, uint8_t adc_mode);

#endif /* NILM_CFG_H */
