/*
 * Labor-Build: Shell-Kommandos für acq.
 *
 *   acq stats | start | stop
 *
 * Läuft im Shell-Thread.
 *
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>

#include "acq.h"
#include "adc_bus_zephyr.h"
#include "adc_raster.h"
#include "pwr.h"

/**
 * @brief acq stats: Zähler der Erfassung und Offset vom letzten Start ausgeben.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente einschließlich Kommandoname
 * @param[in] argv keine weiteren Argumente
 * @return 0 oder ein negativer Fehler
 */
static int cmd_stats(const struct shell *sh, size_t argc, char **argv)
{
	const struct adc_offset *ofs = acq_start_offset();
	struct acq_stats st;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	acq_stats_get(&st);
	shell_print(sh, "Erfassung %s (Stufe A), %u Rahmen/Block = %u us", st.running ? "läuft" :
		    "steht", ADC_N_BLOCK, ADC_BLOCK_US);
	shell_print(sh, "Blöcke %u, Rahmen %u, DRDY-Flanken %u, fehlende Rahmen %u, Resyncs %u",
		    st.blocks, st.frames, adc_bus_zephyr_drdy_edges(), st.frames_missed,
		    st.resyncs);
	shell_print(sh, "DRDY-Timeouts %u, SPI-Fehler %u, verworfene Blöcke %u, Neuaufbauten %u",
		    st.drdy_timeouts, st.spi_errors, st.overruns, st.restarts);
	shell_print(sh, "Rahmenprüfung: CRC %u, RESET %u, Eingangs-CRC %u, REG_MAP %u, DRDY-Bits %u, "
		    "Übersteuerung %u", st.crc_errors, st.reset_frames, st.rx_crc_errors,
		    st.regmap_frames, st.drdy_missing, st.clip_frames);
	if (ofs->frames == 0) {
		shell_print(sh, "Offset-Kurzmessung beim Start: keine");
		return 0;
	}
	shell_print(sh, "Offset-Kurzmessung beim Start (MUX kurz, %u Rahmen), LSB:", ofs->frames);
	for (unsigned int k = 0; k < ADS_CHANNELS; k++) {
		shell_print(sh, "CH%u %9.1f  Rauschen %6.1f", k, (double)ofs->mean[k],
			    (double)ofs->noise[k]);
	}
	return 0;
}

/**
 * @brief acq start: Startsequenz ausführen und Erfassung (neu) starten.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente einschließlich Kommandoname
 * @param[in] argv keine weiteren Argumente
 * @return 0 oder ein negativer Fehler
 */
static int cmd_start(const struct shell *sh, size_t argc, char **argv)
{
	int err;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	err = acq_start();
	shell_print(sh, "acq_start: %d (%s)", err, pwr_analog_str(pwr_analog_get()));
	return err;
}

/**
 * @brief acq stop: Erfassung anhalten.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente einschließlich Kommandoname
 * @param[in] argv keine weiteren Argumente
 * @return 0 oder ein negativer Fehler
 */
static int cmd_stop(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	acq_stop();
	shell_print(sh, "Erfassung gestoppt");
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(sub_acq,
	SHELL_CMD_ARG(stats, NULL, "Zähler und Offset vom Start", cmd_stats, 1, 0),
	SHELL_CMD_ARG(start, NULL, "Startsequenz und Erfassung (neu) starten", cmd_start, 1, 0),
	SHELL_CMD_ARG(stop, NULL, "Erfassung anhalten", cmd_stop, 1, 0),
	SHELL_SUBCMD_SET_END
);
SHELL_CMD_REGISTER(acq, &sub_acq, "Erfassung (Modul acq)", NULL);
