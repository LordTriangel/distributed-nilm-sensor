/*
 * Ersatztakt für den ADS131M08, solange X1 fehlt: PWM20 Kanal 0 auf P1.00
 * (Overlay boards/sensoreinheit_rev15_nrf54lm20a_cpuapp.overlay).
 *
 * PWM-Takt 16 MHz bei PRESCALER DIV_1, COUNTERTOP 3..32767 [belegt,
 * nrfx-MDK nrf54lm20a_types.h: PWM_COUNTERTOP_COUNTERTOP_Min 0x0003,
 * PWM_PRESCALER_PRESCALER_DIV_1 "Divide by 1 (16 MHz)"]. Der Zephyr-Treiber
 * pwm_nrfx.c nimmt 16 MHz, weil pwm20 im DT kein clocks-Attribut hat, und
 * prüft das Minimum nicht selbst; deshalb das BUILD_ASSERT unten.
 * Periode 4 Takte, Puls 2 Takte = 4 MHz, 50 %. 8 MHz bräuchte COUNTERTOP 2
 * und geht nicht. CLKIN im HR-Modus: 0,3-8,4 MHz, Tastgrad 40-60 %
 * [belegt, SBAS950B 6.3]. Datenrate dann 4 MHz / 2 / 1024 = 1953 SPS.
 *
 * SPDX-License-Identifier: MIT
 */

#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/drivers/pwm.h>
#include <zephyr/shell/shell.h>

#include "bu.h"

#define USER_NODE DT_PATH(zephyr_user)
#define PWM_CLK_HZ 16000000
#define PWM_CYCLES_PER_PERIOD (PWM_CLK_HZ / CONFIG_BRINGUP_CLKOUT_HZ)

BUILD_ASSERT(PWM_CYCLES_PER_PERIOD >= 3, "COUNTERTOP < 3 ist beim nRF54LM20A unzulässig");
BUILD_ASSERT(PWM_CYCLES_PER_PERIOD * CONFIG_BRINGUP_CLKOUT_HZ == PWM_CLK_HZ,
	     "Ersatztakt muss 16 MHz ganzzahlig teilen, sonst stimmt die DRDY-Sollperiode nicht");
BUILD_ASSERT(CONFIG_BRINGUP_CLKOUT_HZ >= 300000 && CONFIG_BRINGUP_CLKOUT_HZ <= 8400000,
	     "CLKIN HR-Modus 0,3-8,4 MHz (SBAS950B 6.3)");

#if DT_NODE_HAS_PROP(USER_NODE, pwms)
static const struct pwm_dt_spec clkout = PWM_DT_SPEC_GET(USER_NODE);
#define HAVE_CLKOUT 1
#else
#define HAVE_CLKOUT 0
#endif

static bool active; /* Ersatztakt läuft */

bool bu_clkout_available(void)
{
#if HAVE_CLKOUT
	return pwm_is_ready_dt(&clkout);
#else
	return false;
#endif
}

bool bu_clkout_active(void)
{
	return active;
}

int bu_clkout_set(bool on)
{
#if HAVE_CLKOUT
	int err;

	if (!pwm_is_ready_dt(&clkout)) {
		return -ENODEV;
	}
	err = pwm_set_cycles(clkout.dev, clkout.channel, PWM_CYCLES_PER_PERIOD,
			     on ? PWM_CYCLES_PER_PERIOD / 2 : 0, clkout.flags);
	if (!err) {
		active = on;
	}
	return err;
#else
	ARG_UNUSED(on);
	return -ENOTSUP;
#endif
}

/**
 * @brief `bu clkout <on|off>`: Ersatztakt an P1.00 schalten und die neue DRDY-Sollperiode zeigen.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc unbenutzt
 * @param[in] argv argv[1] = "on" oder "off"
 * @return 0, -EINVAL bei anderer Eingabe, sonst Fehler von bu_clkout_set()
 */
static int cmd_clkout(const struct shell *sh, size_t argc, char **argv)
{
	bool on = (strcmp(argv[1], "on") == 0);
	int err;

	ARG_UNUSED(argc);
	if (!on && strcmp(argv[1], "off") != 0) {
		shell_error(sh, "bu clkout <on|off>");
		return -EINVAL;
	}
	err = bu_clkout_set(on);
	if (err) {
		shell_error(sh, "Ersatztakt nicht verfügbar (%d)", err);
		return err;
	}
	shell_print(sh, "Ersatztakt %d Hz an P1.00 (A0/TP20): %s. Draht TP20 -> TP15 (CLKIN), "
		    "X1 darf nicht bestückt sein.", CONFIG_BRINGUP_CLKOUT_HZ, on ? "AN" : "aus");
	shell_print(sh, "DRDY-Soll jetzt %u ns", bu_expected_drdy_ns());
	return 0;
}
SHELL_SUBCMD_ADD((bu), clkout, NULL, "bu clkout <on|off>: Ersatztakt 4 MHz an P1.00",
		 cmd_clkout, 2, 0);
