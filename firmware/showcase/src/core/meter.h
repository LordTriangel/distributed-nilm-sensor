/*
 * Rechenkern der Messzange: macht aus den Blöcken des ADC alles, was die
 * Anzeige zeigt. Schaltvorgänge findet derselbe Detektor wie in der
 * Hauptfirmware (det_core).
 *
 *   Block (20 ms, 8 Kanäle) -> Effektivwert, Spitze, Scheitelfaktor (200 ms)
 *                           -> Zeiger H1..H15 -> Oberschwingungen, Netzfrequenz
 *                           -> det_core -> Ereignis mit Verlauf, Fingerabdruck
 *
 * Reines C ohne Zephyr. Nicht threadsicher: Auf der Einheit schützt ein Mutex
 * (main.c) Rechnen und Anzeigen gegeneinander.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef SHOW_METER_H
#define SHOW_METER_H

#include <stdbool.h>
#include <stdint.h>

#include "det_core.h"
#include "sig.h"

#define MET_CH       8u    /**< Kanäle */
#define MET_N_MAX    80u   /**< Abtastwerte je Block, höchstens */
#define MET_H        15u   /**< gerechnete Harmonische 1 bis 15 */
#define MET_WIN      10u   /**< Blöcke je Anzeigewert (200 ms) */
#define MET_SCOPE_W  128u  /**< Stützstellen der Wellenform über zwei Netzperioden */
#define MET_TREND    3600u /**< 1-s-Werte im Verlauf */
#define MET_EV       16u   /**< gemerkte Ereignisse */
#define MET_THUMB_W  128u  /**< Spalten im Bild eines Ereignisses */
#define MET_FHIST    128u  /**< Frequenzwerte im Verlauf, einer je Sekunde */
#define MET_PH_HIST  320u  /**< Zeigerverlauf in Blöcken, länger als der längste Übergang */
#define MET_F_MIN_MA 20.0f /**< ab dieser Grundschwingung wird die Netzfrequenz bestimmt */

/** Feste Angaben zum Abtasten. */
struct meter_cfg {
	uint32_t fdata_mhz;       /**< Datenrate in mHz */
	uint16_t n_block;         /**< Abtastwerte je Block, gerade, höchstens MET_N_MAX */
	uint32_t filter_delay_us; /**< Laufzeit der Filter in us */
	float lsb_ma;             /**< mA primär je LSB */
	float mains_v;            /**< angenommene Netzspannung in V für die Leistungsschätzung */
};

/** Anzeigewerte, alle 200 ms neu. Ströme als Effektivwert in mA. */
struct meter_live {
	float rms_ma;          /**< Effektivwert über 200 ms, Nullwert abgezogen */
	float avg_ma;          /**< Effektivwert über 1 s, Nullwert abgezogen */
	float peak_ma;         /**< größter Augenblickswert im Fenster */
	float cf;              /**< Scheitelfaktor, 0 ohne Strom */
	float h_ma[MET_H];     /**< Harmonische 1 bis 15 */
	float thd;             /**< Verzerrung, 0,05 = 5 %; 0 ohne Strom */
	float min_ma, max_ma;  /**< kleinster und größter rms_ma seit meter_minmax_reset() */
	bool clip;             /**< Eingang übersteuert */
	float ch_ma[MET_CH];   /**< Effektivwert aller Kanäle ohne Nullabgleich */
	float scope[MET_SCOPE_W]; /**< zwei Netzperioden ab dem steigenden Nulldurchgang, mA */
};

/** Ein Schaltvorgang mit allem, was die Anzeige dazu zeigt. */
struct meter_ev {
	uint32_t seq;          /**< laufende Nummer ab 1 */
	uint32_t t_s;          /**< Zeitpunkt, Betriebszeit in s */
	bool rising;           /**< true = eingeschaltet */
	float pre_ma, post_ma; /**< Effektivwert vorher und nachher */
	float peak_ma;         /**< betragsgrößter Augenblickswert */
	uint16_t dur_ms;       /**< Dauer des Übergangs oder DET_DUR_TIMEOUT */
	uint8_t ch;            /**< Kanal */
	struct sig sig;        /**< Fingerabdruck */
	int8_t dev;            /**< erkanntes Gerät oder -1 */
	uint8_t dev_name;      /**< Name dazu; bleibt gültig, wenn der Platz neu belegt wird */
	uint8_t match_pct;     /**< Ähnlichkeit in % */
	bool has_thumb;        /**< lo/hi sind gefüllt */
	uint8_t mark;          /**< Spalte des Schaltzeitpunkts */
	int8_t lo[MET_THUMB_W], hi[MET_THUMB_W]; /**< Hüllkurve, 127 = peak_ma */
};

/** Zustand des Rechenkerns. Groß, statisch anlegen. */
struct meter {
	struct meter_cfg cfg;   /**< feste Angaben */
	uint8_t ch;             /**< Kanal der Messzange */
	float null_ma[MET_CH];  /**< Nullabgleich je Kanal, 0 = aus */
	struct meter_live live; /**< Anzeigewerte */
	uint32_t live_seq;      /**< zählt mit jedem neuen Satz Anzeigewerte */

	float freq_hz;          /**< Netzfrequenz, gültig mit freq_ok */
	bool freq_ok;           /**< Frequenz ist aktuell */
	float f_hist[MET_FHIST]; /**< Verlauf, 0 = kein Wert */
	uint32_t f_n;           /**< Zahl der Einträge seit dem Start */

	float trend[MET_TREND]; /**< 1-s-Effektivwerte als Ring */
	uint8_t trend_ev[MET_TREND]; /**< 1 = eingeschaltet, 2 = ausgeschaltet in dieser Sekunde */
	uint32_t trend_n;       /**< Zahl der Einträge seit dem Start */

	struct meter_ev ev[MET_EV]; /**< Ring, Platz (seq - 1) % MET_EV */
	uint32_t ev_n;          /**< Zahl der Ereignisse seit dem Löschen */

	struct sig_dev dev[SIG_DEVS]; /**< gelernte Geräte */

	double vah;             /**< Scheinarbeit seit energy_s0 in VAh */
	uint32_t energy_s0;     /**< Beginn der Zählung, Betriebszeit in s */
	uint32_t up_s;          /**< Betriebszeit in s, setzt der Aufrufer */

	/* intern */
	struct det_core det;
	struct det_params par;
	uint32_t nblk;          /**< Blöcke seit meter_init() */
	uint32_t gap_blk;       /**< erster Block nach der letzten Lücke */
	uint32_t rise_blk;      /**< Block, in dem das letzte Einschalten gemeldet wurde */
	float cs[MET_H][MET_N_MAX], sn[MET_H][MET_N_MAX];
	struct sig_cpx ph[MET_PH_HIST][SIG_PH];
	float wave[3][MET_N_MAX]; /**< letzte drei Blöcke des Kanals in LSB */
	struct {
		uint8_t n;
		double sum, sq;
	} w[MET_CH];
	float w_max, w_min;
	bool w_clip;
	float h_acc[MET_H];
	double x1_re, x1_im;    /**< Grundschwingung des letzten Blocks */
	float th_acc, theta;    /**< Phasenschritt je Block: Summe, geglättet */
	uint8_t th_n;
	uint8_t th_age;         /**< Blöcke seit der letzten gültigen Frequenz, begrenzt */
	float avg_sq;
	uint8_t avg_n;
};

/**
 * @brief Rechenkern anlegen.
 *
 * Gelernte Geräte setzt der Aufrufer danach selbst in m->dev ein.
 *
 * @param[out] m Zustand
 * @param[in] cfg feste Angaben
 * @param[in] ch Kanal der Messzange
 */
void meter_init(struct meter *m, const struct meter_cfg *cfg, uint8_t ch);

/**
 * @brief Einen Block verarbeiten.
 *
 * @param[in,out] m Zustand
 * @param[in] x n_block Rahmen zu 8 Werten in LSB
 * @param[in] bad je Rahmen ungleich 0 = unbrauchbar; NULL = alle gut
 * @param[in] prev_us Zeit am Ende des vorigen Blocks in us
 * @param[in] cur_us Zeit am Ende dieses Blocks in us
 */
void meter_block(struct meter *m, const int32_t *x, const uint8_t *bad, uint64_t prev_us,
		 uint64_t cur_us);

/**
 * @brief Lücke in den Daten melden; danach schwingt die Erkennung neu ein.
 *
 * @param[in,out] m Zustand
 */
void meter_gap(struct meter *m);

/**
 * @brief Kanal der Messzange wechseln. Minimum, Maximum und Verlauf beginnen neu.
 *
 * @param[in,out] m Zustand
 * @param[in] ch Kanal 0 bis 7
 */
void meter_ch_set(struct meter *m, uint8_t ch);

/**
 * @brief Kanal mit dem größten Strom suchen.
 *
 * @param[in] m Zustand
 * @return Kanal 0 bis 7
 */
uint8_t meter_ch_strongest(const struct meter *m);

/**
 * @brief Nullabgleich umschalten: Grundpegel merken oder den Abgleich löschen.
 *
 * Der Grundpegel wird quadratisch abgezogen (sqrt(I² - I0²)). Das gilt für Rauschen; bei
 * Netzbrumm ist es eine Näherung.
 *
 * @param[in,out] m Zustand
 * @return 1 = gesetzt, 0 = gelöscht, -1 = Strom zu groß für einen Nullwert (über 200 mA)
 */
int meter_null_toggle(struct meter *m);

/**
 * @brief Minimum und Maximum neu beginnen.
 *
 * @param[in,out] m Zustand
 */
void meter_minmax_reset(struct meter *m);

/**
 * @brief Energiezählung neu beginnen.
 *
 * @param[in,out] m Zustand
 */
void meter_energy_reset(struct meter *m);

/**
 * @brief Ein Ereignis holen.
 *
 * @param[in] m Zustand
 * @param[in] back 0 = letztes, 1 = vorletztes ...
 * @return Ereignis oder NULL, wenn es keines (mehr) gibt
 */
const struct meter_ev *meter_ev_get(const struct meter *m, uint32_t back);

/**
 * @brief Gerät aus einem Ereignis lernen und dem Ereignis zuordnen.
 *
 * @param[in,out] m Zustand
 * @param[in] seq Nummer des Ereignisses
 * @param[in] name Index der Namensliste
 * @return Platz des Geräts oder -1
 */
int meter_learn(struct meter *m, uint32_t seq, uint8_t name);

/**
 * @brief Gelerntes Gerät löschen, auch seine Zuordnung in den Ereignissen.
 *
 * @param[in,out] m Zustand
 * @param[in] slot Platz 0 bis SIG_DEVS - 1
 */
void meter_forget(struct meter *m, uint8_t slot);

#endif /* SHOW_METER_H */
