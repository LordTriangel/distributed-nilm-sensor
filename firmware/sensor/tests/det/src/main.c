/*
 * Thread det mit nachgebildeten Nachbarn: Übernahme von Konfiguration und
 * Offset, Neustart des ADC, Verhalten beim Anhalten. Jeder Test gibt Blöcke
 * von Hand hinein; der Thread arbeitet sie sofort ab (höhere Priorität).
 *
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <math.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/ztest.h>

#include "acq.h"
#include "cfg.h"
#include "det.h"
#include "diag.h"
#include "rec.h"

#define LSB_MA 0.01f /* rund: 100 LSB = 1 mA */

K_MSGQ_DEFINE(blocks, sizeof(struct acq_block), 1, 4);
static uint8_t data[ADC_N_BLOCK * ADS_FRAME_BYTES];
static struct acq_block blk;
static uint32_t phase; /* laufender Abtastwert des Sinus */

/* Nachgebildete Nachbarn */
static struct cfg cur;
static uint32_t gen;
static struct adc_offset ofs;
static uint32_t starts, restarts, flushes, n_events;
static bool running;
static struct nilm_event last_ev;

int acq_block_get(struct acq_block *b, k_timeout_t timeout)
{
	return k_msgq_get(&blocks, b, timeout);
}

uint32_t acq_block_check(const struct acq_block *b, uint32_t *n_crc)
{
	ARG_UNUSED(b);
	*n_crc = 0;
	return 0;
}

void acq_stats_get(struct acq_stats *st)
{
	memset(st, 0, sizeof(*st));
	st->running = running;
}

int acq_restart(void)
{
	restarts++;
	return running ? 0 : -ECANCELED;
}

int acq_recover(void)
{
	return -ENODEV;
}

void acq_gain_set(const uint8_t gain[ADS_CHANNELS])
{
	ARG_UNUSED(gain);
}

const struct adc_offset *acq_start_offset(void)
{
	return &ofs;
}

uint32_t acq_start_count(void)
{
	return starts;
}

float adc_lsb_na(uint8_t gain, float cal_gain)
{
	return LSB_MA * 1e6f / gain * cal_gain;
}

void cfg_get(struct cfg *c)
{
	*c = cur;
}

uint32_t cfg_gen(void)
{
	return gen;
}

void rec_event(const struct nilm_event *ev, struct det_slot *slot)
{
	last_ev = *ev;
	n_events++;
	if (slot != NULL) {
		slot->state = DET_SLOT_FREE;
	}
}

void rec_rms(uint64_t t_us, const uint16_t ma[NILM_N_CH], uint8_t ch_mask)
{
	ARG_UNUSED(t_us);
	ARG_UNUSED(ma);
	ARG_UNUSED(ch_mask);
}

void rec_flush(void)
{
	flushes++;
}

void diag_alive(enum diag_wdt ch)
{
	ARG_UNUSED(ch);
}

void diag_wdt_suspend(enum diag_wdt ch)
{
	ARG_UNUSED(ch);
}

/**
 * @brief Einen Block mit 50-Hz-Strom auf Kanal 0 an den Thread geben und abarbeiten lassen.
 *
 * @param[in] ma Effektivwert in mA bei PGA 1
 * @param[in] dc Gleichanteil in LSB
 * @param[in] flags ACQ_BLK_F_*
 */
static void block(float ma, int32_t dc, uint16_t flags)
{
	memset(data, 0, sizeof(data));
	for (uint32_t i = 0; i < ADC_N_BLOCK; i++, phase++) {
		uint8_t *f = &data[i * ADS_FRAME_BYTES];
		float s = sinf(2.0f * 3.14159265f * (float)(phase % ADC_N_BLOCK) / ADC_N_BLOCK);
		int32_t v = dc + (int32_t)lrintf(ma / LSB_MA * 1.41421356f * s);

		sys_put_be24((uint32_t)v & 0xFFFFFFu, &f[3]);
		sys_put_be16(ads_crc16(f, 27, 0xFFFF), &f[27]);
	}
	blk.block_no++;
	blk.anchor_us += ADC_BLOCK_US;
	blk.anchor_ok = true;
	blk.flags = flags;
	blk.p_data = data;
	zassert_ok(k_msgq_put(&blocks, &blk, K_NO_WAIT));
	k_msleep(1); /* det läuft */
	zassert_equal(k_msgq_num_used_get(&blocks), 0);
}

/**
 * @brief Mehrere gleiche Blöcke hintereinander.
 *
 * @param[in] n Anzahl
 * @param[in] ma Effektivwert in mA
 * @param[in] dc Gleichanteil in LSB
 */
static void run(uint32_t n, float ma, int32_t dc)
{
	while (n--) {
		block(ma, dc, 0);
	}
}

/**
 * @brief Nachgeführten Offset von Kanal 0 lesen.
 *
 * @return Offset in LSB
 */
static float offset0(void)
{
	struct det_info di;

	det_info_get(&di);
	return di.offset[0];
}

/**
 * @brief Einmal vor allen Tests: Konfiguration mit einem freigegebenen Kanal, Thread starten.
 *
 * @return NULL
 */
static void *setup(void)
{
	cur.cfg_ver = 1;
	for (uint32_t i = 0; i < NILM_N_CH; i++) {
		cur.ch[i] = (struct cfg_ch){ .cal_gain = 1.0f, .thr_abs_ma = 30,
					     .thr_rel_permille = 30, .enabled = i == 0u, .pga = 1 };
	}
	cur.det = (struct cfg_det){ .rest_ma = 10, .rest_permille = 10, .max_trans_ms = 5000,
				    .w_half = 3, .gap_half = 2 };
	cur.raw = (struct cfg_raw){ .pre_samples = 160, .post_samples = 800, .max_per_hour = 200 };
	gen = 1;
	det_start();
	return NULL;
}

/**
 * @brief Vor jedem Test: neuer Start der Erfassung mit Offset 100 LSB, eingeschwungen ohne Last.
 *
 * @param[in] f unbenutzt
 */
static void before(void *f)
{
	ARG_UNUSED(f);
	running = true;
	ofs = (struct adc_offset){ .frames = 2000 };
	ofs.mean[0] = 100.0f;
	starts++;
	block(0, 100, ACQ_BLK_F_FIRST);
	run(20, 0, 100);
	restarts = flushes = n_events = 0;
}

ZTEST(det, test_offset_survives_resync)
{
	float tracked;

	zassert_within(offset0(), 100.0f, 0.5f);
	run(500, 0, 200); /* 10 s: der Offset wandert */
	tracked = offset0();
	zassert_true(tracked > 120.0f, "%f", (double)tracked);
	/* Resync nach einer Lücke: dieselbe Offset-Messung wie vorher */
	block(0, 200, ACQ_BLK_F_FIRST);
	zassert_within(offset0(), tracked, 0.01f);
	/* echter Neustart mit neuer Messung */
	ofs.mean[0] = 300.0f;
	starts++;
	block(0, 300, ACQ_BLK_F_FIRST);
	zassert_within(offset0(), 300.0f, 0.01f);
}

/* cal_offset zählt nur, wenn die Messung beim Start fehlt, dann aber sofort */
ZTEST(det, test_cal_offset_only_without_measurement)
{
	cur.ch[0].cal_offset = 500;
	gen++;
	run(1, 0, 100);
	zassert_within(offset0(), 100.0f, 0.5f);
	ofs.frames = 0;
	cur.ch[0].cal_offset = 90;
	gen++;
	run(1, 0, 100);
	zassert_within(offset0(), 90.0f, 0.01f);
	cur.ch[0].cal_offset = 0;
	gen++;
	run(1, 0, 100);
	zassert_within(offset0(), 90.0f, 0.01f, "0 = nicht gesetzt");
}

/* Neue Parameter mitten im Übergang: sein Event trägt noch die alte Nummer */
ZTEST(det, test_open_transition_keeps_old_cfg_ver)
{
	uint16_t old = cur.cfg_ver;

	run(1, 1000, 100);
	for (uint32_t i = 0; i < 12; i++) { /* schwankt, kommt also nicht zur Ruhe */
		run(1, (i & 1u) ? 1000.0f : 1500.0f, 100);
	}
	zassert_equal(n_events, 0);
	cur.cfg_ver++;
	cur.ch[0].thr_abs_ma = 40;
	gen++;
	run(1, 1000, 100);
	zassert_equal(n_events, 1);
	zassert_equal(last_ev.det, old);
	zassert_equal(last_ev.kind, NILM_EV_RISING);
	run(20, 1000, 100);
	zassert_equal(n_events, 1, "die Umstellung selbst ist kein Event");
	run(20, 0, 100);
	zassert_equal(n_events, 2);
	zassert_equal(last_ev.det, old + 1);
}

/* Änderungen außerhalb der Erkennung (Funk) unterbrechen sie nicht */
ZTEST(det, test_op_change_is_no_gap)
{
	struct det_info a, b;

	det_info_get(&a);
	cur.op.bundle_ms++;
	gen++;
	run(5, 0, 100);
	det_info_get(&b);
	zassert_equal(a.core.gaps, b.core.gaps);
	zassert_equal(a.lost_blocks, b.lost_blocks);
}

/* Ob der ADC wirklich neu startet, entscheidet acq_restart() nach dem Zustand */
ZTEST(det, test_pga_change_requests_restart)
{
	cur.ch[0].thr_abs_ma++;
	gen++;
	run(2, 0, 100);
	zassert_equal(restarts, 0);
	cur.ch[0].pga = cur.ch[0].pga == 1u ? 2u : 1u;
	gen++;
	run(2, 0, 100);
	zassert_equal(restarts, 1);
	cur.ch[0].pga = 1;
	gen++;
	run(2, 0, 100);
}

/* Vor LAGER: det meldet sich erst ruhig, wenn der offene Übergang bei rec ist */
ZTEST(det, test_idle_wait_after_stop)
{
	run(1, 1000, 100);
	for (uint32_t i = 0; i < 6; i++) {
		run(1, (i & 1u) ? 1000.0f : 1500.0f, 100);
	}
	zassert_equal(n_events, 0);
	running = false;
	zassert_equal(det_idle_wait(K_MSEC(200)), -EAGAIN, "Stillstand gilt erst nach 1 s");
	zassert_ok(det_idle_wait(K_MSEC(2000)));
	zassert_equal(n_events, 1);
	zassert_equal(flushes, 1);
}

ZTEST_SUITE(det, NULL, setup, before, NULL, NULL);
