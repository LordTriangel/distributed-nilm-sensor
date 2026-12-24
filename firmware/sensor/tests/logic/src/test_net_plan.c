/*
 * Sendeplanung (net_plan) mit vorgegebener Zeit: Rangfolge, Bündelzeit,
 * Verhalten bei fehlender Antwort, Ablehnung und überlastetem Pi, Teilen
 * einer RMS-Reihe.
 *
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/ztest.h>

#include "net_plan.h"

static const struct net_plan_cfg C = {
	.bundle_ms = 5000, .sync_ms = 60000, .status_ms = 600000, .max_payload = 512,
};
static struct net_plan p;
static uint32_t w; /* Wartezeit aus dem letzten net_plan_next(), ms */

/**
 * @brief Vor jedem Test: frisch angemeldet, Status und erste Serie sind erledigt.
 *
 * @param[in] f unbenutzt
 */
static void before(void *f)
{
	ARG_UNUSED(f);
	net_plan_init(&p, 0);
	zassert_false(net_plan_done(&p, &C, NET_STATUS, NET_OK, 0));
	zassert_false(net_plan_done(&p, &C, NET_SYNC, NET_OK, 0));
}

ZTEST(net_plan, test_first_status_then_sync)
{
	net_plan_init(&p, 100);
	zassert_equal(net_plan_next(&p, &C, 100, &w), NET_STATUS);
	(void)net_plan_done(&p, &C, NET_STATUS, NET_OK, 200);
	zassert_equal(net_plan_next(&p, &C, 200, &w), NET_SYNC);
}

ZTEST(net_plan, test_events_wait_for_bundle)
{
	p.pending_ev = 1;
	zassert_equal(net_plan_next(&p, &C, 1000, &w), NET_WAIT);
	zassert_equal(w, 5000);
	p.pending_ev = 3;
	zassert_equal(net_plan_next(&p, &C, 5999, &w), NET_WAIT);
	zassert_equal(w, 1, "die Bündelzeit läuft ab dem ersten Event");
	zassert_equal(net_plan_next(&p, &C, 6000, &w), NET_EVENTS);
}

ZTEST(net_plan, test_full_bundle_goes_at_once)
{
	p.pending_ev = 14;
	zassert_equal(net_plan_next(&p, &C, 1000, &w), NET_EVENTS);
	(void)net_plan_done(&p, &C, NET_EVENTS, NET_OK, 1100);
	p.pending_ev = 2; /* Rest wartet wieder */
	zassert_equal(net_plan_next(&p, &C, 1100, &w), NET_WAIT);
	p.want_send = true; /* Taste OK */
	zassert_equal(net_plan_next(&p, &C, 1200, &w), NET_EVENTS);
}

ZTEST(net_plan, test_order_events_rms_raw)
{
	p.pending_ev = 14;
	p.pending_rms = 1;
	p.pending_raw = 1;
	zassert_equal(net_plan_next(&p, &C, 1000, &w), NET_EVENTS);
	p.pending_ev = 0;
	zassert_equal(net_plan_next(&p, &C, 1000, &w), NET_RMS);
	p.pending_rms = 0;
	zassert_equal(net_plan_next(&p, &C, 1000, &w), NET_RAW);
	/* Zeitabgleich geht vor Rohdaten, sonst fehlt er beim Nachsenden stundenlang */
	zassert_equal(net_plan_next(&p, &C, 60000, &w), NET_SYNC);
}

/*
 * Messdaten gehen nicht verloren, nur weil der Pi lange weg ist. Die ersten Versuche folgen
 * sofort aufeinander, danach spart eine feste Pause Akku.
 */
ZTEST(net_plan, test_timeout_repeats_forever)
{
	int64_t now = 1000;

	p.pending_ev = 14;
	for (uint32_t i = 1; i <= 25; i++) { /* endet vor dem nächsten Status */
		zassert_equal(net_plan_next(&p, &C, now, &w), NET_EVENTS);
		zassert_false(net_plan_done(&p, &C, NET_EVENTS, NET_NO_ANSWER, now));
		if (i >= NET_SILENT_AFTER) {
			zassert_equal(net_plan_next(&p, &C, now, &w), NET_WAIT);
			zassert_equal(w, NET_SILENT_MS, "Pause wächst nicht");
			now += w;
		}
	}
	/* eine Antwort genügt, auch eine Ablehnung: der Pi ist wieder da */
	(void)net_plan_done(&p, &C, NET_EVENTS, NET_REJECTED, now);
	zassert_false(net_plan_done(&p, &C, NET_EVENTS, NET_NO_ANSWER, now));
	zassert_equal(net_plan_next(&p, &C, now, &w), NET_EVENTS);
}

/* Eine neue Anmeldung am Netz wartet keine alte Pause ab */
ZTEST(net_plan, test_attach_ends_pause)
{
	p.want_hello = true;
	for (uint32_t i = 0; i < NET_SILENT_AFTER; i++) {
		zassert_equal(net_plan_next(&p, &C, 1000, &w), NET_HELLO);
		(void)net_plan_done(&p, &C, NET_HELLO, NET_NO_ANSWER, 1000);
	}
	zassert_equal(net_plan_next(&p, &C, 1000, &w), NET_WAIT);
	net_plan_attached(&p);
	zassert_equal(net_plan_next(&p, &C, 1000, &w), NET_HELLO);
	(void)net_plan_done(&p, &C, NET_HELLO, NET_NO_ANSWER, 1000);
	zassert_equal(net_plan_next(&p, &C, 1000, &w), NET_HELLO, "zählt neu");
}

/* Das Hello geht allem vor, hält aber nach drei Ablehnungen die Daten nicht auf */
ZTEST(net_plan, test_rejected_hello_lets_data_pass)
{
	p.pending_ev = 14;
	p.rejects = 2; /* Rest einer anderen Aufgabe */
	p.last = NET_EVENTS;
	p.want_hello = true;
	for (int i = 0; i < 3; i++) {
		zassert_equal(net_plan_next(&p, &C, 1000, &w), NET_HELLO);
		zassert_equal(net_plan_done(&p, &C, NET_HELLO, NET_REJECTED, 1000), i == 2);
	}
	zassert_false(p.want_hello);
	zassert_equal(net_plan_next(&p, &C, 1000, &w), NET_EVENTS);
}

ZTEST(net_plan, test_unanswered_sync_does_not_block_data)
{
	p.pending_rms = 1;
	zassert_equal(net_plan_next(&p, &C, 60000, &w), NET_SYNC);
	(void)net_plan_done(&p, &C, NET_SYNC, NET_NO_ANSWER, 62000);
	zassert_equal(net_plan_next(&p, &C, 62000, &w), NET_RMS);
	p.pending_rms = 0;
	zassert_equal(net_plan_next(&p, &C, 62000, &w), NET_WAIT);
	zassert_equal(w, 10000);
}

/* Ohne Zeitdienst fordert der Pi mit jeder Quittung einen Abgleich an */
ZTEST(net_plan, test_requested_sync_respects_lockout)
{
	p.pending_rms = 1;
	p.want_sync = true;
	zassert_equal(net_plan_next(&p, &C, 1000, &w), NET_SYNC);
	(void)net_plan_done(&p, &C, NET_SYNC, NET_NO_ANSWER, 2000);
	p.want_sync = true;
	zassert_equal(net_plan_next(&p, &C, 2000, &w), NET_RMS);
	p.pending_rms = 0;
	zassert_equal(net_plan_next(&p, &C, 2000, &w), NET_WAIT);
	zassert_equal(w, NET_LATER_MS);
	zassert_equal(net_plan_next(&p, &C, 2000 + NET_LATER_MS, &w), NET_SYNC);
	/* nach einer beantworteten Serie gilt eine Anforderung sofort */
	(void)net_plan_done(&p, &C, NET_SYNC, NET_OK, 13000);
	p.want_sync = true;
	zassert_equal(net_plan_next(&p, &C, 13000, &w), NET_SYNC);
}

/* Eine Nachricht, die der Pi nie annimmt, darf die folgenden nicht aufhalten */
ZTEST(net_plan, test_dropped_after_three_rejects)
{
	p.pending_ev = 14;
	for (int i = 0; i < 3; i++) {
		zassert_equal(net_plan_next(&p, &C, 1000, &w), NET_EVENTS);
		zassert_equal(net_plan_done(&p, &C, NET_EVENTS, NET_REJECTED, 1000), i == 2);
	}
	zassert_false(net_plan_done(&p, &C, NET_EVENTS, NET_REJECTED, 1000), "zählt neu");
}

/* 5.xx: Pause statt Dauerfeuer, danach dieselbe Aufgabe */
ZTEST(net_plan, test_server_busy_waits)
{
	p.pending_ev = 14;
	(void)net_plan_done(&p, &C, NET_EVENTS, NET_LATER, 1000);
	zassert_equal(net_plan_next(&p, &C, 1000, &w), NET_WAIT);
	zassert_equal(w, NET_LATER_MS);
	zassert_equal(net_plan_next(&p, &C, 1000 + NET_LATER_MS, &w), NET_EVENTS);
}

/* Ein Fehler im eigenen Flash betrifft nur diese Datenart */
ZTEST(net_plan, test_unreadable_entry_pauses_only_its_kind)
{
	p.pending_ev = 14;
	p.pending_rms = 1;
	(void)net_plan_done(&p, &C, NET_RMS, NET_UNREADABLE, 1000);
	zassert_equal(net_plan_next(&p, &C, 1000, &w), NET_EVENTS);
	(void)net_plan_done(&p, &C, NET_EVENTS, NET_UNREADABLE, 2000);
	p.pending_raw = 1;
	zassert_equal(net_plan_next(&p, &C, 2000, &w), NET_RAW);
	(void)net_plan_done(&p, &C, NET_RAW, NET_UNREADABLE, 3000);
	/* alle drei pausieren: warten bis zur ersten, nicht mit 0 ms im Kreis laufen */
	zassert_equal(net_plan_next(&p, &C, 3000, &w), NET_WAIT);
	zassert_equal(w, 1000 + NET_LATER_MS - 3000);
	p.want_status = true;
	zassert_equal(net_plan_next(&p, &C, 3000, &w), NET_STATUS);
	(void)net_plan_done(&p, &C, NET_STATUS, NET_OK, 3000);
	p.want_sync = true;
	zassert_equal(net_plan_next(&p, &C, 3000, &w), NET_SYNC);
	(void)net_plan_done(&p, &C, NET_SYNC, NET_OK, 3000);
	zassert_equal(net_plan_next(&p, &C, 1000 + NET_LATER_MS, &w), NET_RMS);
	zassert_equal(net_plan_next(&p, &C, 2000 + NET_LATER_MS, &w), NET_EVENTS);
	p.pending_ev = p.pending_rms = 0;
	zassert_equal(net_plan_next(&p, &C, 3000 + NET_LATER_MS, &w), NET_RAW);
}

/* Die Teile ergeben zusammen genau die Reihe, mit denselben Zeiten je Zeitpunkt */
ZTEST(net_plan, test_rms_parts)
{
	static struct nilm_rms all, part;
	static uint8_t buf[NILM_MAX_PAYLOAD];
	static const struct { uint16_t max_payload; uint8_t mask, points; } sets[] = {
		{ 512, 0xFF, 30 }, { 200, 0xFF, 11 }, { 146, 0xFF, 7 }, { 146, 0x05, 30 },
	};

	for (size_t s = 0; s < ARRAY_SIZE(sets); s++) {
		uint8_t k = (uint8_t)POPCOUNT(sets[s].mask);
		uint8_t max = net_plan_rms_max(sets[s].max_payload, sets[s].mask);
		uint32_t next = 0;

		all = (struct nilm_rms){ .unit_id = 7, .boot_id = 9, .seq = 42, .n = 30,
					 .t_last_us = 100000000, .interval_ms = 2000,
					 .ch_mask = sets[s].mask };
		for (uint32_t i = 0; i < 30u * k; i++) {
			all.values[i] = (uint16_t)(1000u + i);
		}
		zassert_equal(MIN(max, 30), sets[s].points);
		while (next < all.n) {
			net_plan_rms_part(&all, (uint8_t)next, max, &part);
			zassert_true(part.n >= 1 && part.n <= max);
			zassert_true(nilm_rms_encode(&part, buf, sizeof(buf)) <= sets[s].max_payload);
			zassert_equal(part.seq, 42);
			zassert_equal(part.boot_id, 9);
			for (uint32_t i = 0; i < part.n; i++) {
				zassert_equal(part.t_last_us - (part.n - 1u - i) * 2000000ull,
					      all.t_last_us - (29u - (next + i)) * 2000000ull);
			}
			zassert_mem_equal(part.values, &all.values[next * k],
					  part.n * k * sizeof(part.values[0]));
			next += part.n;
		}
		zassert_equal(next, all.n);
	}
	zassert_equal(net_plan_rms_max(30, 0xFF), 1, "nie 0, sonst käme die Reihe nie voran");
	zassert_equal(net_plan_rms_max(512, 0x01), 244);
}

ZTEST(net_plan, test_sizes_and_backoff)
{
	zassert_equal(net_plan_ev_max(512), 14);
	zassert_equal(net_plan_ev_max(200), 5);
	zassert_equal(net_plan_raw_max(512), 160);
	zassert_equal(net_plan_raw_max(200), 56);
	zassert_equal(net_plan_backoff_ms(0), 10000);
	zassert_equal(net_plan_backoff_ms(4), 160000);
	zassert_equal(net_plan_backoff_ms(5), 300000);
	zassert_equal(net_plan_backoff_ms(4000), 300000);
}

ZTEST_SUITE(net_plan, NULL, NULL, before, NULL, NULL);
