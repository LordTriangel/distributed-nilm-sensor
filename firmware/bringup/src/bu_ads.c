/*
 * ADS131M08 über SPIM23: Rahmen, Register, Reset, Statistik.
 * SPI Mode 1 (CPOL 0, CPHA 1) [belegt, SBAS950B 8.5.1]. CS ist P3.06 als
 * GPIO (cs-gpios), weil P3 kein Hardware-CSN von SPIM23 sein kann.
 *
 * SPDX-License-Identifier: MIT
 */

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/shell/shell.h>

#include "ads131m08_ll.h"
#include "bu.h"

#define ADS_NODE DT_NODELABEL(ads131m08)
#define ADS_SPI_OP (SPI_OP_MODE_MASTER | SPI_WORD_SET(8) | SPI_TRANSFER_MSB | SPI_MODE_CPHA)

/* Kopie, damit die SCLK-Frequenz unabhängig von der DTS (8 MHz) gesetzt werden kann */
static struct spi_dt_spec ads = SPI_DT_SPEC_GET(ADS_NODE, ADS_SPI_OP);
static K_MUTEX_DEFINE(ads_lock); /* je Rahmen, nicht über Befehl und Antwort hinweg */

int bu_ads_init(void)
{
	ads.config.frequency = CONFIG_BRINGUP_SPI_HZ;
	return spi_is_ready_dt(&ads) ? 0 : -ENODEV;
}

int bu_ads_frame(uint16_t cmd, const uint16_t *data, unsigned int n, uint8_t *rx)
{
	uint8_t tx[ADS_FRAME_BYTES];
	uint8_t dummy[ADS_FRAME_BYTES];
	const struct spi_buf txb = { .buf = tx, .len = sizeof(tx) };
	struct spi_buf rxb = { .buf = rx ? rx : dummy, .len = ADS_FRAME_BYTES };
	const struct spi_buf_set txs = { .buffers = &txb, .count = 1 };
	const struct spi_buf_set rxs = { .buffers = &rxb, .count = 1 };
	int err;

	ads_frame_build(tx, cmd, data, n);
	k_mutex_lock(&ads_lock, K_FOREVER);
	err = spi_transceive_dt(&ads, &txs, &rxs);
	k_mutex_unlock(&ads_lock);
	return err;
}

int bu_ads_rreg(uint8_t addr, uint16_t *val)
{
	uint8_t rx[ADS_FRAME_BYTES];
	int err = bu_ads_frame(ads_cmd_rreg(addr, 1), NULL, 0, NULL);

	if (!err) {
		err = bu_ads_frame(ADS_CMD_NULL, NULL, 0, rx);
	}
	if (!err) {
		*val = ads_word16(rx, 0);
	}
	return err;
}

int bu_ads_wreg(uint8_t addr, uint16_t val)
{
	uint8_t rx[ADS_FRAME_BYTES];
	int err = bu_ads_frame(ads_cmd_wreg(addr, 1), &val, 1, NULL);

	if (!err) {
		err = bu_ads_frame(ADS_CMD_NULL, NULL, 0, rx);
	}
	if (!err && ads_word16(rx, 0) != ads_ack_wreg(addr, 1)) {
		return -EIO;
	}
	return err;
}

int bu_ads_status(uint16_t *status)
{
	uint8_t rx[ADS_FRAME_BYTES];
	int err = bu_ads_frame(ADS_CMD_NULL, NULL, 0, NULL);

	if (!err) {
		err = bu_ads_frame(ADS_CMD_NULL, NULL, 0, rx);
	}
	if (!err) {
		*status = ads_word16(rx, 0);
	}
	return err;
}

int bu_ads_pin_reset(void)
{
	int err = bu_pin_set_raw(&bu_sync, 0);

	k_msleep(2); /* > 2048 t_CLKIN */
	err |= bu_pin_set_raw(&bu_sync, 1);
	k_busy_wait(10); /* > t_REGACQ */
	(void)bu_drdy_wait(10);
	return err;
}

/* BU_OSR_CODE (bu.h) rechnet mit der Bitposition, also nur für Zweierpotenzen ab 128 richtig */
BUILD_ASSERT((CONFIG_BRINGUP_ADC_OSR & (CONFIG_BRINGUP_ADC_OSR - 1)) == 0 &&
	     CONFIG_BRINGUP_ADC_OSR >= 128 && CONFIG_BRINGUP_ADC_OSR <= 16384,
	     "BRINGUP_ADC_OSR muss 128 ... 16384 und eine Zweierpotenz sein");

int bu_ads_configure(void)
{
	uint16_t v;
	int err;

	err = bu_ads_wreg(ADS_REG_MODE, ADS_MODE_BRINGUP);
	err = err ? err : bu_ads_wreg(ADS_REG_CLOCK, BU_ADS_CLOCK);
	err = err ? err : bu_ads_rreg(ADS_REG_MODE, &v);
	if (!err && v != ADS_MODE_BRINGUP) {
		return -EIO;
	}
	err = err ? err : bu_ads_rreg(ADS_REG_CLOCK, &v);
	if (!err && v != BU_ADS_CLOCK) {
		return -EIO;
	}
	if (err) {
		return err;
	}
	/* SYNC-Puls 1..2047 t_CLKIN: 20 us = 80 Perioden bei 4 MHz, 164 bei 8,192 MHz */
	bu_pin_set_raw(&bu_sync, 0);
	k_busy_wait(20);
	bu_pin_set_raw(&bu_sync, 1);
	for (int i = 0; i < 3; i++) {
		if (bu_drdy_wait(10) == 0) {
			(void)bu_ads_frame(ADS_CMD_NULL, NULL, 0, NULL);
		}
	}
	return 0;
}

int bu_ads_collect(uint32_t ms, struct bu_ads_stats *st)
{
	uint8_t rx[ADS_FRAME_BYTES];
	double sum[8] = { 0 };
	double sq[8] = { 0 };
	uint32_t e0;
	int64_t end;

	memset(st, 0, sizeof(*st));
	for (int k = 0; k < 8; k++) {
		st->min[k] = INT32_MAX;
		st->max[k] = INT32_MIN;
	}
	/* zwei Rahmen sofort lesen, damit der FIFO leer ist */
	(void)bu_ads_frame(ADS_CMD_NULL, NULL, 0, NULL);
	(void)bu_ads_frame(ADS_CMD_NULL, NULL, 0, NULL);
	bu_drdy_flush();
	e0 = bu_drdy_total();
	end = k_uptime_get() + ms;

	while (k_uptime_get() < end) {
		if (bu_drdy_wait(10) != 0) {
			break;
		}
		if (bu_ads_frame(ADS_CMD_NULL, NULL, 0, rx) != 0) {
			break;
		}
		st->frames++;
		if (!ads_frame_crc_ok(rx)) {
			st->crc_errors++;
			continue;
		}
		for (int k = 0; k < 8; k++) {
			int32_t v = ads_channel(rx, k);

			sum[k] += v;
			sq[k] += (double)v * v;
			st->min[k] = MIN(st->min[k], v);
			st->max[k] = MAX(st->max[k], v);
		}
	}
	st->drdy_edges = bu_drdy_total() - e0;

	uint32_t good = st->frames - st->crc_errors;

	for (int k = 0; k < 8 && good > 0; k++) {
		st->mean[k] = sum[k] / good;
		double var = sq[k] / good - st->mean[k] * st->mean[k];

		st->rms[k] = var > 0 ? sqrt(var) : 0;
	}
	return st->frames ? 0 : -ETIMEDOUT;
}

/* --- Shell --- */

/**
 * @brief `bu ads id`: ID-Register lesen (Soll 0x28xx).
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc unbenutzt
 * @param[in] argv unbenutzt
 * @return 0 oder Fehler von bu_ads_rreg()
 */
static int cmd_id(const struct shell *sh, size_t argc, char **argv)
{
	uint16_t id;
	int err;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	err = bu_ads_rreg(ADS_REG_ID, &id);
	if (err) {
		shell_error(sh, "SPI-Fehler %d", err);
		return err;
	}
	shell_print(sh, "ID = 0x%04x (Soll 0x28xx, Kanäle = %u)", id, (id >> 8) & 0xF);
	return 0;
}

/**
 * @brief `bu ads rreg <addr> [n]`: n Register ab addr einzeln lesen und ausgeben.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente mit Kommando
 * @param[in] argv argv[1] = Adresse, argv[2] = Anzahl (Standard 1)
 * @return 0 oder Fehler von bu_ads_rreg()
 */
static int cmd_rreg(const struct shell *sh, size_t argc, char **argv)
{
	uint8_t addr = (uint8_t)strtoul(argv[1], NULL, 0);
	uint8_t n = (argc > 2) ? (uint8_t)strtoul(argv[2], NULL, 0) : 1;

	for (uint8_t i = 0; i < n; i++) {
		uint16_t v;
		int err = bu_ads_rreg(addr + i, &v);

		if (err) {
			shell_error(sh, "SPI-Fehler %d", err);
			return err;
		}
		shell_print(sh, "reg 0x%02x = 0x%04x", addr + i, v);
	}
	return 0;
}

/**
 * @brief `bu ads wreg <addr> <wert>`: ein Register schreiben und die Quittung melden.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc unbenutzt
 * @param[in] argv argv[1] = Adresse, argv[2] = Wert
 * @return 0 oder Fehler von bu_ads_wreg()
 */
static int cmd_wreg(const struct shell *sh, size_t argc, char **argv)
{
	uint8_t addr = (uint8_t)strtoul(argv[1], NULL, 0);
	uint16_t val = (uint16_t)strtoul(argv[2], NULL, 0);
	int err = bu_ads_wreg(addr, val);

	ARG_UNUSED(argc);
	shell_print(sh, "WREG 0x%02x = 0x%04x: %s", addr, val,
		    err == 0 ? "ok" : err == -EIO ? "keine Quittung" : "SPI-Fehler");
	return err;
}

/**
 * @brief `bu ads reset [cmd]`: ADC zurücksetzen und die Wirkung zeigen.
 *
 * Ohne Argument über den Pin SYNC/RESET, mit "cmd" über den RESET-Befehl. Die Konfiguration ist
 * danach weg, vor Messungen `bu ads init` aufrufen.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente mit Kommando
 * @param[in] argv argv[1] = "cmd" oder nichts
 * @return 0 oder negativer Fehler eines Pins oder der SPI
 */
static int cmd_reset(const struct shell *sh, size_t argc, char **argv)
{
	uint16_t st;
	int err;

	if (argc > 1 && strcmp(argv[1], "cmd") == 0) {
		uint8_t rx[ADS_FRAME_BYTES];

		/* RESET wirkt erst am Ende des vollständigen Rahmens; danach
		 * t_REGACQ = 5 us warten (SBAS950B 8.4.1.3, 6.7).
		 */
		err = bu_ads_frame(ADS_CMD_RESET, NULL, 0, NULL);
		k_busy_wait(10);
		err = err ? err : bu_ads_frame(ADS_CMD_NULL, NULL, 0, rx);
		if (err) {
			shell_error(sh, "SPI-Fehler %d", err);
			return err;
		}
		shell_print(sh, "RESET-Befehl, Antwort 0x%04x (Soll 0x%04x; 0x0011 = Rahmen "
			    "unvollständig, kein Reset)", ads_word16(rx, 0), ADS_RESET_ACK);
		return 0;
	}
	err = bu_ads_pin_reset();
	err = err ? err : bu_ads_status(&st);
	if (err) {
		shell_error(sh, "Pin- oder SPI-Fehler %d", err);
		return err;
	}
	shell_print(sh, "Reset über SYNC/RESET, STATUS = 0x%04x (RESET-Bit %s)", st,
		    (st & ADS_STATUS_RESET) ? "gesetzt" : "NICHT gesetzt");
	return 0;
}

/**
 * @brief `bu ads init`: Startsequenz bu_ads_configure() ausführen.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc unbenutzt
 * @param[in] argv unbenutzt
 * @return 0 oder Fehler von bu_ads_configure()
 */
static int cmd_init(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	int err = bu_ads_configure();

	shell_print(sh, "Konfiguration MODE=0x%04x CLOCK=0x%04x: %s", ADS_MODE_BRINGUP,
		    BU_ADS_CLOCK, err ? "FEHLER" : "ok");
	return err;
}

/**
 * @brief `bu ads stats [ms]`: Mittelwert, Rauschen, Min/Max je Kanal und CRC-Fehler zeigen.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente mit Kommando
 * @param[in] argv argv[1] = Messdauer in ms (Standard 500)
 * @return 0 oder -ETIMEDOUT ohne Daten
 */
static int cmd_stats(const struct shell *sh, size_t argc, char **argv)
{
	uint32_t ms = (argc > 1) ? (uint32_t)strtoul(argv[1], NULL, 0) : 500;
	struct bu_ads_stats st;
	int err = bu_ads_collect(ms, &st);

	shell_print(sh, "%u Rahmen, %u CRC-Fehler, %u DRDY-Flanken (Differenz = verpasste Rahmen)",
		    st.frames, st.crc_errors, st.drdy_edges);
	if (err) {
		shell_error(sh, "keine Daten (%d)", err);
		return err;
	}
	shell_print(sh, "Kanal  Mittel[LSB]  Rausch[LSB eff]  Rausch[uV eff]  Min  Max");
	for (int k = 0; k < 8; k++) {
		shell_print(sh, "CH%d  %11.1f  %15.1f  %14.2f  %d  %d", k, st.mean[k], st.rms[k],
			    st.rms[k] * ADS_LSB_NV_GAIN1 / 1000.0, st.min[k], st.max[k]);
	}
	return 0;
}

/**
 * @brief `bu ads dump [n]`: n Rahmen als Hex mit STATUS und CRC-Ergebnis ausgeben.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente mit Kommando
 * @param[in] argv argv[1] = Anzahl der Rahmen (Standard 4)
 * @return 0 oder -EIO bei einem SPI-Fehler
 */
static int cmd_dump(const struct shell *sh, size_t argc, char **argv)
{
	uint32_t n = (argc > 1) ? (uint32_t)strtoul(argv[1], NULL, 0) : 4;
	uint8_t rx[ADS_FRAME_BYTES];

	for (uint32_t i = 0; i < n; i++) {
		if (bu_drdy_wait(10) != 0) {
			shell_print(sh, "(kein DRDY, lese trotzdem)");
		}
		if (bu_ads_frame(ADS_CMD_NULL, NULL, 0, rx) != 0) {
			return -EIO;
		}
		shell_hexdump(sh, rx, sizeof(rx));
		shell_print(sh, "STATUS 0x%04x, CRC %s", ads_word16(rx, 0),
			    ads_frame_crc_ok(rx) ? "ok" : "FALSCH");
	}
	return 0;
}

/**
 * @brief `bu ads burst [ms]`: dauernd RREG-Rahmen senden, Antworten verwerfen.
 *
 * Für Oszilloskop an TP9 (SCLK), TP11 (MOSI), TP12 (CS), R2 (MISO).
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente mit Kommando
 * @param[in] argv argv[1] = Dauer in ms (Standard 2000)
 * @return 0
 */
static int cmd_burst(const struct shell *sh, size_t argc, char **argv)
{
	uint32_t ms = (argc > 1) ? (uint32_t)strtoul(argv[1], NULL, 0) : 2000;
	int64_t end = k_uptime_get() + ms;
	uint32_t n = 0;

	while (k_uptime_get() < end) {
		(void)bu_ads_frame(ads_cmd_rreg(ADS_REG_ID, 1), NULL, 0, NULL);
		n++;
		k_usleep(200);
	}
	shell_print(sh, "%u Rahmen gesendet", n);
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(sub_ads,
	SHELL_CMD_ARG(id, NULL, "ID lesen (Soll 0x28xx)", cmd_id, 1, 0),
	SHELL_CMD_ARG(rreg, NULL, "rreg <addr> [n]", cmd_rreg, 2, 1),
	SHELL_CMD_ARG(wreg, NULL, "wreg <addr> <wert>", cmd_wreg, 3, 0),
	SHELL_CMD_ARG(reset, NULL, "reset [cmd]: über SYNC/RESET-Pin oder RESET-Befehl",
		      cmd_reset, 1, 1),
	SHELL_CMD_ARG(init, NULL, "Startsequenz (MODE, CLOCK, SYNC)", cmd_init, 1, 0),
	SHELL_CMD_ARG(stats, NULL, "stats [ms]: Mittel, Rauschen, CRC je Kanal", cmd_stats, 1, 1),
	SHELL_CMD_ARG(dump, NULL, "dump [n]: n Rahmen als Hex", cmd_dump, 1, 1),
	SHELL_CMD_ARG(burst, NULL, "burst [ms]: SPI-Rahmen dauernd senden (Oszi)", cmd_burst, 1, 1),
	SHELL_SUBCMD_SET_END
);
SHELL_SUBCMD_ADD((bu), ads, &sub_ads, "ADS131M08 über SPI", NULL, 1, 0);
