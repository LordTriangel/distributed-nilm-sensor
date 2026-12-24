/*
 * nPM1300 auf dem XIAO: Akkuspannung, Strom, Temperatur, Ladestatus.
 * Der Sensor-Treiber schreibt beim Start auch term-microvolt (E6).
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdlib.h>
#include <zephyr/kernel.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/drivers/sensor/npm13xx_charger.h>
#include <zephyr/shell/shell.h>

#include "bu.h"

static const struct device *const charger = DEVICE_DT_GET(DT_NODELABEL(pmic_charger));

/**
 * @brief Sensorwert in Tausendstel seiner Einheit umrechnen.
 *
 * @param[in] v Wert des Sensortreibers (val1 ganze, val2 Millionstel)
 * @return z. B. mV bei einer Spannung in V
 */
static int32_t to_milli(const struct sensor_value *v)
{
	return v->val1 * 1000 + v->val2 / 1000;
}

int bu_power_read(int32_t *vbat_mv, int32_t *ibat_ua, int32_t *temp_dc, int32_t *status)
{
	struct sensor_value v;
	int err;

	if (!device_is_ready(charger)) {
		return -ENODEV;
	}
	err = sensor_sample_fetch(charger);
	if (err) {
		return err;
	}
	sensor_channel_get(charger, SENSOR_CHAN_GAUGE_VOLTAGE, &v);
	*vbat_mv = to_milli(&v);
	sensor_channel_get(charger, SENSOR_CHAN_GAUGE_AVG_CURRENT, &v);
	*ibat_ua = v.val1 * 1000000 + v.val2;
	sensor_channel_get(charger, SENSOR_CHAN_GAUGE_TEMP, &v);
	*temp_dc = v.val1 * 10 + v.val2 / 100000;
	sensor_channel_get(charger, (enum sensor_channel)SENSOR_CHAN_NPM13XX_CHARGER_STATUS, &v);
	*status = v.val1;
	return 0;
}

/**
 * @brief `bu power`: Akkuspannung, Strom, Temperatur und Ladestatus zeigen.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc unbenutzt
 * @param[in] argv unbenutzt
 * @return 0 oder Fehler von bu_power_read()
 */
static int cmd_power(const struct shell *sh, size_t argc, char **argv)
{
	int32_t mv, ua, dc, st;
	int err;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	err = bu_power_read(&mv, &ua, &dc, &st);
	if (err) {
		shell_error(sh, "nPM1300 nicht lesbar (%d)", err);
		return err;
	}
	shell_print(sh, "VBAT %d mV, Strom %d uA, Temperatur %s%d.%d C (Festwiderstand 10k, "
		    "kein NTC), Ladestatus 0x%02x", mv, ua, dc < 0 ? "-" : "", abs(dc) / 10,
		    abs(dc) % 10, st);
	return 0;
}
SHELL_SUBCMD_ADD((bu), power, NULL, "Akku über den nPM1300", cmd_power, 1, 0);
