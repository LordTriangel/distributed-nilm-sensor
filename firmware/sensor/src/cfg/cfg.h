/*
 * Konfiguration und Kalibrierung (Softwareplan 4.6): Parameter in den
 * Settings (interner RRAM), Teil-Konfiguration über die Ressource c,
 * Änderungen im Labor über die Shell.
 *
 * Verbraucher holen eine Kopie mit cfg_get() und prüfen mit cfg_gen(), ob
 * sich seit ihrer letzten Kopie etwas geändert hat. So gibt es keine
 * Rückrufe in fremde Threads.
 *
 * Ohne eigenen Thread. Lesen dürfen alle; geändert wird über die Shell
 * (cfg_set()) und im net-Thread (cfg_apply_remote()). Die Grenzen, die unten
 * an den Feldern stehen, prüft cfg_check().
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_CFG_H
#define NILM_CFG_H

#include <stdbool.h>
#include <stdint.h>

#include "proto/nilm_proto.h"

/** Kennung und Gegenstelle; kommt nie über Funk, nur über die Shell. */
struct cfg_unit {
	uint16_t unit_id;   /**< 0 = nicht vergeben, dann sendet net nichts */
	uint8_t server[16]; /**< Mesh-Local-Adresse des Pi; alles 0 = CONFIG_NILM_SERVER_ADDR */
};

/** Einstellungen eines Kanals. */
struct cfg_ch {
	float cal_gain;            /**< Kalibrierfaktor, 0,5 bis 2 */
	int32_t cal_offset;        /**< LSB; Startwert, falls die Offset-Kurzmessung fehlt */
	uint16_t thr_abs_ma;       /**< kleinster Sprung, der als Event zählt, ab 5 mA */
	uint16_t thr_rel_permille; /**< Schwelle im Verhältnis zum Strom in ‰, bis 500 */
	uint8_t enabled;           /**< 1 = Kanal misst */
	uint8_t raw_enabled;       /**< 1 = Rohdatenfenster zu Events aufheben */
	uint8_t pga;               /**< PGA-Verstärkung, Zweierpotenz 1 bis 128 */
	uint8_t cal_mode;          /**< ADC-Modus der Kalibrierung (0 VLP, 1 LP, 2 HR) */
};

/** Parameter der Ereigniserkennung (det). Halbschritt = halbe Netzperiode, 10 ms. */
struct cfg_det {
	/** Ruhekriterium in mA und in ‰ des Stroms, eines davon > 0; höchste Übergangsdauer */
	uint16_t rest_ma, rest_permille, max_trans_ms;
	/** Fenster W (1 bis 6) und Lücke G (0 bis 6) in Halbschritten, zusammen höchstens 8 */
	uint8_t w_half, gap_half;
};

/** Rohdatenfenster um ein Event; pre_samples + post_samples höchstens 960. */
struct cfg_raw {
	/** Abtastwerte vor und nach dem Beginn; höchste Zahl der Fenster je Stunde */
	uint16_t pre_samples, post_samples, max_per_hour;
};

/** Betrieb: Abstände von Messwerten, Abgleich und Funk. */
struct cfg_op {
	uint32_t poll_idle_ms; /**< Abfrageabstand beim Parent in Ruhe, 100 bis 60000 ms */
	/**
	 * rms_interval_ms: Mittelungsdauer, Vielfaches von 1000. sync_interval_s,
	 * status_interval_s: Abstände, ab 10 s. poll_active_ms: Abfrageabstand beim Parent
	 * während eines Austauschs, ab 10. bundle_ms: so lange sammeln sich Events, bis 60000.
	 * max_payload: größte Nutzlast in Byte, 146 bis 512.
	 */
	uint16_t rms_interval_ms, sync_interval_s, poll_active_ms, bundle_ms, status_interval_s,
		max_payload;
};

/** Vollständige Konfiguration der Einheit, wie sie in den Settings liegt. */
struct cfg {
	struct cfg_unit unit;        /**< Kennung und Adresse des Pi */
	uint16_t cfg_ver;            /**< 0 = Werkseinstellung */
	struct cfg_ch ch[NILM_N_CH]; /**< Kanal 0 bis 7 */
	struct cfg_det det;          /**< Ereigniserkennung */
	struct cfg_raw raw;          /**< Rohdatenfenster */
	struct cfg_op op;            /**< Abstände und Funk */
};

/* --- cfg_core.c: ohne Zephyr --- */

/**
 * @brief Startwerte setzen (Plan 4.5, 4.6, 4.8 und 8.4).
 *
 * @param[out] c Konfiguration
 * @param[in] cal_gain Kalibrierfaktor für alle Kanäle
 * @param[in] adc_mode ADC-Modus, zu dem cal_gain gehört (0 VLP, 1 LP, 2 HR)
 */
void cfg_defaults(struct cfg *c, float cal_gain, uint8_t adc_mode);

/**
 * @brief Konfiguration auf zulässige Werte prüfen.
 *
 * @param[in] c zu prüfende Konfiguration
 * @return NULL = gültig, sonst Klartext, was nicht passt
 */
const char *cfg_check(const struct cfg *c);

/**
 * @brief Teil-Konfiguration vom Pi übernehmen: nur die Felder, die in der Nachricht standen.
 *
 * @param[in,out] c Konfiguration, die ergänzt wird
 * @param[in] m Nachricht vom Pi
 * @param[in] adc_mode aktueller ADC-Modus; wird zu neuen Kalibrierwerten vermerkt
 */
void cfg_merge(struct cfg *c, const struct nilm_cfg *m, uint8_t adc_mode);

/* --- cfg.c --- */

/**
 * @brief Konfiguration aus dem Flash laden. Einmal beim Start.
 *
 * Fehlt sie oder ist sie ungültig, gelten die Startwerte; die Kennung der Einheit bleibt dann
 * erhalten.
 *
 * @return 0 oder Fehler der Settings; die Einheit läuft auch dann mit Startwerten
 */
int cfg_init(void);

/**
 * @brief Kopie der gültigen Konfiguration holen.
 *
 * @param[out] c Kopie
 */
void cfg_get(struct cfg *c);

/**
 * @brief Änderungszähler lesen. Ist er anders als beim letzten cfg_get(), neu holen.
 *
 * @return Zähler, ändert sich mit jeder neuen Konfiguration
 */
uint32_t cfg_gen(void);

/**
 * @brief Konfiguration prüfen, speichern und gültig machen.
 *
 * Scheitert nur das Speichern, gilt sie trotzdem bis zum Neustart.
 *
 * @param[in] c neue Konfiguration
 * @param[out] why Klartext zum Ablehnungsgrund, NULL ohne Ablehnung; why = NULL erlaubt
 * @return 0, -EINVAL bei ungültigen Werten, sonst Fehler beim Speichern
 */
int cfg_set(const struct cfg *c, const char **why);

/**
 * @brief Konfiguration vom Pi in die gültige einfügen und mit cfg_set() übernehmen.
 *
 * @param[in] m Nachricht vom Pi
 * @param[out] why wie bei cfg_set()
 * @return wie cfg_set()
 */
int cfg_apply_remote(const struct nilm_cfg *m, const char **why);

/**
 * @brief Prüfen, ob ein freigegebener Kanal in einem anderen ADC-Modus kalibriert wurde.
 *
 * @param[in] c Konfiguration
 * @param[in] adc_mode aktueller ADC-Modus
 * @return true, wenn neu kalibriert werden sollte
 */
bool cfg_cal_mode_mismatch(const struct cfg *c, uint8_t adc_mode);

#endif /* NILM_CFG_H */
