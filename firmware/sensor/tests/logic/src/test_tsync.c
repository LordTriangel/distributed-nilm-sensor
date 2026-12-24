/*
 * Buchführung des Zeitabgleichs (tsync): Nummern, t4 im nächsten Paket,
 * Abweisen fremder und veralteter Antworten.
 *
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/ztest.h>

#include "tsync.h"

static struct tsync s;
static uint8_t buf[64];

/**
 * @brief Vor jedem Test: neuer Start, Einheit 7, boot_id 0xABCD.
 *
 * @param[in] f unbenutzt
 */
static void before(void *f)
{
	ARG_UNUSED(f);
	tsync_init(&s, 7, 0xABCD);
}

/**
 * @brief Anfrage bauen und so lesen, wie der Pi sie sieht.
 *
 * @param[in] t1 Sendezeit in us
 * @return gelesene Anfrage
 */
static struct nilm_sync_req request(uint64_t t1)
{
	struct nilm_sync_req m;

	zassert_equal(tsync_request(&s, t1, buf, sizeof(buf)), NILM_SYNC_REQ_LEN);
	zassert_ok(nilm_sync_req_decode(buf, NILM_SYNC_REQ_LEN, &m));
	return m;
}

/**
 * @brief Antwort des Pi nachstellen und an tsync geben.
 *
 * @param[in] boot gespiegelte boot_id
 * @param[in] seq gespiegelte Nummer
 * @param[in] t4 Empfangszeit in us
 * @return true, wenn tsync sie annimmt
 */
static bool answer(uint32_t boot, uint32_t seq, uint64_t t4)
{
	const struct nilm_sync_resp r = { .unit_id = 7, .boot_id = boot, .seq = seq, .t2_utc_ns = 1,
					  .t3_utc_ns = 2 };

	zassert_equal(nilm_sync_resp_encode(&r, buf, sizeof(buf)), NILM_SYNC_RESP_LEN);
	return tsync_response(&s, buf, NILM_SYNC_RESP_LEN, t4);
}

ZTEST(tsync, test_series_carries_previous_t4)
{
	struct nilm_sync_req m = request(100);

	zassert_equal(m.seq, 0);
	zassert_equal(m.prev_seq, NILM_SEQ_NONE);
	zassert_true(answer(0xABCD, 0, 150));
	m = request(200);
	zassert_equal(m.seq, 1);
	zassert_equal(m.prev_seq, 0);
	zassert_equal(m.prev_t4_us, 150);
	/* Antwort auf 1 verloren: prev bleibt stehen */
	m = request(300);
	zassert_equal(m.prev_seq, 0);
	zassert_true(answer(0xABCD, 2, 350));
	zassert_equal(tsync_followup(&s, buf, sizeof(buf)), NILM_SYNC_REQ_LEN);
	zassert_ok(nilm_sync_req_decode(buf, NILM_SYNC_REQ_LEN, &m));
	zassert_equal(m.type, NILM_SYNC_FOLLOWUP);
	zassert_equal(m.prev_seq, 2);
	zassert_equal(m.prev_t4_us, 350);
}

ZTEST(tsync, test_foreign_stale_and_duplicate_answers)
{
	zassert_equal(tsync_followup(&s, buf, sizeof(buf)), 0, "ohne Antwort kein Nachtrag");
	(void)request(100);
	(void)request(200);
	zassert_false(answer(0x9999, 0, 150), "andere Epoche");
	zassert_false(answer(0xABCD, 5, 150), "nie gefragt");
	zassert_true(answer(0xABCD, 1, 250));
	zassert_false(answer(0xABCD, 1, 260), "doppelt");
	zassert_false(answer(0xABCD, 0, 270), "überholt");
	zassert_equal(s.prev_t4_us, 250);
	zassert_equal(s.last_ok_us, 250);
	zassert_equal(s.last_utc_ns, 2, "t3 der letzten gültigen Antwort");
	zassert_false(tsync_response(&s, buf, 10, 300), "abgeschnitten");
	zassert_equal(s.answered, 1);
}

ZTEST_SUITE(tsync, NULL, NULL, before, NULL, NULL);
