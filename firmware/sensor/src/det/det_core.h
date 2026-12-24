/*
 * Ereigniserkennung (Softwareplan 4.5), Rechenkern ohne Zephyr: läuft auf der
 * Einheit, in ztest auf native_sim und am PC gegen die Python-Referenz
 * tools/detector/detector_ref.py. Beide Fassungen sind gleich aufgebaut;
 * eine Änderung am Algorithmus gehört in beide, im selben Commit.
 *
 * Aufruf: je Block det_core_block(), nach einer Erfassungslücke vorher
 * det_core_gap(). Ergebnisse kommen über die Rückrufe in struct det_ops, im
 * Kontext des Aufrufers. Auf der Einheit ruft nur der Thread det (det.c) den
 * Kern auf; eine eigene Sperre hat er nicht.
 *
 * Begriffe: Block = eine Netzperiode (20 ms), Halbschritt = halber Block
 * (10 ms). Der Effektivwert läuft über 20 ms und wird je Halbschritt neu
 * gebildet; alle Vergleiche rechnen auf diesen Werten.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_DET_CORE_H
#define NILM_DET_CORE_H

#include <stdbool.h>
#include <stdint.h>

#define DET_CH          8u      /**< Kanäle des ADC */
#define DET_RING_HALVES 20u     /**< Rohdaten-Ring 200 ms (Plan 4.5 Punkt 6) */
#define DET_N_HALF_MAX  40u     /**< 4 kSPS; kleinere Datenraten passen hinein */
#define DET_RING_LEN    (DET_RING_HALVES * DET_N_HALF_MAX) /**< Abtastwerte je Kanal */
#define DET_HIST        128u    /**< Effektivwerte je Kanal, > 1 s für den langsamen Vergleich */
#define DET_ANCHORS     64u     /**< Blockanker, > 1 s zurück für den langsamen Vergleich */
#define DET_SLOTS       8u      /**< gleichzeitig offene oder wartende Rohdatenfenster */
#define DET_RAW_MAX     960u    /**< Abtastwerte je Rohdatenfenster (E12: 40 + 200 ms) */
#define DET_DUR_TIMEOUT 0xFFFFu /**< dur_ms: Übergang kam nicht zur Ruhe */

/* Startwerte aus Plan 4.5; über die Konfiguration änderbar (4.6) */
#define DET_W_DEFAULT          3u    /**< Fensterlänge W in Halbschritten */
#define DET_G_DEFAULT          2u    /**< Lücke G zwischen den Fenstern in Halbschritten */
#define DET_REST_MA_DEFAULT    10.0f /**< Ruhekriterium, absolute Schwankung in mA */
#define DET_REST_REL_DEFAULT   0.01f /**< Ruhekriterium, Anteil am Pegel */
#define DET_MAX_TRANS_DEFAULT  5000u /**< längster Übergang in ms */
#define DET_THR_ABS_MA_DEFAULT 30.0f /**< Auslöseschwelle in mA */
#define DET_THR_REL_DEFAULT    0.03f /**< Auslöseschwelle, Anteil am höheren Pegel */

/** Abtastraster, fest zur Laufzeit; auf der Einheit aus adc_raster.h. */
struct det_raster {
	uint32_t fdata_mhz; /**< Datenrate in mHz (4 kSPS = 4 000 000) */
	uint16_t n_half; /**< Halbschritt 10 ms, höchstens DET_N_HALF_MAX; Block = 2 Halbschritte */
	uint16_t n_rms_1s; /**< Abtastwerte je 1-s-Effektivwert */
	uint32_t filter_delay_us; /**< Filterlaufzeit in us, wird von allen Zeiten abgezogen */
};

/** Einstellbare Parameter der Erkennung, zulässige Werte prüft det_params_ok(). */
struct det_params {
	uint8_t w, g;            /**< Fenster W, Lücke G in Halbschritten: 1..6, 0..6, Summe <= 8 */
	/** Ruhe, wenn der Strom um weniger als max(rest_ma in mA, rest_rel * Pegel) schwankt */
	float rest_ma, rest_rel;
	uint16_t max_trans_ms;         /**< Grenze eines Übergangs (NILM_EVF_TIMEOUT), ab 100 ms */
	/** Abtastwerte vor und nach dem Beginn des Übergangs */
	uint16_t raw_pre, raw_post; /**< zusammen <= DET_RAW_MAX */
	uint16_t raw_max_per_hour;  /**< Fenster je Stunde, alle Kanäle zusammen; 0 = keine */
	struct {
		bool enabled, raw_enabled; /**< Kanal auswerten; Rohdatenfenster aufnehmen */
		float lsb_ma;              /**< mA primär je LSB einschließlich Kalibrierung */
		/** Schwelle = max(thr_abs_ma in mA, thr_rel * höherer der beiden Pegel) */
		float thr_abs_ma, thr_rel;
	} ch[DET_CH];                  /**< Werte je Kanal */
};

/** Ein erkannter Schaltvorgang, Ströme als Effektivwert in mA primär. */
struct det_event {
	uint64_t t_start_us;     /**< Einheitenzeit, Filterlaufzeit abgezogen */
	uint32_t start;          /**< Abtastwert seit det_core_init() */
	uint16_t dur_ms;         /**< Dauer des Übergangs in ms oder DET_DUR_TIMEOUT */
	uint8_t ch, kind, flags; /**< Kanal 0..7, NILM_EV_*, NILM_EVF_* (nilm_proto.h) */
	/** Pegel vorher, nachher, größter Effektivwert dazwischen, betragsgrößter Abtastwert */
	float i_pre_ma, i_post_ma, i_os_ma, i_peak_ma;
};

/**
 * Weg eines Rohdatenfensters: FREE -> FILLING (Übergang erkannt, Werte laufen ein) -> FULL (alle
 * Werte da, Event noch offen) -> HANDED (mit dem Event abgegeben) -> FREE (Empfänger ist fertig).
 * Wird der Übergang verworfen, geht es von FILLING oder FULL direkt zurück nach FREE.
 */
enum det_slot_state { DET_SLOT_FREE = 0, DET_SLOT_FILLING, DET_SLOT_FULL, DET_SLOT_HANDED };

/** Rohdatenfenster um den Beginn eines Übergangs. */
struct det_slot {
	/** enum det_slot_state; volatile, weil der Empfänger auf DET_SLOT_FREE zurücksetzt */
	volatile uint8_t state;
	bool has_event;       /**< Event ist fertig und wartet auf das Ende des Fensters */
	uint8_t ch;           /**< Kanal 0..7 */
	uint16_t n, n_target; /**< Abtastwerte: vorhanden, verlangt */
	uint32_t first;       /**< Abtastwert des ersten Werts, gezählt seit det_core_init() */
	uint64_t t_first_us;  /**< Einheitenzeit des ersten Werts in us */
	float lsb_na;         /**< nA primär je LSB einschließlich Kalibrierung */
	struct det_event ev;  /**< zugehöriges Event, gültig mit has_event */
	uint8_t data[3u * DET_RAW_MAX]; /**< int24 LE, Rohwerte wie vom ADC */
};

/** Rückrufe des Rechenkerns; laufen synchron in det_core_block() und det_core_gap(). */
struct det_ops {
	/**
	 * @brief Ein Event ist fertig.
	 *
	 * @param[in] user Zeiger aus det_ops.user
	 * @param[in] ev Event; nur während des Aufrufs gültig
	 * @param[in,out] slot Rohdatenfenster (Zustand DET_SLOT_HANDED) oder NULL; der
	 *     Empfänger setzt es nach Gebrauch auf DET_SLOT_FREE
	 */
	void (*event)(void *user, const struct det_event *ev, struct det_slot *slot);

	/**
	 * @brief Eine Sekunde ist vollständig.
	 *
	 * @param[in] user Zeiger aus det_ops.user
	 * @param[in] t_us Ende der Sekunde, Einheitenzeit in us
	 * @param[in] ma Effektivwert je Kanal in mA
	 */
	void (*rms_1s)(void *user, uint64_t t_us, const float ma[DET_CH]);

	void *user; /**< wird unverändert an die Rückrufe übergeben */
};

/** Zähler seit det_core_init(). */
struct det_stats {
	/**
	 * Abgegebene Events; Übergänge ohne bleibende Änderung; Events ohne Fenster, weil kein
	 * Platz frei bzw. die Stundengrenze erreicht war; Erfassungslücken; Rahmen mit falschem CRC
	 */
	uint32_t events, discarded, no_slot, quota, gaps, bad_frames;
};

/**
 * Zustand eines Kanals (intern). Der Automat hat drei Zustände: Ruhe (armed und trans falsch),
 * gespannt (armed: Schwelle überschritten, wartet auf das größte Differenzmaß) und Übergang (trans:
 * wartet, bis der Strom wieder ruhig ist).
 */
struct det_chan {
	int32_t ring[DET_RING_LEN]; /**< Rohwerte der letzten 200 ms in LSB */
	float rms[DET_HIST];        /**< Effektivwerte in mA je Halbschritt, Index h % DET_HIST */
	float msq_prev;             /**< Mittel der Quadrate des vorigen Halbschritts in mA^2 */
	float offset;               /**< nachgeführter Offset in LSB */
	float sq1s;                 /**< laufende Quadratsumme der Sekunde in mA^2 */
	/**
	 * Pegel vor dem Übergang; Stufe an der Auslösung (mit Vorzeichen); größter Effektivwert;
	 * betragsgrößter Abtastwert; Pegel vor der letzten Lücke. Alle in mA
	 */
	float i_pre, best, i_os, i_peak, gap_level;
	uint64_t t_start_us;        /**< Beginn des laufenden Übergangs, Einheitenzeit in us */
	/**
	 * Halbschritte seit der letzten Lücke: erster ruhiger Wert, ab dem verglichen werden darf;
	 * erstes Überschreiten der Schwelle; Auslösung; Beginn des Übergangs. start_k ist der
	 * Beginn als Abtastwert seit der letzten Lücke
	 */
	uint32_t quiet_from, arm_h, trig_h, start_h, start_k;
	uint8_t flags;                  /**< gesammelte NILM_EVF_* des laufenden Übergangs */
	bool has_offset, has_gap_level; /**< offset bzw. gap_level ist gesetzt */
	/**
	 * Zustand des Automaten; slow: Übergang kam vom langsamen Vergleich; above: der
	 * Pegelvergleich lag zuletzt über der Schwelle
	 */
	bool armed, trans, slow, above;
	struct det_slot *slot;      /**< Rohdatenfenster des laufenden Übergangs oder NULL */
};

/** Gesamter Zustand des Rechenkerns. Groß (Ringe und Fenster), deshalb statisch anlegen. */
struct det_core {
	struct det_raster r;            /**< Raster aus det_core_init() */
	struct det_params p;            /**< gültige Parameter */
	struct det_ops ops;             /**< Rückrufe */
	struct det_stats stats;         /**< Zähler */
	uint32_t base;                  /**< erster Abtastwert seit der letzten Lücke */
	uint32_t total;                 /**< Abtastwerte seit det_core_init() */
	uint32_t n1s;                   /**< Abtastwerte in der laufenden Sekunde */
	uint32_t gap_start;             /**< Abtastwert, an dem die letzte Lücke begann */
	uint64_t gap_t_us;              /**< Einheitenzeit des letzten Werts vor der Lücke in us */
	uint32_t raw_hour, raw_in_hour; /**< laufende Stunde und darin geöffnete Fenster */
	struct {
		uint64_t prev_us, cur_us; /**< Anker am Anfang und am Ende des Blocks in us */
	} anchor[DET_ANCHORS];     /**< Index Block % DET_ANCHORS, gezählt seit der letzten Lücke */
	uint8_t bad[DET_RING_LEN]; /**< je Ringplatz: ungleich 0 = Rahmen hatte falsches CRC */
	struct det_chan ch[DET_CH]; /**< Zustand je Kanal */
	struct det_slot slots[DET_SLOTS]; /**< Rohdatenfenster, von allen Kanälen geteilt */
};

/**
 * @brief Startwerte der Erkennung setzen (Plan 4.5), alle Kanäle an.
 *
 * @param[out] p Parameter
 * @param[in] lsb_ma Primärstrom je LSB in mA, für alle Kanäle gleich
 */
void det_params_default(struct det_params *p, float lsb_ma);

/**
 * @brief Parameter der Erkennung auf zulässige Werte prüfen.
 *
 * @param[in] p zu prüfende Parameter
 * @return true, wenn zulässig
 */
bool det_params_ok(const struct det_params *p);

/**
 * @brief Rechenkern anlegen. Danach je Block det_core_block() aufrufen.
 *
 * @param[out] d Zustand des Rechenkerns
 * @param[in] r Raster: Datenrate, Halbschritt, Filterlaufzeit
 * @param[in] p Parameter; müssen gültig sein (det_params_ok())
 * @param[in] ops Rückrufe für Events und 1-s-Werte
 */
void det_core_init(struct det_core *d, const struct det_raster *r, const struct det_params *p,
		   const struct det_ops *ops);

/**
 * @brief Startwert des Offsets setzen (Kurzmessung oder cal_offset).
 *
 * Ohne ihn zählt der Mittelwert des ersten Blocks.
 *
 * @param[in,out] d Zustand des Rechenkerns
 * @param[in] ch Kanal 0 bis 7
 * @param[in] lsb Offset in LSB
 */
void det_core_offset_set(struct det_core *d, uint32_t ch, float lsb);

/**
 * @brief Aktuellen, laufend nachgeführten Offset lesen.
 *
 * @param[in] d Zustand des Rechenkerns
 * @param[in] ch Kanal 0 bis 7
 * @return Offset in LSB
 */
float det_core_offset_get(const struct det_core *d, uint32_t ch);

/**
 * @brief Neue Parameter übernehmen, nur zwischen zwei Blöcken.
 *
 * Ein laufender Übergang rechnet damit weiter.
 *
 * @param[in,out] d Zustand des Rechenkerns
 * @param[in] p neue Parameter
 * @return false, wenn sie ungültig sind; dann bleiben die alten
 */
bool det_core_params_set(struct det_core *d, const struct det_params *p);

/**
 * @brief Erfassungslücke melden: laufende Übergänge abschließen, danach neu einschwingen (200 ms).
 *
 * @param[in,out] d Zustand des Rechenkerns
 */
void det_core_gap(struct det_core *d);

/**
 * @brief Einen Block Abtastwerte verarbeiten. Ergebnisse kommen über die Rückrufe in ops.
 *
 * @param[in,out] d Zustand des Rechenkerns
 * @param[in] x 2 * n_half Abtastwerte je Kanal, x[k * DET_CH + ch], vorzeichenrichtig in LSB
 * @param[in] bad je Rahmen: ungleich 0 = falsches CRC, der Wert wird ersetzt
 * @param[in] prev_us Anker des vorigen Blocks in us (Plan 4.4)
 * @param[in] cur_us Anker dieses Blocks in us
 */
void det_core_block(struct det_core *d, const int32_t *x, const uint8_t *bad,
		    uint64_t prev_us, uint64_t cur_us);

/**
 * @brief Laufenden Effektivwert (20 ms) für Anzeige und Shell lesen.
 *
 * @param[in] d Zustand des Rechenkerns
 * @param[in] ch Kanal 0 bis 7
 * @return Strom in mA; 0 direkt nach dem Start oder einer Lücke
 */
float det_core_rms_ma(const struct det_core *d, uint32_t ch);

#endif /* NILM_DET_CORE_H */
