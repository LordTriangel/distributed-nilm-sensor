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
 * Die Kommandos laufen im Shell-Thread, cap_feed() im det-Thread. Gerechnet
 * wird in cap_core.c.
 *
 * Die Werte gelten für die Verstärkung (PGA), mit der der ADC gerade läuft.
 * Die Kopfzeile des Mitschnitts kennt nur ein LSB für alle Kanäle; Kanäle mit
 * verschiedener PGA lassen sich deshalb nicht zusammen aufnehmen.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdlib.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/atomic.h>

#include "acq.h"
#include "adc_raster.h"
#include "cap.h"
#include "cap_core.h"
#include "capout.h"

#define CAP_BUF_BYTES   (CONFIG_NILM_CAP_BUF_KB * 1024u)
#define CAP_RMS_MAX_MS  10000u /* Quadratsumme in int64 bleibt auch bei Vollausschlag gültig */
#define CAP_FULL_SCALE  8388607 /* größter Betrag des ADC in LSB */

static uint8_t cap_buf[CAP_BUF_BYTES] __aligned(4);
static atomic_t busy; /* 1 = Auftrag läuft; cap_feed() prüft es ohne Sperre */
static K_SEM_DEFINE(done_sem, 0, 1);
/*
 * Schützt job zwischen Shell-Thread (Auftrag anlegen, abbrechen) und
 * Verbraucher (cap_feed). Ist busy wieder 0, fasst der Verbraucher job nicht
 * mehr an, der Shell-Thread liest das Ergebnis dann ohne Sperre.
 */
static K_MUTEX_DEFINE(job_lock);

static struct cap_job job;

/* Ergebnis des letzten Mitschnitts */
static struct capout_hdr result;
static uint32_t result_start;
static uint32_t result_ring;
static bool result_valid;

void cap_feed(const struct acq_block *blk)
{
	if (!atomic_get(&busy)) {
		return; /* Normalfall ohne Auftrag: keine Sperre */
	}
	k_mutex_lock(&job_lock, K_FOREVER);
	/* busy mit Sperre noch einmal lesen: Der Auftrag kann inzwischen abgebrochen sein */
	for (uint32_t i = 0; i < ADC_N_BLOCK && atomic_get(&busy); i++) {
		if (cap_core_feed(&job, &blk->p_data[i * ADS_FRAME_BYTES])) {
			atomic_clear(&busy); /* der Rest des Blocks wird nicht mehr gebraucht */
			k_sem_give(&done_sem);
		}
	}
	k_mutex_unlock(&job_lock);
}

/**
 * @brief Angelegten Auftrag starten und auf das Ende warten.
 *
 * Solange busy 0 ist, fasst cap_feed() job nicht an; der Aufrufer legt ihn vorher ohne Sperre an.
 *
 * @param[in] timeout höchste Wartezeit
 * @return true, wenn der Auftrag fertig wurde; sonst ist er abgebrochen
 */
static bool run_job(k_timeout_t timeout)
{
	k_sem_reset(&done_sem);
	atomic_set(&busy, 1);
	if (k_sem_take(&done_sem, timeout) != 0) {
		/* mit Sperre: danach arbeitet cap_feed() sicher nicht mehr an job */
		k_mutex_lock(&job_lock, K_FOREVER);
		atomic_clear(&busy);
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
 * @brief Primärstrom je LSB, unkalibriert.
 *
 * @param[in] gain PGA-Verstärkung, 1 bis 128
 * @return Strom in A
 */
static double lsb_amp(uint8_t gain)
{
	return (double)adc_lsb_na(gain, 1.0f) * 1e-9;
}

/**
 * @brief Verstärkung lesen, mit der der ADC gerade läuft.
 *
 * Aus dem Treiber statt aus cfg: Eine neue Einstellung gilt erst nach dem nächsten Start des ADC.
 * Ohne acq_pause(), es ist nur ein Byte, das allein acq_start() schreibt.
 *
 * @param[in] ch Kanal 0 bis 7
 * @return 1 bis 128
 */
static uint8_t gain_of(unsigned int ch)
{
	return MAX(acq_adc()->gain[ch], 1u);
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
	uint32_t max_frames, missed0, want, pre = 0;
	struct acq_stats st;
	uint8_t gain = 0;
	double thr = 0.0;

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
	for (unsigned int k = 0; k < ADS_CHANNELS; k++) {
		if (!(mask & BIT(k))) {
			continue;
		}
		if (gain != 0u && gain != gain_of(k)) {
			shell_error(sh, "Kanäle mit verschiedener PGA (CH%u: %u, davor %u): die "
				    "Kopfzeile kennt nur ein LSB, bitte einzeln aufnehmen", k,
				    gain_of(k), gain);
			return -ENOTSUP;
		}
		gain = gain_of(k);
	}
	if (trig_ma) {
		pre = MIN(frames_of_ms(pre_ms), want / 2);
		thr = MAX(1.0, trig_ma * 1e-3 / lsb_amp(gain));
		if (thr >= CAP_FULL_SCALE) {
			shell_error(sh, "Schwelle über dem Vollausschlag von %.1f A bei PGA %u",
				    CAP_FULL_SCALE * lsb_amp(gain), gain);
			return -EINVAL;
		}
		shell_print(sh, "warte auf |I| > %u mA (%d LSB) auf Maske 0x%02x, höchstens %u s",
			    trig_ma, (int32_t)thr, mask, tmo_s);
	}
	/* Grundlinie über 100 ms (5 Netzperioden), Last muss dabei aus sein */
	cap_core_run(&job, cap_buf, mask, want, (int32_t)thr, pre,
		     ADC_DIV_ROUND(ADC_F_DATA_MHZ, 10000u));
	result_valid = false;
	acq_stats_get(&st);
	missed0 = st.frames_missed;
	if (!run_job(K_SECONDS(tmo_s + ms / 1000u + 2u))) {
		if (trig_ma) {
			shell_error(sh, "keine Auslösung in %u s", tmo_s);
		} else {
			shell_error(sh, "Lesefehler: Mitschnitt nicht fertig");
		}
		return -ETIMEDOUT;
	}
	acq_stats_get(&st);

	result = (struct capout_hdr){
		.mask = mask, .period_ns = ADC_DRDY_PERIOD_NS,
		.lsb_fv = (uint32_t)(ADS_LSB_NV_GAIN1 * 1000000.0 / gain), .ratio = CONFIG_NILM_CT_RATIO,
		.burden_mohm = CONFIG_NILM_BURDEN_MOHM, .pre = job.pre,
		.trig_ma = trig_ma, .crc = job.crc_err, .clip = job.clip,
		.missed = (int32_t)(st.frames_missed - missed0), .fdata_mhz = ADC_F_DATA_MHZ,
	};
	cap_core_span(&job, &result.frames, &result_start, &result.trig);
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
 * Rechnet je Kanal mit seiner PGA-Verstärkung.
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

	/* ganze Netzperioden, damit der Effektivwert nicht schwankt */
	ms = CLAMP((ms / 20u) * 20u, 20u, CAP_RMS_MAX_MS);
	if (!acq_running(sh)) {
		return -ENODEV;
	}
	cap_core_rms(&job, frames_of_ms(ms));
	if (!run_job(K_MSEC(ms + 1000u))) {
		shell_error(sh, "Lesefehler: keine Daten in %u ms", ms + 1000u);
		return -ETIMEDOUT;
	}
	shell_print(sh, "%u ms, %u Rahmen, %u CRC-Fehler", ms, job.rms_frames, job.crc_err);
	if (job.rms_frames == 0) {
		return -EIO;
	}
	shell_print(sh, "Skalierung %u:1, Bürde %u mOhm, %.3f uA/LSB bei PGA 1 (unkalibriert, "
		    "cal_gain-Startwert %.4f)", CONFIG_NILM_CT_RATIO, CONFIG_NILM_BURDEN_MOHM,
		    lsb_amp(1) * 1e6,
		    (double)ADC_CAL_GAIN_START);
	shell_print(sh, "Kanal  AC-eff[uV]  I_eff[A]  I_spitze[A]  Scheitelf.  Mittel[LSB]  PGA");
	for (unsigned int k = 0; k < ADS_CHANNELS; k++) {
		const struct cap_rms r = cap_core_rms_get(&job, k);
		const uint8_t gain = gain_of(k);
		const double a = lsb_amp(gain);

		shell_print(sh, "CH%u  %10.1f  %8.4f  %11.3f  %10.2f  %11.1f  %3u", k,
			    r.rms * ADS_LSB_NV_GAIN1 / gain / 1000.0, r.rms * a, r.peak * a,
			    r.rms > 0.0 ? r.peak / r.rms : 0.0, r.mean, gain);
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
