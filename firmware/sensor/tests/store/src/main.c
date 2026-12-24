/*
 * Flash-Ringe: Nummern, Quittung, Neustart, Überlauf, boot_id-Grenze,
 * beschädigte Einträge. "Neustart" ist ein erneutes store_init().
 *
 * SPDX-License-Identifier: MIT
 */

#include <string.h>
#include <zephyr/drivers/flash.h>
#include <zephyr/drivers/flash/flash_simulator.h>
#include <zephyr/settings/settings.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/ztest.h>

#include "store.h"

/**
 * @brief Flash-Partition vollständig löschen.
 *
 * @param[in] id Kennung der Partition
 */
static void erase(uint8_t id)
{
	const struct flash_area *fa;

	zassert_ok(flash_area_open(id, &fa));
	zassert_ok(flash_area_flatten(fa, 0, fa->fa_size));
	flash_area_close(fa);
}

/**
 * @brief Vor jedem Test: leere Ringe, kein gesicherter Quittungsstand, boot_id 100.
 *
 * @param[in] f unbenutzt
 */
static void before(void *f)
{
	ARG_UNUSED(f);
	erase(PARTITION_ID(ev_log_partition));
	erase(PARTITION_ID(rms_log_partition));
	erase(PARTITION_ID(raw_log_partition));
	zassert_ok(settings_subsys_init());
	(void)settings_delete("nilm_st/ack");
	zassert_ok(store_init(100));
}

/**
 * @brief Unterscheidbare Events speichern: Zeit, Kanal und raw_id folgen aus der Nummer.
 *
 * @param[in] n Anzahl
 * @param[in] base Nummer des ersten, für t_start_us und raw_id
 */
static void put_events(uint32_t n, uint32_t base)
{
	for (uint32_t i = 0; i < n; i++) {
		struct nilm_event ev = {
			.t_start_us = 1000000ull * (base + i), .dur_ms = 20, .ch = (base + i) % 8u,
			.kind = NILM_EV_RISING, .i_pre_ma = 1, .i_post_ma = 65535,
			.i_os_ma = 3, .i_peak_ma = 100000, .raw_id = base + i,
		};

		zassert_ok(store_event_put(&ev));
	}
}

/**
 * @brief Zähler holen, als Wert für kurze Prüfungen.
 *
 * @return aktuelle Zähler
 */
static struct store_stats stats(void)
{
	struct store_stats st;

	store_stats_get(&st);
	return st;
}

ZTEST(store, test_events_bundle_and_ack)
{
	struct nilm_events m;

	zassert_equal(store_events_peek(&m, 14), -ENOENT);
	put_events(20, 1);
	zassert_ok(store_events_peek(&m, 14));
	zassert_equal(m.count, 14);
	zassert_equal(m.first_seq, 1, "neue Einheit beginnt bei 1 (FORMAT.md 1.4)");
	zassert_equal(m.boot_id, 100);
	zassert_equal(m.events[3].t_start_us, 4000000);
	zassert_equal(m.events[3].i_post_ma, 65535);
	zassert_equal(m.events[3].i_peak_ma, 100000);
	zassert_equal(m.events[3].raw_id, 4);
	/* ohne Quittung dasselbe Bündel noch einmal */
	zassert_ok(store_events_peek(&m, 14));
	zassert_equal(m.first_seq, 1);
	store_ack(STORE_EV, 14);
	zassert_ok(store_events_peek(&m, 14));
	zassert_equal(m.first_seq, 15);
	zassert_equal(m.count, 6);
	store_ack(STORE_EV, 99); /* Unsinn vom Pi: nie über die letzte Nummer hinaus */
	zassert_equal(store_pending(STORE_EV), 6);
	store_ack(STORE_EV, 20);
	zassert_equal(store_pending(STORE_EV), 0);
	zassert_equal(stats().fill_pct[STORE_EV], 0);
}

/* Alte und neue Einträge dürfen nicht in ein Paket: der Kopf trägt nur eine boot_id */
ZTEST(store, test_restart_and_boot_boundary)
{
	struct nilm_events m;

	put_events(5, 1);
	store_ack(STORE_EV, 2);
	store_flush();
	zassert_ok(store_init(200));
	put_events(3, 6);
	zassert_ok(store_events_peek(&m, 14));
	zassert_equal(m.first_seq, 3);
	zassert_equal(m.count, 3, "Bündel endet am Wechsel der boot_id");
	zassert_equal(m.boot_id, 100);
	store_ack(STORE_EV, 5);
	zassert_ok(store_events_peek(&m, 14));
	zassert_equal(m.first_seq, 6);
	zassert_equal(m.boot_id, 200);
}

/* Lieber doppelt senden als verlieren: der Pi erkennt Duplikate an der Nummer */
ZTEST(store, test_restart_without_saved_ack_resends)
{
	struct nilm_events m;

	put_events(5, 1);
	store_ack(STORE_EV, 5); /* < 60 s nach dem Start: noch nicht gesichert */
	zassert_ok(store_init(200));
	zassert_ok(store_events_peek(&m, 14));
	zassert_equal(m.first_seq, 1);
	zassert_equal(m.count, 5);
}

ZTEST(store, test_overflow_counts_lost)
{
	struct nilm_events m;
	struct store_stats st;

	put_events(1000, 1); /* 4 Sektoren zu ≈ 90 Einträgen */
	st = stats();
	zassert_equal(st.next[STORE_EV], 1001);
	zassert_true(st.lost[STORE_EV] > 500 && st.lost[STORE_EV] < 800, "%u", st.lost[STORE_EV]);
	zassert_true(st.fill_pct[STORE_EV] > 70);
	zassert_ok(store_events_peek(&m, 14));
	zassert_equal(m.first_seq, st.lost[STORE_EV] + 1, "weiter bei der ältesten vorhandenen Nummer");
	zassert_equal(m.events[0].t_start_us, 1000000ull * m.first_seq);
	/* Neustart: gleiche Nummern, nichts doppelt gezählt */
	zassert_ok(store_init(300));
	zassert_ok(store_events_peek(&m, 14));
	zassert_equal(m.first_seq, st.lost[STORE_EV] + 1);
	zassert_equal(stats().next[STORE_EV], 1001);
}

ZTEST(store, test_acked_sectors_are_freed)
{
	struct nilm_events m;

	/* zehnmal so viel wie hineinpasst, laufend quittiert: nichts geht verloren */
	for (uint32_t i = 0; i < 300; i++) {
		put_events(12, 12 * i + 1);
		zassert_ok(store_events_peek(&m, 14));
		zassert_equal(m.first_seq, 12 * i + 1);
		zassert_equal(m.count, 12);
		store_ack(STORE_EV, m.first_seq + m.count - 1);
	}
	zassert_equal(stats().lost[STORE_EV], 0);
	/* die höchste Nummer überlebt den Neustart, auch wenn alles quittiert ist */
	zassert_ok(store_init(200));
	zassert_equal(stats().next[STORE_EV], 3601);
}

/* Volle Reihe (30 x 8 Werte) und eine kurze mit zwei Kanälen kommen unverändert zurück */
ZTEST(store, test_rms_round_trip)
{
	static struct nilm_rms in = { .t_last_us = 77, .interval_ms = 1000, .n = 30, .ch_mask = 0xFF };
	static struct nilm_rms out;

	for (uint32_t i = 0; i < 240; i++) {
		in.values[i] = (uint16_t)(i * 7u);
	}
	zassert_ok(store_rms_put(&in));
	in.n = 2;
	in.ch_mask = 0x05;
	zassert_ok(store_rms_put(&in));
	zassert_ok(store_rms_peek(&out));
	zassert_equal(out.seq, 1);
	zassert_equal(out.n, 30);
	zassert_equal(out.t_last_us, 77);
	zassert_mem_equal(out.values, in.values, 480);
	store_ack(STORE_RMS, 1);
	zassert_ok(store_rms_peek(&out));
	zassert_equal(out.seq, 2);
	zassert_equal(out.ch_mask, 5);
	in.ch_mask = 0;
	zassert_equal(store_rms_put(&in), -EINVAL);
}

/* Vorzeichen, stückweises Lesen und ein Überlauf mit den großen Einträgen */
ZTEST(store, test_raw_windows)
{
	static uint8_t data[2880];
	int32_t s[160];
	struct store_raw_info in = { .t_first_us = 5, .lsb_na = 9050.5f, .n_samples = 960, .ch = 3 };
	struct store_raw_info out;

	for (uint32_t i = 0; i < 960; i++) {
		sys_put_le24((uint32_t)((int32_t)i * 1000 - 400000) & 0xFFFFFFu, &data[3 * i]);
	}
	for (uint32_t i = 1; i <= 30; i++) { /* 4 Sektoren zu 4 Fenstern */
		zassert_ok(store_raw_put(&in, data));
		zassert_equal(in.raw_id, i);
	}
	zassert_ok(store_raw_peek(&out));
	zassert_equal(out.raw_id, stats().lost[STORE_RAW] + 1);
	zassert_true(stats().lost[STORE_RAW] <= 18, "4 Fenster je 12-KB-Sektor");
	zassert_equal(out.n_samples, 960);
	zassert_equal(out.ch, 3);
	zassert_within(out.lsb_na, 9050.5f, 0.0f);
	zassert_ok(store_raw_read(out.raw_id, 800, 160, s));
	for (int32_t i = 0; i < 160; i++) {
		zassert_equal(s[i], (800 + i) * 1000 - 400000);
	}
	zassert_ok(store_raw_read(out.raw_id, 0, 1, s));
	zassert_equal(s[0], -400000);
	zassert_equal(store_raw_read(1, 0, 1, s), -ENOENT, "Fenster 1 ist überschrieben");
}

/* Ein gekipptes Byte kostet genau einen Eintrag, nicht den Ring */
ZTEST(store, test_corrupt_entry_is_skipped)
{
	const struct flash_area *fa;
	struct nilm_events m;
	uint8_t zero = 0;

	put_events(5, 1);
	zassert_ok(flash_area_open(PARTITION_ID(ev_log_partition), &fa));
	/* Sektorkopf 8 Byte, je Eintrag 1 + 40 + 1 Byte; ein Byte in Eintrag 3 löschen */
	zassert_ok(flash_area_write(fa, 8 + 2 * 42 + 1 + 14, &zero, 1));
	flash_area_close(fa);
	zassert_ok(store_events_peek(&m, 14));
	zassert_equal(m.count, 2, "Bündel endet vor der Lücke");
	store_ack(STORE_EV, 2);
	zassert_ok(store_events_peek(&m, 14));
	zassert_equal(m.first_seq, 4);
	zassert_equal(m.count, 2);
}

/* Fabrikneuer oder fremd beschriebener Flash darf die Einheit nicht blockieren */
ZTEST(store, test_foreign_content_is_reformatted)
{
	const struct flash_area *fa;
	uint8_t junk[64];

	memset(junk, 0x5A, sizeof(junk));
	erase(PARTITION_ID(ev_log_partition));
	zassert_ok(flash_area_open(PARTITION_ID(ev_log_partition), &fa));
	zassert_ok(flash_area_write(fa, 0, junk, sizeof(junk)));
	flash_area_close(fa);
	zassert_ok(store_init(1));
	zassert_equal(stats().formats, 1);
	put_events(1, 1);
	zassert_equal(store_pending(STORE_EV), 1);
}

ZTEST(store, test_status_seq_survives_restart)
{
	zassert_equal(store_status_seq_next(), 1);
	zassert_equal(store_status_seq_next(), 2);
	zassert_ok(store_init(2));
	zassert_equal(store_status_seq_next(), 3);
}

static const struct device *const flash = DEVICE_DT_GET(DT_CHOSEN(zephyr_flash_controller));

/**
 * @brief Löschen im Flash-Simulator: rms_log ist defekt, der Rest arbeitet normal.
 *
 * @param[in] dev Flash-Simulator
 * @param[in] off Anfang der Löscheinheit
 * @return 0 oder -EIO in rms_log
 */
static int erase_rms_broken(const struct device *dev, off_t off)
{
	size_t size;
	uint8_t *mem = flash_simulator_get_memory(dev, &size);

	if (off >= PARTITION_OFFSET(rms_log_partition) &&
	    off < PARTITION_OFFSET(rms_log_partition) + PARTITION_SIZE(rms_log_partition)) {
		return -EIO;
	}
	/* mit eigenem Rückruf löscht der Simulator nicht mehr selbst */
	memset(&mem[off], 0xFF, flash_simulator_get_params(dev)->erase_unit);
	return 0;
}

/*
 * Ein Start mit defektem Flash darf den gesicherten Quittungsstand nicht mit 0 überschreiben,
 * sonst vergibt der nächste gute Start bei leerem Ring wieder Nummern ab 1.
 */
ZTEST(store, test_failed_init_keeps_saved_ack)
{
	static const struct flash_simulator_cb broken = { .erase_unit = erase_rms_broken };
	static const struct nilm_rms row = { .interval_ms = 1000, .n = 1, .ch_mask = 1 };
	const struct flash_area *fa;
	uint8_t junk[64];

	for (int i = 0; i < 3; i++) {
		zassert_ok(store_rms_put(&row));
	}
	store_ack(STORE_RMS, 3);
	put_events(5, 1);
	store_ack(STORE_EV, 5);
	store_flush();
	zassert_equal(store_status_seq_next(), 1);

	/* rms_log unlesbar und nicht löschbar: store_init() bricht nach ev_log ab */
	memset(junk, 0x5A, sizeof(junk));
	zassert_ok(flash_area_open(PARTITION_ID(rms_log_partition), &fa));
	zassert_ok(flash_area_erase(fa, 0, 4096));
	zassert_ok(flash_area_write(fa, 0, junk, sizeof(junk)));
	flash_area_close(fa);
	flash_simulator_set_callbacks(flash, &broken);
	zassert_not_equal(store_init(200), 0);
	zassert_equal(store_status_seq_next(), 2, "Statusnummer läuft weiter");
	store_flush();
	flash_simulator_set_callbacks(flash, NULL);

	/* rms_log wird jetzt neu angelegt: leer, nur die Settings kennen den Stand */
	zassert_ok(store_init(300));
	zassert_equal(stats().ack[STORE_RMS], 3);
	zassert_equal(stats().next[STORE_RMS], 4);
	zassert_equal(stats().ack[STORE_EV], 5);
	zassert_equal(store_status_seq_next(), 3);
}

ZTEST_SUITE(store, NULL, NULL, before, NULL, NULL);
