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

ZTEST(pwr, test_storage_only_ends_with_reset)
{
	zassert_equal(pwr_next_state(PWR_ST_STORAGE, &in), PWR_ST_STORAGE);
}

/* "nie angelaufen" und "ausgefallen" unterscheiden sich nur durch analog_was_ok */
ZTEST(pwr, test_flags)
{
	zassert_equal(pwr_status_flags(&in), 0);
	in.analog = PWR_ANALOG_OFF;
	zassert_equal(pwr_status_flags(&in), NILM_PWR_ANALOG_LOST);
	in.analog_was_ok = false;
	in.vbus = true;
	zassert_equal(pwr_status_flags(&in), NILM_PWR_ANALOG_NEVER | NILM_PWR_USB);
	in.vbat_mv = 2750;
	zassert_equal(pwr_status_flags(&in),
		      NILM_PWR_ANALOG_NEVER | NILM_PWR_USB | NILM_PWR_UVLO_SUSPECT);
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
