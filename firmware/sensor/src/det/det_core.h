/*
 * Ereigniserkennung (Softwareplan 4.5), Rechenkern ohne Zephyr: läuft auf der
 * Einheit, in ztest auf native_sim und am PC gegen die Python-Referenz
 * tools/detector/detector_ref.py. Beide Fassungen sind gleich aufgebaut;
 * eine Änderung am Algorithmus gehört in beide, im selben Commit.
 *
 * Aufruf: je Block det_core_block(), nach einer Erfassungslücke vorher
 * det_core_gap(). Ergebnisse kommen über die Rückrufe in struct det_ops, im
 * Kontext des Aufrufers.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_DET_CORE_H
#define NILM_DET_CORE_H

#include <stdbool.h>
#include <stdint.h>

#define DET_CH          8u
#define DET_RING_HALVES 20u              /* Rohdaten-Ring 200 ms (Plan 4.5 Punkt 6) */
#define DET_N_HALF_MAX  40u              /* 4 kSPS; kleinere Datenraten passen hinein */
#define DET_RING_LEN    (DET_RING_HALVES * DET_N_HALF_MAX)
#define DET_HIST        128u             /* Effektivwerte je Kanal, > 1 s für den langsamen Vergleich */
#define DET_ANCHORS     64u              /* Blockanker, > 1 s zurück für den langsamen Vergleich */
#define DET_SLOTS       8u
#define DET_RAW_MAX     960u             /* Abtastwerte je Rohdatenfenster (E12: 40 + 200 ms) */
#define DET_DUR_TIMEOUT 0xFFFFu

/* Startwerte aus Plan 4.5; über die Konfiguration änderbar (4.6) */
#define DET_W_DEFAULT          3u
#define DET_G_DEFAULT          2u
#define DET_REST_MA_DEFAULT    10.0f
#define DET_REST_REL_DEFAULT   0.01f
#define DET_MAX_TRANS_DEFAULT  5000u
#define DET_THR_ABS_MA_DEFAULT 30.0f
#define DET_THR_REL_DEFAULT    0.03f

struct det_raster {
	uint32_t fdata_mhz;
	uint16_t n_half;    /* Halbschritt 10 ms, höchstens DET_N_HALF_MAX; Block = 2 Halbschritte */
	uint16_t n_rms_1s;
	uint32_t filter_delay_us;
};

struct det_params {
	uint8_t w, g;            /* 1..6, 0..6, w + g <= 8 */
	float rest_ma, rest_rel;
	uint16_t max_trans_ms;
	uint16_t raw_pre, raw_post;    /* zusammen <= DET_RAW_MAX */
	uint16_t raw_max_per_hour;     /* 0 = keine Rohdatenfenster */
	struct {
		bool enabled, raw_enabled;
		float lsb_ma;          /* mA primär je LSB einschließlich Kalibrierung */
		float thr_abs_ma, thr_rel;
	} ch[DET_CH];
};

struct det_event {
	uint64_t t_start_us;   /* Einheitenzeit, Filterlaufzeit abgezogen */
	uint32_t start;        /* Abtastwert seit det_core_init() */
	uint16_t dur_ms;
	uint8_t ch, kind, flags;  /* NILM_EV_*, NILM_EVF_* (nilm_proto.h) */
	float i_pre_ma, i_post_ma, i_os_ma, i_peak_ma;
};

enum det_slot_state { DET_SLOT_FREE = 0, DET_SLOT_FILLING, DET_SLOT_FULL, DET_SLOT_HANDED };

struct det_slot {
	volatile uint8_t state;   /* DET_SLOT_FREE setzt der Empfänger nach dem Schreiben */
	bool has_event;           /* Event ist fertig und wartet auf das Ende des Fensters */
	uint8_t ch;
	uint16_t n, n_target;
	uint32_t first;           /* Abtastwert des ersten Werts */
	uint64_t t_first_us;
	float lsb_na;
	struct det_event ev;
	uint8_t data[3u * DET_RAW_MAX]; /* int24 LE, Rohwerte wie vom ADC */
};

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

	void *user; /* wird unverändert an die Rückrufe übergeben */
};

struct det_stats {
	uint32_t events, discarded, no_slot, quota, gaps, bad_frames;
};

struct det_chan {
	int32_t ring[DET_RING_LEN];
	float rms[DET_HIST];
	float msq_prev;
	float offset;
	float sq1s;
	float i_pre, best, i_os, i_peak, gap_level;
	uint64_t t_start_us;
	uint32_t quiet_from, arm_h, trig_h, start_h, start_k;
	uint8_t flags;
	bool has_offset, has_gap_level;
	bool armed, trans, slow, above;
	struct det_slot *slot;
};

struct det_core {
	struct det_raster r;
	struct det_params p;
	struct det_ops ops;
	struct det_stats stats;
	uint32_t base;       /* erster Abtastwert seit der letzten Lücke */
	uint32_t total;      /* Abtastwerte seit det_core_init() */
	uint32_t n1s;
	uint32_t gap_start;
	uint64_t gap_t_us;
	uint32_t raw_hour, raw_in_hour;
	struct {
		uint64_t prev_us, cur_us;
	} anchor[DET_ANCHORS];
	uint8_t bad[DET_RING_LEN];
	struct det_chan ch[DET_CH];
	struct det_slot slots[DET_SLOTS];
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
