/*
 * Umsetzung zu pwr_core.h; dort steht die Beschreibung der öffentlichen Funktionen.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stddef.h>

#include "proto/nilm_proto.h"
#include "pwr_core.h"

/*
 * Leerlaufspannung gegen Ladestand. [Schätzung]: Verlauf einer üblichen
 * NMC/NCA-Rundzelle, nicht an der Molicel M35A gemessen, Unsicherheit etwa
 * ±10 Prozentpunkte. Im ersten Langlauf nachmessen (Plan 4.9).
 */
static const struct {
	uint16_t mv;
	uint8_t pct;
} ocv[] = {
	{ 4200, 100 }, { 4150, 97 }, { 4100, 92 }, { 4000, 79 }, { 3900, 69 },
	{ 3800, 59 },  { 3700, 49 }, { 3600, 36 }, { 3500, 26 }, { 3400, 17 },
	{ 3300, 11 },  { 3200, 6 },  { 3100, 4 },  { 3000, 2 },  { 2700, 0 },
};
#define OCV_N (sizeof(ocv) / sizeof(ocv[0]))

uint8_t pwr_soc_pct(uint16_t mv, bool vbus)
{
	if (vbus || mv == 0u) {
		return PWR_SOC_UNKNOWN;
	}
	if (mv >= ocv[0].mv) {
		return ocv[0].pct;
	}
	for (size_t i = 1; i < OCV_N; i++) {
		if (mv >= ocv[i].mv) {
			uint32_t dv = ocv[i - 1].mv - ocv[i].mv, dp = ocv[i - 1].pct - ocv[i].pct;

			return (uint8_t)(ocv[i].pct + ((mv - ocv[i].mv) * dp + dv / 2u) / dv);
		}
	}
	return 0;
}

uint16_t pwr_vbat_smooth(uint32_t *acc, uint16_t mv, bool restart)
{
	if (mv == 0u) {
		*acc = 0;
	} else if (*acc == 0u || restart) {
		*acc = (uint32_t)mv * PWR_VBAT_SMOOTH;
	} else {
		/* mit dem vierfachen Mittelwert geht beim Teilen kaum etwas verloren */
		*acc += (uint32_t)mv - *acc / PWR_VBAT_SMOOTH;
	}
	return (uint16_t)(*acc / PWR_VBAT_SMOOTH);
}

uint8_t pwr_status_flags(enum pwr_state st, const struct pwr_in *in)
{
	uint8_t f = in->vbus ? NILM_PWR_USB : 0u;

	if (in->analog == PWR_ANALOG_OFF && st != PWR_ST_BATT_LOW && st != PWR_ST_STORAGE) {
		f |= in->analog_was_ok ? NILM_PWR_ANALOG_LOST : NILM_PWR_ANALOG_NEVER;
		if (in->vbat_mv != 0u && in->vbat_mv < PWR_LTC_CUTOFF_MV) {
			f |= NILM_PWR_UVLO_SUSPECT;
		}
	}
	return f;
}

enum pwr_state pwr_next_state(enum pwr_state cur, const struct pwr_in *in)
{
	/*
	 * Hysterese: hinein unter 3050 mV, heraus erst über 3300 mV. Ohne Last erholt sich die
	 * Spannung, sonst schaltete die Einheit ständig um. Das + 1 lässt 3300 mV selbst noch als
	 * leer gelten. Eine fehlende Messung (0) schaltet nicht ab, beendet AKKU_LEER aber auch nicht.
	 */
	bool low = in->vbat_mv != 0u && !in->vbus &&
		   in->vbat_mv < (cur == PWR_ST_BATT_LOW ? PWR_BATT_OK_MV + 1u : PWR_BATT_LOW_MV);

	if (cur == PWR_ST_STORAGE) {
		return cur; /* endet nur mit einem Neustart */
	}
	if (low) {
		return PWR_ST_BATT_LOW;
	}
	if (cur == PWR_ST_BATT_LOW) {
		if (in->vbat_mv == 0u && !in->vbus) {
			return cur; /* ohne Messwert ist nicht belegt, dass der Akku wieder voll ist */
		}
		return PWR_ST_ANALOG_OFF; /* der nächste Startversuch entscheidet */
	}
	switch (in->analog) {
	case PWR_ANALOG_OFF:
		return PWR_ST_ANALOG_OFF;
	case PWR_ANALOG_FAULT:
		return PWR_ST_ADC_FAULT;
	case PWR_ANALOG_OK:
		return in->provisioned ? PWR_ST_MEASURE : PWR_ST_SETUP;
	default:
		return PWR_ST_START;
	}
}

const char *pwr_state_str(enum pwr_state s)
{
	static const char *const n[] = { "START", "INBETRIEBNAHME", "MESSEN", "ANALOG_AUS",
					 "ADC_FEHLER", "AKKU_LEER", "LAGER" };

	return (size_t)s < sizeof(n) / sizeof(n[0]) ? n[s] : "?";
}
