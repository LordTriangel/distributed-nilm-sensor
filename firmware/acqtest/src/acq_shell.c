/*
 * Shell von T-ACQ-0. Die Varianten werden zur Laufzeit gewählt; jeder
 * `acq run` startet den ADC neu, baut die Kette auf und wieder ab.
 *
 *   acq cfg                      Einstellungen zeigen
 *   acq cs 1|2                   B-CS1 (CS über GPIOTE) / B-CS2 (CS low + RX_CRC)
 *   acq errata on|off            SPIM+0xC80 = 0x82 während des Laufs
 *   acq anchor a1|a2             GRTC aktiv halten (a1) oder nicht (a2)
 *   acq sclk 2|4|8               SCLK in MHz während der Kette
 *   acq mode ring|lin            DMA-Ring mit Zeigerrücksetzung / linear
 *   acq rxdelay 0..7             SPIM IFTIMING.RXDELAY
 *   acq probe                    ADC da? (DRDY, ID)
 *   acq run <ms> [mask] [mA] [pre_ms] [timeout_s]   Lauf (Argumente wie bu cap run)
 *   acq info                     Ergebnis des letzten Laufs
 *   acq hist a1|a2|lat|fit       Histogramm (nur besetzte Klassen)
 *   acq blocks [ab] [anzahl]     Blockprotokoll
 *   acq out                      Mitschnitt im Format von bu cap out
 *
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>

#include "adc.h"
#include "adc_raster.h"
#include "capout.h"
#include "chain.h"
#include "hal_bus.h"

/* Einstellungen für den nächsten Lauf */
static struct chain_cfg cfg = {
	.cs = CHAIN_CS1,
	.errata = true,
	.anchor = CHAIN_A1,
	.sclk_hz = 2000000u,
	.mode = CHAIN_RING,
	.rxdelay = CHAIN_RXDELAY_RESET,
};

static bool have_result; /* acq run lief mindestens einmal bis chain_run() */
static struct chain_cfg run_cfg; /* Einstellungen des letzten Laufs (acq info) */

/**
 * @brief Zeile "ACQ CFG" ausgeben.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] c Einstellungen
 */
static void print_cfg_of(const struct shell *sh, const struct chain_cfg *c)
{
	shell_print(sh, "ACQ CFG cs=%u errata=%s anchor=a%u sclk=%u mode=%s rxdelay=%u "
		    "n_block=%u fdata_mhz=%u block_us=%u",
		    c->cs, c->errata ? "on" : "off", c->anchor, c->sclk_hz,
		    c->mode == CHAIN_LIN ? "lin" : "ring", c->rxdelay, ADC_N_BLOCK,
		    ADC_F_DATA_MHZ, ADC_BLOCK_US);
}

/**
 * @brief Einstellungen für den nächsten Lauf ausgeben.
 *
 * @param[in] sh Shell für die Ausgabe
 */
static void print_cfg(const struct shell *sh)
{
	print_cfg_of(sh, &cfg);
}

/**
 * @brief `acq cfg`: Einstellungen zeigen.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc unbenutzt
 * @param[in] argv unbenutzt
 * @return 0
 */
static int cmd_cfg(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	print_cfg(sh);
	return 0;
}

/**
 * @brief `acq cs 1|2`: CS-Variante B-CS1 oder B-CS2 für den nächsten Lauf wählen.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc unbenutzt
 * @param[in] argv argv[1] = "1" oder "2"
 * @return 0 oder -EINVAL
 */
static int cmd_cs(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	if (strcmp(argv[1], "1") == 0) {
		cfg.cs = CHAIN_CS1;
	} else if (strcmp(argv[1], "2") == 0) {
		cfg.cs = CHAIN_CS2;
	} else {
		shell_error(sh, "cs 1 oder 2");
		return -EINVAL;
	}
	print_cfg(sh);
	return 0;
}

/**
 * @brief Text "on" oder "off" auswerten.
 *
 * @param[in] s Eingabe
 * @param[out] v true bei "on"; bei einem Fehler unverändert
 * @return 0 oder -EINVAL
 */
static int parse_onoff(const char *s, bool *v)
{
	if (strcmp(s, "on") == 0) {
		*v = true;
	} else if (strcmp(s, "off") == 0) {
		*v = false;
	} else {
		return -EINVAL;
	}
	return 0;
}

/**
 * @brief `acq errata on|off`: Errata-Umgehung (SPIM+0xC80) wählen.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc unbenutzt
 * @param[in] argv argv[1] = "on" oder "off"
 * @return 0 oder -EINVAL
 */
static int cmd_errata(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	if (parse_onoff(argv[1], &cfg.errata)) {
		shell_error(sh, "errata on oder off");
		return -EINVAL;
	}
	print_cfg(sh);
	return 0;
}

/**
 * @brief `acq anchor a1|a2`: GRTC während des Laufs aktiv halten (a1) oder nicht (a2).
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc unbenutzt
 * @param[in] argv argv[1] = "a1" oder "a2"
 * @return 0 oder -EINVAL
 */
static int cmd_anchor(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	if (strcmp(argv[1], "a1") == 0) {
		cfg.anchor = CHAIN_A1;
	} else if (strcmp(argv[1], "a2") == 0) {
		cfg.anchor = CHAIN_A2;
	} else {
		shell_error(sh, "anchor a1 oder a2");
		return -EINVAL;
	}
	print_cfg(sh);
	return 0;
}

/**
 * @brief `acq sclk 2|4|8`: SCLK der Kette wählen; konfiguriert wird der ADC immer mit 2 MHz.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc unbenutzt
 * @param[in] argv argv[1] = Frequenz in MHz
 * @return 0 oder -EINVAL
 */
static int cmd_sclk(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	uint32_t mhz = (uint32_t)strtoul(argv[1], NULL, 10);

	if ((mhz != 2u && mhz != 4u && mhz != 8u) || hal_bus_prescaler(mhz * 1000000u) == 0u) {
		shell_error(sh, "sclk 2, 4 oder 8 (MHz)");
		return -EINVAL;
	}
	cfg.sclk_hz = mhz * 1000000u;
	print_cfg(sh);
	return 0;
}

/**
 * @brief `acq mode ring|lin`: DMA-Ring oder lineare DMA wählen.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc unbenutzt
 * @param[in] argv argv[1] = "ring" oder "lin"
 * @return 0 oder -EINVAL
 */
static int cmd_mode(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	if (strcmp(argv[1], "ring") == 0) {
		cfg.mode = CHAIN_RING;
	} else if (strcmp(argv[1], "lin") == 0) {
		cfg.mode = CHAIN_LIN;
	} else {
		shell_error(sh, "mode ring oder lin");
		return -EINVAL;
	}
	print_cfg(sh);
	return 0;
}

/**
 * @brief `acq rxdelay 0..7`: Abtastverzögerung IFTIMING.RXDELAY von SPIM23 wählen.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc unbenutzt
 * @param[in] argv argv[1] = Registerwert 0 bis 7
 * @return 0 oder -EINVAL
 */
static int cmd_rxdelay(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	unsigned long v = strtoul(argv[1], NULL, 10);

	if (v > 7u) {
		shell_error(sh, "rxdelay 0..7");
		return -EINVAL;
	}
	cfg.rxdelay = (uint8_t)v;
	print_cfg(sh);
	return 0;
}

/**
 * @brief `acq probe`: ADC zurücksetzen und prüfen, ob er da ist (DRDY, ID). X1 bleibt an.
 *
 * Der Pin-Reset vorab ist nötig, weil nach einem Lauf mit `acq cs 2` das Eingangs-CRC im ADC aktiv
 * bleibt; adc_probe() fragt ohne CRC und bekäme dann keine gültige ID. Eine Konfiguration geht
 * dabei nicht verloren, `acq run` startet den ADC ohnehin neu.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc unbenutzt
 * @param[in] argv unbenutzt
 * @return 0 oder -EIO
 */
static int cmd_probe(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	static struct adc_dev dev;
	uint16_t id = 0;

	const struct adc_bus *b = hal_bus();

	hal_bus_polled_mode();
	adc_init(&dev, b);
	/* Der Reset am Pin zählt in Takten, deshalb X1 zuerst (SBAS950B 6.7) */
	b->clk_en_set(b, true);
	b->delay_us(b, ADC_CLK_STARTUP_US);
	b->sync_set(b, true);
	b->delay_us(b, ADC_RESET_LOW_US);
	b->sync_set(b, false);
	b->delay_us(b, 10); /* t_REGACQ >= 5 us, wie pin_reset() in adc.c */
	enum adc_probe_result r = adc_probe(&dev, &id);

	static const char *const txt[] = {
		[ADC_PROBE_OK] = "OK",
		[ADC_PROBE_NO_DRDY] = "kein DRDY (Analogteil unversorgt oder X1 fehlt)",
		[ADC_PROBE_BAD_ID] = "falsche ID",
		[ADC_PROBE_BUS_ERR] = "Busfehler",
	};

	shell_print(sh, "ACQ PROBE %s id=0x%04x spi_timeouts=%u", txt[r], id, hal_bus_timeouts());
	return r == ADC_PROBE_OK ? 0 : -EIO;
}

/**
 * @brief Kennwerte eines Histogramms in einer Zeile "ACQ <name>" ausgeben.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] name Kürzel der Zeile, z. B. "A1D"
 * @param[in] h Histogramm
 */
static void print_hist_line(const struct shell *sh, const char *name, const struct as_hist *h)
{
	double mean, std;

	as_hist_mean_std(h, &mean, &std);
	shell_print(sh, "ACQ %s n=%u mean=%+.2f std=%.2f min=%d max=%d under=%u over=%u", name,
		    h->n, mean, std, h->n ? h->min : 0, h->n ? h->max : 0, h->under, h->over);
}

/**
 * @brief Ergebnis des letzten Laufs mit Bewertung (ACQ VERDICT) ausgeben.
 *
 * Felder und Sollwerte: firmware/acqtest/README.md, Abschnitt "Shell".
 *
 * @param[in] sh Shell für die Ausgabe
 */
static void print_result(const struct shell *sh)
{
	const struct chain_result *r = chain_result_get();
	const struct chain_cfg *c = &run_cfg;
	const int32_t missed = (int32_t)(r->drdy_total - r->end_total);

	print_cfg_of(sh, c);
	shell_print(sh, "ACQ CNT err=%d blocks=%u drdy=%u end=%u missed=%d frames=%u stored=%u",
		    r->err, r->blocks, r->drdy_total, r->end_total, missed, r->frames_checked,
		    r->stored);
	shell_print(sh, "ACQ CHK crc=%u rx_crc=%u reset=%u drdy_miss=%u regmap=%u clip=%u",
		    r->crc, r->rx_crc, r->reset, r->drdy_miss, r->regmap, r->clip);
	shell_print(sh, "ACQ RT late=%u worker_late=%u queue_full=%u isr_double=%u cnt_mismatch=%u "
		    "grtc_busy=%u grtc_err=%u",
		    r->late, r->worker_late, r->queue_full, r->isr_double, r->cnt_mismatch,
		    r->grtc_busy, r->grtc_err);
	/* Erwartung: Zeiger rückt nach jedem END um 30 Byte weiter [prüfen, T-ACQ-0] */
	shell_print(sh, "ACQ PTR seen0=0x%08x exp0=0x%08x seen1=0x%08x exp1=0x%08x%s",
		    r->ptr_seen[0], r->ptr_expect[0], r->ptr_seen[1], r->ptr_expect[1],
		    ((r->blocks >= 1u && r->ptr_seen[0] != r->ptr_expect[0]) ||
		     (r->blocks >= 2u && r->ptr_seen[1] != r->ptr_expect[1]))
			    ? " HINWEIS: Zeiger anders als erwartet (README)" : "");
	print_hist_line(sh, "A1D", &r->h_a1);
	print_hist_line(sh, "A2D", &r->h_a2);
	shell_print(sh, "ACQ LAT mean=%.2f min=%d max=%d (A2 - A1 in us)", r->lat_mean_us,
		    r->lat_min_us, r->lat_max_us);
	print_hist_line(sh, "LATJ", &r->h_lat);
	print_hist_line(sh, "FIT", &r->h_fit);

	/* Bewertung [Vorschlag]: Schwellen siehe README, Abschnitt "Bewertung" */
	char why[160] = "";
	size_t len = 0;

/* Grund txt an why anhängen, wenn cond zutrifft */
#define WHY(cond, txt)                                                                     \
	do {                                                                               \
		if (cond) {                                                                \
			len += (size_t)snprintk(why + len, sizeof(why) - MIN(len, sizeof(why)), \
						" %s", txt);                                 \
		}                                                                          \
	} while (0)

	WHY(r->err != 0, "err");
	WHY(missed != 0, "missed");
	WHY(r->crc != 0u || r->rx_crc != 0u || r->reset != 0u, "crc/reset");
	WHY(r->late != 0u || r->worker_late != 0u, "late");
	WHY(r->queue_full != 0u || r->isr_double != 0u, "irq");
	WHY(r->cnt_mismatch != 0u, "cnt");
	WHY(c->anchor == CHAIN_A1 && r->grtc_busy != 0u, "grtc_busy");
	WHY(r->grtc_err != 0u, "grtc_err");
	WHY(c->anchor == CHAIN_A1 && r->h_a1.n > 0u &&
		    (r->h_a1.min < -2 || r->h_a1.max > 2), "a1_jitter");
#undef WHY
	shell_print(sh, "ACQ VERDICT %s%s", why[0] ? "FEHLER:" : "ok", why);
}

/**
 * @brief `acq run <ms> [mask] [mA] [pre_ms] [timeout_s]`: Lauf ausführen und Ergebnis ausgeben.
 *
 * Argumente wie `bu cap run`, damit capture.py beide bedient. Blockiert die Shell bis zum Ende.
 * Die Rückgabe 0 heißt nur, dass Blöcke kamen; die Bewertung steht in ACQ VERDICT.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente mit Kommando, 2 bis 6
 * @param[in] argv argv[1] = Dauer in ms, argv[2] = Kanalmaske (Standard 0x07), argv[3] = mA, muss 0
 *            sein, argv[4] und argv[5] ohne Wirkung
 * @retval 0 mindestens ein Block erfasst
 * @retval -EINVAL Argument oder Einstellung ungültig
 * @retval -ENOTSUP Auslösung verlangt
 * @retval andere Fehler von chain_run() ohne einen Block
 */
static int cmd_run(const struct shell *sh, size_t argc, char **argv)
{
	uint32_t ms = (uint32_t)strtoul(argv[1], NULL, 0);
	uint8_t mask = (argc > 2) ? (uint8_t)strtoul(argv[2], NULL, 0) : 0x07u;
	uint32_t trig_ma = (argc > 3) ? (uint32_t)strtoul(argv[3], NULL, 0) : 0u;

	/* argv[4] (pre_ms) und argv[5] (timeout_s) nur für capture.py, hier ohne Wirkung */
	if (mask == 0u) {
		shell_error(sh, "Kanalmaske leer");
		return -EINVAL;
	}
	if (trig_ma != 0u) {
		shell_error(sh, "keine Auslösung: acqtest kennt keinen Trigger (mA muss 0 sein)");
		return -ENOTSUP;
	}
	if (ms == 0u) {
		shell_error(sh, "Dauer in ms fehlt");
		return -EINVAL;
	}

	print_cfg(sh);
	run_cfg = cfg;
	int rc = chain_run(&run_cfg, ms, mask);

	have_result = true;
	const struct chain_result *r = chain_result_get();

	if (rc == -ENODEV && r->blocks == 0u) {
		shell_error(sh, "kein DRDY (Analogteil unversorgt oder X1 fehlt)");
		return rc;
	}
	if (rc == -EINVAL) {
		shell_error(sh, "Einstellung ungültig");
		return rc;
	}
	print_result(sh);
	if (rc != 0 && r->blocks == 0u) {
		shell_error(sh, "Lesefehler (%d)", rc);
		return rc;
	}
	shell_print(sh, "CAP DONE frames=%u trig=-1 crc=%u clip=%u missed=%d", r->stored, r->crc,
		    r->clip, (int32_t)(r->drdy_total - r->end_total));
	return 0;
}

/**
 * @brief `acq info`: Ergebnis des letzten Laufs noch einmal ausgeben.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc unbenutzt
 * @param[in] argv unbenutzt
 * @return 0 oder -ENODATA ohne Lauf
 */
static int cmd_info(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (!have_result) {
		shell_error(sh, "noch kein Lauf");
		return -ENODATA;
	}
	print_result(sh);
	return 0;
}

/**
 * @brief `acq hist a1|a2|lat|fit`: Histogramm ausgeben, nur besetzte 1-us-Klassen.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc unbenutzt
 * @param[in] argv argv[1] = "a1", "a2", "lat" oder "fit"
 * @return 0 oder -EINVAL
 */
static int cmd_hist(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	const struct chain_result *r = chain_result_get();
	const struct as_hist *h;

	if (strcmp(argv[1], "a1") == 0) {
		h = &r->h_a1;
	} else if (strcmp(argv[1], "a2") == 0) {
		h = &r->h_a2;
	} else if (strcmp(argv[1], "lat") == 0) {
		h = &r->h_lat;
	} else if (strcmp(argv[1], "fit") == 0) {
		h = &r->h_fit;
	} else {
		shell_error(sh, "hist a1|a2|lat|fit");
		return -EINVAL;
	}
	print_hist_line(sh, argv[1], h);
	if (h->under) {
		shell_print(sh, "HIST %s <%d %u", argv[1], -AS_HIST_HALF, h->under);
	}
	for (int i = 0; i < AS_HIST_BINS; i++) {
		if (h->bin[i]) {
			shell_print(sh, "HIST %s %+d %u", argv[1], i - AS_HIST_HALF, h->bin[i]);
		}
	}
	if (h->over) {
		shell_print(sh, "HIST %s >%d %u", argv[1], AS_HIST_HALF, h->over);
	}
	return 0;
}

/**
 * @brief `acq blocks [ab] [anzahl]`: Blockprotokoll mit Ankern und Kennungen ausgeben.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente mit Kommando, 1 bis 3
 * @param[in] argv argv[1] = erster Block (Standard 0), argv[2] = Anzahl (Standard alle)
 * @return 0
 */
static int cmd_blocks(const struct shell *sh, size_t argc, char **argv)
{
	const uint64_t *a1, *a2;
	const uint8_t *fl;
	uint32_t n = chain_records(&a1, &a2, &fl);
	uint32_t from = (argc > 1) ? (uint32_t)strtoul(argv[1], NULL, 0) : 0u;
	uint32_t cnt = (argc > 2) ? (uint32_t)strtoul(argv[2], NULL, 0) : n;

	shell_print(sh, "BLK j a1_us a2_us flags  (flags: 1=A1 gültig 2=late 4=worker_late 8=Fehler "
		    "16=Zähler)");
	for (uint32_t j = from; j < n && j - from < cnt; j++) {
		shell_print(sh, "BLK %u %llu %llu %u", j, (unsigned long long)a1[j],
			    (unsigned long long)a2[j], fl[j]);
	}
	return 0;
}

/**
 * @brief Rückruf für capout: eine Zeile auf der Shell ausgeben.
 *
 * @param[in] ctx Shell (const struct shell *)
 * @param[in] line Text ohne Zeilenende
 */
static void shell_line(void *ctx, const char *line)
{
	shell_print((const struct shell *)ctx, "%s", line);
}

/**
 * @brief `acq out`: Mitschnitt des letzten Laufs im Format von `bu cap out` ausgeben.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc unbenutzt
 * @param[in] argv unbenutzt
 * @return 0 oder -ENODATA ohne Mitschnitt
 */
static int cmd_out(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	struct capout_hdr hdr;
	struct capout_src src;

	if (!chain_capture(&hdr, &src)) {
		shell_error(sh, "kein Mitschnitt");
		return -ENODATA;
	}
	capout_header(shell_line, (void *)sh, &hdr);
	capout_data(shell_line, (void *)sh, &hdr, &src);
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(sub_acq,
	SHELL_CMD(cfg, NULL, "Einstellungen zeigen", cmd_cfg),
	SHELL_CMD_ARG(cs, NULL, "1|2: CS über GPIOTE / CS low mit Eingangs-CRC", cmd_cs, 2, 0),
	SHELL_CMD_ARG(errata, NULL, "on|off: SPIM+0xC80 während des Laufs", cmd_errata, 2, 0),
	SHELL_CMD_ARG(anchor, NULL, "a1|a2: GRTC aktiv halten oder nicht", cmd_anchor, 2, 0),
	SHELL_CMD_ARG(sclk, NULL, "2|4|8: SCLK in MHz", cmd_sclk, 2, 0),
	SHELL_CMD_ARG(mode, NULL, "ring|lin: DMA-Ring oder linear", cmd_mode, 2, 0),
	SHELL_CMD_ARG(rxdelay, NULL, "0..7: SPIM RXDELAY", cmd_rxdelay, 2, 0),
	SHELL_CMD(probe, NULL, "ADC vorhanden? (DRDY, ID)", cmd_probe),
	SHELL_CMD_ARG(run, NULL, "<ms> [mask] [mA=0] [pre_ms] [timeout_s]", cmd_run, 2, 4),
	SHELL_CMD(info, NULL, "Ergebnis des letzten Laufs", cmd_info),
	SHELL_CMD_ARG(hist, NULL, "a1|a2|lat|fit", cmd_hist, 2, 0),
	SHELL_CMD_ARG(blocks, NULL, "[ab] [anzahl]: Blockprotokoll", cmd_blocks, 1, 2),
	SHELL_CMD(out, NULL, "Mitschnitt ausgeben (Format bu cap out)", cmd_out),
	SHELL_SUBCMD_SET_END);

SHELL_CMD_REGISTER(acq, &sub_acq, "T-ACQ-0: Erfassungskette Stufe B", NULL);
