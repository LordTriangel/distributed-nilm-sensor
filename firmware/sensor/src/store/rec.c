/*
 * Schreiber-Thread, Beschreibung in rec.h.
 *
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "cfg.h"
#include "net.h"
#include "rec.h"
#include "rms_pack.h"
#include "store.h"

LOG_MODULE_REGISTER(rec, LOG_LEVEL_INF);

#define REC_STACK    2560
#define REC_PRIORITY K_PRIO_PREEMPT(3)

enum rec_what { REC_EVENT, REC_RMS, REC_FLUSH, REC_SYNC };

/* Auftrag in der Warteschlange */
struct rec_item {
	uint8_t what;          /* enum rec_what, wählt das Glied der Union */
	uint8_t mask;          /* nur REC_RMS: freigegebene Kanäle */
	struct det_slot *slot; /* nur REC_EVENT: Rohdatenfenster oder NULL */
	union {
		struct nilm_event ev;
		struct {
			uint64_t t_us;
			uint16_t ma[NILM_N_CH];
		} rms;
	};
};

/* Platz für einen Schwung Events auf allen Kanälen, während ein Sektor gelöscht wird */
K_MSGQ_DEFINE(rec_q, sizeof(struct rec_item), 32, 8);
static K_SEM_DEFINE(sync_sem, 0, 1); /* REC_SYNC ist abgearbeitet */
static atomic_t dropped;

/**
 * @brief Auftrag in die Warteschlange stellen; ist sie voll, verwerfen und zählen.
 *
 * @param[in] it Auftrag; wird kopiert
 */
static void put(const struct rec_item *it)
{
	if (k_msgq_put(&rec_q, it, K_NO_WAIT) != 0) {
		(void)atomic_inc(&dropped);
		if (it->slot != NULL) {
			/* sonst bliebe das Fenster für det für immer belegt */
			it->slot->state = DET_SLOT_FREE;
		}
	}
}

void rec_event(const struct nilm_event *ev, struct det_slot *slot)
{
	put(&(struct rec_item){ .what = REC_EVENT, .slot = slot, .ev = *ev });
}

void rec_rms(uint64_t t_us, const uint16_t ma[NILM_N_CH], uint8_t ch_mask)
{
	struct rec_item it = { .what = REC_RMS, .mask = ch_mask };

	it.rms.t_us = t_us;
	memcpy(it.rms.ma, ma, sizeof(it.rms.ma));
	put(&it);
}

void rec_flush(void)
{
	put(&(struct rec_item){ .what = REC_FLUSH });
}

int rec_sync(k_timeout_t timeout)
{
	const struct rec_item it = { .what = REC_SYNC };
	k_timepoint_t end = sys_timepoint_calc(timeout);

	k_sem_reset(&sync_sem);
	/* anders als put(): auf Platz warten, denn dieser Auftrag darf nicht verloren gehen */
	if (k_msgq_put(&rec_q, &it, timeout) != 0) {
		return -EAGAIN;
	}
	return k_sem_take(&sync_sem, sys_timepoint_timeout(end)) ? -EAGAIN : 0;
}

uint32_t rec_dropped(void)
{
	return (uint32_t)atomic_get(&dropped);
}

/**
 * @brief Event speichern, vorher sein Rohdatenfenster: das Event trägt dessen Nummer.
 *
 * @param[in,out] it Auftrag mit Event und Fenster (oder NULL)
 */
static void write_event(struct rec_item *it)
{
	int err;

	it->ev.flags &= (uint8_t)~NILM_EVF_RAW;
	if (it->slot != NULL) {
		/* erst das Fenster: das Event trägt dessen Nummer */
		struct store_raw_info info = {
			.t_first_us = it->slot->t_first_us, .lsb_na = it->slot->lsb_na,
			.n_samples = it->slot->n, .ch = it->slot->ch,
		};

		err = store_raw_put(&info, it->slot->data);
		it->slot->state = DET_SLOT_FREE;
		if (!err) {
			it->ev.raw_id = info.raw_id;
			it->ev.flags |= NILM_EVF_RAW;
		} else {
			LOG_ERR("Rohdatenfenster nicht gespeichert (%d)", err);
		}
	}
	err = store_event_put(&it->ev);
	if (err) {
		LOG_ERR("Event nicht gespeichert (%d)", err);
	}
	net_kick();
}

/**
 * @brief Schreiber-Thread: Aufträge der Reihe nach in den Flash schreiben.
 *
 * @param[in] p1 unbenutzt
 * @param[in] p2 unbenutzt
 * @param[in] p3 unbenutzt
 */
static void rec_thread(void *p1, void *p2, void *p3)
{
	static struct rms_pack pack;
	uint32_t cfg_seen = 0;
	static struct cfg cfg;
	struct rec_item it;

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	rms_pack_init(&pack, 1000);
	for (;;) {
		bool full = false;

		(void)k_msgq_get(&rec_q, &it, K_FOREVER);
		if (cfg_seen != cfg_gen()) {
			cfg_seen = cfg_gen();
			cfg_get(&cfg);
		}
		switch (it.what) {
		case REC_EVENT:
			write_event(&it);
			break;
		case REC_RMS:
			full = rms_pack_add(&pack, it.rms.t_us, it.rms.ma, it.mask,
					    cfg.op.rms_interval_ms);
			break;
		default:
			full = rms_pack_flush(&pack);
			break;
		}
		if (full) {
			int err = store_rms_put(&pack.out);

			if (err) {
				LOG_ERR("RMS-Reihe nicht gespeichert (%d)", err);
			}
			net_kick();
		}
		if (it.what == REC_SYNC) {
			k_sem_give(&sync_sem); /* erst nach dem Schreiben der Reihe */
		}
	}
}

K_THREAD_STACK_DEFINE(rec_stack, REC_STACK);
static struct k_thread rec_tcb;

void rec_start(void)
{
	k_tid_t tid = k_thread_create(&rec_tcb, rec_stack, K_THREAD_STACK_SIZEOF(rec_stack),
				      rec_thread, NULL, NULL, NULL, REC_PRIORITY, K_FP_REGS,
				      K_NO_WAIT);

	(void)k_thread_name_set(tid, "rec");
}
