/*
 * Zustandslogik, Statusflags und Ladestand aus pwr_core.
 *
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/ztest.h>

#include "proto/nilm_proto.h"
#include "pwr_core.h"

static struct pwr_in in;

/**
 * @brief Vor jedem Test: Normalfall, eingerichtet, Akku gut, Analogteil misst.
 *
 * @param[in] f unbenutzt
 */
static void before(void *f)
{
	ARG_UNUSED(f);
	in = (struct pwr_in){ .vbat_mv = 3800, .provisioned = true, .analog = PWR_ANALOG_OK,
			      .analog_was_ok = true };
}

ZTEST(pwr, test_states_follow_analog)
{
	zassert_equal(pwr_next_state(PWR_ST_START, &in), PWR_ST_MEASURE);
	in.provisioned = false;
	zassert_equal(pwr_next_state(PWR_ST_MEASURE, &in), PWR_ST_SETUP);
	in.analog = PWR_ANALOG_OFF;
	zassert_equal(pwr_next_state(PWR_ST_MEASURE, &in), PWR_ST_ANALOG_OFF);
	in.analog = PWR_ANALOG_FAULT;
	zassert_equal(pwr_next_state(PWR_ST_MEASURE, &in), PWR_ST_ADC_FAULT);
	in.analog = PWR_ANALOG_UNKNOWN;
	zassert_equal(pwr_next_state(PWR_ST_START, &in), PWR_ST_START);
}

ZTEST(pwr, test_battery_hysteresis)
{
	in.vbat_mv = 3050;
	zassert_equal(pwr_next_state(PWR_ST_MEASURE, &in), PWR_ST_MEASURE);
	in.vbat_mv = 3049;
	zassert_equal(pwr_next_state(PWR_ST_MEASURE, &in), PWR_ST_BATT_LOW);
	in.vbat_mv = 3300;
	zassert_equal(pwr_next_state(PWR_ST_BATT_LOW, &in), PWR_ST_BATT_LOW);
	in.vbat_mv = 3301;
	zassert_equal(pwr_next_state(PWR_ST_BATT_LOW, &in), PWR_ST_ANALOG_OFF);
	in.vbat_mv = 3049;
	in.vbus = true;
	zassert_equal(pwr_next_state(PWR_ST_MEASURE, &in), PWR_ST_MEASURE, "USB versorgt");
	in.vbus = false;
	in.vbat_mv = 0;
	zassert_equal(pwr_next_state(PWR_ST_MEASURE, &in), PWR_ST_MEASURE, "Messung fehlt");
}

/* Schlägt die Messung fehl, ist der Akku nicht plötzlich voll */
ZTEST(pwr, test_batt_low_survives_failed_reading)
{
	in.vbat_mv = 0;
	zassert_equal(pwr_next_state(PWR_ST_BATT_LOW, &in), PWR_ST_BATT_LOW);
	in.vbus = true;
	zassert_equal(pwr_next_state(PWR_ST_BATT_LOW, &in), PWR_ST_ANALOG_OFF, "USB versorgt");
}

/* Einschwingen, Ausreißer, fehlende Messung und Neubeginn */
ZTEST(pwr, test_vbat_smooth)
{
	uint32_t acc = 0;

	zassert_equal(pwr_vbat_smooth(&acc, 3800, false), 3800, "erster Wert zählt sofort");
	zassert_equal(pwr_vbat_smooth(&acc, 3000, false), 3600, "Ausreißer nur zu einem Viertel");
	for (int i = 0; i < 40; i++) {
		(void)pwr_vbat_smooth(&acc, 3500, false);
	}
	zassert_within(pwr_vbat_smooth(&acc, 3500, false), 3500, 1);
	zassert_equal(pwr_vbat_smooth(&acc, 0, false), 0);
	zassert_equal(pwr_vbat_smooth(&acc, 3700, false), 3700, "nach Ausfall neu begonnen");
}

/* AKKU_LEER misst alle 30 min: nach dem Laden muss die erste Messung genügen */
ZTEST(pwr, test_batt_low_ends_with_first_good_reading)
{
	uint32_t acc = 0;

	(void)pwr_vbat_smooth(&acc, 3000, false);
	in.vbat_mv = pwr_vbat_smooth(&acc, 3310, true);
	zassert_equal(in.vbat_mv, 3310);
	zassert_equal(pwr_next_state(PWR_ST_BATT_LOW, &in), PWR_ST_ANALOG_OFF);
}

ZTEST(pwr, test_storage_only_ends_with_reset)
{
	zassert_equal(pwr_next_state(PWR_ST_STORAGE, &in), PWR_ST_STORAGE);
}

/* "nie angelaufen" und "ausgefallen" unterscheiden sich nur durch analog_was_ok */
ZTEST(pwr, test_flags)
{
	zassert_equal(pwr_status_flags(PWR_ST_MEASURE, &in), 0);
	in.analog = PWR_ANALOG_OFF;
	zassert_equal(pwr_status_flags(PWR_ST_ANALOG_OFF, &in), NILM_PWR_ANALOG_LOST);
	in.analog_was_ok = false;
	in.vbus = true;
	zassert_equal(pwr_status_flags(PWR_ST_ANALOG_OFF, &in),
		      NILM_PWR_ANALOG_NEVER | NILM_PWR_USB);
	in.vbat_mv = 2750;
	zassert_equal(pwr_status_flags(PWR_ST_ANALOG_OFF, &in),
		      NILM_PWR_ANALOG_NEVER | NILM_PWR_USB | NILM_PWR_UVLO_SUSPECT);
	/* absichtlich aus ist kein Ausfall */
	in.analog_was_ok = true;
	in.vbus = false;
	zassert_equal(pwr_status_flags(PWR_ST_BATT_LOW, &in), 0);
	zassert_equal(pwr_status_flags(PWR_ST_STORAGE, &in), 0);
}

/* Stützstellen, Zwischenwert, Ränder; die Kurve darf nirgends fallen */
ZTEST(pwr, test_soc)
{
	zassert_equal(pwr_soc_pct(4250, false), 100);
	zassert_equal(pwr_soc_pct(4100, false), 92);
	zassert_equal(pwr_soc_pct(3650, false), 43);
	zassert_equal(pwr_soc_pct(2700, false), 0);
	zassert_equal(pwr_soc_pct(2500, false), 0);
	zassert_equal(pwr_soc_pct(4000, true), PWR_SOC_UNKNOWN);
	zassert_equal(pwr_soc_pct(0, false), PWR_SOC_UNKNOWN);
	for (uint16_t mv = 2700; mv < 4200; mv++) {
		zassert_true(pwr_soc_pct(mv, false) <= pwr_soc_pct(mv + 1, false));
	}
}

ZTEST_SUITE(pwr, NULL, NULL, before, NULL, NULL);
