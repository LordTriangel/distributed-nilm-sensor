/*
 * Umsetzung zu tsync.h; dort steht die Beschreibung der öffentlichen Funktionen.
 *
 * SPDX-License-Identifier: MIT
 */

#include <string.h>

#include "tsync.h"

void tsync_init(struct tsync *s, uint16_t unit_id, uint32_t boot_id)
{
	memset(s, 0, sizeof(*s));
	s->unit_id = unit_id;
	s->boot_id = boot_id;
	s->prev_seq = NILM_SEQ_NONE;
}

int tsync_request(struct tsync *s, uint64_t t1_us, uint8_t *buf, size_t cap)
{
	const struct nilm_sync_req m = {
		.type = NILM_SYNC_REQ, .unit_id = s->unit_id, .boot_id = s->boot_id, .seq = s->seq,
		.prev_seq = s->prev_seq, .t1_us = t1_us, .prev_t4_us = s->prev_t4_us,
	};
	int n = nilm_sync_req_encode(&m, buf, cap);

	if (n > 0) {
		s->seq++;
		s->sent++;
	}
	return n;
}

int tsync_followup(struct tsync *s, uint8_t *buf, size_t cap)
{
	const struct nilm_sync_req m = {
		.type = NILM_SYNC_FOLLOWUP, .unit_id = s->unit_id, .boot_id = s->boot_id,
		.prev_seq = s->prev_seq, .prev_t4_us = s->prev_t4_us,
	};

	return s->prev_seq == NILM_SEQ_NONE ? 0 : nilm_sync_req_encode(&m, buf, cap);
}

bool tsync_response(struct tsync *s, const uint8_t *buf, size_t len, uint64_t t4_us)
{
	struct nilm_sync_resp m;

	if (nilm_sync_resp_decode(buf, len, &m) != NILM_PROTO_OK || m.unit_id != s->unit_id ||
	    m.boot_id != s->boot_id || m.seq >= s->seq) {
		return false;
	}
	if (s->prev_seq != NILM_SEQ_NONE && m.seq <= s->prev_seq) {
		return false; /* doppelt oder von einer späteren Antwort überholt */
	}
	s->prev_seq = m.seq;
	s->prev_t4_us = t4_us;
	s->last_ok_us = t4_us;
	s->last_utc_ns = m.t3_utc_ns;
	s->answered++;
	return true;
}
