/*
 * "bu all": automatische Prüfungen A1-A12 (Plan, Abschnitt 4).
 * Jede Prüfung meldet PASS, FAIL, SKIP oder INFO mit Messwert.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdlib.h>
#include <zephyr/kernel.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/shell/shell.h>

#include "ads131m08_ll.h"
#include "bu.h"

/* Ergebnis einer Prüfung; zugleich Index in res_txt und tally.n */
enum res { PASS, FAIL, SKIP, INFO };
static const char *const res_txt[] = { "PASS", "FAIL", "SKIP", "INFO" };

static const struct device *const i2c = DEVICE_DT_GET(DT_NODELABEL(i2c22));

/* Anzahl der Prüfungen je Ergebnis */
struct tally {
	int n[4]; /* Index enum res */
};

/**
 * @brief Ergebniszeile einer Prüfung ausgeben und mitzählen.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in,out] t Zähler je Ergebnis
 * @param[in] id Nummer der Prüfung, z. B. "A3"
 * @param[in] r Ergebnis
 * @param[in] what was geprüft wurde
 * @param[in] detail Messwert oder Grund
 */
static void report(const struct shell *sh, struct tally *t, const char *id, enum res r,
		   const char *what, const char *detail)
{
	t->n[r]++;
	shell_print(sh, "%-4s %-4s %-44s %s", id, res_txt[r], what, detail);
}

/**
 * @brief Gemessene Periode gegen den Sollwert prüfen, ±1 %.
 *
 * @param[in] meas gemessen in ns
 * @param[in] soll Sollwert in ns
 * @return true, wenn innerhalb der Toleranz
 */
static bool period_ok(uint32_t meas, uint32_t soll)
{
	uint32_t tol = soll / 100; /* ±1 % */

	return meas + tol >= soll && meas <= soll + tol;
}

/**
 * @brief Auf einen Tastendruck warten (Abfrage alle 10 ms).
 *
 * @param[in] name Signalname, "btn_next" oder "btn_ok"
 * @param[in] ms höchste Wartezeit in ms
 * @return true, wenn gedrückt
 */
static bool wait_button(const char *name, uint32_t ms)
{
	int64_t end = k_uptime_get() + ms;

	while (k_uptime_get() < end) {
		if (bu_pin_get_by_name(name) == 0) { /* Taster aktiv low */
			return true;
		}
		k_msleep(10);
	}
	return false;
}

/*
 * Schreibt Steuerbyte 0x00 (Kommando folgt) und 0xAE (Display aus, ohnehin der
 * Zustand nach Power-on). Ein Lesezugriff wäre unsauber: Der SSD1306 kann im
 * I2C-Modus nicht gelesen werden [prüfen, SSD1306-Datenblatt Abschnitt 8.1.5].
 * Der nRF-TWIM meldet einen Fehler, wenn die Adresse nicht quittiert wird.
 */
int bu_oled_probe(void)
{
	static const uint8_t display_off[] = { 0x00, 0xAE };

	if (!device_is_ready(i2c)) {
		return -ENODEV;
	}
	return i2c_write(i2c, display_off, sizeof(display_off), 0x3C);
}

/**
 * @brief `bu all [i]`: Prüfungen A1 bis A12 nacheinander ausführen (Plan, Abschnitt 4).
 *
 * Spätere Prüfungen bauen auf früheren auf: clk (A2) und spi (A6) entscheiden, was SKIP wird. Bis
 * A4 läuft der ADC mit den Reset-Werten, also OSR 1024; erst A8 konfiguriert ihn
 * (bu_ads_configure) und damit die OSR aus Kconfig.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente mit Kommando
 * @param[in] argv ein beliebiges Argument (üblich "i") schaltet die Taster-Prüfung A11 ein
 * @return 0 oder -EIO, wenn mindestens eine Prüfung FAIL ergab
 */
static int cmd_all(const struct shell *sh, size_t argc, char **argv)
{
	struct tally t = { 0 };
	char d[80];
	bool clk = false;
	bool spi = false;
	uint32_t period;
	uint32_t n;
	uint16_t v;

	ARG_UNUSED(argv);
	bool interactive = (argc > 1);

	shell_print(sh, "Bring-Up-Prüfung, Takt: %s",
		    bu_clkout_active() ? "Ersatztakt P1.00" : "X1");
	shell_print(sh, "Nr   Erg. Prüfung                                      Messwert");

	/* A1 nPM1300 / BAT+ */
	{
		int32_t mv, ua, dc, st;
		int err = bu_power_read(&mv, &ua, &dc, &st);

		if (err) {
			snprintk(d, sizeof(d), "Fehler %d", err);
			report(sh, &t, "A1", FAIL, "nPM1300 antwortet, VBAT plausibel", d);
		} else {
			snprintk(d, sizeof(d), "VBAT %d mV", mv);
			report(sh, &t, "A1", (mv >= 3000 && mv <= 4300) ? PASS : FAIL,
			       "nPM1300 antwortet, VBAT 3,0-4,3 V", d);
		}
	}

	/*
	 * A2/A3 DRDY. Vorher Reset: Nach 'bu ads init' oder einem früheren 'bu all' liefe der ADC
	 * mit der OSR aus Kconfig, und der Sollwert für den Reset-Zustand passte nicht.
	 */
	const uint32_t soll = bu_drdy_ns(BU_OSR_RESET);

	(void)bu_ads_pin_reset();
	n = bu_drdy_count(50, &period);
	snprintk(d, sizeof(d), "%u Flanken / 50 ms", n);
	clk = n > 50; /* 50 ms: 200 bei 250 us, 100 bei 500 us, 97 bei 512 us */
	report(sh, &t, "A2", clk ? PASS : FAIL, "DRDY pulst (D18, Takt, AVDD/DVDD)", d);
	if (clk) {
		snprintk(d, sizeof(d), "%u ns, Soll %u ns", period, soll);
		report(sh, &t, "A3", period_ok(period, soll) ? PASS : FAIL,
		       "DRDY-Periode +-1 % (OSR 1024 nach Reset)", d);
	} else {
		report(sh, &t, "A3", SKIP, "DRDY-Periode", "kein Takt");
	}

	/* A6 ID (auch ohne Takt versuchen; ob SPI ohne CLKIN antwortet: [prüfen]) */
	if (bu_ads_rreg(ADS_REG_ID, &v) == 0) {
		snprintk(d, sizeof(d), "ID 0x%04x", v);
		spi = ((v & 0xFF00u) == 0x2800u);
		report(sh, &t, "A6", spi ? PASS : (clk ? FAIL : INFO),
		       "ID lesen (CS D17, SCLK D8, MISO D9, MOSI D10)", d);
	} else {
		report(sh, &t, "A6", FAIL, "ID lesen", "SPI-Fehler");
	}

	/* A7 Register schreiben/lesen */
	if (spi) {
		int err = bu_ads_wreg(ADS_REG_GAIN1, 0x1234);

		err |= bu_ads_rreg(ADS_REG_GAIN1, &v);
		snprintk(d, sizeof(d), "GAIN1 0x%04x, Soll 0x1234", v);
		report(sh, &t, "A7", (!err && v == 0x1234) ? PASS : FAIL,
		       "Register schreiben und zurücklesen", d);
		(void)bu_ads_wreg(ADS_REG_GAIN1, ADS_RESET_GAIN1);
	} else {
		report(sh, &t, "A7", SKIP, "Register schreiben und zurücklesen", "ID falsch");
	}

	/* A5 SYNC/RESET: RESET-Bit löschen, Pin-Reset, Bit muss wieder stehen */
	if (spi && clk) {
		uint16_t s1 = 0, s2 = 0;

		(void)bu_ads_wreg(ADS_REG_MODE, ADS_MODE_BRINGUP);
		(void)bu_ads_status(&s1);
		(void)bu_ads_pin_reset();
		(void)bu_ads_status(&s2);
		snprintk(d, sizeof(d), "STATUS 0x%04x -> 0x%04x", s1, s2);
		report(sh, &t, "A5", (!(s1 & ADS_STATUS_RESET) && (s2 & ADS_STATUS_RESET)) ? PASS
											     : FAIL,
		       "SYNC/RESET (D16) setzt den ADC zurück", d);
	} else {
		report(sh, &t, "A5", SKIP, "SYNC/RESET (D16)", "kein Takt oder SPI");
	}

	/* A4 clk_en: nur mit X1 */
	if (clk && !bu_clkout_active()) {
		/* Flanken in 10 ms: 40 bei 8,192 MHz, 20 bei 4,096 MHz; die Hälfte genügt */
		const uint32_t want = 10000000u / soll;
		uint32_t off, on;

		bu_pin_set_raw(&bu_clk_en, 0);
		k_msleep(2);
		off = bu_drdy_count(10, NULL);
		bu_pin_set_raw(&bu_clk_en, 1);
		k_msleep(10); /* Anlauf X1 <= 5 ms [belegt, ECS-2520MV-Datenblatt] */
		on = bu_drdy_count(10, NULL);
		snprintk(d, sizeof(d), "aus: %u, an: %u Flanken / 10 ms, Soll %u", off, on,
			 want);
		report(sh, &t, "A4", (off == 0 && on > want / 2u) ? PASS : FAIL,
		       "clk_en (D12) schaltet X1", d);
	} else {
		report(sh, &t, "A4", SKIP, "clk_en (D12) schaltet X1",
		       bu_clkout_active() ? "Ersatztakt aktiv" : "kein Takt");
	}

	/* A8/A9 Datenstrom */
	if (!spi || !clk) {
		report(sh, &t, "A8", SKIP, "Ausgangs-CRC", "kein Takt oder SPI");
		report(sh, &t, "A9", SKIP, "Rauschen je Kanal", "kein Takt oder SPI");
	} else if (bu_ads_configure() != 0) {
		report(sh, &t, "A8", FAIL, "Startsequenz (MODE, CLOCK)", "Quittung oder Wert falsch");
		report(sh, &t, "A9", SKIP, "Rauschen je Kanal", "ADC nicht konfiguriert");
	} else {
		const uint32_t want = 500000000u / bu_expected_drdy_ns();
		struct bu_ads_stats st;

		(void)bu_ads_collect(500, &st);

		const uint32_t good = st.frames - st.crc_errors;
		const int32_t missed = (int32_t)(st.drdy_edges - st.frames);

		/*
		 * bu_ads_collect() bricht beim ersten Fehler ab, deshalb die Zahl der Rahmen
		 * prüfen, ±1 % wie A3. Eine Flanke darf nach dem letzten Rahmen noch gekommen sein.
		 */
		snprintk(d, sizeof(d), "%u Rahmen (Soll %u), %u CRC-Fehler, %d verpasst", st.frames,
			 want, st.crc_errors, missed);
		report(sh, &t, "A8", (st.frames >= want - want / 100u && st.crc_errors == 0 &&
				      missed <= 1) ? PASS : FAIL,
		       "Datenstrom und Ausgangs-CRC über 500 ms", d);
		/* mit wenigen Rahmen sagen Mittel und Rauschen nichts, 0 LSB sähe sogar gut aus */
		if (good < want / 2u) {
			snprintk(d, sizeof(d), "nur %u gültige Rahmen", good);
			report(sh, &t, "A9", SKIP, "Rauschen je Kanal", d);
		}
		for (int k = 0; k < 8 && good >= want / 2u; k++) {
			char id[6];
			/*
			 * [Schätzung] Grenzen ohne Global-Chop (HR, OSR 1024):
			 * - Rauschen laut Datenblatt ~37 LSB eff. (< 200 LSB fängt offene Eingänge)
			 * - DC-Offset: am 19.12.2026 von ±2000 auf ±10000 LSB (~±1,43 mV, 0,12 % FS)
			 *   angepasst, nachdem Einheit 01 CH3 ohne Global-Chop +2267 LSB (+324 uV)
			 *   und mit Global-Chop +44 LSB (+6,3 uV) zeigte [belegt, einheit-01-protokoll.md].
			 */
			bool ok = st.rms[k] < 200.0 && st.mean[k] > -10000.0 && st.mean[k] < 10000.0;

			snprintk(id, sizeof(id), "A9.%d", k);
			snprintk(d, sizeof(d), "Mittel %.0f, Rauschen %.1f LSB", st.mean[k],
				 st.rms[k]);
			report(sh, &t, id, ok ? PASS : FAIL, "Kanal ohne SCT: Offset, Rauschen", d);
		}
	}

	/* A10 EH_ON */
	snprintk(d, sizeof(d), "Pegel %d", gpio_pin_get_raw(bu_eh_on.port, bu_eh_on.pin));
	report(sh, &t, "A10", INFO, "EH_ON (D11), ohne Harvest 0 erwartet", d);

	/* A11 Taster, nur interaktiv (bu all i) */
	if (interactive) {
		shell_print(sh, "     SW1 (NEXT) drücken ...");
		report(sh, &t, "A11", wait_button("btn_next", 10000) ? PASS : FAIL,
		       "Taster SW1 (D6)", "");
		shell_print(sh, "     SW2 (OK) drücken ...");
		report(sh, &t, "A11", wait_button("btn_ok", 10000) ? PASS : FAIL,
		       "Taster SW2 (D7)", "");
	} else {
		report(sh, &t, "A11", SKIP, "Taster", "nur mit 'bu all i'");
	}

	/* A12 OLED: braucht U5 und gestecktes Modul */
	if (bu_oled_power(true) == 0) {
		k_msleep(100);
		int err = bu_oled_probe();

		snprintk(d, sizeof(d), "I2C 0x3C: %s", err ? "keine Antwort" : "ACK");
		report(sh, &t, "A12", err ? INFO : PASS, "OLED_EN (D15), U5, OLED", d);
		(void)bu_oled_power(false);
	} else {
		report(sh, &t, "A12", SKIP, "OLED", "Regler nicht bereit");
	}

	shell_print(sh, "Summe: %d PASS, %d FAIL, %d SKIP, %d INFO", t.n[PASS], t.n[FAIL],
		    t.n[SKIP], t.n[INFO]);
	return t.n[FAIL] ? -EIO : 0;
}
SHELL_SUBCMD_ADD((bu), all, NULL, "bu all [i]: alle Prüfungen (i = mit Tastern)", cmd_all, 1, 1);

/**
 * @brief `bu oled`: OLED versorgen und an 0x3C abfragen; die Versorgung bleibt an.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc unbenutzt
 * @param[in] argv unbenutzt
 * @return immer 0, das Ergebnis steht in der Ausgabe
 */
static int cmd_oled(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	int err = bu_oled_power(true);

	k_msleep(100);
	err = err ? err : bu_oled_probe();
	shell_print(sh, "OLED an 0x3C: %s (%d). OLED_EN bleibt an, aus mit 'bu set oled_en 0'",
		    err ? "keine Antwort" : "ACK", err);
	return 0;
}
SHELL_SUBCMD_ADD((bu), oled, NULL, "OLED versorgen und an 0x3C abfragen", cmd_oled, 1, 0);
