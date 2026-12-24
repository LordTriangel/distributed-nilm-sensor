/*
 * Konfiguration mit echten Settings: Startwerte, Teil-Konfiguration vom Pi,
 * Neustart (erneutes cfg_init()), Grenzwerte.
 *
 * SPDX-License-Identifier: MIT
 */

#include <math.h>
#include <string.h>
#include <zephyr/settings/settings.h>
#include <zephyr/ztest.h>

#include "adc_raster.h"
#include "cfg.h"

/**
 * @brief Vor jedem Test: gespeicherte Werte löschen, dann gelten die Startwerte.
 *
 * @param[in] f unbenutzt
 */
static void before(void *f)
{
	static const char *const keys[] = { "unit", "ver", "det", "raw", "op", "ch/0", "ch/3" };

	ARG_UNUSED(f);
	zassert_ok(settings_subsys_init());
	for (size_t i = 0; i < ARRAY_SIZE(keys); i++) {
		char path[16];

		snprintf(path, sizeof(path), "nilm/%s", keys[i]);
		(void)settings_delete(path);
	}
	zassert_ok(cfg_init());
}

ZTEST(cfg, test_defaults_are_valid)
{
	struct cfg c;

	cfg_get(&c);
	zassert_is_null(cfg_check(&c));
	zassert_equal(c.cfg_ver, 0);
	zassert_equal(c.det.w_half, 3);
	zassert_equal(c.op.max_payload, 512);
	zassert_within(c.ch[0].cal_gain, ADC_CAL_GAIN_START, 0.0f);
	zassert_false(cfg_cal_mode_mismatch(&c, ADC_PWR_CODE));
	zassert_true(cfg_cal_mode_mismatch(&c, ADC_PWR_CODE ^ 1u), "anderer ADC-Modus");
}

ZTEST(cfg, test_partial_remote_config_survives_restart)
{
	/* nur die gesetzten Schlüssel ändern etwas (FORMAT.md 7.1) */
	struct nilm_cfg m = {
		.cfg_ver = 7,
		.n_channels = 1,
		.channels = { { .present = BIT(0) | BIT(3) | BIT(5), .ch = 3, .cal_gain = 1.03f,
				.thr_abs_ma = 50, .enabled = 0 } },
		.det = { .present = BIT(0), .w_half = 4, .gap_half = 6 },
		.op = { .present = BIT(1), .sync_interval_s = 600 },
	};
	uint32_t g = cfg_gen();
	struct cfg c;

	zassert_ok(cfg_apply_remote(&m, NULL));
	zassert_not_equal(cfg_gen(), g);
	zassert_ok(cfg_init()); /* Neustart */
	cfg_get(&c);
	zassert_equal(c.cfg_ver, 7);
	zassert_within(c.ch[3].cal_gain, 1.03f, 0.0f);
	zassert_equal(c.ch[3].thr_abs_ma, 50);
	zassert_equal(c.ch[3].enabled, 1, "enabled war nicht gesetzt");
	zassert_equal(c.ch[2].thr_abs_ma, 30);
	zassert_equal(c.det.w_half, 4);
	zassert_equal(c.det.gap_half, 2);
	zassert_equal(c.op.sync_interval_s, 600);
}

/* Jeder Wert für sich ist erlaubt, die Summe W + G nicht: ganz oder gar nicht übernehmen */
ZTEST(cfg, test_invalid_config_changes_nothing)
{
	struct nilm_cfg m = { .cfg_ver = 8, .det = { .present = BIT(0) | BIT(1), .w_half = 6, .gap_half = 6 } };
	const char *why = NULL;
	struct cfg c;

	zassert_equal(cfg_apply_remote(&m, &why), -EINVAL);
	zassert_not_null(why);
	cfg_get(&c);
	zassert_equal(c.cfg_ver, 0);
	zassert_equal(c.det.w_half, 3);
}

/* Nach einem Firmware-Wechsel fällt nur die geänderte Gruppe zurück, nicht die Kalibrierung */
ZTEST(cfg, test_wrong_length_keeps_other_groups)
{
	struct cfg c;
	uint32_t old = 1;

	cfg_get(&c);
	c.ch[0].cal_gain = 0.98f;
	c.unit.unit_id = 5;
	zassert_ok(cfg_set(&c, NULL));
	zassert_ok(settings_save_one("nilm/op", &old, sizeof(old))); /* Stand einer anderen Firmware */
	zassert_ok(cfg_init());
	cfg_get(&c);
	zassert_equal(c.unit.unit_id, 5);
	zassert_within(c.ch[0].cal_gain, 0.98f, 0.0f);
	zassert_equal(c.op.bundle_ms, 5000);
}

/* Je Prüfung ein Wert knapp oder deutlich außerhalb, der Rest bleibt gültig */
ZTEST(cfg, test_check_ranges)
{
	struct cfg good, c;

	cfg_get(&good);
#define BAD(field, val)                                                                            \
	do {                                                                                       \
		c = good;                                                                          \
		c.field = (val);                                                                   \
		zassert_not_null(cfg_check(&c), #field);                                           \
	} while (0)
	BAD(ch[7].pga, 3);
	BAD(ch[7].pga, 0);
	BAD(ch[1].cal_gain, 3.0f);
	BAD(ch[1].cal_gain, NAN);
	BAD(raw.pre_samples, 161);
	BAD(op.rms_interval_ms, 1500);
	BAD(op.poll_active_ms, 20000);
	BAD(op.max_payload, 145);
	BAD(op.max_payload, 513);
	c = good;
	c.op.max_payload = 146; /* genau ein Hello */
	zassert_is_null(cfg_check(&c));
}

ZTEST_SUITE(cfg, NULL, NULL, before, NULL, NULL);
