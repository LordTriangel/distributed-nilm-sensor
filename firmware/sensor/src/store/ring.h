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

struct ring_hdr {
	uint32_t seq;
	uint32_t boot_id;
	uint16_t len;    /* Nutzdaten */
	uint16_t crc;    /* CRC-16/CCITT über seq, boot_id, len und Nutzdaten */
};
BUILD_ASSERT(sizeof(struct ring_hdr) == 12);

struct ring {
	struct fcb fcb;
	struct fcb_entry pos;  /* letzter quittierter Eintrag; fe_sector = NULL: Anfang */
	uint32_t seq_next;
	uint32_t ack;          /* alles bis hier quittiert oder verloren */
	uint32_t lost;         /* unquittiert überschrieben oder unlesbar */
	uint32_t formats;      /* Ring war unlesbar und wurde neu angelegt */
};

struct ring_entry {
	struct fcb_entry loc;
	struct ring_hdr hdr;
};

/*
 * sectors: Feld mit n Einträgen, wird hier gefüllt (sector_size je Sektor).
 * saved_ack: gespeicherter Quittungsstand; die Nummerierung geht dahinter weiter.
 */
int ring_init(struct ring *r, uint8_t area_id, struct flash_sector *sectors, uint16_t n,
	      uint32_t sector_size, uint32_t saved_ack);

/* Zwei Teile (z. B. Kopf und Rohdaten) als ein Eintrag; *seq = vergebene Nummer */
int ring_put(struct ring *r, uint32_t boot_id, const void *a, size_t a_len, const void *b,
	     size_t b_len, uint32_t *seq);

/*
 * Unquittierte Einträge der Reihe nach: e->loc.fe_sector = NULL beginnt vorn.
 * 0 oder -ENOENT am Ende. Der Kopf ist geprüft, die Nutzdaten nicht.
 */
int ring_next(struct ring *r, struct ring_entry *e);
int ring_read(struct ring *r, const struct ring_entry *e, size_t off, void *buf, size_t len);
/* CRC-16 über den ganzen Eintrag */
bool ring_verify(struct ring *r, const struct ring_entry *e);

/* Alles bis seq quittiert; true, wenn danach ein Sektor freigegeben werden kann */
bool ring_ack(struct ring *r, uint32_t seq);
/* Vollständig quittierte Sektoren löschen (vorher den Quittungsstand sichern) */
int ring_free_acked(struct ring *r);

/* Anteil der Sektoren mit unquittierten Einträgen in % */
uint8_t ring_fill_pct(const struct ring *r);

#endif /* NILM_RING_H */
