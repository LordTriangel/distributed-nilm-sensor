/*
 * Speicher auf drei Flash-Ringen, Beschreibung in store.h.
 *
 * Der Quittungsstand steht in den Settings (interner RRAM). Geschrieben wird
 * er höchstens alle 60 s, außerdem immer, bevor ein quittierter Sektor
 * gelöscht wird: danach steht die höchste Nummer sonst nirgends mehr.
 *
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include "ring.h"
#include "store.h"

LOG_MODULE_REGISTER(store, LOG_LEVEL_INF);

#define SECTOR           4096u
#define RAW_SECTOR       (3u * SECTOR)  /* 4 Fenster zu ≈ 2,9 KB (Plan 4.7) */
#define EV_SECTORS       (PARTITION_SIZE(ev_log_partition) / SECTOR)
#define RMS_SECTORS      (PARTITION_SIZE(rms_log_partition) / SECTOR)
#define RAW_SECTORS      (PARTITION_SIZE(raw_log_partition) / RAW_SECTOR)
#define ACK_SAVE_MS      60000
#define SETTINGS_KEY     "nilm_st/ack"

/*
 * Festgelegte Bytefolge im Flash, unabhängig von Änderungen an nilm_proto.h.
 * Nummer und boot_id stehen im Kopf des Rings (ring_hdr).
 */
struct ev_rec {
	uint64_t t_start_us;
	uint32_t i_peak_ma;
	uint32_t raw_id;
	uint16_t dur_ms, i_pre_ma, i_post_ma, i_os_ma;
	uint8_t ch, kind, flags, det;
} __packed;
BUILD_ASSERT(sizeof(struct ev_rec) == 28); /* mit ring_hdr 40 Byte je Event (Plan 4.7) */

/* Kopf einer RMS-Reihe; dahinter die Werte wie in nilm_rms.values */
struct rms_rec {
	uint64_t t_last_us;
	uint16_t interval_ms;
	uint8_t n;
	uint8_t ch_mask;
} __packed;

/* Kopf eines Rohdatenfensters; dahinter n_samples Werte zu 3 Byte, int24 Little-Endian */
struct raw_rec {
	uint64_t t_first_us;
	float lsb_na;
	uint16_t n_samples;
	uint8_t ch;
	uint8_t rsv;
} __packed;

/* Inhalt des Schlüssels SETTINGS_KEY; andere Länge = anderer Aufbau, dann gilt alles als 0 */
static struct {
	uint32_t ack[STORE_KINDS];
	uint32_t status_seq;
} saved;

static K_MUTEX_DEFINE(lock);
static struct ring rings[STORE_KINDS];
static struct flash_sector ev_sectors[EV_SECTORS], rms_sectors[RMS_SECTORS],
	raw_sectors[RAW_SECTORS];
static uint32_t boot;
static uint32_t write_errors;
static int64_t saved_at; /* letztes Sichern, ms */
static bool ready;       /* alle drei Ringe sind offen */

/**
 * @brief Rückruf der Settings: gesicherten Quittungsstand lesen.
 *
 * @param[in] key unbenutzt
 * @param[in] len gespeicherte Länge; eine unpassende wird ignoriert
 * @param[in] read_cb Lesefunktion der Settings
 * @param[in] arg Argument für read_cb
 * @param[in] param unbenutzt
 * @return immer 0, damit das Laden weitergeht
 */
static int load_cb(const char *key, size_t len, settings_read_cb read_cb, void *arg, void *param)
{
	ARG_UNUSED(key);
	ARG_UNUSED(param);
	if (len == sizeof(saved)) {
		(void)read_cb(arg, &saved, sizeof(saved));
	}
	return 0;
}

/**
 * @brief Quittungsstand und Statusnummer in die Settings schreiben. Nur mit gehaltener Sperre.
 *
 * Sind die Ringe nach einem Fehler in store_init() nicht offen, bleibt der geladene Quittungsstand
 * stehen: Die Ringe im RAM stehen dann auf 0, und damit begänne die Zählung nach dem nächsten
 * Neustart von vorn. Die Statusnummer läuft auch ohne Ringe weiter.
 */
static void save(void)
{
	for (unsigned int i = 0; ready && i < STORE_KINDS; i++) {
		saved.ack[i] = rings[i].ack;
	}
	if (settings_save_one(SETTINGS_KEY, &saved, sizeof(saved)) != 0) {
		write_errors++;
	}
	saved_at = k_uptime_get();
}

int store_init(uint32_t boot_id)
{
	static const struct {
		uint8_t area;
		struct flash_sector *sectors;
		uint16_t n;
		uint32_t size;
		const char *name;
	} def[STORE_KINDS] = {
		{ PARTITION_ID(ev_log_partition), ev_sectors, EV_SECTORS, SECTOR, "ev_log" },
		{ PARTITION_ID(rms_log_partition), rms_sectors, RMS_SECTORS, SECTOR, "rms_log" },
		{ PARTITION_ID(raw_log_partition), raw_sectors, RAW_SECTORS, RAW_SECTOR, "raw_log" },
	};
	int err = settings_subsys_init();

	k_mutex_lock(&lock, K_FOREVER);
	ready = false;
	boot = boot_id;
	write_errors = 0;
	memset(&saved, 0, sizeof(saved));
	if (!err) {
		err = settings_load_subtree_direct(SETTINGS_KEY, load_cb, NULL);
	}
	if (err) {
		LOG_ERR("Settings nicht lesbar (%d), Quittungsstand unbekannt", err);
		err = 0; /* dann sendet die Einheit erneut, der Pi verwirft Duplikate */
	}
	for (unsigned int i = 0; !err && i < STORE_KINDS; i++) {
		err = ring_init(&rings[i], def[i].area, def[i].sectors, def[i].n, def[i].size,
				saved.ack[i]);
		if (err) {
			LOG_ERR("%s: %d", def[i].name, err);
			break;
		}
		LOG_INF("%s: nächste Nummer %u, quittiert bis %u, %u %% belegt", def[i].name,
			rings[i].seq_next, rings[i].ack, ring_fill_pct(&rings[i]));
	}
	saved_at = k_uptime_get();
	ready = !err;
	k_mutex_unlock(&lock);
	return err;
}

uint32_t store_boot_id(void)
{
	return boot;
}

/**
 * @brief Eintrag in einen Ring schreiben, unter der Sperre und mit Fehlerzähler.
 *
 * @param[in] kind Ring
 * @param[in] a erster Teil
 * @param[in] a_len Länge in Byte
 * @param[in] b zweiter Teil oder NULL
 * @param[in] b_len Länge in Byte
 * @param[out] seq vergebene Nummer; NULL erlaubt
 * @return 0, -ENODEV ohne Speicher, sonst Fehler von ring_put()
 */
static int put(enum store_kind kind, const void *a, size_t a_len, const void *b, size_t b_len,
	       uint32_t *seq)
{
	int err;

	k_mutex_lock(&lock, K_FOREVER);
	err = ready ? ring_put(&rings[kind], boot, a, a_len, b, b_len, seq) : -ENODEV;
	if (err) {
		write_errors++;
	}
	k_mutex_unlock(&lock);
	return err;
}

int store_event_put(const struct nilm_event *ev)
{
	const struct ev_rec rec = {
		.t_start_us = ev->t_start_us, .i_peak_ma = ev->i_peak_ma, .raw_id = ev->raw_id,
		.dur_ms = ev->dur_ms, .i_pre_ma = ev->i_pre_ma, .i_post_ma = ev->i_post_ma,
		.i_os_ma = ev->i_os_ma, .ch = ev->ch, .kind = ev->kind, .flags = ev->flags,
		.det = ev->det,
	};

	return put(STORE_EV, &rec, sizeof(rec), NULL, 0, NULL);
}

int store_rms_put(const struct nilm_rms *m)
{
	const struct rms_rec rec = {
		.t_last_us = m->t_last_us, .interval_ms = m->interval_ms, .n = m->n,
		.ch_mask = m->ch_mask,
	};
	size_t n = (size_t)m->n * (size_t)POPCOUNT(m->ch_mask);

	if (n == 0u || n > NILM_RMS_MAX_VALUES) {
		return -EINVAL;
	}
	return put(STORE_RMS, &rec, sizeof(rec), m->values, n * sizeof(m->values[0]), NULL);
}

int store_raw_put(struct store_raw_info *info, const uint8_t *data)
{
	const struct raw_rec rec = {
		.t_first_us = info->t_first_us, .lsb_na = info->lsb_na,
		.n_samples = info->n_samples, .ch = info->ch,
	};

	info->boot_id = boot;
	return put(STORE_RAW, &rec, sizeof(rec), data, 3u * info->n_samples, &info->raw_id);
}

/**
 * @brief Nächsten heilen Eintrag suchen.
 *
 * Beschädigte am Anfang zählen als verloren und gelten als quittiert; innerhalb eines Bündels endet
 * dieses vor dem beschädigten.
 *
 * @param[in,out] r Ring
 * @param[in,out] e Position; e->loc.fe_sector = NULL beginnt vorn
 * @param[in] min_len kleinste gültige Länge der Nutzdaten
 * @return 0 oder -ENOENT
 */
static int next_ok(struct ring *r, struct ring_entry *e, size_t min_len)
{
	bool first = e->loc.fe_sector == NULL;

	while (ring_next(r, e) == 0) {
		if (e->hdr.len >= min_len && ring_verify(r, e)) {
			return 0;
		}
		if (!first) {
			return -ENOENT; /* Bündel endet vor dem beschädigten Eintrag */
		}
		r->lost++;
		(void)ring_ack(r, e->hdr.seq);
	}
	return -ENOENT;
}

int store_events_peek(struct nilm_events *m, uint8_t max)
{
	struct ring *r = &rings[STORE_EV];
	struct ring_entry e = { 0 };
	struct ev_rec rec;

	k_mutex_lock(&lock, K_FOREVER);
	m->count = 0;
	while (ready && m->count < MIN(max, NILM_EV_MAX) && next_ok(r, &e, sizeof(rec)) == 0 &&
	       ring_read(r, &e, 0, &rec, sizeof(rec)) == 0) {
		if (m->count == 0u) {
			m->boot_id = e.hdr.boot_id;
			m->first_seq = e.hdr.seq;
		} else if (e.hdr.boot_id != m->boot_id || e.hdr.seq != m->first_seq + m->count) {
			break;
		}
		m->events[m->count++] = (struct nilm_event){
			.t_start_us = rec.t_start_us, .i_peak_ma = rec.i_peak_ma,
			.raw_id = rec.raw_id, .dur_ms = rec.dur_ms, .i_pre_ma = rec.i_pre_ma,
			.i_post_ma = rec.i_post_ma, .i_os_ma = rec.i_os_ma, .ch = rec.ch,
			.kind = rec.kind, .flags = rec.flags, .det = rec.det,
		};
	}
	k_mutex_unlock(&lock);
	return m->count ? 0 : -ENOENT;
}

int store_rms_peek(struct nilm_rms *m)
{
	struct ring *r = &rings[STORE_RMS];
	struct ring_entry e = { 0 };
	struct rms_rec rec;
	int err = -ENOENT;

	k_mutex_lock(&lock, K_FOREVER);
	if (ready && next_ok(r, &e, sizeof(rec)) == 0) {
		size_t len = e.hdr.len - sizeof(rec);

		err = len > sizeof(m->values) ? -EMSGSIZE : ring_read(r, &e, 0, &rec, sizeof(rec));
		if (!err) {
			err = ring_read(r, &e, sizeof(rec), m->values, len);
		}
		m->boot_id = e.hdr.boot_id;
		m->seq = e.hdr.seq;
		m->t_last_us = rec.t_last_us;
		m->interval_ms = rec.interval_ms;
		m->n = rec.n;
		m->ch_mask = rec.ch_mask;
	}
	k_mutex_unlock(&lock);
	return err;
}

int store_raw_peek(struct store_raw_info *info)
{
	struct ring *r = &rings[STORE_RAW];
	struct ring_entry e = { 0 };
	struct raw_rec rec;
	int err = -ENOENT;

	k_mutex_lock(&lock, K_FOREVER);
	if (ready && next_ok(r, &e, sizeof(rec)) == 0) {
		err = ring_read(r, &e, 0, &rec, sizeof(rec));
		*info = (struct store_raw_info){
			.raw_id = e.hdr.seq, .boot_id = e.hdr.boot_id, .t_first_us = rec.t_first_us,
			.lsb_na = rec.lsb_na, .n_samples = rec.n_samples, .ch = rec.ch,
		};
	}
	k_mutex_unlock(&lock);
	return err;
}

int store_raw_read(uint32_t raw_id, uint16_t offset, uint16_t count, int32_t *samples)
{
	struct ring *r = &rings[STORE_RAW];
	struct ring_entry e = { 0 };
	uint8_t buf[3 * 16]; /* stückweise lesen, der Stack des Aufrufers ist klein */
	int err;

	k_mutex_lock(&lock, K_FOREVER);
	/*
	 * Bei jedem Stück neu suchen statt sich die Fundstelle zu merken: Zwischen zwei Aufrufen
	 * liegt ein Funkaustausch, und rec kann den Sektor inzwischen überschrieben haben.
	 */
	err = ready ? ring_next(r, &e) : -ENODEV;
	if (!err && e.hdr.seq != raw_id) {
		err = -ENOENT;
	}
	for (uint16_t i = 0; !err && i < count; i += 16u) {
		uint16_t n = MIN(16u, count - i);

		err = ring_read(r, &e, sizeof(struct raw_rec) + 3u * (offset + i), buf, 3u * n);
		for (uint16_t k = 0; !err && k < n; k++) {
			samples[i + k] = sign_extend(sys_get_le24(&buf[3u * k]), 23);
		}
	}
	k_mutex_unlock(&lock);
	return err;
}

uint32_t store_pending(enum store_kind kind)
{
	uint32_t n;

	k_mutex_lock(&lock, K_FOREVER);
	n = ready ? rings[kind].seq_next - 1u - rings[kind].ack : 0u;
	k_mutex_unlock(&lock);
	return n;
}

void store_ack(enum store_kind kind, uint32_t seq)
{
	k_mutex_lock(&lock, K_FOREVER);
	if (ready) {
		bool can_free = ring_ack(&rings[kind], seq);

		/* erst sichern, dann löschen, siehe Dateikopf */
		if (can_free || k_uptime_get() - saved_at >= ACK_SAVE_MS) {
			save();
		}
		if (can_free && ring_free_acked(&rings[kind]) != 0) {
			write_errors++;
		}
	}
	k_mutex_unlock(&lock);
}

uint32_t store_status_seq_next(void)
{
	uint32_t seq;

	k_mutex_lock(&lock, K_FOREVER);
	/* sofort sichern: Statusmeldungen liegen in keinem Ring, aus dem die Nummer hervorginge */
	seq = ++saved.status_seq;
	save();
	k_mutex_unlock(&lock);
	return seq;
}

void store_flush(void)
{
	k_mutex_lock(&lock, K_FOREVER);
	save();
	k_mutex_unlock(&lock);
}

void store_stats_get(struct store_stats *st)
{
	memset(st, 0, sizeof(*st));
	k_mutex_lock(&lock, K_FOREVER);
	st->write_errors = write_errors;
	for (unsigned int i = 0; ready && i < STORE_KINDS; i++) {
		st->next[i] = rings[i].seq_next;
		st->ack[i] = rings[i].ack;
		st->lost[i] = rings[i].lost;
		st->fill_pct[i] = ring_fill_pct(&rings[i]);
		st->formats += rings[i].formats;
	}
	k_mutex_unlock(&lock);
}
