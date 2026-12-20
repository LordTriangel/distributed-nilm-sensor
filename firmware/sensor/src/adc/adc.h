/*
 * Modul adc: ADS131M08 starten, prüfen, konfigurieren (Softwareplan 4.3).
 * Ohne eigenen Thread; alle Aufrufe sind synchron und warten höchstens
 * begrenzt (DRDY-Timeout = 3 Blockdauern), blockieren also nie dauerhaft.
 * Nicht threadsicher: der Aufrufer (acq bzw. acqtest) serialisiert.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_ADC_H
#define NILM_ADC_H

#include <stdbool.h>
#include <stdint.h>

#include "ads131m08_ll.h"
#include "adc_bus.h"

enum adc_probe_result {
	ADC_PROBE_OK = 0,
	ADC_PROBE_NO_DRDY,  /* kein DRDY: Analogteil unversorgt oder X1 fehlt (ANALOG_AUS) */
	ADC_PROBE_BAD_ID,   /* DRDY da, aber ID falsch oder Antwort ohne gültiges CRC */
	ADC_PROBE_BUS_ERR,  /* SPI-Transfer fehlgeschlagen */
};

struct adc_config {
	uint8_t ch_mask;              /* CLOCK.CHn_EN */
	uint8_t gain[ADS_CHANNELS];   /* PGA 1, 2, 4 ... 128 */
	int32_t ocal[ADS_CHANNELS];   /* OCAL, 24 bit vorzeichenbehaftet (vorerst 0, Plan 4.3) */
	uint32_t gcal[ADS_CHANNELS];  /* GCAL, ADS_GCAL_UNITY = 1 */
	bool reg_crc;                 /* MODE.REG_CRC_EN */
	bool rx_crc;                  /* MODE.RX_CRC_EN (Pflicht bei CS dauerhaft low, B-CS2) */
};

struct adc_dev {
	const struct adc_bus *bus;
	bool rx_crc;          /* Eingangs-CRC aktiv: jeder gesendete Rahmen trägt ein CRC-Wort */
	uint8_t ch_mask;
	uint8_t gain[ADS_CHANNELS];
	uint16_t id;
	uint16_t mode;
	uint16_t clock;
	bool reg_crc;         /* MODE.REG_CRC_EN aktiv */
	uint16_t regmap_crc;  /* REGMAP_CRC nach der letzten Registeränderung (nur mit reg_crc) */
	uint32_t drdy_period_ns; /* beim Start gemessene DRDY-Periode (0 = nicht gemessen) */
};

enum adc_offset_mode {
	ADC_OFFSET_MUX_SHORT,  /* CHn_CFG.MUX = Eingänge kurzgeschlossen [prüfen] */
	ADC_OFFSET_GLOBAL_CHOP, /* CFG.GC_EN = 1, Eingänge normal (nur Diagnose) */
	ADC_OFFSET_INPUT,      /* Eingänge normal, ohne Global-Chop (Vergleich) */
};

struct adc_offset {
	float mean[ADS_CHANNELS];   /* LSB */
	float noise[ADS_CHANNELS];  /* Standardabweichung, LSB eff. */
	uint32_t frames;            /* gültige Rahmen */
	uint32_t crc_errors;
};

/* Standardkonfiguration: alle Kanäle, Gain 1, OCAL 0, GCAL 1, REG_CRC laut CONFIG_NILM_ADC_REG_CRC, RX_CRC aus */
void adc_config_default(struct adc_config *cfg);

void adc_init(struct adc_dev *dev, const struct adc_bus *bus);

/*
 * X1 an, auf DRDY warten (höchstens 3 Blockdauern), ID lesen. X1 bleibt an;
 * adc_clock_off() schaltet ihn ab (Prüfung auf Rückkehr in ANALOG_AUS).
 */
enum adc_probe_result adc_probe(struct adc_dev *dev, uint16_t *id);
void adc_clock_off(struct adc_dev *dev);

/*
 * Startsequenz Plan 4.3 Schritte 1-7: X1 an, Reset über SYNC/RESET, RESET-Bit
 * prüfen, ID, MODE (RESET = 0, CRC-Bits), CLOCK (XTAL_DIS = 1), GAIN, OCAL/GCAL,
 * Rücklesen, REGMAP_CRC lesen, SYNC-Puls, Rahmen verwerfen, DRDY-Periode
 * gegen den Sollwert aus der Build-Konfiguration prüfen.
 * 0, -ENODEV (kein DRDY), -EIO (falsche ID, Rücklesefehler, RESET-Bit fehlt),
 * -ERANGE (DRDY-Periode weicht mehr als ADC_DRDY_TOL_PPM ab: falscher
 * Oszillator bestückt), -EINVAL (Konfiguration ungültig), Busfehler.
 * X1 bleibt in jedem Fall an; bei -ENODEV schaltet der Aufrufer ihn ab.
 */
int adc_start(struct adc_dev *dev, const struct adc_config *cfg);

/*
 * DRDY-Periode über n_frames Perioden gegen die Zeitquelle des Busses
 * messen (Plan 4.3). 0 und *period_ns, -ENODEV (kein DRDY), -ENOTSUP
 * (Bus ohne Zeitquelle). Liest keine Rahmen; danach adc_resync().
 */
int adc_drdy_period_measure(struct adc_dev *dev, uint32_t n_frames, uint32_t *period_ns);

/*
 * Mit REG_CRC_EN: REGMAP_CRC neu lesen, nachdem Register geändert wurden.
 * Laut Plan setzt der ADC sonst STATUS.REG_MAP in jedem Rahmen [prüfen,
 * SBAS950B 8.3.12: Bit löscht beim Lesen von REGMAP_CRC]. Ohne reg_crc: 0.
 */
int adc_regmap_refresh(struct adc_dev *dev);

/* Register lesen/schreiben (WREG mit Prüfung der Quittung). -EBADMSG bei falschem CRC. */
int adc_rreg(struct adc_dev *dev, uint8_t addr, uint16_t *val);
int adc_wreg(struct adc_dev *dev, uint8_t addr, uint16_t val);

/* Einen Rahmen mit NULL-Befehl lesen (Messbetrieb, Stufe A) */
int adc_frame_read(struct adc_dev *dev, uint8_t rx[ADS_FRAME_BYTES]);

/*
 * NULL-Rahmen so, wie der ADC ihn im aktuellen Modus erwartet (mit
 * Eingangs-CRC, falls aktiv). Für die Hardware-Kette (TXD-Puffer).
 */
void adc_null_frame(const struct adc_dev *dev, uint8_t tx[ADS_FRAME_BYTES]);

/* Kurzer SYNC-Puls und ADC_SETTLE_FRAMES Rahmen verwerfen (nach Pause oder Umschaltung) */
int adc_resync(struct adc_dev *dev);

/*
 * ADC in Standby (Zustand LAGER, Plan 4.9) bzw. zurück. Prüft die Quittung
 * im nächsten Rahmen (= Befehlswort [prüfen, SBAS950B Tabelle der Befehle]).
 * Vorher die Erfassung stoppen; nach adc_wakeup() mit adc_resync() oder
 * acq_start() neu aufsetzen. X1 schaltet der Aufrufer (adc_clock_off()).
 * 0, -EIO (falsche Quittung), -EBADMSG (CRC), Busfehler.
 */
int adc_standby(struct adc_dev *dev);
int adc_wakeup(struct adc_dev *dev);

/* Global-Chop (CFG.GC_EN) ein/aus, nur zur Diagnose (Plan 4.3). Mit Resync. */
int adc_gc_set(struct adc_dev *dev, bool on);

/* Offset je freigegebenem Kanal über n_frames Rahmen messen; stellt den Zustand wieder her */
int adc_offset_measure(struct adc_dev *dev, enum adc_offset_mode mode, uint32_t n_frames,
		       struct adc_offset *res);

/* Primärstrom je LSB in nA: Nennwert (8941 nA bei Gain 1) / Gain * cal_gain */
float adc_lsb_na(uint8_t gain, float cal_gain);

#endif /* NILM_ADC_H */
