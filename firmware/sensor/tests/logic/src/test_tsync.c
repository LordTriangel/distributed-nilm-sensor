/*
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/ztest.h>

#include "tsync.h"

static struct tsync s;
static uint8_t buf[64];

static void before(void *f)
{
	ARG_UNUSED(f);
	tsync_init(&s, 7, 0xABCD);
}

static struct nilm_sync_req request(uint64_t t1)
{
	struct nilm_sync_req m;

	zassert_equal(tsync_request(&s, t1, buf, sizeof(buf)), NILM_SYNC_REQ_LEN);
	zassert_ok(nilm_sync_req_decode(buf, NILM_SYNC_REQ_LEN, &m));
	return m;
}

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
