/*
 * Bring-Up-Firmware der NILM-Sensoreinheit Rev. 1.5.
 * Plan und Prüfungen: docs/bringup/BRINGUP-FIRMWARE-PLAN.md.
 *
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/sys/printk.h>

#include "bu.h"

/* Offene Kommandomenge: jede Datei hängt ihre Befehle mit SHELL_SUBCMD_ADD((bu), ...) an */
SHELL_SUBCMD_SET_CREATE(sub_bu, (bu));
SHELL_CMD_REGISTER(bu, &sub_bu, "Bring-Up der Sensoreinheit (bu all = alle Prüfungen)", NULL);

/**
 * @brief `bu info`: Board, Build, Reset-Grund, Laufzeit und Soll-Takte zeigen.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc unbenutzt
 * @param[in] argv unbenutzt
 * @return 0
 */
static int cmd_info(const struct shell *sh, size_t argc, char **argv)
{
	uint32_t cause = 0;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	(void)hwinfo_get_reset_cause(&cause);
	shell_print(sh, "Board      %s", CONFIG_BOARD_TARGET);
	shell_print(sh, "Build      %s %s", __DATE__, __TIME__);
	shell_print(sh, "Reset      0x%08x (hwinfo)", cause);
	shell_print(sh, "Laufzeit   %lld ms", k_uptime_get());
	shell_print(sh, "X1 Soll    %d Hz, Ersatztakt %s", CONFIG_BRINGUP_ADC_CLK_HZ,
		    bu_clkout_active() ? "AN" : "aus");
	shell_print(sh, "DRDY Soll  %u ns", bu_expected_drdy_ns());
	shell_print(sh, "SPI        %d Hz", CONFIG_BRINGUP_SPI_HZ);
	return 0;
}
SHELL_SUBCMD_ADD((bu), info, NULL, "Board, Build, Reset-Grund, Takt", cmd_info, 1, 0);

/**
 * @brief Pins, DRDY-Interrupt und SPI einrichten; danach läuft alles über die Shell.
 *
 * Ein Fehler wird nur gemeldet: Auf einer halb funktionierenden Platine sollen die übrigen Befehle
 * weiter gehen.
 *
 * @return immer 0
 */
int main(void)
{
	int err;

	err = bu_pins_init();
	if (err) {
		printk("bu: Pins nicht bereit (%d)\n", err);
	}
	err = bu_drdy_init();
	if (err) {
		printk("bu: DRDY-Interrupt nicht bereit (%d)\n", err);
	}
	err = bu_ads_init();
	if (err) {
		printk("bu: SPI zum ADS131M08 nicht bereit (%d)\n", err);
	}

	printk("\nNILM-Sensoreinheit Bring-Up, %s\n", CONFIG_BOARD_TARGET);
	printk("Befehle: bu info | bu pins | bu all | bu help\n");
	return 0;
}
