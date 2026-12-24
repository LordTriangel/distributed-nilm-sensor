/*
 * Neustartgrund: Bits von hwinfo und Marke des Task-Watchdogs auf die Kodes
 * aus FORMAT.md 6.
 *
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/drivers/hwinfo.h>
#include <zephyr/ztest.h>

#include "reset_reason.h"

/* Die Zahlen stehen im Protokoll und in der Datenbank des Pi, sie dürfen sich nicht verschieben */
ZTEST(reset_reason, test_codes_match_format)
{
	zassert_equal(reset_reason_map(RESET_DEBUG, false), 0, "unbekannt");
	zassert_equal(reset_reason_map(0, false), 1, "Einschalten ohne Bit");
	zassert_equal(reset_reason_map(RESET_POR, false), 1);
	zassert_equal(reset_reason_map(RESET_PIN, false), 2);
	zassert_equal(reset_reason_map(RESET_WATCHDOG, false), 3);
	zassert_equal(reset_reason_map(RESET_SOFTWARE, false), 4);
	zassert_equal(reset_reason_map(RESET_BROWNOUT, false), 5);
	zassert_equal(reset_reason_map(RESET_CPU_LOCKUP, false), 6);
	zassert_equal(reset_reason_map(RESET_LOW_POWER_WAKE, false), 7);
	zassert_equal(reset_reason_map(RESET_WATCHDOG | RESET_SOFTWARE | RESET_PIN, false), 3);
}

ZTEST(reset_reason, test_task_watchdog_mark)
{
	zassert_equal(reset_reason_map(RESET_SOFTWARE, true), 3, "Neustart durch den Task-Watchdog");
	zassert_equal(reset_reason_map(RESET_PIN, true), 2, "Marke ohne Software-Reset ist alt");
	zassert_equal(reset_reason_map(0, true), 1, "Zufall im RAM nach dem Einschalten");
}

ZTEST_SUITE(reset_reason, NULL, NULL, NULL, NULL, NULL);
