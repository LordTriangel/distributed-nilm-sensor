/*
 * Gemeinsame Deklarationen der Bring-Up-Firmware.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef BU_H
#define BU_H

#include <stdbool.h>
#include <stdint.h>
#include <zephyr/drivers/gpio.h>

/* --- bu_pins.c --- */
extern const struct gpio_dt_spec bu_clk_en;  /* P3.01 MCU_CLK_EN -> R16 -> X1 OE */
extern const struct gpio_dt_spec bu_sync;    /* P3.05 ADC_SYNC_RST_N (aktiv low) */
extern const struct gpio_dt_spec bu_cs;      /* P3.06 ADC_CS_N (aktiv low) */
extern const struct gpio_dt_spec bu_drdy;    /* P3.07 ADC_DRDY_N (aktiv low) */
extern const struct gpio_dt_spec bu_eh_on;   /* P3.00 EH_ON_3V3 */
/**
 * @brief Alle Signale der Tabelle konfigurieren und in den Grundzustand bringen.
 *
 * X1 an, SYNC/RESET high, CS high, LEDs aus. Einmal beim Start.
 *
 * @return 0, -ENODEV, wenn ein GPIO-Port fehlt, -EIO bei einem Fehler der Konfiguration
 */
int bu_pins_init(void);
/**
 * @brief Physikalischen Pegel eines Pins setzen; macht ihn zum Ausgang mit Eingangspuffer.
 *
 * @param[in] s Pin; GPIO_ACTIVE_LOW im Devicetree bleibt ohne Wirkung
 * @param[in] level 0 = 0 V, 1 = 3,3 V
 * @return 0 oder negativer Fehler des GPIO-Treibers
 */
int bu_pin_set_raw(const struct gpio_dt_spec *s, int level);
/**
 * @brief Physikalischen Pegel eines Signals aus der Tabelle lesen.
 *
 * @param[in] name Signalname wie in `bu pins`, z. B. "btn_ok"
 * @return 0 oder 1; negativ, wenn das Signal unbekannt ist
 */
int bu_pin_get_by_name(const char *name);
/**
 * @brief OLED-Versorgung über den regulator-fixed an P3.04 schalten.
 *
 * @param[in] on true = an
 * @return 0 (auch ohne Änderung), -ENODEV oder Fehler des Reglertreibers
 */
int bu_oled_power(bool on);

/* --- bu_selftest.c --- */
/**
 * @brief OLED an I2C-Adresse 0x3C ansprechen; schaltet dabei das Display aus.
 *
 * Vorher bu_oled_power(true) und etwa 50 ms warten.
 *
 * @return 0 bei Quittung, -ENODEV ohne I2C-Treiber, sonst Fehler des Transfers
 */
int bu_oled_probe(void);

/* --- bu_drdy.c --- */
/**
 * @brief DRDY als Eingang mit Interrupt auf die fallende Flanke einrichten. Einmal beim Start.
 *
 * @return 0 oder negativer Fehler des GPIO-Treibers
 */
int bu_drdy_init(void);
/**
 * @brief DRDY-Flanken zählen und die mittlere Periode messen. Schläft für die Messdauer.
 *
 * @param[in] ms Messdauer in ms
 * @param[out] period_ns mittlere Periode in ns; 0 bei weniger als 2 Flanken; NULL erlaubt
 * @return Anzahl der fallenden Flanken
 */
uint32_t bu_drdy_count(uint32_t ms, uint32_t *period_ns);
/**
 * @brief Auf die nächste fallende DRDY-Flanke warten.
 *
 * Eine bereits gemeldete Flanke beendet das Warten sofort; bu_drdy_flush() verwirft sie.
 *
 * @param[in] timeout_ms höchste Wartezeit in ms
 * @return 0 oder -EAGAIN nach Ablauf der Zeit
 */
int bu_drdy_wait(uint32_t timeout_ms);
/**
 * @brief Ausstehende DRDY-Meldung verwerfen.
 */
void bu_drdy_flush(void);
/**
 * @brief Gesamtzahl der DRDY-Flanken lesen.
 *
 * @return Flanken seit dem Start
 */
uint32_t bu_drdy_total(void);

/* --- bu_ads.c --- */
/**
 * @brief SPI zum ADC vorbereiten (SCLK aus Kconfig). Greift nicht auf den ADC zu.
 *
 * @return 0 oder -ENODEV
 */
int bu_ads_init(void);
/**
 * @brief Einen Rahmen senden und gleichzeitig empfangen.
 *
 * Der empfangene Rahmen enthält die Antwort auf den vorigen Befehl (SBAS950B 8.5.1.7). Der Bus ist
 * nur für diesen einen Rahmen gesperrt.
 *
 * @param[in] cmd Befehlswort, ADS_CMD_* oder ads_cmd_rreg() / ads_cmd_wreg()
 * @param[in] data Datenworte für WREG; NULL erlaubt, wenn n = 0
 * @param[in] n Anzahl der Datenworte
 * @param[out] rx empfangener Rahmen, ADS_FRAME_BYTES Byte; NULL = verwerfen
 * @return 0 oder negativer Fehler des SPI-Treibers
 */
int bu_ads_frame(uint16_t cmd, const uint16_t *data, unsigned int n, uint8_t *rx);
/**
 * @brief Ein Register lesen: RREG, dann NULL, denn die Antwort kommt im nächsten Rahmen.
 *
 * Das Ausgangs-CRC wird nicht geprüft.
 *
 * @param[in] addr Registeradresse, ADS_REG_*
 * @param[out] val Registerinhalt; bei einem Fehler unverändert
 * @return 0 oder negativer Fehler des SPI-Treibers
 */
int bu_ads_rreg(uint8_t addr, uint16_t *val);
/**
 * @brief Ein Register schreiben und die Quittung prüfen.
 *
 * @param[in] addr Registeradresse, ADS_REG_*
 * @param[in] val neuer Inhalt
 * @return 0, -EIO bei falscher Quittung, sonst Fehler des SPI-Treibers
 */
int bu_ads_wreg(uint8_t addr, uint16_t val);
/**
 * @brief STATUS-Register lesen; es ist die Antwort auf NULL (SBAS950B 8.6).
 *
 * @param[out] status Inhalt; bei einem Fehler unverändert
 * @return 0 oder negativer Fehler des SPI-Treibers
 */
int bu_ads_status(uint16_t *status);
/**
 * @brief ADC über SYNC/RESET zurücksetzen. Alle Register stehen danach auf dem Reset-Wert.
 *
 * Der Pin muss mindestens 2048 t_CLKIN low sein (SBAS950B 6.6, 8.4.1.2), bei 4 MHz 512 us. Gewählt
 * 2 ms. Danach t_REGACQ = 5 us warten. Ohne Takt an CLKIN wirkt der Reset nicht.
 *
 * @return 0 oder ein Fehler des GPIO-Treibers; ob der Reset gewirkt hat, zeigt STATUS
 */
int bu_ads_pin_reset(void);
/**
 * @brief Startsequenz des ADC (Plan, Abschnitt 5; `bu ads init`).
 *
 * MODE mit RESET = 0, CLOCK = BU_ADS_CLOCK (alle Kanäle, XTAL_DIS, OSR und Leistungsmodus aus
 * Kconfig); zurücklesen; kurzer SYNC-Puls; drei Rahmen verwerfen (der FIFO hält zwei Werte,
 * SBAS950B 8.5.1.9.1).
 *
 * @return 0, -EIO bei falscher Quittung oder falschem Rücklesen, sonst Fehler des SPI-Treibers
 */
int bu_ads_configure(void);

/* Ergebnis von bu_ads_collect(); Kanalwerte in LSB, ohne Rahmen mit CRC-Fehler */
struct bu_ads_stats {
	uint32_t frames;     /* gelesene Rahmen, auch die mit CRC-Fehler */
	uint32_t crc_errors;
	uint32_t drdy_edges; /* mehr als frames = verpasste Rahmen */
	double mean[8];
	double rms[8];  /* Effektivwert um den Mittelwert (Rauschen), LSB */
	int32_t min[8];
	int32_t max[8];
};
/**
 * @brief Bei jeder DRDY-Flanke einen Rahmen lesen und Statistik je Kanal bilden.
 *
 * Endet vorzeitig, wenn DRDY länger als 10 ms ausbleibt oder ein SPI-Transfer scheitert. Vorher
 * bu_ads_configure() aufrufen.
 *
 * @param[in] ms Messdauer in ms
 * @param[out] st Statistik; ohne gültigen Rahmen sind min und max nicht brauchbar
 * @return 0, sobald mindestens ein Rahmen gelesen wurde, sonst -ETIMEDOUT
 */
int bu_ads_collect(uint32_t ms, struct bu_ads_stats *st);

/* --- bu_clkout.c --- */
/**
 * @brief Prüfen, ob der Ersatztakt im Devicetree vorhanden und der PWM-Treiber bereit ist.
 *
 * @return true, wenn bu_clkout_set() möglich ist
 */
bool bu_clkout_available(void);
/**
 * @brief Prüfen, ob der Ersatztakt läuft. Davon hängt die Soll-Periode von DRDY ab.
 *
 * @return true, wenn eingeschaltet
 */
bool bu_clkout_active(void);
/**
 * @brief Ersatztakt an P1.00 ein- oder ausschalten.
 *
 * Schaltet X1 nicht ab: Der Draht TP20 -> TP15 darf nur ohne bestückten X1 stecken.
 *
 * @param[in] on true = an
 * @return 0, -ENODEV, -ENOTSUP ohne Eintrag im Devicetree, sonst Fehler des PWM-Treibers
 */
int bu_clkout_set(bool on);

/* --- bu_power.c --- */
/**
 * @brief Akkuwerte und Ladestatus vom nPM1300 lesen.
 *
 * @param[out] vbat_mv Akkuspannung in mV
 * @param[out] ibat_ua Akkustrom in uA, Vorzeichen wie vom Sensortreiber
 * @param[out] temp_dc Temperatur in 0,1 °C (Festwiderstand statt NTC, also ohne Aussage)
 * @param[out] status Ladestatus, Registerwert des nPM1300
 * @return 0, -ENODEV oder Fehler des Sensortreibers
 */
int bu_power_read(int32_t *vbat_mv, int32_t *ibat_ua, int32_t *temp_dc, int32_t *status);

/*
 * CLOCK-Register aus Kconfig: alle Kanäle, XTAL_DIS (CLKIN von X1), OSR, PWR.
 * OSR-Kode = log2(OSR / 128), also 1024 -> 3 (wie ADS_CLOCK_OSR_1024).
 * Standard (OSR 1024, HR) ergibt 0xFF8E wie bisher.
 */
#define BU_OSR_CODE (__builtin_ctz(CONFIG_BRINGUP_ADC_OSR) - 7)
#define BU_ADS_CLOCK ((uint16_t)(ADS_CLOCK_CH_ALL | ADS_CLOCK_XTAL_DIS | \
		      (BU_OSR_CODE << ADS_CLOCK_OSR_POS) | CONFIG_BRINGUP_ADC_PWR))

/* OSR nach einem Reset: CLOCK = 0xFF0E [belegt, SBAS950B 8.6] */
#define BU_OSR_RESET 1024u

/**
 * @brief DRDY-Periode bei einer bestimmten OSR ausrechnen: 2 * OSR / f_CLKIN.
 *
 * f_CLKIN ist der gerade aktive Takt (X1 oder Ersatztakt).
 *
 * @param[in] osr Überabtastung; BU_OSR_RESET für den Zustand nach einem Reset
 * @return Periode in ns
 */
uint32_t bu_drdy_ns(uint32_t osr);
/**
 * @brief Erwartete DRDY-Periode nach bu_ads_configure(), mit der OSR aus Kconfig.
 *
 * Nach einem Reset gilt stattdessen bu_drdy_ns(BU_OSR_RESET). Mit 8,192 MHz ist das dasselbe, mit
 * 4,096 MHz (OSR 512) die doppelte Periode.
 *
 * @return Periode in ns
 */
uint32_t bu_expected_drdy_ns(void);

#endif /* BU_H */
