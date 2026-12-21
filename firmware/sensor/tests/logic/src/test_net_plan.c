/*
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/ztest.h>

#include "net_plan.h"

static const struct net_plan_cfg C = {
	.bundle_ms = 5000, .sync_ms = 60000, .status_ms = 600000, .max_payload = 512,
};
static struct net_plan p;
static uint32_t w;

/* frisch angemeldet: Status und erste Serie sind erledigt */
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

ZTEST(net_plan, test_timeout_repeats_forever)
{
	p.pending_ev = 14;
	for (int i = 0; i < 100; i++) {
		zassert_equal(net_plan_next(&p, &C, 1000, &w), NET_EVENTS);
		zassert_false(net_plan_done(&p, &C, NET_EVENTS, NET_NO_ANSWER, 1000));
	}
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

ZTEST(net_plan, test_dropped_after_three_rejects)
{
	p.pending_ev = 14;
	for (int i = 0; i < 3; i++) {
		zassert_equal(net_plan_next(&p, &C, 1000, &w), NET_EVENTS);
		zassert_equal(net_plan_done(&p, &C, NET_EVENTS, NET_REJECTED, 1000), i == 2);
	}
	zassert_false(net_plan_done(&p, &C, NET_EVENTS, NET_REJECTED, 1000), "zählt neu");
}

ZTEST(net_plan, test_server_busy_waits)
{
	p.pending_ev = 14;
	(void)net_plan_done(&p, &C, NET_EVENTS, NET_LATER, 1000);
	zassert_equal(net_plan_next(&p, &C, 1000, &w), NET_WAIT);
	zassert_equal(w, NET_LATER_MS);
	zassert_equal(net_plan_next(&p, &C, 1000 + NET_LATER_MS, &w), NET_EVENTS);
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
