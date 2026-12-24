/*
 * Labor-Build: Rohdaten-Mitschnitt und Effektivwert aus den Blöcken von acq
 * (Softwareplan 4.11). Bedienung und Ausgabe wie `bu cap` der Bring-Up-
 * Firmware, damit tools/capture/capture.py ohne Änderung am Format liest:
 *
 *   cap run <ms> [maske] [mA] [vor_ms] [timeout_s]   Mitschnitt; mA > 0 = Auslösung
 *   cap out                                          Hex-Zeilen (capture.py run --prefix cap)
 *   cap info                                         Kopfzeile
 *   cap rms [ms]                                     AC-Effektivwert je Kanal
 *
 * Unterschied zur Bring-Up: Die Rahmen kommen nicht aus einer eigenen
 * Leseschleife, sondern aus acq_block (cap_feed() im Verbraucher-Thread).
 * Damit misst cap genau die Daten, die auch det bekommt.
 *
 * Die Kommandos laufen im Shell-Thread, cap_feed() im det-Thread.
 *
 * SPDX-License-Identifier: MIT
 */

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/atomic.h>

#include "acq.h"
#include "adc_raster.h"
#include "cap.h"
#include "capout.h"

#define CAP_BUF_BYTES   (CONFIG_NILM_CAP_BUF_KB * 1024u)
#define CAP_RMS_MAX_MS  10000u /* Quadratsumme in int64 bleibt auch bei Vollausschlag gültig */
#define CAP_LSB_FV      ((uint32_t)(ADS_LSB_NV_GAIN1 * 1000000.0)) /* Gain 1 (adc_config_default) */

/* Ablauf: ohne Auftrag, Grundlinie vor einer Auslösung, Mitschnitt, Effektivwert */
enum cap_phase { CAP_IDLE, CAP_BASELINE, CAP_RUN, CAP_RMS };

static uint8_t cap_buf[CAP_BUF_BYTES] __aligned(4);
static atomic_t phase = ATOMIC_INIT(CAP_IDLE);
static K_SEM_DEFINE(done_sem, 0, 1);
/*
 * Schützt job zwischen Shell-Thread (Auftrag anlegen, abbrechen) und
 * Verbraucher (cap_feed). Nach finish() fasst der Verbraucher job nicht mehr
 * an, der Shell-Thread liest das Ergebnis dann ohne Sperre.
 */
static K_MUTEX_DEFINE(job_lock);

/* Auftrag und Fortschritt; geschrieben vom Shell-Thread vor dem Start, danach vom Verbraucher */
static struct {
	uint8_t mask;
	uint8_t nch;
	uint32_t want;      /* Rahmen im Ring */
	uint32_t pre;       /* Vorlauf in Rahmen */
	uint32_t n;         /* geschriebene Rahmen */
	uint32_t stop_n;
	uint32_t base_target;
	uint32_t base_n;
	int64_t base_sum[ADS_CHANNELS];
	int32_t base[ADS_CHANNELS];
	int32_t thr;        /* Auslöseschwelle in LSB, 0 = sofort */
	int32_t trig;       /* Rahmen der Auslösung, -1 = keine */
	uint32_t crc_err;
	uint32_t clip;
	/* cap rms */
	uint32_t rms_target;
	uint32_t rms_frames;
	int64_t sum[ADS_CHANNELS];
	int64_t sq[ADS_CHANNELS];
	int32_t min[ADS_CHANNELS];
	int32_t max[ADS_CHANNELS];
} job;

/* Ergebnis des letzten Mitschnitts */
static struct capout_hdr result;
static uint32_t result_start;
static uint32_t result_ring;
static bool result_valid;

/**
 * @brief Auftrag beenden und den wartenden Shell-Thread wecken.
 */
static void finish(void)
{
	atomic_set(&phase, CAP_IDLE);
	k_sem_give(&done_sem);
}

/**
 * @brief Rahmen zur Grundlinie vor einer Auslösung mitteln; danach beginnt der Mitschnitt.
 *
 * @param[in] f Rahmen vom ADC, ADS_FRAME_BYTES Byte
 */
static void feed_baseline(const uint8_t *f)
{
	if (ads_frame_crc_ok(f)) {
		for (unsigned int k = 0; k < ADS_CHANNELS; k++) {
			job.base_sum[k] += ads_channel(f, k);
		}
		job.base_n++;
	}
	if (job.base_n < job.base_target) {
		return;
	}
	for (unsigned int k = 0; k < ADS_CHANNELS; k++) {
		job.base[k] = (int32_t)(job.base_sum[k] / job.base_n);
	}
	atomic_set(&phase, CAP_RUN);
}

/**
 * @brief Rahmen in den Ringpuffer schreiben und auf die Auslösung prüfen.
 *
 * @param[in] f Rahmen vom ADC, ADS_FRAME_BYTES Byte
 */
static void feed_run(const uint8_t *f)
{
	bool crc_ok = ads_frame_crc_ok(f);
	uint8_t *dst = &cap_buf[(job.n % job.want) * ADS_WORD_BYTES * job.nch];

	if (!crc_ok) {
		job.crc_err++;
	}
	for (unsigned int k = 0; k < ADS_CHANNELS; k++) {
		int32_t v;

		if (!(job.mask & BIT(k))) {
			continue;
		}
		v = ads_channel(f, k);
		memcpy(dst, &f[ADS_WORD_BYTES * (1u + k)], ADS_WORD_BYTES);
		dst += ADS_WORD_BYTES;
		if (v == INT32_C(8388607) || v == INT32_C(-8388608)) {
			job.clip++;
		}
		if (job.thr > 0 && crc_ok && job.trig < 0 && job.n >= job.pre &&
		    abs(v - job.base[k]) > job.thr) {
			job.trig = (int32_t)job.n;
			job.stop_n = job.n + (job.want - job.pre);
		}
	}
	job.n++;
	if ((job.thr == 0 && job.n == job.want) || job.n == job.stop_n) {
		finish();
	}
}

/**
 * @brief Rahmen in die Summen für cap rms aufnehmen.
 *
 * @param[in] f Rahmen vom ADC, ADS_FRAME_BYTES Byte
 */
static void feed_rms(const uint8_t *f)
{
	if (!ads_frame_crc_ok(f)) {
		job.crc_err++;
	} else {
		for (unsigned int k = 0; k < ADS_CHANNELS; k++) {
			int32_t v = ads_channel(f, k);

			job.sum[k] += v;
			job.sq[k] += (int64_t)v * v;
			job.min[k] = MIN(job.min[k], v);
			job.max[k] = MAX(job.max[k], v);
		}
		job.rms_frames++;
	}
	if (job.rms_frames + job.crc_err >= job.rms_target) {
		finish();
	}
}

void cap_feed(const struct acq_block *blk)
{
	if (atomic_get(&phase) == CAP_IDLE) {
		return; /* Normalfall ohne Auftrag: keine Sperre */
	}
	k_mutex_lock(&job_lock, K_FOREVER);
	/* finish() setzt CAP_IDLE: Auftrag fertig, der Rest des Blocks wird nicht mehr gebraucht */
	for (uint32_t i = 0; i < ADC_N_BLOCK && atomic_get(&phase) != CAP_IDLE; i++) {
		const uint8_t *f = &blk->p_data[i * ADS_FRAME_BYTES];

		switch (atomic_get(&phase)) {
		case CAP_BASELINE:
			feed_baseline(f);
			break;
		case CAP_RUN:
			feed_run(f);
			break;
		case CAP_RMS:
			feed_rms(f);
			break;
		default:
			break;
		}
	}
	k_mutex_unlock(&job_lock);
}

/**
 * @brief Neuen Auftrag anlegen: job leeren, solange kein Verbraucher daran arbeitet.
 *
 * Kehrt mit gehaltener job_lock zurück; run_job() gibt sie frei.
 */
static void job_begin(void)
{
	k_mutex_lock(&job_lock, K_FOREVER);
	atomic_set(&phase, CAP_IDLE);
	memset(&job, 0, sizeof(job));
}

/**
 * @brief Auftrag starten (job_lock gehalten aus job_begin()) und auf das Ende warten.
 *
 * @param[in] first erste Phase: CAP_BASELINE, CAP_RUN oder CAP_RMS
 * @param[in] timeout höchste Wartezeit
 * @return true, wenn der Auftrag fertig wurde; sonst ist er abgebrochen
 */
static bool run_job(enum cap_phase first, k_timeout_t timeout)
{
	k_sem_reset(&done_sem);
	atomic_set(&phase, first);
	k_mutex_unlock(&job_lock);
	if (k_sem_take(&done_sem, timeout) != 0) {
		k_mutex_lock(&job_lock, K_FOREVER);
		atomic_set(&phase, CAP_IDLE);
		k_mutex_unlock(&job_lock);
		return false;
	}
	return true;
}

/**
 * @brief Prüfen, ob die Erfassung läuft; sonst Fehlermeldung ausgeben.
 *
 * @param[in] sh Shell für die Ausgabe
 * @return true, wenn sie läuft
 */
static bool acq_running(const struct shell *sh)
{
	struct acq_stats st;

	acq_stats_get(&st);
	if (!st.running) {
		shell_error(sh, "kein DRDY: Erfassung läuft nicht (acq start, pwr)");
	}
	return st.running;
}

/**
 * @brief Primärstrom je LSB bei Gain 1, unkalibriert.
 *
 * @return Strom in A
 */
static double lsb_amp(void)
{
	return (double)adc_lsb_na(1, 1.0f) * 1e-9;
}

/**
 * @brief Zahl aus den Kommandoargumenten lesen, mit Vorgabewert.
 *
 * @param[in] argc Anzahl der Argumente einschließlich Kommandoname
 * @param[in] argv Argumente
 * @param[in] i Index des gewünschten Arguments
 * @param[in] def Wert, wenn es fehlt
 * @return gelesene Zahl (auch 0x...) oder def
 */
static uint32_t arg_or(size_t argc, char **argv, size_t i, uint32_t def)
{
	return argc > i ? (uint32_t)strtoul(argv[i], NULL, 0) : def;
}

/**
 * @brief Dauer in Rahmen umrechnen.
 *
 * @param[in] ms Dauer in ms
 * @return Anzahl der Rahmen, abgerundet
 */
static uint32_t frames_of_ms(uint32_t ms)
{
	return (uint32_t)((uint64_t)ms * 1000000u / ADC_DRDY_PERIOD_NS);
}

/**
 * @brief cap run <ms> [maske] [mA] [vor_ms] [timeout_s]: Rohdaten mitschneiden.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente einschließlich Kommandoname
 * @param[in] argv argv[1] = Dauer, argv[2] = Kanalmaske (sonst alle), argv[3] = Auslöseschwelle in
 *     mA (sonst sofort), argv[4] = Vorlauf in ms (sonst 200), argv[5] = Wartezeit auf die Auslösung
 *     in s (sonst 60)
 * @return 0 oder ein negativer Fehler
 */
static int cmd_run(const struct shell *sh, size_t argc, char **argv)
{
	uint32_t ms = arg_or(argc, argv, 1, 0);
	uint8_t mask = (uint8_t)arg_or(argc, argv, 2, 0xFF);
	uint32_t trig_ma = arg_or(argc, argv, 3, 0);
	uint32_t pre_ms = arg_or(argc, argv, 4, 200);
	uint32_t tmo_s = arg_or(argc, argv, 5, 60);
	unsigned int nch = capout_nch(mask);
	uint32_t max_frames, missed0, want;
	struct acq_stats st;

	if (nch == 0) {
		shell_error(sh, "Kanalmaske leer");
		return -EINVAL;
	}
	max_frames = CAP_BUF_BYTES / (ADS_WORD_BYTES * nch);
	want = frames_of_ms(ms);
	if (want == 0 || want > max_frames) {
		shell_error(sh, "höchstens %u ms bei %u Kanälen",
			    (uint32_t)((uint64_t)max_frames * ADC_DRDY_PERIOD_NS / 1000000u), nch);
		return -EINVAL;
	}
	if (!acq_running(sh)) {
		return -ENODEV;
	}
	job_begin();
	job.mask = mask;
	job.nch = (uint8_t)nch;
	job.want = want;
	job.stop_n = UINT32_MAX;
	job.trig = -1;
	if (trig_ma) {
		job.pre = MIN(frames_of_ms(pre_ms), want / 2);
		/* Grundlinie über 100 ms (5 Netzperioden), Last muss dabei aus sein */
		job.base_target = ADC_DIV_ROUND(ADC_F_DATA_MHZ, 10000u);
		job.thr = MAX(1, (int32_t)(trig_ma * 1e-3 / lsb_amp()));
		shell_print(sh, "warte auf |I| > %u mA (%d LSB) auf Maske 0x%02x, höchstens %u s",
			    trig_ma, job.thr, mask, tmo_s);
	}
	result_valid = false;
	acq_stats_get(&st);
	missed0 = st.frames_missed;
	if (!run_job(trig_ma ? CAP_BASELINE : CAP_RUN,
		     K_SECONDS(tmo_s + ms / 1000u + 2u))) {
		if (trig_ma) {
			shell_error(sh, "keine Auslösung in %u s", tmo_s);
		} else {
			shell_error(sh, "Lesefehler: Mitschnitt nicht fertig");
		}
		return -ETIMEDOUT;
	}
	acq_stats_get(&st);

	result = (struct capout_hdr){
		.frames = MIN(job.n, job.want), .mask = mask, .period_ns = ADC_DRDY_PERIOD_NS,
		.lsb_fv = CAP_LSB_FV, .ratio = CONFIG_NILM_CT_RATIO,
		.burden_mohm = CONFIG_NILM_BURDEN_MOHM, .pre = job.pre, .trig = -1,
		.trig_ma = trig_ma, .crc = job.crc_err, .clip = job.clip,
		.missed = (int32_t)(st.frames_missed - missed0), .fdata_mhz = ADC_F_DATA_MHZ,
	};
	if (job.trig >= 0) {
		/* Index im ausgegebenen Strom (ältester Rahmen = 0) */
		result.trig = (int32_t)(job.trig - (job.n - result.frames));
	}
	result_start = (job.n > job.want) ? (job.n % job.want) : 0;
	result_ring = job.want;
	result_valid = true;
	shell_print(sh, "CAP DONE frames=%u trig=%d crc=%u clip=%u missed=%d", result.frames,
		    result.trig, result.crc, result.clip, result.missed);
	return 0;
}

/**
 * @brief Rückruf für capout: eine Zeile auf der Shell ausgeben.
 *
 * @param[in] ctx Shell (const struct shell *)
 * @param[in] line Text ohne Zeilenende
 */
static void shell_line(void *ctx, const char *line)
{
	shell_print((const struct shell *)ctx, "%s", line);
}

/**
 * @brief cap info: Kopfzeile des letzten Mitschnitts ausgeben.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente einschließlich Kommandoname
 * @param[in] argv keine weiteren Argumente
 * @return 0 oder ein negativer Fehler
 */
static int cmd_info(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (!result_valid) {
		shell_print(sh, "kein Mitschnitt");
		return 0;
	}
	capout_header(shell_line, (void *)sh, &result);
	return 0;
}

/**
 * @brief cap out: letzten Mitschnitt als Hex-Zeilen ausgeben (tools/capture/capture.py).
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente einschließlich Kommandoname
 * @param[in] argv keine weiteren Argumente
 * @return 0 oder ein negativer Fehler
 */
static int cmd_out(const struct shell *sh, size_t argc, char **argv)
{
	struct capout_src src = {
		.buf = cap_buf,
		.ring_frames = result_ring,
		.start = result_start,
		.stride = ADS_WORD_BYTES * capout_nch(result.mask),
	};

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (!result_valid) {
		shell_error(sh, "kein Mitschnitt");
		return -ENODATA;
	}
	for (unsigned int k = 0, i = 0; k < ADS_CHANNELS; k++) {
		if (result.mask & BIT(k)) {
			src.ch_off[k] = (uint8_t)(ADS_WORD_BYTES * i++);
		}
	}
	capout_header(shell_line, (void *)sh, &result);
	capout_data(shell_line, (void *)sh, &result, &src);
	return 0;
}

/**
 * @brief cap rms [ms]: AC-Effektivwert je Kanal messen und ausgeben, unkalibriert.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente einschließlich Kommandoname
 * @param[in] argv argv[1] = Messdauer in ms (sonst 1000), gerundet auf ganze Netzperioden,
 *     höchstens 10 s
 * @return 0 oder ein negativer Fehler
 */
static int cmd_rms(const struct shell *sh, size_t argc, char **argv)
{
	uint32_t ms = arg_or(argc, argv, 1, 1000);
	const double a = lsb_amp();

	/* ganze Netzperioden, damit der Effektivwert nicht schwankt */
	ms = CLAMP((ms / 20u) * 20u, 20u, CAP_RMS_MAX_MS);
	if (!acq_running(sh)) {
		return -ENODEV;
	}
	job_begin();
	for (unsigned int k = 0; k < ADS_CHANNELS; k++) {
		job.min[k] = INT32_MAX;
		job.max[k] = INT32_MIN;
	}
	job.rms_target = frames_of_ms(ms);
	if (!run_job(CAP_RMS, K_MSEC(ms + 1000u))) {
		shell_error(sh, "Lesefehler: keine Daten in %u ms", ms + 1000u);
		return -ETIMEDOUT;
	}
	shell_print(sh, "%u ms, %u Rahmen, %u CRC-Fehler", ms, job.rms_frames, job.crc_err);
	if (job.rms_frames == 0) {
		return -EIO;
	}
	shell_print(sh, "Skalierung %u:1, Bürde %u mOhm, %.3f uA/LSB (unkalibriert, cal_gain-"
		    "Startwert %.4f)", CONFIG_NILM_CT_RATIO, CONFIG_NILM_BURDEN_MOHM, a * 1e6,
		    (double)ADC_CAL_GAIN_START);
	shell_print(sh, "Kanal  AC-eff[uV]  I_eff[A]  I_spitze[A]  Scheitelf.  Mittel[LSB]");
	for (unsigned int k = 0; k < ADS_CHANNELS; k++) {
		double mean = (double)job.sum[k] / job.rms_frames;
		double var = (double)job.sq[k] / job.rms_frames - mean * mean;
		double rms = var > 0.0 ? sqrt(var) : 0.0;
		double pk = MAX(fabs(job.max[k] - mean), fabs(job.min[k] - mean));

		shell_print(sh, "CH%u  %10.1f  %8.4f  %11.3f  %10.2f  %11.1f", k,
			    rms * ADS_LSB_NV_GAIN1 / 1000.0, rms * a, pk * a,
			    rms > 0.0 ? pk / rms : 0.0, mean);
	}
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(sub_cap,
	SHELL_CMD_ARG(run, NULL,
		      "run <ms> [maske] [mA] [vor_ms] [timeout_s]: Mitschnitt, mA > 0 = Auslösung",
		      cmd_run, 2, 4),
	SHELL_CMD_ARG(out, NULL, "out: Mitschnitt als Hex-Zeilen (tools/capture/capture.py)",
		      cmd_out, 1, 0),
	SHELL_CMD_ARG(info, NULL, "info: Kopfzeile des letzten Mitschnitts", cmd_info, 1, 0),
	SHELL_CMD_ARG(rms, NULL, "rms [ms]: AC-Effektivwert je Kanal in A (unkalibriert)",
		      cmd_rms, 1, 1),
	SHELL_SUBCMD_SET_END
);
SHELL_CMD_REGISTER(cap, &sub_cap, "Rohdaten-Mitschnitt aus acq (Format wie bu cap)", NULL);
