/*
 * Entscheidungen von pwr ohne Zephyr (Softwareplan 4.9): Betriebszustand,
 * Ladestand aus der Leerlaufspannung, Statusflags. Nur Rechnung ohne eigenen
 * Zustand; Aufrufer ist pwr.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_PWR_CORE_H
#define NILM_PWR_CORE_H

#include <stdbool.h>
#include <stdint.h>

/** Betriebszustand. Werte wie das Feld state in FORMAT.md 6 */
enum pwr_state {
	PWR_ST_START = 0,  /**< noch kein Ergebnis vom Analogteil */
	PWR_ST_SETUP,      /**< INBETRIEBNAHME */
	PWR_ST_MEASURE,    /**< MESSEN */
	PWR_ST_ANALOG_OFF, /**< ANALOG_AUS */
	PWR_ST_ADC_FAULT,  /**< ADC_FEHLER */
	PWR_ST_BATT_LOW,   /**< AKKU_LEER */
	PWR_ST_STORAGE,    /**< LAGER */
};

/** Zustand des Analogteils, wie acq ihn meldet. */
enum pwr_analog {
	PWR_ANALOG_UNKNOWN = 0, /**< noch nichts gemeldet */
	PWR_ANALOG_OK,          /**< MESSEN */
	PWR_ANALOG_OFF,         /**< ANALOG_AUS: kein DRDY (nie angelaufen oder ausgefallen) */
	PWR_ANALOG_FAULT,       /**< ADC_FEHLER: DRDY da, aber ID/Register/CRC falsch */
};

#define PWR_BATT_LOW_MV    3050u /**< darunter AKKU_LEER, in mV */
#define PWR_BATT_OK_MV     3300u /**< erst darüber endet AKKU_LEER wieder, in mV */
#define PWR_LTC_CUTOFF_MV  2800u /**< JP13 = 0: LTC3331 trennt bei 2,70 V */
#define PWR_VBAT_SMOOTH    4u    /**< Glättung über etwa 4 Messungen, siehe pwr_vbat_smooth() */
#define PWR_SOC_UNKNOWN    255u  /**< Ladestand nicht bestimmbar */

/** Eingänge der Zustandslogik. */
struct pwr_in {
	uint16_t vbat_mv;       /**< 0 = nicht lesbar */
	bool vbus;              /**< USB steckt */
	bool provisioned;       /**< Thread-Datensatz und unit_id vorhanden */
	bool analog_was_ok;     /**< seit dem Start schon einmal gemessen */
	enum pwr_analog analog; /**< letzte Meldung von acq */
};

/**
 * @brief Akkuspannung gleitend mitteln: m += (x - m) / PWR_VBAT_SMOOTH.
 *
 * Ein einzelner Ausreißer löst so kein AKKU_LEER aus.
 *
 * @param[in,out] acc PWR_VBAT_SMOOTH-facher Mittelwert, 0 = noch leer
 * @param[in] mv neuer Messwert in mV, 0 = nicht lesbar (leert den Mittelwert)
 * @param[in] restart true = nur der neue Wert zählt: nach einem Spannungssprung (USB) und in
 *     AKKU_LEER, wo zwischen zwei Messungen 30 min liegen
 * @return geglättete Spannung in mV, 0 = nicht lesbar
 */
uint16_t pwr_vbat_smooth(uint32_t *acc, uint16_t mv, bool restart);

/**
 * @brief Nächsten Betriebszustand aus den Eingängen bestimmen (Plan 4.9).
 *
 * @param[in] cur aktueller Zustand
 * @param[in] in Akku, USB, Analogteil, Einrichtung
 * @return neuer Zustand; gleich cur, wenn sich nichts ändert
 */
enum pwr_state pwr_next_state(enum pwr_state cur, const struct pwr_in *in);

/**
 * @brief Flags pwr_flags der Statusmeldung bilden (FORMAT.md 6).
 *
 * In AKKU_LEER und LAGER ist der Analogteil absichtlich aus; dann steht keines der Flags, die einen
 * Fehler des Analogteils melden.
 *
 * @param[in] st Betriebszustand
 * @param[in] in Akku, USB, Analogteil
 * @return ODER der NILM_PWR_*
 */
uint8_t pwr_status_flags(enum pwr_state st, const struct pwr_in *in);

/**
 * @brief Ladestand aus der Akkuspannung schätzen [Schätzung, siehe Tabelle ocv].
 *
 * @param[in] vbat_mv Akkuspannung in mV, 0 = nicht lesbar
 * @param[in] vbus true, wenn USB steckt; die Spannung ist dann keine Leerlaufspannung
 * @return Ladestand in % oder PWR_SOC_UNKNOWN
 */
uint8_t pwr_soc_pct(uint16_t vbat_mv, bool vbus);

/**
 * @brief Betriebszustand als Text.
 *
 * @param[in] s Zustand
 * @return Text, "?" bei unbekanntem Zustand
 */
const char *pwr_state_str(enum pwr_state s);

#endif /* NILM_PWR_CORE_H */
