/*
 * Labor-Build: Shell-Kommandos für das Modul adc (Softwareplan 4.11).
 * Jedes Kommando hält die Erfassung an (Registerzugriffe verschieben sonst
 * die Antworten im Rahmenstrom), sperrt den ADC bis zum Ende (acq_pause/
 * acq_resume) und setzt die Erfassung danach mit Resync fort.
 *
 *   adc info                  ID, MODE, CLOCK, Raster aus der Build-Konfiguration
 *   adc probe                 Prüfung "ADC vorhanden" (wie beim Start, Plan 4.3)
 *   adc reg <addr> [n]        Register lesen
 *   adc wreg <addr> <wert>    Register schreiben (mit Quittung und Rücklesen)
 *   adc gc on|off             Global-Chop, nur Diagnose
 *   adc sclk 2|4|8            SCLK der Stufe A zur Laufzeit (T-ADC-1)
 *   adc offset [ms]           Offset je Kanal: MUX kurzgeschlossen, Global-Chop, Eingang
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdlib.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>

#include "acq.h"
#include "adc_bus_zephyr.h"
#include "adc_raster.h"

/**
 * @brief adc info: Takt, Raster und Registerstand des letzten Starts ausgeben.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente einschließlich Kommandoname
 * @param[in] argv keine weiteren Argumente
 * @return 0 oder ein negativer Fehler
 */
static int cmd_info(const struct shell *sh, size_t argc, char **argv)
{
	const struct adc_dev *adc = acq_adc();

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	shell_print(sh, "X1 %u Hz, OSR %u, PWR %u (0 VLP, 1 LP, 2 HR), SCLK %u Hz", ADC_CLKIN_HZ,
		    ADC_OSR, ADC_PWR_CODE, adc_bus_zephyr_sclk_get());
	shell_print(sh, "f_DATA %u mHz, DRDY-Periode %u ns, Sinc3 %u ns", ADC_F_DATA_MHZ,
		    ADC_DRDY_PERIOD_NS, ADC_SINC3_DELAY_NS);
	shell_print(sh, "N_BLOCK %u (%u us), N_HALF %u, N_PERIOD %u, N_RMS_1S %u, N_RING %u",
		    ADC_N_BLOCK, ADC_BLOCK_US, ADC_N_HALF, ADC_N_PERIOD, ADC_N_RMS_1S, ADC_N_RING);
	shell_print(sh, "letzter Start: ID 0x%04x, MODE 0x%04x, CLOCK 0x%04x, REGMAP_CRC 0x%04x",
		    adc->id, adc->mode, adc->clock, adc->regmap_crc);
	shell_print(sh, "DRDY-Periode beim Start %u ns (Soll %u ns, Toleranz %u ppm)",
		    adc->drdy_period_ns, ADC_DRDY_PERIOD_NS, ADC_DRDY_TOL_PPM);
	shell_print(sh, "1 LSB = %.1f nA primär (Gain 1, unkalibriert), cal_gain-Startwert %.4f",
		    (double)adc_lsb_na(1, 1.0f), (double)ADC_CAL_GAIN_START);
	return 0;
}

/**
 * @brief adc probe: prüfen, ob der ADC antwortet (DRDY, ID).
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente einschließlich Kommandoname
 * @param[in] argv keine weiteren Argumente
 * @return 0 oder ein negativer Fehler
 */
static int cmd_probe(const struct shell *sh, size_t argc, char **argv)
{
	static const char *const text[] = {
		[ADC_PROBE_OK] = "vorhanden",
		[ADC_PROBE_NO_DRDY] = "kein DRDY (Analogteil aus oder X1 fehlt -> ANALOG_AUS)",
		[ADC_PROBE_BAD_ID] = "ID falsch oder Antwort ohne gültiges CRC",
		[ADC_PROBE_BUS_ERR] = "SPI-Fehler",
	};
	bool was = acq_pause();
	uint16_t id = 0;
	enum adc_probe_result r = adc_probe(acq_adc(), &id);

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	shell_print(sh, "adc_probe: %s, ID 0x%04x", text[r], id);
	if (!was) {
		/* wie in ANALOG_AUS: X1 nur für die Prüfung an (Plan 4.9) */
		adc_clock_off(acq_adc());
	}
	acq_resume(was);
	return r == ADC_PROBE_OK ? 0 : -EIO;
}

/**
 * @brief adc reg <addr> [n]: Register lesen und ausgeben.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente einschließlich Kommandoname
 * @param[in] argv argv[1] = Adresse, argv[2] = Anzahl (sonst 1)
 * @return 0 oder ein negativer Fehler
 */
static int cmd_reg(const struct shell *sh, size_t argc, char **argv)
{
	uint8_t addr = (uint8_t)strtoul(argv[1], NULL, 0);
	uint8_t n = (argc > 2) ? (uint8_t)strtoul(argv[2], NULL, 0) : 1;
	bool was = acq_pause();
	int err = 0;

	for (uint8_t i = 0; i < n && !err; i++) {
		uint16_t v;

		err = adc_rreg(acq_adc(), (uint8_t)(addr + i), &v);
		if (!err) {
			shell_print(sh, "reg 0x%02x = 0x%04x", addr + i, v);
		}
	}
	if (err) {
		shell_error(sh, "Lesefehler %d", err);
	}
	acq_resume(was);
	return err;
}

/**
 * @brief adc wreg <addr> <wert>: Register schreiben und zurücklesen.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente einschließlich Kommandoname
 * @param[in] argv argv[1] = Adresse, argv[2] = Wert
 * @return 0 oder ein negativer Fehler
 */
static int cmd_wreg(const struct shell *sh, size_t argc, char **argv)
{
	uint8_t addr = (uint8_t)strtoul(argv[1], NULL, 0);
	uint16_t val = (uint16_t)strtoul(argv[2], NULL, 0);
	bool was = acq_pause();
	uint16_t back = 0;
	int err = adc_wreg(acq_adc(), addr, val);

	ARG_UNUSED(argc);
	err = err ? err : adc_rreg(acq_adc(), addr, &back);
	/* sonst meldet jeder folgende Rahmen REG_MAP (mit REG_CRC_EN) */
	err = err ? err : adc_regmap_refresh(acq_adc());
	shell_print(sh, "WREG 0x%02x = 0x%04x: %s, gelesen 0x%04x", addr, val,
		    err ? "keine Quittung" : "ok", back);
	acq_resume(was);
	return err;
}

/**
 * @brief adc gc on|off: Global-Chop schalten, nur Diagnose.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente einschließlich Kommandoname
 * @param[in] argv argv[1] = "on" oder "off"
 * @return 0 oder ein negativer Fehler
 */
static int cmd_gc(const struct shell *sh, size_t argc, char **argv)
{
	bool on = strcmp(argv[1], "on") == 0;
	bool was = acq_pause();
	int err = adc_gc_set(acq_adc(), on);

	ARG_UNUSED(argc);
	shell_print(sh, "Global-Chop %s: %s%s", on ? "an" : "aus", err ? "FEHLER" : "ok",
		    on ? " (wirksame Datenrate sinkt, nicht für den Messbetrieb)" : "");
	acq_resume(was);
	return err;
}

/**
 * @brief adc offset [ms]: Offset je Kanal auf drei Arten messen und ausgeben.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente einschließlich Kommandoname
 * @param[in] argv argv[1] = Messdauer je Art in ms (sonst 1000)
 * @return 0 oder ein negativer Fehler
 */
static int cmd_offset(const struct shell *sh, size_t argc, char **argv)
{
	static const char *const name[] = { "MUX kurz", "Global-Chop", "Eingang" };
	static struct adc_offset res[3];
	uint32_t ms = (argc > 1) ? (uint32_t)strtoul(argv[1], NULL, 0) : 1000;
	uint32_t n = MAX(1u, (uint32_t)ADC_DIV_ROUND((uint64_t)ms * ADC_F_DATA_MHZ, 1000000u));
	uint32_t dur_ms[3];
	bool was = acq_pause();
	int err = 0;

	for (int m = 0; m < 3 && !err; m++) {
		int64_t t0 = k_uptime_get();

		err = adc_offset_measure(acq_adc(), (enum adc_offset_mode)m, n, &res[m]);
		dur_ms[m] = (uint32_t)(k_uptime_get() - t0);
	}
	acq_resume(was);
	if (err) {
		shell_error(sh, "Messung fehlgeschlagen (%d)", err);
		return err;
	}
	for (int m = 0; m < 3; m++) {
		shell_print(sh, "%-11s %u Rahmen in %u ms (inkl. Umschalten), %u CRC-Fehler", name[m],
			    res[m].frames, dur_ms[m], res[m].crc_errors);
	}
	shell_print(sh, "Kanal  Mittel[LSB]: MUX kurz  Global-Chop  Eingang   Rauschen[LSB eff]: "
		    "MUX kurz  Global-Chop  Eingang");
	for (unsigned int k = 0; k < ADS_CHANNELS; k++) {
		shell_print(sh, "CH%u  %10.1f  %11.1f  %8.1f   %10.1f  %11.1f  %8.1f", k,
			    (double)res[0].mean[k], (double)res[1].mean[k], (double)res[2].mean[k],
			    (double)res[0].noise[k], (double)res[1].noise[k],
			    (double)res[2].noise[k]);
	}
	return 0;
}

/**
 * @brief adc sclk 2|4|8: SPI-Takt der Stufe A ändern (T-ADC-1).
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente einschließlich Kommandoname
 * @param[in] argv argv[1] = Takt in MHz
 * @return 0 oder ein negativer Fehler
 */
static int cmd_sclk(const struct shell *sh, size_t argc, char **argv)
{
	uint32_t mhz = (uint32_t)strtoul(argv[1], NULL, 10);
	bool was;
	int err;

	ARG_UNUSED(argc);
	if (mhz != 2u && mhz != 4u && mhz != 8u) {
		shell_error(sh, "sclk 2, 4 oder 8 (MHz)");
		return -EINVAL;
	}
	was = acq_pause();
	err = adc_bus_zephyr_sclk_set(mhz * 1000000u);
	acq_resume(was);
	shell_print(sh, "SCLK %u Hz%s (T-ADC-1; 8 MHz auf Einheit 01 ungeprüft)",
		    adc_bus_zephyr_sclk_get(), err ? ": FEHLER" : "");
	return err;
}

SHELL_STATIC_SUBCMD_SET_CREATE(sub_adc,
	SHELL_CMD_ARG(info, NULL, "Takt, Raster, Registerstand des letzten Starts", cmd_info,
		      1, 0),
	SHELL_CMD_ARG(probe, NULL, "Prüfung 'ADC vorhanden' (DRDY, ID)", cmd_probe, 1, 0),
	SHELL_CMD_ARG(reg, NULL, "reg <addr> [n]: Register lesen", cmd_reg, 2, 1),
	SHELL_CMD_ARG(wreg, NULL, "wreg <addr> <wert>: Register schreiben", cmd_wreg, 3, 0),
	SHELL_CMD_ARG(gc, NULL, "gc on|off: Global-Chop (nur Diagnose)", cmd_gc, 2, 0),
	SHELL_CMD_ARG(sclk, NULL, "sclk 2|4|8: SCLK in MHz für Stufe A (T-ADC-1)", cmd_sclk, 2, 0),
	SHELL_CMD_ARG(offset, NULL, "offset [ms]: Offset je Kanal, MUX/Global-Chop/Eingang",
		      cmd_offset, 1, 1),
	SHELL_SUBCMD_SET_END
);
SHELL_CMD_REGISTER(adc, &sub_adc, "ADS131M08 (Modul adc)", NULL);
