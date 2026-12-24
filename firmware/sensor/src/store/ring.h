/*
 * Ein Flash-Ring auf Zephyrs FCB (Softwareplan 4.7): fortlaufende Nummer je
 * Eintrag, Quittungsstand, Rotieren quittierter Sektoren, Zählen verlorener
 * Einträge beim Überlauf. Ohne eigene Sperre: store.c serialisiert.
 *
 * Eintrag im Flash: ring_hdr + Nutzdaten. FCB sichert nur mit CRC-8, deshalb
 * steht im Kopf zusätzlich ein CRC-16 über Kopf und Nutzdaten.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_RING_H
#define NILM_RING_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <zephyr/fs/fcb.h>

/** Kopf eines Eintrags im Flash, 12 Byte. */
struct ring_hdr {
	uint32_t seq;     /**< fortlaufende Nummer, ab 1 */
	uint32_t boot_id; /**< Start, in dem der Eintrag entstand */
	uint16_t len;     /**< Nutzdaten */
	uint16_t crc;     /**< CRC-16/CCITT über seq, boot_id, len und Nutzdaten */
};
BUILD_ASSERT(sizeof(struct ring_hdr) == 12);

/** Zustand eines Rings im RAM; ring_init() stellt ihn aus dem Flash wieder her. */
struct ring {
	struct fcb fcb;       /**< Verwaltung durch Zephyr */
	struct fcb_entry pos; /**< letzter quittierter Eintrag; fe_sector = NULL: Anfang */
	uint32_t seq_next;    /**< Nummer des nächsten Eintrags */
	uint32_t ack;         /**< alles bis hier quittiert oder verloren */
	uint32_t lost;        /**< unquittiert überschrieben oder unlesbar */
	uint32_t formats;     /**< Ring war unlesbar und wurde neu angelegt */
};

/** Fundstelle eines Eintrags mit seinem Kopf. Gilt nur, solange der Ring nicht rotiert. */
struct ring_entry {
	struct fcb_entry loc; /**< Lage im Flash; fe_sector = NULL: noch vor dem ersten */
	struct ring_hdr hdr;  /**< gelesener Kopf */
};

/**
 * @brief Ring öffnen und Nummern wiederherstellen; einen unlesbaren Ring neu anlegen.
 *
 * @param[out] r Ring
 * @param[in] area_id Flash-Partition
 * @param[out] sectors Feld mit n Einträgen, wird hier gefüllt; muss so lange gültig bleiben wie r
 * @param[in] n Anzahl der Sektoren
 * @param[in] sector_size Größe je Sektor in Byte
 * @param[in] saved_ack gespeicherter Quittungsstand; die Nummerierung geht dahinter weiter
 * @return 0 oder Fehler des Flash-Treibers
 */
int ring_init(struct ring *r, uint8_t area_id, struct flash_sector *sectors, uint16_t n,
	      uint32_t sector_size, uint32_t saved_ack);

/**
 * @brief Eintrag anhängen, aus zwei Teilen (z. B. Kopf und Rohdaten).
 *
 * Ist der Ring voll, wird der älteste Sektor gelöscht; was darin unquittiert war, zählt als
 * verloren.
 *
 * @param[in,out] r Ring
 * @param[in] boot_id Kennung des Starts
 * @param[in] a erster Teil
 * @param[in] a_len Länge in Byte
 * @param[in] b zweiter Teil; NULL erlaubt, wenn b_len = 0
 * @param[in] b_len Länge in Byte
 * @param[out] seq vergebene Nummer; NULL erlaubt
 * @return 0, -EINVAL bei zu langem Eintrag, sonst Fehler des Flash-Treibers
 */
int ring_put(struct ring *r, uint32_t boot_id, const void *a, size_t a_len, const void *b,
	     size_t b_len, uint32_t *seq);

/**
 * @brief Nächsten unquittierten Eintrag suchen.
 *
 * Der Kopf ist danach geprüft, die Nutzdaten nicht (siehe ring_verify()).
 *
 * @param[in,out] r Ring
 * @param[in,out] e Position; e->loc.fe_sector = NULL beginnt vorn
 * @return 0 oder -ENOENT am Ende
 */
int ring_next(struct ring *r, struct ring_entry *e);

/**
 * @brief Teil der Nutzdaten eines Eintrags lesen.
 *
 * @param[in,out] r Ring
 * @param[in] e Eintrag aus ring_next()
 * @param[in] off Anfang in Byte
 * @param[out] buf Ziel
 * @param[in] len Länge in Byte
 * @return 0, -EINVAL hinter dem Ende, sonst Fehler des Flash-Treibers
 */
int ring_read(struct ring *r, const struct ring_entry *e, size_t off, void *buf, size_t len);

/**
 * @brief CRC-16 über den ganzen Eintrag prüfen.
 *
 * @param[in,out] r Ring
 * @param[in] e Eintrag aus ring_next()
 * @return true, wenn er heil ist
 */
bool ring_verify(struct ring *r, const struct ring_entry *e);

/**
 * @brief Alle Einträge bis zu einer Nummer als quittiert vermerken.
 *
 * @param[in,out] r Ring
 * @param[in] seq letzte quittierte Nummer
 * @return true, wenn danach ein Sektor freigegeben werden kann (ring_free_acked())
 */
bool ring_ack(struct ring *r, uint32_t seq);

/**
 * @brief Vollständig quittierte Sektoren löschen. Vorher den Quittungsstand sichern.
 *
 * @param[in,out] r Ring
 * @return 0 oder Fehler des Flash-Treibers
 */
int ring_free_acked(struct ring *r);

/**
 * @brief Anteil der Sektoren mit unquittierten Einträgen.
 *
 * @param[in] r Ring
 * @return Anteil in %, aufgerundet
 */
uint8_t ring_fill_pct(const struct ring *r);

#endif /* NILM_RING_H */
