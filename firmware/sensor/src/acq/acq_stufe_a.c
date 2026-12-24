/*
 * Erfassung Stufe A (Softwareplan 4.4): DRDY-Interrupt + Zephyr-SPI, ein
 * Rahmen je DRDY, wie in der Bring-Up-Firmware erprobt (2 MHz, 0 CRC-Fehler).
 * Ein Thread liest die Rahmen in zwei aufeinanderfolgende Blockpuffer (wie
 * Stufe B: Block A, Block B) und übergibt je Block die Struktur acq_block.
 *
 * Anker: GRTC-Zeit, die der DRDY-ISR bei der Flanke des letzten Rahmens
 * des Blocks genommen hat (k_cycle_get_64, 1 us; Flankenzahl und Zeit
 * zusammen gelesen). Das entspricht Variante A2 ohne Geradenausgleich; die
 * Latenz des GPIO-Interrupts geht ungefiltert ein.
 *
 * Lücken (mehr DRDY-Flanken als gelesene Rahmen): Der ADC hält zwei
 * Datensätze vor, danach stimmt die Zuordnung DRDY <-> Daten nicht mehr
 * (Plan 4.3). Deshalb SYNC, Rahmen verwerfen und mit einem neuen Block
 * (ACQ_BLK_F_FIRST) weiter, statt Daten mit falscher Zeit zu liefern.
 *
 * Analogteil weg (Plan 4.3 "ADC weg", 4.9): kein DRDY in 3 Blockdauern beim
 * Start oder im Betrieb -> X1 aus, pwr meldet ANALOG_AUS; RESET-Bit bzw.
 * Blöcke ohne gültigen Rahmen -> acq_recover(), nach 3 erfolglosen
 * Neuaufbauten ebenfalls ANALOG_AUS. Neue Versuche plant pwr.
 *
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "acq.h"
#include "adc_bus_zephyr.h"
#include "adc_raster.h"
#include "pwr.h"

LOG_MODULE_REGISTER(acq, LOG_LEVEL_INF);

#define ACQ_STACK_SIZE 2048
#define ACQ_PRIORITY   K_PRIO_COOP(2)

/* Block A und Block B lückenlos hintereinander wie in Stufe B (Plan 4.4) */
static uint8_t blk_buf[2][ADC_N_BLOCK * ADS_FRAME_BYTES] __aligned(4);

/* Tiefe 1: Bei zwei Puffern darf nur ein fertiger Block warten, der andere wird gerade gefüllt */
K_MSGQ_DEFINE(blk_q, sizeof(struct acq_block), 1, 4);
static K_SEM_DEFINE(run_sem, 0, 1);  /* go() -> Thread: loslaufen */
static K_SEM_DEFINE(idle_sem, 0, 1); /* Thread -> halt(): run() ist zu Ende */
static K_MUTEX_DEFINE(ctl_lock);     /* ordnet Start, Stopp und Registerzugriffe */

static struct adc_dev adc;
static struct adc_offset start_offset;
static atomic_t start_count; /* erfolgreiche acq_start(), gehört zu start_offset */
static struct acq_stats stats;
static atomic_t stop_req;
static atomic_t recover_cnt; /* Neuaufbauten seit dem letzten brauchbaren Block */
static volatile bool running;
static uint8_t gains[ADS_CHANNELS] = { 1, 1, 1, 1, 1, 1, 1, 1 };

struct adc_dev *acq_adc(void)
{
	return &adc;
}

const struct adc_offset *acq_start_offset(void)
{
	return &start_offset;
}

uint32_t acq_start_count(void)
{
	return (uint32_t)atomic_get(&start_count);
}

/**
 * @brief Fertigen Block an den Verbraucher übergeben.
 *
 * Hat er den vorigen noch nicht abgeholt, wird dieser verworfen, denn sein Puffer wird gleich
 * überschrieben; der neue Block trägt dann ACQ_BLK_F_OVERRUN.
 *
 * @param[in,out] blk fertiger Block
 */
static void deliver(struct acq_block *blk)
{
	if (k_msgq_put(&blk_q, blk, K_NO_WAIT) != 0) {
		/* voriger Block nicht abgeholt: sein Puffer wird gleich überschrieben */
		k_msgq_purge(&blk_q);
		stats.overruns++;
		blk->flags |= ACQ_BLK_F_OVERRUN;
		(void)k_msgq_put(&blk_q, blk, K_NO_WAIT);
	}
	stats.blocks++;
}

/**
 * @brief Analogteil als ausgefallen behandeln: X1 aus (Plan 4.9, ANALOG_AUS), an pwr melden.
 */
static void analog_lost(void)
{
	adc_clock_off(&adc);
	pwr_report_analog(PWR_ANALOG_OFF);
}

/**
 * @brief Rahmen lesen und als Blöcke übergeben, bis acq_stop() kommt oder DRDY ausbleibt.
 *
 * Fehlt eine DRDY-Flanke, wird neu synchronisiert und mit einem neuen Block weitergemacht.
 */
static void run(void)
{
	const struct adc_bus *bus = adc.bus;
	struct acq_block blk = { .flags = ACQ_BLK_F_FIRST };
	uint32_t block_no = 0, idx = 0, cur = 0;
	uint32_t last_edges, edges;
	uint64_t t_edge;

	/* Zuordnung DRDY <-> Daten erst unmittelbar vor der Schleife festlegen */
	if (adc_resync(&adc) != 0) {
		stats.drdy_timeouts++;
		analog_lost();
		return;
	}
	adc_bus_zephyr_drdy_snapshot(&last_edges, &t_edge);
	while (!atomic_get(&stop_req)) {
		if (bus->drdy_wait(bus, ADC_DRDY_TIMEOUT_US) != 0) {
			stats.drdy_timeouts++;
			LOG_WRN("kein DRDY in %u us, Erfassung gestoppt", ADC_DRDY_TIMEOUT_US);
			analog_lost();
			return;
		}
		/* Flankenzahl und Zeit gehören zusammen (Anker = Zeit genau dieser Flanke) */
		adc_bus_zephyr_drdy_snapshot(&edges, &t_edge);
		if (adc_frame_read(&adc, &blk_buf[cur][idx * ADS_FRAME_BYTES]) != 0) {
			/* last_edges bleibt stehen: die nächste Runde sieht die Lücke */
			stats.spi_errors++;
			continue;
		}
		stats.frames++;
		/*
		 * Verpasste Flanke: Welcher Datensatz gerade kam, ist unsicher (siehe Dateikopf).
		 * Den angefangenen Block aufgeben, statt ihn um einen Rahmen verschoben zu liefern.
		 */
		if (edges - last_edges > 1u) {
			stats.frames_missed += edges - last_edges - 1u;
			stats.resyncs++;
			(void)adc_resync(&adc);
			adc_bus_zephyr_drdy_snapshot(&last_edges, &t_edge);
			idx = 0;
			blk.flags = ACQ_BLK_F_FIRST;
			continue;
		}
		last_edges = edges;
		if (++idx < ADC_N_BLOCK) {
			continue;
		}
		blk.block_no = block_no++;
		blk.anchor_us = t_edge;
		blk.anchor_ok = true;
		blk.flags |= ACQ_BLK_F_ANCHOR_ISR;
		blk.p_data = blk_buf[cur];
		deliver(&blk);
		blk.flags = 0;
		cur ^= 1u;
		idx = 0;
	}
}

/**
 * @brief Erfassungsthread: wartet auf go(), führt run() aus und meldet das Ende.
 *
 * @param[in] p1 unbenutzt
 * @param[in] p2 unbenutzt
 * @param[in] p3 unbenutzt
 */
static void acq_thread(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	for (;;) {
		k_sem_take(&run_sem, K_FOREVER);
		running = true;
		run();
		running = false;
		k_sem_give(&idle_sem);
	}
}

K_THREAD_DEFINE(acq_tid, ACQ_STACK_SIZE, acq_thread, NULL, NULL, NULL, ACQ_PRIORITY, 0, 0);

int acq_init(void)
{
	int err = adc_bus_zephyr_init();

	adc_init(&adc, adc_bus_zephyr());
	return err;
}

/**
 * @brief Erfassungsthread anhalten und warten, bis er steht. Nur mit gehaltener ctl_lock.
 *
 * Alle Wartezeiten im Thread sind begrenzt (Resync höchstens 3, sonst 1 DRDY-Timeout), 1 s reicht.
 *
 * @return true, wenn die Erfassung lief
 */
static bool halt(void)
{
	if (!running) {
		return false;
	}
	atomic_set(&stop_req, 1);
	if (k_sem_take(&idle_sem, K_MSEC(1000)) == 0) {
		atomic_set(&stop_req, 0);
	} else {
		/* stop_req bleibt gesetzt, der Thread hält spätestens nach dem nächsten Rahmen */
		LOG_ERR("Erfassungsthread hält nicht an");
	}
	k_msgq_purge(&blk_q);
	return true;
}

/**
 * @brief Erfassungsthread loslaufen lassen. Nur mit gehaltener ctl_lock und konfiguriertem ADC.
 */
static void go(void)
{
	atomic_set(&stop_req, 0);
	k_sem_reset(&idle_sem);
	k_sem_give(&run_sem);
	/* warten, bis der Thread wirklich läuft, damit halt() ihn sicher sieht */
	while (!running && !k_sem_count_get(&idle_sem)) {
		k_yield();
	}
}

int acq_start(void)
{
	struct adc_config cfg;
	int err;

	k_mutex_lock(&ctl_lock, K_FOREVER);
	(void)halt();
	adc_config_default(&cfg);
	memcpy(cfg.gain, gains, sizeof(cfg.gain));
	err = adc_start(&adc, &cfg);
	memset(&start_offset, 0, sizeof(start_offset));
	if (!err && CONFIG_NILM_ADC_OFFSET_MS > 0) {
		uint32_t n = (uint32_t)ADC_DIV_ROUND((uint64_t)CONFIG_NILM_ADC_OFFSET_MS *
						     ADC_F_DATA_MHZ, 1000000u);

		/* Fehler hier ist kein Startfehler: Startwert kommt dann aus cfg (Plan 4.3) */
		if (adc_offset_measure(&adc, ADC_OFFSET_MUX_SHORT, n, &start_offset) != 0) {
			LOG_WRN("Offset-Kurzmessung fehlgeschlagen");
			memset(&start_offset, 0, sizeof(start_offset));
		}
	}
	if (!err) {
		LOG_INF("ADC ID 0x%04x, MODE 0x%04x, CLOCK 0x%04x, DRDY %u ns, %u Rahmen/Block",
			adc.id, adc.mode, adc.clock, adc.drdy_period_ns, ADC_N_BLOCK);
		(void)atomic_inc(&start_count); /* start_offset ist fertig, noch kein Block da */
		go();
	} else if (err == -ENODEV) {
		adc_clock_off(&adc);
	} else {
		LOG_WRN("adc_start: %d (DRDY %u ns, Soll %u ns)", err, adc.drdy_period_ns,
			ADC_DRDY_PERIOD_NS);
	}
	k_mutex_unlock(&ctl_lock);
	if (err == -ENODEV) {
		pwr_report_analog(PWR_ANALOG_OFF);
	} else {
		pwr_report_analog(err ? PWR_ANALOG_FAULT : PWR_ANALOG_OK);
	}
	return err;
}

int acq_restart(void)
{
	int err = -ECANCELED;

	/*
	 * Prüfen und Starten unter einer Sperre (rekursiv): Sonst könnte pwr den Analogteil
	 * dazwischen abschalten, und dieser Start machte ihn wieder an.
	 */
	k_mutex_lock(&ctl_lock, K_FOREVER);
	if (running) {
		err = acq_start();
	}
	k_mutex_unlock(&ctl_lock);
	return err;
}

void acq_gain_set(const uint8_t gain[ADS_CHANNELS])
{
	k_mutex_lock(&ctl_lock, K_FOREVER);
	memcpy(gains, gain, sizeof(gains));
	k_mutex_unlock(&ctl_lock);
}

void acq_stop(void)
{
	k_mutex_lock(&ctl_lock, K_FOREVER);
	(void)halt();
	k_mutex_unlock(&ctl_lock);
}

bool acq_pause(void)
{
	/* Sperre bleibt bis acq_resume() gehalten (k_mutex ist rekursiv) */
	k_mutex_lock(&ctl_lock, K_FOREVER);
	return halt();
}

void acq_resume(bool was_running)
{
	if (was_running) {
		go();
	}
	k_mutex_unlock(&ctl_lock);
}

int acq_recover(void)
{
	/* atomic_inc() liefert den alten Wert: ACQ_RECOVER_MAX Versuche, der nächste gibt auf */
	if ((uint32_t)atomic_inc(&recover_cnt) >= ACQ_RECOVER_MAX) {
		atomic_clear(&recover_cnt);
		LOG_WRN("%u Neuaufbauten ohne brauchbaren Block: Analogteil als ausgefallen gemeldet",
			ACQ_RECOVER_MAX);
		k_mutex_lock(&ctl_lock, K_FOREVER);
		(void)halt();
		adc_clock_off(&adc);
		k_mutex_unlock(&ctl_lock);
		pwr_report_analog(PWR_ANALOG_OFF);
		return -ENODEV;
	}
	stats.restarts++;
	return acq_restart();
}

int acq_block_get(struct acq_block *blk, k_timeout_t timeout)
{
	return k_msgq_get(&blk_q, blk, timeout);
}

uint32_t acq_block_check(const struct acq_block *blk, uint32_t *n_crc)
{
	uint32_t all = 0, crc = 0;

	for (uint32_t i = 0; i < ADC_N_BLOCK; i++) {
		uint32_t f = ads_frame_check(&blk->p_data[i * ADS_FRAME_BYTES], adc.ch_mask);

		all |= f;
		crc += (f & ADS_CHK_CRC) != 0u;
		stats.reset_frames += (f & ADS_CHK_RESET) != 0u;
		stats.rx_crc_errors += (f & ADS_CHK_RX_CRC) != 0u;
		stats.regmap_frames += (f & ADS_CHK_REG_MAP) != 0u;
		stats.drdy_missing += (f & ADS_CHK_DRDY) != 0u;
		stats.clip_frames += (f & ADS_CHK_CLIP) != 0u;
	}
	stats.crc_errors += crc;
	if (!(all & ADS_CHK_RESET) && crc < ADC_N_BLOCK) {
		atomic_clear(&recover_cnt);
	}
	if (n_crc != NULL) {
		*n_crc = crc;
	}
	return all;
}

void acq_stats_get(struct acq_stats *st)
{
	*st = stats;
	st->running = running;
}
