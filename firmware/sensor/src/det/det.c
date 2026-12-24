/*
 * Thread der Ereigniserkennung, Beschreibung in det.h.
 *
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <math.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "acq.h"
#include "adc_raster.h"
#include "cap.h"
#include "cfg.h"
#include "det.h"
#include "diag.h"
#include "rec.h"

LOG_MODULE_REGISTER(det, LOG_LEVEL_INF);

#define DET_STACK    4096
#define DET_PRIORITY K_PRIO_PREEMPT(1) /* unter acq (kooperativ), über store und net */
#define WAIT_MS      1000 /* so lange ohne Block, dann gilt die Messung als angehalten */

BUILD_ASSERT(ADC_N_HALF <= DET_N_HALF_MAX, "Datenrate über 4 kSPS: DET_N_HALF_MAX erhöhen");
BUILD_ASSERT(ADC_N_BLOCK == 2u * ADC_N_HALF, "Blocklänge muss gerade sein");
BUILD_ASSERT(DET_CH == ADS_CHANNELS && DET_CH == NILM_N_CH);

static struct det_core core;
static int32_t samples[ADC_N_BLOCK * DET_CH];
static uint8_t bad[ADC_N_BLOCK];
static struct cfg cfg;
static uint32_t cfg_seen;
static uint32_t ofs_seen; /* acq_start_count(), dessen Offset-Messung schon übernommen ist */
static uint32_t lost_blocks, max_us;
/*
 * Der Anker des Blocks unmittelbar davor ist bekannt: Die Erkennung läuft. volatile, weil
 * det_idle_wait() aus einem anderen Thread darauf wartet.
 */
static volatile bool in_step;

/* Kopien für Leser in anderen Threads; core selbst fasst nur der det-Thread an */
static K_MUTEX_DEFINE(out_lock);
static K_CONDVAR_DEFINE(sec_cond);
static float rms_now[DET_CH], rms_sec[DET_CH];

/**
 * @brief Strom auf ganze mA runden und auf 16 Bit begrenzen.
 *
 * @param[in] ma Strom in mA
 * @param[in,out] flags bekommt NILM_EVF_OVERRANGE, wenn begrenzt wurde
 * @return Strom in mA, höchstens 65535
 */
static uint16_t sat16(float ma, uint8_t *flags)
{
	if (ma > 65535.0f) {
		*flags |= NILM_EVF_OVERRANGE;
		return UINT16_MAX;
	}
	return (uint16_t)lrintf(ma);
}

/**
 * @brief Rückruf des Rechenkerns: Event in das Protokollformat bringen und an rec geben.
 *
 * @param[in] user unbenutzt
 * @param[in] e Event des Rechenkerns
 * @param[in] slot zugehöriges Rohdatenfenster oder NULL
 */
static void on_event(void *user, const struct det_event *e, struct det_slot *slot)
{
	struct nilm_event ev = {
		.t_start_us = e->t_start_us,
		.dur_ms = e->dur_ms,
		.ch = e->ch,
		.kind = e->kind,
		.flags = e->flags,
		.det = (uint8_t)(cfg.cfg_ver % 255u), /* 255 = Prüfeingang, siehe diag */
		.i_peak_ma = (uint32_t)lrintf(e->i_peak_ma),
	};

	ARG_UNUSED(user);
	ev.i_pre_ma = sat16(e->i_pre_ma, &ev.flags);
	ev.i_post_ma = sat16(e->i_post_ma, &ev.flags);
	ev.i_os_ma = sat16(e->i_os_ma, &ev.flags);
	LOG_INF("CH%u %s %u -> %u mA, Dauer %u ms, Flags 0x%02x", ev.ch,
		ev.kind == NILM_EV_RISING ? "steigend" : "fallend", ev.i_pre_ma, ev.i_post_ma,
		ev.dur_ms, ev.flags);
	rec_event(&ev, slot);
}

/**
 * @brief Rückruf des Rechenkerns: 1-s-Werte an rec geben und Wartende wecken.
 *
 * @param[in] user unbenutzt
 * @param[in] t_us Ende der Sekunde, Einheitenzeit in us
 * @param[in] ma Effektivwert je Kanal in mA
 */
static void on_rms_1s(void *user, uint64_t t_us, const float ma[DET_CH])
{
	uint16_t v[DET_CH];
	uint8_t mask = 0, flags = 0;

	ARG_UNUSED(user);
	for (uint32_t ch = 0; ch < DET_CH; ch++) {
		v[ch] = sat16(ma[ch], &flags);
		mask |= cfg.ch[ch].enabled ? (uint8_t)BIT(ch) : 0u;
	}
	rec_rms(t_us, v, mask);
	k_mutex_lock(&out_lock, K_FOREVER);
	memcpy(rms_sec, ma, sizeof(rms_sec));
	k_condvar_broadcast(&sec_cond);
	k_mutex_unlock(&out_lock);
}

/**
 * @brief Gültige Konfiguration umrechnen und die PGA-Werte an acq geben.
 *
 * @param[out] p Parameter für den Rechenkern
 */
static void cfg_apply(struct det_params *p)
{
	uint8_t gain[ADS_CHANNELS];

	det_params_default(p, 0.0f);
	p->w = cfg.det.w_half;
	p->g = cfg.det.gap_half;
	p->rest_ma = cfg.det.rest_ma;
	p->rest_rel = cfg.det.rest_permille / 1000.0f;
	p->max_trans_ms = cfg.det.max_trans_ms;
	p->raw_pre = cfg.raw.pre_samples;
	p->raw_post = cfg.raw.post_samples;
	p->raw_max_per_hour = cfg.raw.max_per_hour;
	for (uint32_t i = 0; i < DET_CH; i++) {
		p->ch[i].enabled = cfg.ch[i].enabled;
		p->ch[i].raw_enabled = cfg.ch[i].raw_enabled;
		p->ch[i].lsb_ma = adc_lsb_na(cfg.ch[i].pga, cfg.ch[i].cal_gain) / 1e6f;
		p->ch[i].thr_abs_ma = cfg.ch[i].thr_abs_ma;
		p->ch[i].thr_rel = cfg.ch[i].thr_rel_permille / 1000.0f;
		gain[i] = cfg.ch[i].pga;
	}
	acq_gain_set(gain);
}

/**
 * @brief Geänderte Konfiguration im laufenden Betrieb übernehmen.
 *
 * Betrifft die Änderung die Erkennung, endet ein offener Übergang vorher mit den alten Werten: Sein
 * Event trägt die Nummer der Konfiguration, mit der es entstand. Eine andere PGA-Verstärkung
 * startet den ADC neu, wenn die Erfassung läuft.
 *
 * @return true, wenn die Erkennung deshalb neu aufsetzt
 */
static bool cfg_reload(void)
{
	static struct cfg next; /* static: der Stack ist klein */
	bool ch_changed, changed, pga_changed = false;
	struct det_params p;

	cfg_seen = cfg_gen();
	cfg_get(&next);
	ch_changed = memcmp(next.ch, cfg.ch, sizeof(cfg.ch)) != 0;
	changed = ch_changed || memcmp(&next.det, &cfg.det, sizeof(cfg.det)) != 0 ||
		  memcmp(&next.raw, &cfg.raw, sizeof(cfg.raw)) != 0;
	if (changed) {
		det_core_gap(&core); /* on_event() liest dabei noch die alte cfg */
	}
	for (uint32_t i = 0; ch_changed && i < DET_CH; i++) {
		/*
		 * Kalibrierung oder Freigabe geändert: der Pegelsprung ist kein Schaltereignis.
		 * Ohne gemerkten Pegel vergleicht der Kern nicht über die Umstellung hinweg.
		 */
		core.ch[i].has_gap_level = false;
		pga_changed |= next.ch[i].pga != cfg.ch[i].pga;
		/* cal_offset zählt nur, wenn die Messung beim ADC-Start fehlt (offsets_init()) */
		if (next.ch[i].cal_offset != cfg.ch[i].cal_offset && next.ch[i].cal_offset != 0 &&
		    acq_start_offset()->frames == 0u) {
			det_core_offset_set(&core, i, (float)next.ch[i].cal_offset);
		}
	}
	cfg = next;
	cfg_apply(&p);
	if (!det_core_params_set(&core, &p)) {
		LOG_ERR("Parameter der Erkennung ungültig, alte bleiben");
	}
	if (pga_changed) {
		(void)acq_restart();
	}
	return changed;
}

/**
 * @brief Startwert des Offsets setzen: Kurzmessung beim ADC-Start, sonst der Wert aus cfg (Plan
 *     4.3).
 *
 * Tut nur nach einem neuen acq_start() etwas. Nach einem Resync ist der laufend nachgeführte Offset
 * besser als die alte Messung vom Start.
 */
static void offsets_init(void)
{
	const struct adc_offset *ofs = acq_start_offset();
	uint32_t n = acq_start_count();

	if (n == ofs_seen) {
		return;
	}
	ofs_seen = n;
	for (uint32_t i = 0; i < DET_CH; i++) {
		if (ofs->frames > 0u) {
			det_core_offset_set(&core, i, ofs->mean[i]);
		} else if (cfg.ch[i].cal_offset != 0) {
			det_core_offset_set(&core, i, (float)cfg.ch[i].cal_offset);
		}
	}
}

/**
 * @brief Einen lückenlos anschließenden Block auspacken und durch den Rechenkern schicken.
 *
 * @param[in] blk Block von acq
 * @param[in] prev_us Anker des Blocks davor in us
 */
static void process(const struct acq_block *blk, uint64_t prev_us)
{
	uint32_t t0 = k_cycle_get_32(), us;

	for (uint32_t i = 0; i < ADC_N_BLOCK; i++) {
		const uint8_t *f = &blk->p_data[i * ADS_FRAME_BYTES];

		bad[i] = !ads_frame_crc_ok(f);
		for (uint32_t ch = 0; ch < DET_CH; ch++) {
			samples[i * DET_CH + ch] = ads_channel(f, ch);
		}
	}
	det_core_block(&core, samples, bad, prev_us, blk->anchor_us);
	us = k_cyc_to_us_near32(k_cycle_get_32() - t0);
	max_us = MAX(max_us, us);
	k_mutex_lock(&out_lock, K_FOREVER);
	for (uint32_t ch = 0; ch < DET_CH; ch++) {
		rms_now[ch] = cfg.ch[ch].enabled ? det_core_rms_ma(&core, ch) : 0.0f;
	}
	k_mutex_unlock(&out_lock);
}

/**
 * @brief Thread der Erkennung: Blöcke holen, prüfen, verarbeiten.
 *
 * Bei Lücken setzt er die Erkennung neu auf, bei einem Neustart des ADC die ganze Kette.
 *
 * @param[in] p1 unbenutzt
 * @param[in] p2 unbenutzt
 * @param[in] p3 unbenutzt
 */
static void det_thread(void *p1, void *p2, void *p3)
{
	uint64_t prev_us = 0; /* gültig, solange in_step */
	struct acq_block blk;
	struct acq_stats as;

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	for (;;) {
		uint32_t n_crc, chk;

		if (acq_block_get(&blk, K_MSEC(WAIT_MS)) != 0) {
			if (in_step) {
				det_core_gap(&core);
				rec_flush();
				in_step = false; /* zuletzt: gibt det_idle_wait() frei */
			}
			acq_stats_get(&as);
			if (!as.running) {
				/* angehalten oder ANALOG_AUS: kein Fall für den Watchdog */
				diag_wdt_suspend(DIAG_WDT_DET);
			}
			if (cfg_gen() != cfg_seen) {
				(void)cfg_reload();
			}
			continue;
		}
		diag_alive(DIAG_WDT_DET);
		if (cfg_gen() != cfg_seen && cfg_reload()) {
			/* Block verwerfen: er kann noch mit den alten Werten aufgenommen sein */
			in_step = false;
			continue;
		}
		chk = acq_block_check(&blk, &n_crc);
		if ((chk & ADS_CHK_RESET) || n_crc == ADC_N_BLOCK) {
			/*
			 * ADC hat neu gestartet (Register weg) oder kein Rahmen des
			 * Blocks ist brauchbar: Kette neu aufbauen; nach
			 * ACQ_RECOVER_MAX Versuchen ohne Erfolg ANALOG_AUS (Plan 4.3, 4.9)
			 */
			LOG_WRN("%s, Kette wird neu aufgebaut",
				(chk & ADS_CHK_RESET) ? "RESET-Bit im Statuswort"
						      : "kein Rahmen mit gültigem CRC");
			det_core_gap(&core);
			in_step = false;
			lost_blocks++;
			(void)acq_recover();
			continue;
		}
		IF_ENABLED(CONFIG_NILM_LAB, (cap_feed(&blk);))
		if (in_step && !(blk.flags & (ACQ_BLK_F_FIRST | ACQ_BLK_F_OVERRUN)) &&
		    acq_block_delta_ok(prev_us, &blk)) {
			process(&blk, prev_us);
			prev_us = blk.anchor_us;
			continue;
		}
		/* Nach Start oder Lücke liefert der erste Block nur den Anker A_0 */
		if (in_step) {
			det_core_gap(&core);
		}
		lost_blocks += (blk.flags & ACQ_BLK_F_FIRST) ? 0u : 1u;
		if (blk.flags & ACQ_BLK_F_FIRST) {
			offsets_init();
		}
		prev_us = blk.anchor_us;
		in_step = blk.anchor_ok;
	}
}

K_THREAD_STACK_DEFINE(det_stack, DET_STACK);
static struct k_thread det_tcb;

void det_start(void)
{
	static const struct det_raster raster = {
		.fdata_mhz = ADC_F_DATA_MHZ,
		.n_half = ADC_N_HALF,
		.n_rms_1s = ADC_N_RMS_1S,
		.filter_delay_us = ACQ_FILTER_DELAY_US,
	};
	static const struct det_ops ops = { .event = on_event, .rms_1s = on_rms_1s };
	struct det_params p;
	k_tid_t tid;

	cfg_seen = cfg_gen();
	cfg_get(&cfg);
	cfg_apply(&p);
	det_core_init(&core, &raster, &p, &ops);
	tid = k_thread_create(&det_tcb, det_stack, K_THREAD_STACK_SIZEOF(det_stack), det_thread, NULL,
			      NULL, NULL, DET_PRIORITY, K_FP_REGS, K_NO_WAIT);
	(void)k_thread_name_set(tid, "det");
}

int det_idle_wait(k_timeout_t timeout)
{
	k_timepoint_t end = sys_timepoint_calc(timeout);

	while (in_step) {
		if (sys_timepoint_expired(end)) {
			return -EAGAIN;
		}
		k_msleep(20);
	}
	return 0;
}

void det_info_get(struct det_info *info)
{
	info->core = core.stats;
	info->lost_blocks = lost_blocks;
	info->max_us = max_us;
	for (uint32_t i = 0; i < DET_CH; i++) {
		info->offset[i] = det_core_offset_get(&core, i);
	}
}

void det_rms_get(float ma[DET_CH])
{
	k_mutex_lock(&out_lock, K_FOREVER);
	memcpy(ma, rms_now, sizeof(rms_now));
	k_mutex_unlock(&out_lock);
}

int det_rms_1s_wait(float ma[DET_CH], k_timeout_t timeout)
{
	int err;

	k_mutex_lock(&out_lock, K_FOREVER);
	err = k_condvar_wait(&sec_cond, &out_lock, timeout);
	if (!err) {
		memcpy(ma, rms_sec, sizeof(rms_sec));
	}
	k_mutex_unlock(&out_lock);
	return err;
}
