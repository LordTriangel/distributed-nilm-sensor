/*
 * Modul adc: ADS131M08 starten, prüfen, konfigurieren (Softwareplan 4.3).
 * Ohne eigenen Thread; alle Aufrufe sind synchron und warten höchstens
 * begrenzt (DRDY-Timeout = 3 Blockdauern), blockieren also nie dauerhaft.
 * Nicht threadsicher: der Aufrufer (acq bzw. acqtest) serialisiert. Shell
 * und pwr greifen nur zwischen acq_pause() und acq_resume() zu.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_ADC_H
#define NILM_ADC_H

#include <stdbool.h>
#include <stdint.h>

#include "ads131m08_ll.h"
#include "adc_bus.h"

/** Ergebnis von adc_probe(). */
enum adc_probe_result {
	ADC_PROBE_OK = 0,  /**< DRDY kommt, ID stimmt */
	ADC_PROBE_NO_DRDY, /**< kein DRDY: Analogteil unversorgt oder X1 fehlt (ANALOG_AUS) */
	ADC_PROBE_BAD_ID,  /**< DRDY da, aber ID falsch oder Antwort ohne gültiges CRC */
	ADC_PROBE_BUS_ERR, /**< SPI-Transfer fehlgeschlagen */
};

/** Gewünschte Einstellung des ADC für adc_start(); Startwerte: adc_config_default(). */
struct adc_config {
	uint8_t ch_mask;             /**< CLOCK.CHn_EN, Bit k = Kanal k, nicht 0 */
	uint8_t gain[ADS_CHANNELS];  /**< PGA 1, 2, 4 ... 128 */
	int32_t ocal[ADS_CHANNELS];  /**< OCAL, 24 bit vorzeichenbehaftet (vorerst 0, Plan 4.3) */
	uint32_t gcal[ADS_CHANNELS]; /**< GCAL, ADS_GCAL_UNITY = 1 */
	bool reg_crc;                /**< MODE.REG_CRC_EN */
	bool rx_crc;                 /**< MODE.RX_CRC_EN (Pflicht bei CS dauerhaft low, B-CS2) */
};

/** Zustand des ADC nach dem letzten adc_start(). */
struct adc_dev {
	const struct adc_bus *bus; /**< Busschicht aus adc_init() */
	bool rx_crc;         /**< Eingangs-CRC aktiv: jeder gesendete Rahmen trägt ein CRC-Wort */
	uint8_t ch_mask;     /**< freigegebene Kanäle, Bit k = Kanal k */
	uint8_t gain[ADS_CHANNELS]; /**< PGA-Verstärkung je Kanal, 1 bis 128 */
	uint16_t id;         /**< gelesenes Register ID */
	uint16_t mode;       /**< geschriebener Wert von MODE */
	uint16_t clock;      /**< geschriebener Wert von CLOCK */
	bool reg_crc;        /**< MODE.REG_CRC_EN aktiv */
	uint16_t regmap_crc; /**< REGMAP_CRC nach der letzten Registeränderung (nur mit reg_crc) */
	uint32_t drdy_period_ns; /**< beim Start gemessene DRDY-Periode (0 = nicht gemessen) */
};

/** Art der Offset-Messung. */
enum adc_offset_mode {
	ADC_OFFSET_MUX_SHORT,   /**< CHn_CFG.MUX = Eingänge kurzgeschlossen [prüfen] */
	ADC_OFFSET_GLOBAL_CHOP, /**< CFG.GC_EN = 1, Eingänge normal (nur Diagnose) */
	ADC_OFFSET_INPUT,       /**< Eingänge normal, ohne Global-Chop (Vergleich) */
};

/** Ergebnis von adc_offset_measure(). */
struct adc_offset {
	float mean[ADS_CHANNELS];  /**< Mittelwert je Kanal in LSB */
	float noise[ADS_CHANNELS]; /**< Standardabweichung, LSB eff. */
	uint32_t frames;           /**< gültige Rahmen */
	uint32_t crc_errors;       /**< Rahmen mit falschem CRC, nicht im Ergebnis */
};

/**
 * @brief Standardkonfiguration füllen.
 *
 * Alle Kanäle an, Gain 1, OCAL 0, GCAL 1, REG_CRC laut CONFIG_NILM_ADC_REG_CRC, RX_CRC aus.
 *
 * @param[out] cfg Konfiguration für adc_start()
 */
void adc_config_default(struct adc_config *cfg);

/**
 * @brief ADC-Zustand anlegen und mit der Busschicht verbinden. Greift nicht auf den ADC zu.
 *
 * @param[out] dev Zustand des ADC
 * @param[in] bus Busschicht; muss so lange gültig bleiben wie dev
 */
void adc_init(struct adc_dev *dev, const struct adc_bus *bus);

/**
 * @brief Prüfen, ob der ADC da ist: X1 an, auf DRDY warten, ID lesen.
 *
 * Wartet höchstens 3 Blockdauern auf DRDY. X1 bleibt danach an; adc_clock_off() schaltet ihn ab
 * (Prüfung auf Rückkehr in ANALOG_AUS).
 *
 * @param[in,out] dev Zustand des ADC
 * @param[out] id gelesene ID; NULL erlaubt
 * @return ADC_PROBE_OK oder der Grund, warum nicht
 */
enum adc_probe_result adc_probe(struct adc_dev *dev, uint16_t *id);

/**
 * @brief Taktgeber X1 des ADC abschalten.
 *
 * @param[in,out] dev Zustand des ADC
 */
void adc_clock_off(struct adc_dev *dev);

/**
 * @brief ADC vollständig starten und konfigurieren (Plan 4.3, Schritte 1 bis 7).
 *
 * X1 an, Reset über SYNC/RESET, RESET-Bit prüfen, ID, MODE (RESET = 0, CRC-Bits), CLOCK (XTAL_DIS =
 * 1), GAIN, OCAL/GCAL, Rücklesen, REGMAP_CRC lesen, DRDY-Periode gegen den Sollwert aus der
 * Build-Konfiguration prüfen, SYNC-Puls, Rahmen verwerfen. X1 bleibt in jedem Fall an; bei -ENODEV
 * schaltet der Aufrufer ihn ab.
 *
 * @param[in,out] dev Zustand des ADC
 * @param[in] cfg gewünschte Konfiguration
 * @retval 0 ADC läuft und liefert Rahmen
 * @retval -EINVAL Konfiguration ungültig
 * @retval -ENODEV kein DRDY: Analogteil unversorgt oder X1 fehlt
 * @retval -EIO falsche ID, RESET-Bit fehlt, Quittung oder Rücklesen falsch
 * @retval -EBADMSG Antwort mit falschem CRC
 * @retval -ERANGE DRDY-Periode weicht mehr als ADC_DRDY_TOL_PPM ab: falscher Oszillator bestückt
 * @retval andere negativer Fehler der Busschicht
 */
int adc_start(struct adc_dev *dev, const struct adc_config *cfg);

/**
 * @brief DRDY-Periode gegen die Zeitquelle des Busses messen (Plan 4.3).
 *
 * Liest keine Rahmen; danach muss adc_resync() folgen.
 *
 * @param[in,out] dev Zustand des ADC
 * @param[in] n_frames Messdauer in DRDY-Perioden, mindestens 1
 * @param[out] period_ns gemessene Periode in ns
 * @retval 0 gemessen
 * @retval -EINVAL n_frames ist 0
 * @retval -ENODEV kein DRDY
 * @retval -ENOTSUP Bus ohne Zeitquelle
 * @retval -EIO keine Flanke gezählt oder Zeit nicht fortgeschritten
 */
int adc_drdy_period_measure(struct adc_dev *dev, uint32_t n_frames, uint32_t *period_ns);

/**
 * @brief REGMAP_CRC neu lesen, nachdem Register geändert wurden.
 *
 * Nur mit REG_CRC_EN wirksam. Laut Plan setzt der ADC sonst STATUS.REG_MAP in jedem Rahmen [prüfen,
 * SBAS950B 8.3.12: Bit löscht beim Lesen von REGMAP_CRC].
 *
 * @param[in,out] dev Zustand des ADC
 * @return 0 (auch ohne REG_CRC_EN) oder ein Fehler wie bei adc_rreg()
 */
int adc_regmap_refresh(struct adc_dev *dev);

/**
 * @brief Ein Register lesen.
 *
 * @param[in,out] dev Zustand des ADC
 * @param[in] addr Registeradresse, ADS_REG_*
 * @param[out] val Registerinhalt
 * @return 0, -EBADMSG bei falschem CRC der Antwort, sonst Fehler der Busschicht
 */
int adc_rreg(struct adc_dev *dev, uint8_t addr, uint16_t *val);

/**
 * @brief Ein Register schreiben und die Quittung prüfen.
 *
 * @param[in,out] dev Zustand des ADC
 * @param[in] addr Registeradresse, ADS_REG_*
 * @param[in] val neuer Inhalt
 * @return 0, -EIO bei falscher Quittung, -EBADMSG bei falschem CRC, sonst Fehler der Busschicht
 */
int adc_wreg(struct adc_dev *dev, uint8_t addr, uint16_t val);

/**
 * @brief Einen Rahmen mit Messwerten lesen (NULL-Befehl; Messbetrieb, Stufe A).
 *
 * @param[in,out] dev Zustand des ADC
 * @param[out] rx Rahmen, wie er vom ADC kommt; prüfen mit ads_frame_check()
 * @return 0 oder Fehler der Busschicht
 */
int adc_frame_read(struct adc_dev *dev, uint8_t rx[ADS_FRAME_BYTES]);

/**
 * @brief NULL-Rahmen bauen, wie der ADC ihn im aktuellen Modus erwartet.
 *
 * Mit Eingangs-CRC, falls es aktiv ist. Für die Hardware-Kette (TXD-Puffer).
 *
 * @param[in] dev Zustand des ADC
 * @param[out] tx Sende-Rahmen
 */
void adc_null_frame(const struct adc_dev *dev, uint8_t tx[ADS_FRAME_BYTES]);

/**
 * @brief ADC neu synchronisieren: kurzer SYNC-Puls, dann ADC_SETTLE_FRAMES Rahmen verwerfen.
 *
 * Nötig nach jeder Pause oder Umschaltung.
 *
 * @param[in,out] dev Zustand des ADC
 * @return 0, -ENODEV ohne DRDY, sonst Fehler der Busschicht
 */
int adc_resync(struct adc_dev *dev);

/**
 * @brief ADC in den Stromsparmodus STANDBY schicken (AKKU_LEER, LAGER; Plan 4.9).
 *
 * Prüft die Quittung im nächsten Rahmen (= Befehlswort [prüfen, SBAS950B Tabelle der Befehle]).
 * Vorher die Erfassung stoppen. X1 schaltet der Aufrufer mit adc_clock_off().
 *
 * @param[in,out] dev Zustand des ADC
 * @return 0, -EIO bei falscher Quittung, -EBADMSG bei falschem CRC, sonst Fehler der Busschicht
 */
int adc_standby(struct adc_dev *dev);

/**
 * @brief ADC aus STANDBY zurückholen.
 *
 * X1 muss laufen. Danach mit adc_resync() oder acq_start() neu aufsetzen.
 *
 * @param[in,out] dev Zustand des ADC
 * @return wie adc_standby()
 */
int adc_wakeup(struct adc_dev *dev);

/**
 * @brief Global-Chop (CFG.GC_EN) schalten, mit Resync. Nur zur Diagnose (Plan 4.3).
 *
 * @param[in,out] dev Zustand des ADC
 * @param[in] on true = an, false = aus
 * @return 0 oder ein negativer Fehler
 */
int adc_gc_set(struct adc_dev *dev, bool on);

/**
 * @brief Offset und Rauschen je freigegebenem Kanal messen.
 *
 * Stellt den vorigen Zustand des ADC in jedem Fall wieder her. Die Erfassung muss angehalten sein.
 *
 * @param[in,out] dev Zustand des ADC
 * @param[in] mode Art der Messung: Eingänge kurzgeschlossen, Global-Chop oder normal
 * @param[in] n_frames Anzahl der Rahmen, mindestens 1
 * @param[out] res Mittelwert und Rauschen in LSB, Zähler der Rahmen
 * @return 0, -EINVAL, -EIO ohne gültigen Rahmen, sonst wie adc_resync()
 */
int adc_offset_measure(struct adc_dev *dev, enum adc_offset_mode mode, uint32_t n_frames,
		       struct adc_offset *res);

/**
 * @brief Primärstrom je LSB ausrechnen.
 *
 * Nennwert (8941 nA bei Gain 1 [Rechnung]) / Gain * cal_gain.
 *
 * @param[in] gain PGA-Verstärkung, 1 bis 128
 * @param[in] cal_gain Kalibrierfaktor, 1.0 = unkalibriert
 * @return Strom in nA je LSB; 0 bei gain = 0
 */
float adc_lsb_na(uint8_t gain, float cal_gain);

#endif /* NILM_ADC_H */
