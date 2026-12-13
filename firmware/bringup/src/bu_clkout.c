/*
 * Ersatztakt für den ADS131M08, solange X1 fehlt: PWM20 Kanal 0 auf P1.00
 * (Overlay boards/sensoreinheit_rev15_nrf54lm20a_cpuapp.overlay).
 *
 * PWM-Takt 16 MHz (PCLK16M). Periode 4 Takte, Puls 2 Takte = 4 MHz, 50 %.
 * 8 MHz bräuchte COUNTERTOP = 2; zulässig ist beim nRF52840 [3..32767]
 * (PWM-Registerbeschreibung COUNTERTOP), beim nRF54LM20A vermutlich gleich
 * [prüfen]. CLKIN im HR-Modus: 0,3-8,4 MHz, Tastgrad 40-60 %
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
#define PWM_CYCLES_PER_PERIOD (16000000 / CONFIG_BRINGUP_CLKOUT_HZ)

#if DT_NODE_HAS_PROP(USER_NODE, pwms)
static const struct pwm_dt_spec clkout = PWM_DT_SPEC_GET(USER_NODE);
#define HAVE_CLKOUT 1
#else
#define HAVE_CLKOUT 0
#endif

static bool active;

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

static int cmd_clkout(const struct shell *sh, size_t argc, char **argv)
{
	bool on = (strcmp(argv[1], "on") == 0);
	int err = bu_clkout_set(on);

	ARG_UNUSED(argc);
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
