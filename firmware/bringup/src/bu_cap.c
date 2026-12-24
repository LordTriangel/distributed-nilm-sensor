/*
 * Messkette mit echtem Signal: Effektivwert je Kanal und Mitschnitt in den RAM.
 *
 * bu cap rms [ms]                         AC-Effektivwert je Kanal, in µV und A primär
 * bu cap run <ms> [maske] [mA] [vor_ms] [timeout_s]
 *                                         Mitschnitt; mit mA > 0 auf Einschaltflanke warten
 * bu cap out                              Mitschnitt als Hex-Zeilen ausgeben (tools/capture)
 * bu cap info                             Kopfzeile des letzten Mitschnitts
 *
 * Gelesen wird wie in bu_ads_collect(): ein Rahmen je DRDY über den
 * Zephyr-SPI-Treiber (Stufe A des Softwareplans, Abschnitt 4.4). Gespeichert
 * werden die 24-bit-Rohwörter der gewählten Kanäle, so wie sie aus dem ADC
 * kommen (MSB zuerst). Umrechnung in Strom erst auf dem PC.
 *
 * Skalierung [belegt, PROJEKTSTAND 3.2]: SCT-013-000 2000 : 1, Bürde
 * 2 x 16 Ohm = 32 Ohm. I_prim = U_ADC * Übersetzung / R_Bürde, also
 * 62,5 A je V; ein LSB (143 nV bei Gain 1) entspricht etwa 8,9 µA primär.
 * Wandlerfehler und Gain-Fehler sind darin nicht enthalten, deshalb wird
 * gegen ein Referenzgerät kalibriert.
 *
 * SPDX-License-Identifier: MIT
 */

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>

#include "ads131m08_ll.h"
#include "bu.h"

#define CAP_BUF_BYTES (CONFIG_BRINGUP_CAP_BUF_KB * 1024u)
#define CAP_LINE_BYTES 48u /* Rohdaten je Zeile "CAP D" */

/**
 * @brief Primärstrom je LSB aus den Nennwerten ausrechnen, ohne Kalibrierung [Schätzung].
 *
 * @return Strom in A je LSB
 */
static double lsb_amp(void)
{
	return ADS_LSB_NV_GAIN1 * 1e-9 * CONFIG_BRINGUP_CT_RATIO /
	       (CONFIG_BRINGUP_BURDEN_MOHM / 1000.0);
}

/* Rohwerte, Ring aus Rahmen zu 3 Byte je gewähltem Kanal */
static uint8_t cap_buf[CAP_BUF_BYTES] __aligned(4);

/* Letzter Mitschnitt */
static struct {
	bool valid;         /* erst nach vollständigem Lauf gesetzt */
	uint8_t mask;       /* gespeicherte Kanäle, Bit k = Kanal k */
	uint8_t nch;        /* Anzahl der Kanäle in mask */
	uint32_t frames;    /* gültige Rahmen im Puffer */
	uint32_t start;     /* Index des ältesten Rahmens im Ring */
	uint32_t pre;       /* Rahmen vor der Auslösung */
	int32_t trig;       /* Index der Auslösung im ausgegebenen Strom, -1 = ohne */
	uint32_t crc_err;   /* Rahmen mit falschem CRC, trotzdem gespeichert */
	uint32_t clip;      /* Einzelwerte am Rand des 24-bit-Bereichs */
	int32_t missed;     /* DRDY-Flanken minus gelesene Rahmen */
	uint32_t period_ns; /* Soll-Periode, nicht gemessen */
	uint32_t trig_ma;   /* Auslöseschwelle in mA, 0 = ohne */
} cap;

/**
 * @brief Gesetzte Bits zählen.
 *
 * @param[in] m Kanalmaske
 * @return Anzahl der Kanäle, 0 bis 8
 */
static unsigned int popcount8(uint8_t m)
{
	unsigned int n = 0;

	for (; m; m &= m - 1) {
		n++;
	}
	return n;
}

/**
 * @brief FIFO des ADC leeren und den nächsten Rahmen abwarten (wie bu_ads_collect).
 *
 * @return 0 oder -EAGAIN, wenn 10 ms lang kein DRDY kommt
 */
static int cap_sync(void)
{
	(void)bu_ads_frame(ADS_CMD_NULL, NULL, 0, NULL);
	(void)bu_ads_frame(ADS_CMD_NULL, NULL, 0, NULL);
	bu_drdy_flush();
	return bu_drdy_wait(10);
}

/**
 * @brief `bu cap rms [ms]`: AC-Effektivwert, Spitze und Scheitelfaktor je Kanal zeigen.
 *
 * Umrechnung in A mit Nennwerten, unkalibriert. Vorher `bu ads init`.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente mit Kommando
 * @param[in] argv argv[1] = Messdauer in ms (Standard 1000), auf 20 ms abgerundet
 * @return 0 oder -ETIMEDOUT ohne Daten
 */
static int cmd_rms(const struct shell *sh, size_t argc, char **argv)
{
	uint32_t ms = (argc > 1) ? (uint32_t)strtoul(argv[1], NULL, 0) : 1000;
	struct bu_ads_stats st;
	const double a = lsb_amp();
	int err;

	/* ganze Netzperioden (20 ms), damit der Effektivwert nicht schwankt */
	ms = MAX(20u, (ms / 20u) * 20u);
	err = bu_ads_collect(ms, &st);
	shell_print(sh, "%u ms, %u Rahmen, %u CRC-Fehler, %u DRDY", ms, st.frames,
		    st.crc_errors, st.drdy_edges);
	if (err) {
		shell_error(sh, "keine Daten (%d), erst 'bu ads init'", err);
		return err;
	}
	shell_print(sh, "Skalierung %u:1, Bürde %u mOhm, %.3f uA/LSB (unkalibriert)",
		    CONFIG_BRINGUP_CT_RATIO, CONFIG_BRINGUP_BURDEN_MOHM, a * 1e6);
	shell_print(sh, "Kanal  AC-eff[uV]  I_eff[A]  I_spitze[A]  Scheitelf.  Mittel[LSB]");
	for (int k = 0; k < 8; k++) {
		double pk = MAX(fabs(st.max[k] - st.mean[k]), fabs(st.min[k] - st.mean[k]));
		double cf = st.rms[k] > 0 ? pk / st.rms[k] : 0;

		shell_print(sh, "CH%d  %10.1f  %8.4f  %11.3f  %10.2f  %11.1f", k,
			    st.rms[k] * ADS_LSB_NV_GAIN1 / 1000.0, st.rms[k] * a, pk * a, cf,
			    st.mean[k]);
	}
	return 0;
}

/**
 * @brief `bu cap run <ms> [maske] [mA] [vor_ms] [timeout_s]`: Rohwerte in den RAM schreiben.
 *
 * Mit mA > 0 zuerst 100 ms Grundlinie (Last aus), dann läuft der Ring, bis ein Kanal um mehr als mA
 * davon abweicht. Blockiert die Shell; ein früherer Mitschnitt geht verloren. Vorher `bu ads init`.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente mit Kommando, 2 bis 6
 * @param[in] argv argv[1] = Länge in ms, argv[2] = Kanalmaske (Standard 0xFF), argv[3] = Schwelle
 *            in mA Primärstrom (Standard 0 = sofort), argv[4] = Vorlauf in ms (Standard 200,
 *            höchstens die halbe Länge), argv[5] = Wartezeit auf die Auslösung in s (Standard 60)
 * @retval 0 Mitschnitt vollständig, Ausgabe mit `bu cap out`
 * @retval -EINVAL Kanalmaske leer oder Länge passt nicht in den Puffer
 * @retval -ETIMEDOUT kein DRDY oder keine Auslösung
 * @retval -EIO DRDY oder SPI unterwegs ausgefallen
 */
static int cmd_run(const struct shell *sh, size_t argc, char **argv)
{
	uint32_t ms = (uint32_t)strtoul(argv[1], NULL, 0);
	uint8_t mask = (argc > 2) ? (uint8_t)strtoul(argv[2], NULL, 0) : 0xFF;
	uint32_t trig_ma = (argc > 3) ? (uint32_t)strtoul(argv[3], NULL, 0) : 0;
	uint32_t pre_ms = (argc > 4) ? (uint32_t)strtoul(argv[4], NULL, 0) : 200;
	uint32_t tmo_s = (argc > 5) ? (uint32_t)strtoul(argv[5], NULL, 0) : 60;
	const uint32_t period = bu_expected_drdy_ns();
	unsigned int nch = popcount8(mask);
	uint8_t rx[ADS_FRAME_BYTES];
	int32_t base[8] = { 0 };
	int32_t thr = 0;
	uint32_t want, pre, n = 0, stop_n = UINT32_MAX, e0;
	int64_t deadline;

	if (nch == 0) {
		shell_error(sh, "Kanalmaske leer");
		return -EINVAL;
	}
	want = (uint32_t)((uint64_t)ms * 1000000u / period);
	uint32_t max_frames = CAP_BUF_BYTES / (ADS_WORD_BYTES * nch);

	if (want == 0 || want > max_frames) {
		shell_error(sh, "höchstens %u ms bei %u Kanälen", (uint32_t)((uint64_t)max_frames *
			    period / 1000000u), nch);
		return -EINVAL;
	}
	pre = trig_ma ? MIN((uint32_t)((uint64_t)pre_ms * 1000000u / period), want / 2) : 0;

	memset(&cap, 0, sizeof(cap));
	if (cap_sync() != 0) {
		shell_error(sh, "kein DRDY, erst 'bu ads init'");
		return -ETIMEDOUT;
	}

	if (trig_ma) {
		/* Grundlinie über 100 ms (5 Netzperioden), Last muss dabei aus sein */
		int64_t sum[8] = { 0 };
		uint32_t nb = 0;

		for (uint32_t i = 0; i < 100000000u / period; i++) {
			if (bu_drdy_wait(10) || bu_ads_frame(ADS_CMD_NULL, NULL, 0, rx)) {
				return -EIO;
			}
			if (!ads_frame_crc_ok(rx)) {
				continue;
			}
			for (int k = 0; k < 8; k++) {
				sum[k] += ads_channel(rx, k);
			}
			nb++;
		}
		for (int k = 0; k < 8 && nb; k++) {
			base[k] = (int32_t)(sum[k] / nb);
		}
		thr = (int32_t)(trig_ma * 1e-3 / lsb_amp());
		shell_print(sh, "warte auf |I| > %u mA (%d LSB) auf Maske 0x%02x, höchstens %u s",
			    trig_ma, thr, mask, tmo_s);
	}

	bu_drdy_flush();
	e0 = bu_drdy_total();
	deadline = k_uptime_get() + (int64_t)tmo_s * 1000;
	cap.trig = -1;

	while (n != stop_n) {
		if (bu_drdy_wait(10) != 0 || bu_ads_frame(ADS_CMD_NULL, NULL, 0, rx) != 0) {
			shell_error(sh, "Lesefehler nach %u Rahmen", n);
			return -EIO;
		}
		bool crc_ok = ads_frame_crc_ok(rx);
		uint8_t *dst = &cap_buf[(n % want) * ADS_WORD_BYTES * nch];

		if (!crc_ok) {
			cap.crc_err++;
		}
		for (int k = 0; k < 8; k++) {
			if (!(mask & BIT(k))) {
				continue;
			}
			const uint8_t *w = &rx[ADS_WORD_BYTES * (1 + k)];
			int32_t v = ads_channel(rx, k);

			memcpy(dst, w, ADS_WORD_BYTES);
			dst += ADS_WORD_BYTES;
			if (v >= 0x7FFFF0 || v <= -0x7FFFF0) {
				cap.clip++;
			}
			if (trig_ma && crc_ok && cap.trig < 0 && n >= pre && abs(v - base[k]) > thr) {
				cap.trig = (int32_t)n;
				/* noch want - pre Rahmen; davor bleiben pre Rahmen im Ring */
				stop_n = n + (want - pre);
			}
		}
		n++;
		if (!trig_ma && n == want) {
			break;
		}
		if (trig_ma && cap.trig < 0 && k_uptime_get() > deadline) {
			shell_error(sh, "keine Auslösung in %u s", tmo_s);
			return -ETIMEDOUT;
		}
	}

	cap.valid = true;
	cap.mask = mask;
	cap.nch = (uint8_t)nch;
	cap.frames = MIN(n, want);
	cap.start = (n > want) ? (n % want) : 0;
	cap.pre = pre;
	cap.missed = (int32_t)(bu_drdy_total() - e0) - (int32_t)n;
	cap.period_ns = period;
	cap.trig_ma = trig_ma;
	if (cap.trig >= 0) {
		/* Index im ausgegebenen Strom (ältester Rahmen = 0) */
		cap.trig = (int32_t)(cap.trig - (n - cap.frames));
	}
	shell_print(sh, "CAP DONE frames=%u trig=%d crc=%u clip=%u missed=%d", cap.frames,
		    cap.trig, cap.crc_err, cap.clip, cap.missed);
	return 0;
}

/**
 * @brief Kopfzeile "CAP HDR" ausgeben; Schlüssel wie von capture.py erwartet.
 *
 * @param[in] sh Shell für die Ausgabe
 */
static void print_header(const struct shell *sh)
{
	shell_print(sh,
		    "CAP HDR v=1 frames=%u mask=0x%02x nch=%u period_ns=%u lsb_nv=%.6f ratio=%u "
		    "burden_mohm=%u pre=%u trig=%d trig_ma=%u crc=%u clip=%u missed=%d",
		    cap.frames, cap.mask, cap.nch, cap.period_ns, ADS_LSB_NV_GAIN1,
		    CONFIG_BRINGUP_CT_RATIO, CONFIG_BRINGUP_BURDEN_MOHM, cap.pre, cap.trig,
		    cap.trig_ma, cap.crc_err, cap.clip, cap.missed);
}

/**
 * @brief `bu cap info`: Kopfzeile des letzten Mitschnitts zeigen.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc unbenutzt
 * @param[in] argv unbenutzt
 * @return 0, auch ohne Mitschnitt
 */
static int cmd_info(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (!cap.valid) {
		shell_print(sh, "kein Mitschnitt");
		return 0;
	}
	print_header(sh);
	return 0;
}

/**
 * @brief `bu cap out`: Mitschnitt als Hex-Zeilen ausgeben.
 *
 * Kopfzeile, dann Zeilen "CAP D <Offset hex> <48 Byte hex> <Summe hex>" in zeitlicher Reihenfolge,
 * dann "CAP END". Die Summe (16 bit, Bytes addiert) erkennt verstümmelte Zeilen;
 * tools/capture/capture.py prüft sie.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc unbenutzt
 * @param[in] argv unbenutzt
 * @return 0 oder -ENODATA ohne Mitschnitt
 */
static int cmd_out(const struct shell *sh, size_t argc, char **argv)
{
	static const char hex[] = "0123456789abcdef";
	char line[2 * CAP_LINE_BYTES + 1];
	uint32_t fbytes, total, ring, lines = 0;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (!cap.valid) {
		shell_error(sh, "kein Mitschnitt");
		return -ENODATA;
	}
	fbytes = ADS_WORD_BYTES * cap.nch;
	total = cap.frames * fbytes;
	ring = total; /* Ringgröße = Anzahl gespeicherter Rahmen * Rahmenbytes */
	print_header(sh);

	for (uint32_t off = 0; off < total; off += CAP_LINE_BYTES) {
		uint32_t len = MIN(CAP_LINE_BYTES, total - off);
		uint16_t sum = 0;

		for (uint32_t i = 0; i < len; i++) {
			uint8_t b = cap_buf[(cap.start * fbytes + off + i) % ring];

			sum += b;
			line[2 * i] = hex[b >> 4];
			line[2 * i + 1] = hex[b & 0xF];
		}
		line[2 * len] = '\0';
		shell_print(sh, "CAP D %06x %s %04x", off, line, sum);
		lines++;
	}
	shell_print(sh, "CAP END lines=%u bytes=%u", lines, total);
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(sub_cap,
	SHELL_CMD_ARG(rms, NULL, "rms [ms]: AC-Effektivwert je Kanal in A (unkalibriert)",
		      cmd_rms, 1, 1),
	SHELL_CMD_ARG(run, NULL,
		      "run <ms> [maske] [mA] [vor_ms] [timeout_s]: Mitschnitt, mA > 0 = Auslösung",
		      cmd_run, 2, 4),
	SHELL_CMD_ARG(out, NULL, "out: Mitschnitt als Hex-Zeilen (tools/capture/capture.py)",
		      cmd_out, 1, 0),
	SHELL_CMD_ARG(info, NULL, "info: Kopfzeile des letzten Mitschnitts", cmd_info, 1, 0),
	SHELL_SUBCMD_SET_END
);
SHELL_SUBCMD_ADD((bu), cap, &sub_cap, "Effektivwert und Mitschnitt mit SCT", NULL, 1, 0);
