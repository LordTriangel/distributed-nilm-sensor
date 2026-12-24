/*
 * Flash-Ring auf FCB, Beschreibung in ring.h.
 *
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <string.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/crc.h>

#include "ring.h"

#define RING_MAGIC   0x4E494C4Du /* "NILM" */
#define RING_VERSION 1u
#define CRC_SEED     0xFFFFu

/**
 * @brief CRC-16 über den Kopf eines Eintrags rechnen, ohne das CRC-Feld selbst.
 *
 * @param[in] h Kopf
 * @return Prüfsumme; Startwert für die Nutzdaten
 */
static uint16_t hdr_crc(const struct ring_hdr *h)
{
	return crc16_itu_t(CRC_SEED, (const uint8_t *)h, offsetof(struct ring_hdr, crc));
}

/**
 * @brief Zum nächsten lesbaren Eintrag hinter e->loc gehen, quittiert oder nicht.
 *
 * fcb_getnext() verschiebt die Position auch bei Fehlern und kann nach einem unterbrochenen
 * Rotieren 0 ohne neuen Eintrag liefern, deshalb die Prüfung auf Fortschritt.
 *
 * @param[in,out] r Ring
 * @param[in,out] e Position; danach Lage und Kopf des Eintrags
 * @return 0 oder -ENOENT am Ende
 */
static int next_entry(struct ring *r, struct ring_entry *e)
{
	for (;;) {
		struct fcb_entry prev = e->loc;

		if (fcb_getnext(&r->fcb, &e->loc) != 0) {
			return -ENOENT;
		}
		if (e->loc.fe_sector == prev.fe_sector && e->loc.fe_elem_off <= prev.fe_elem_off) {
			return -ENOENT;
		}
		if (e->loc.fe_data_len < sizeof(e->hdr) ||
		    fcb_flash_read(&r->fcb, e->loc.fe_sector, e->loc.fe_data_off, &e->hdr,
				   sizeof(e->hdr)) != 0 ||
		    e->hdr.len != e->loc.fe_data_len - sizeof(e->hdr)) {
			continue;
		}
		return 0;
	}
}

/**
 * @brief Ring vollständig löschen und leer neu anlegen.
 *
 * @param[in,out] r Ring
 * @param[in] area_id Flash-Partition
 * @return 0 oder Fehler des Flash-Treibers
 */
static int format(struct ring *r, uint8_t area_id)
{
	const struct flash_area *fa;
	int err = flash_area_open(area_id, &fa);

	if (err) {
		return err;
	}
	for (uint16_t i = 0; !err && i < r->fcb.f_sector_cnt; i++) {
		err = flash_area_flatten(fa, r->fcb.f_sectors[i].fs_off, r->fcb.f_sectors[i].fs_size);
	}
	flash_area_close(fa);
	r->formats++;
	return err ? err : fcb_init(area_id, &r->fcb);
}

int ring_init(struct ring *r, uint8_t area_id, struct flash_sector *sectors, uint16_t n,
	      uint32_t sector_size, uint32_t saved_ack)
{
	struct ring_entry e = { 0 };
	uint32_t last = 0; /* höchste gefundene Nummer, 0 = noch keine; Nummern beginnen bei 1 */
	int err;

	memset(r, 0, sizeof(*r));
	for (uint16_t i = 0; i < n; i++) {
		sectors[i].fs_off = (off_t)i * sector_size;
		sectors[i].fs_size = sector_size;
	}
	r->fcb.f_magic = RING_MAGIC;
	r->fcb.f_version = RING_VERSION;
	r->fcb.f_sectors = sectors;
	r->fcb.f_sector_cnt = n;
	err = fcb_init(area_id, &r->fcb);
	if (err) {
		err = format(r, area_id); /* fremder Inhalt oder beschädigter Kopf */
		if (err) {
			return err;
		}
	}
	/*
	 * Ein Durchlauf genügt (bei vollem raw_log liest FCB dabei alle Einträge
	 * für die Prüfsumme): Der erste Eintrag legt fest, ab wo es noch Daten gibt.
	 */
	r->ack = saved_ack;
	/*
	 * Fehlen vor dem ersten Eintrag Nummern, dann sind ihre Sektoren gelöscht: quittiert oder
	 * verloren, auf jeden Fall nicht mehr zu senden. Der gespeicherte Stand kann bis zu
	 * ACK_SAVE_MS (store.c) älter sein.
	 */
	while (next_entry(r, &e) == 0) {
		if (last == 0u) {
			r->ack = MAX(saved_ack, e.hdr.seq - 1u);
		}
		if (e.hdr.seq <= r->ack) {
			r->pos = e.loc;
		}
		last = MAX(last, e.hdr.seq);
	}
	/* leerer Ring: die Nummern gehen trotzdem hinter dem gespeicherten Stand weiter */
	r->seq_next = MAX(last, r->ack) + 1u;
	return 0;
}

int ring_next(struct ring *r, struct ring_entry *e)
{
	if (e->loc.fe_sector == NULL) {
		e->loc = r->pos;
	}
	do {
		if (next_entry(r, e) != 0) {
			return -ENOENT;
		}
	} while (e->hdr.seq <= r->ack);
	return 0;
}

int ring_read(struct ring *r, const struct ring_entry *e, size_t off, void *buf, size_t len)
{
	if (off + len > e->hdr.len) {
		return -EINVAL;
	}
	return fcb_flash_read(&r->fcb, e->loc.fe_sector,
			      e->loc.fe_data_off + sizeof(struct ring_hdr) + off, buf, len);
}

bool ring_verify(struct ring *r, const struct ring_entry *e)
{
	uint16_t crc = hdr_crc(&e->hdr);
	uint8_t buf[64];

	for (size_t off = 0; off < e->hdr.len; off += sizeof(buf)) {
		size_t n = MIN(sizeof(buf), e->hdr.len - off);

		if (ring_read(r, e, off, buf, n) != 0) {
			return false;
		}
		crc = crc16_itu_t(crc, buf, n);
	}
	return crc == e->hdr.crc;
}

/**
 * @brief Ältesten Sektor löschen; was darin unquittiert war, ist verloren und wird gezählt.
 *
 * @param[in,out] r Ring
 * @return 0 oder Fehler des Flash-Treibers
 */
static int rotate(struct ring *r)
{
	struct flash_sector *old = r->fcb.f_oldest;
	struct ring_entry e = { 0 };
	uint32_t last = r->ack;
	int err;

	/* vor dem Löschen zählen, danach sind die Nummern nicht mehr lesbar */
	while (next_entry(r, &e) == 0 && e.loc.fe_sector == old) {
		last = MAX(last, e.hdr.seq);
	}
	err = fcb_rotate(&r->fcb);
	if (err) {
		return err;
	}
	r->lost += last - r->ack;
	r->ack = last;
	/* Position im gelöschten Sektor: wieder vorn beginnen, dort steht jetzt der nächstältere */
	if (r->pos.fe_sector == old) {
		memset(&r->pos, 0, sizeof(r->pos));
	}
	return 0;
}

int ring_put(struct ring *r, uint32_t boot_id, const void *a, size_t a_len, const void *b,
	     size_t b_len, uint32_t *seq)
{
	struct ring_hdr h = { .seq = r->seq_next, .boot_id = boot_id };
	size_t len = sizeof(h) + a_len + b_len;
	struct fcb_entry loc = { 0 };
	off_t off;
	int err;

	if (len > FCB_MAX_LEN) {
		return -EINVAL;
	}
	h.len = (uint16_t)(a_len + b_len);
	h.crc = crc16_itu_t(crc16_itu_t(hdr_crc(&h), a, a_len), b, b_len);

	err = fcb_append(&r->fcb, (uint16_t)len, &loc);
	if (err == -ENOSPC) {
		err = rotate(r);
		if (!err) {
			err = fcb_append(&r->fcb, (uint16_t)len, &loc);
		}
	}
	if (err) {
		return err;
	}
	/*
	 * Reihenfolge gegen Stromausfall: Die Länge steht schon im Flash, jetzt die Daten, zuletzt
	 * die Endmarke. Bricht es dazwischen ab, überspringt FCB den Eintrag beim Lesen.
	 */
	loc.fe_data_len = (uint16_t)len;
	off = FCB_ENTRY_FA_DATA_OFF(loc);
	err = flash_area_write(r->fcb.fap, off, &h, sizeof(h));
	if (!err) {
		err = flash_area_write(r->fcb.fap, off + sizeof(h), a, a_len);
	}
	if (!err && b_len > 0u) {
		err = flash_area_write(r->fcb.fap, off + sizeof(h) + a_len, b, b_len);
	}
	if (!err) {
		err = fcb_append_finish(&r->fcb, &loc);
	}
	if (err) {
		return err; /* Eintrag ohne gültige Endmarke, wird beim Lesen übersprungen */
	}
	/* Nummer erst jetzt verbrauchen, ein Schreibfehler hinterlässt so keine Lücke */
	if (seq != NULL) {
		*seq = h.seq;
	}
	r->seq_next++;
	return 0;
}

bool ring_ack(struct ring *r, uint32_t seq)
{
	struct ring_entry e = { .loc = r->pos };

	if (seq <= r->ack || seq >= r->seq_next) {
		return false; /* schon quittiert oder nie vergeben */
	}
	r->ack = seq;
	while (next_entry(r, &e) == 0 && e.hdr.seq <= seq) {
		r->pos = e.loc;
	}
	return r->pos.fe_sector != NULL && r->pos.fe_sector != r->fcb.f_oldest;
}

int ring_free_acked(struct ring *r)
{
	int err = 0;

	/*
	 * Alles vor dem Sektor der Position ist quittiert. Der Sektor der
	 * Position bleibt, damit die letzte Nummer auch im Flash steht.
	 */
	while (!err && r->pos.fe_sector != NULL && r->pos.fe_sector != r->fcb.f_oldest) {
		err = fcb_rotate(&r->fcb);
	}
	return err;
}

uint8_t ring_fill_pct(const struct ring *r)
{
	const struct flash_sector *from = r->pos.fe_sector ? r->pos.fe_sector : r->fcb.f_oldest;
	uint32_t n = r->fcb.f_sector_cnt;
	uint32_t used;

	if (r->ack + 1u >= r->seq_next) {
		return 0;
	}
	/* Abstand vom Sektor der Position bis zum aktiven, der Ring läuft am Ende um (modulo n) */
	used = ((uint32_t)(r->fcb.f_active.fe_sector - r->fcb.f_sectors) + n -
		(uint32_t)(from - r->fcb.f_sectors)) % n + 1u;
	return (uint8_t)DIV_ROUND_UP(used * 100u, n);
}
