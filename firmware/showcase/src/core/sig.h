/*
 * Fingerabdruck eines Schaltvorgangs und Wiedererkennen gelernter Geräte.
 *
 * Grundlage ist der Differenzstrom: Zeiger der Grundschwingung und der
 * ungeraden Oberschwingungen nach dem Schalten minus davor, auf dieselbe
 * Netzphase gedreht. Übrig bleibt nur der Strom des geschalteten Geräts,
 * auch wenn auf derselben Leitung schon andere laufen. Die Oberschwingungen
 * werden auf Betrag und Phase der Grundschwingung bezogen. Damit ist der
 * Fingerabdruck unabhängig vom Startzeitpunkt, von der Pfeilrichtung des
 * Wandlers und davon, ob ein- oder ausgeschaltet wurde.
 *
 * Reines C ohne Zephyr. Alle Schwellen sind [Schätzung], gewählt an den
 * nachgebildeten Lasten aus demo.c und nicht an einer Messreihe geprüft.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef SHOW_SIG_H
#define SHOW_SIG_H

#include <stdbool.h>
#include <stdint.h>

#define SIG_H     5u  /**< Oberschwingungen im Fingerabdruck: 3, 5, 7, 9, 11 */
#define SIG_PH    (SIG_H + 1u) /**< Zeiger je Messung: 1, 3, 5, 7, 9, 11 */
#define SIG_DEVS  8u  /**< Plätze für gelernte Geräte */
#define SIG_NAMES 20u /**< Einträge der Namensliste */
#define SIG_MATCH_MIN 50u /**< ab dieser Ähnlichkeit in % gilt ein Gerät als erkannt */

/** Komplexer Zeiger, Effektivwert in mA. */
struct sig_cpx {
	float re, im;
};

/** Fingerabdruck eines Schaltvorgangs. */
struct sig {
	bool valid;             /**< Zeiger vor und nach dem Schalten waren brauchbar */
	float amp_ma;           /**< Grundschwingung des Differenzstroms, Effektivwert in mA */
	struct sig_cpx r[SIG_H]; /**< Oberschwingungen, bezogen auf die Grundschwingung */
	float thd;              /**< Verzerrung des Differenzstroms, 0,05 = 5 % */
	float inrush;           /**< Spitze beim Einschalten durch Scheitelwert danach, 0 = unbekannt */
	uint16_t dur_ms;        /**< Dauer des Übergangs in ms, 0xFFFF = kam nicht zur Ruhe */
};

/** Grobe Einordnung ohne gelerntes Gerät. */
enum sig_class { SIG_UNKNOWN = 0, SIG_HEATER, SIG_LAMP, SIG_MOTOR, SIG_SMPS, SIG_MIXED };

/** Ein gelerntes Gerät. Die Felder bis learned werden gespeichert. */
struct sig_dev {
	uint8_t name;   /**< Index für sig_name() */
	bool used;      /**< Platz belegt */
	uint16_t learned; /**< Zahl der gemittelten Schaltvorgänge */
	struct sig s;   /**< mittlerer Fingerabdruck */
	/* Laufzeit, beginnt bei jedem Start neu */
	bool on;        /**< zuletzt eingeschaltet */
	uint16_t count; /**< erkannte Einschaltvorgänge */
	uint32_t on_s;  /**< Betriebszeit in s, abgeschlossene Läufe */
	uint32_t since_s; /**< Beginn des laufenden Betriebs, Betriebszeit der Einheit in s */
};

/**
 * @brief Fingerabdruck aus den Zeigern vor und nach dem Schalten bilden.
 *
 * @param[out] s Fingerabdruck; valid nur, wenn der Differenzstrom mindestens 15 mA hat
 * @param[in] pre Zeiger vorher (Ordnung 1, 3, 5, 7, 9, 11)
 * @param[in] post Zeiger nachher, auf dieselbe Netzphase bezogen
 */
void sig_from_phasors(struct sig *s, const struct sig_cpx pre[SIG_PH],
		      const struct sig_cpx post[SIG_PH]);

/**
 * @brief Grobe Einordnung nach Verzerrung, Einschaltstrom und Dauer des Anlaufs.
 *
 * @param[in] s Fingerabdruck
 * @return Klasse, SIG_UNKNOWN ohne gültigen Fingerabdruck
 */
enum sig_class sig_classify(const struct sig *s);

/**
 * @brief Name einer Klasse.
 *
 * @param[in] c Klasse
 * @return Text (UTF-8)
 */
const char *sig_class_str(enum sig_class c);

/**
 * @brief Ähnlichkeit zweier Fingerabdrücke.
 *
 * @param[in] a erster Fingerabdruck
 * @param[in] b zweiter Fingerabdruck
 * @return 0 bis 100 %, 0 wenn einer ungültig ist
 */
uint8_t sig_similarity(const struct sig *a, const struct sig *b);

/**
 * @brief Ähnlichstes gelerntes Gerät suchen.
 *
 * Geräte, deren Zustand nicht zur Richtung passt (Ausschalten eines Geräts, das nicht läuft),
 * bekommen einen Abzug.
 *
 * @param[in] dev SIG_DEVS Plätze
 * @param[in] s Fingerabdruck des Schaltvorgangs
 * @param[in] rising true = eingeschaltet
 * @param[out] pct Ähnlichkeit in %
 * @return Platz oder -1, wenn keines SIG_MATCH_MIN erreicht
 */
int sig_match(const struct sig_dev dev[SIG_DEVS], const struct sig *s, bool rising, uint8_t *pct);

/**
 * @brief Fingerabdruck unter einem Namen lernen; ist der Name schon vergeben, wird gemittelt.
 *
 * Weicht ein vorhandener Eintrag stark ab (Ähnlichkeit unter 20 %), wird er ersetzt.
 *
 * @param[in,out] dev SIG_DEVS Plätze
 * @param[in] s Fingerabdruck
 * @param[in] name Index der Namensliste
 * @return Platz oder -1: ungültig oder alles belegt
 */
int sig_learn(struct sig_dev dev[SIG_DEVS], const struct sig *s, uint8_t name);

/**
 * @brief Namen für ein neues Gerät vorschlagen.
 *
 * @param[in] s Fingerabdruck
 * @return Index der Namensliste
 */
uint8_t sig_suggest(const struct sig *s);

/**
 * @brief Eintrag der Namensliste.
 *
 * @param[in] i Index, wird auf SIG_NAMES begrenzt
 * @return Name (UTF-8), höchstens 13 Zeichen
 */
const char *sig_name(uint8_t i);

#endif /* SHOW_SIG_H */
