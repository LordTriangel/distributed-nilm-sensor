/*
 * Erfassungskette Stufe B (siehe chain.h). Ressourcen (DPPI-Kanäle, GPIOTE-
 * Kanal für CS, GRTC-Kanal) kommen aus den nrfx-/Zephyr-Allokatoren; die vier
 * TIMER sind im Devicetree abgeschaltet und werden direkt über die HAL
 * betrieben (BUILD_ASSERT unten).
 *
 * Nichts hier schreibt in den Flash oder in UICR/NVM: ein Fehler endet
 * schlimmstenfalls mit einem hängenden Lauf, den Reset (oder die
 * Zeitüberschreitung in chain_run) beendet.
 *
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <string.h>

#include <zephyr/devicetree.h>
#include <zephyr/drivers/timer/nrf_grtc_timer.h>
#include <zephyr/irq.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

#include <helpers/nrfx_gppi.h>
#include <hal/nrf_gpio.h>
#include <hal/nrf_spim.h>
#include <hal/nrf_timer.h>
#include <nrfx_gpiote.h>
#include <nrfx_grtc.h>

#include "adc.h"
#include "adc_raster.h"
#include "chain.h"
#include "hal_bus.h"

/* Rollen der Zähler, siehe chain.h */
#define ACQ_SPIM    NRF_SPIM23
#define TIMER_A NRF_TIMER22
#define TIMER_B NRF_TIMER23
#define TIMER_C NRF_TIMER24
#define TIMER_D NRF_TIMER21

#define TIMER_B_NODE DT_NODELABEL(timer23)

BUILD_ASSERT(!DT_NODE_HAS_STATUS_OKAY(DT_NODELABEL(timer21)) &&
	     !DT_NODE_HAS_STATUS_OKAY(DT_NODELABEL(timer22)) &&
	     !DT_NODE_HAS_STATUS_OKAY(DT_NODELABEL(timer23)) &&
	     !DT_NODE_HAS_STATUS_OKAY(DT_NODELABEL(timer24)),
	     "TIMER21..24 müssen im Devicetree abgeschaltet sein (kein Treiber darf sie halten)");
BUILD_ASSERT(DT_REG_ADDR(TIMER_B_NODE) == (uint32_t)NRF_TIMER23, "timer23 ist nicht TIMER23");

#define N_BLOCK  ADC_N_BLOCK
#define FRAME    ADS_FRAME_BYTES
#define BLK_B    (N_BLOCK * FRAME) /* Byte je Block */

/* DMA-Ring: Block 0, Block 1, Schutzblock (fängt einen zu spät umgelenkten Rahmen) */
static uint8_t ring[3 * BLK_B] __aligned(4);
#define GUARD (ring + 2u * BLK_B)
#define GUARD_MARK 0xA5u /* Füllmuster; ein geschriebener Rahmen überschreibt es */

/* Großer Puffer: Mitschnitt (Ring) bzw. DMA-Ziel (linear, letzter Block = Schutz) */
static uint8_t big[CONFIG_ACQTEST_BUF_KB * 1024u] __aligned(4);

/* Sende-Rahmen der Kette, nur bei B-CS2 benutzt (NULL mit Eingangs-CRC) */
static uint8_t txbuf[FRAME] __aligned(4);

/* Blockprotokoll: Anker in us, Kennungen CHAIN_BLK_*, rec_ok1 = A1 gültig */
static uint64_t rec_a1[CONFIG_ACQTEST_MAX_BLOCKS];
static uint64_t rec_a2[CONFIG_ACQTEST_MAX_BLOCKS];
static uint8_t rec_flags[CONFIG_ACQTEST_MAX_BLOCKS];
static uint8_t rec_ok1[CONFIG_ACQTEST_MAX_BLOCKS];

static struct chain_result res;
static struct adc_dev dev;
static int32_t grtc_ch = -1; /* GRTC-Kanal für Anker A1, -1 = chain_init() fehlt */
static uint8_t cs_ch; /* GPIOTE-Kanal für CS (B-CS1) */

/* Eine DPPI-Verbindung: ein Ereignis, eine Aufgabe, dazu weitere Endpunkte auf demselben Kanal */
struct gppi_conn {
	nrfx_gppi_handle_t h;
	uint32_t eep;      /* Registeradresse des Ereignisses */
	uint32_t tep;      /* Registeradresse der Aufgabe */
	uint32_t extra[3]; /* mit conn_attach() angehängte Endpunkte, für conn_release() gemerkt */
	uint8_t n_extra;
	bool used;
};

/* DRDY -> START, SPIM END -> Zähler, TIMER_A -> GRTC; Bild in chain.h */
static struct gppi_conn c_drdy, c_end, c_cap;

/* Laufzustand: chain_run() setzt ihn, der Blockinterrupt schreibt blk, stop und active */
static struct {
	uint8_t mode;          /* enum chain_mode */
	uint8_t mask;          /* gespeicherte Kanäle */
	uint8_t nch;           /* Anzahl der Kanäle in mask */
	uint32_t target;       /* Blöcke */
	volatile uint32_t blk; /* fertige Blöcke, zugleich Nummer des laufenden */
	uint32_t store_cap;    /* Rahmen, die in big passen */
	volatile bool stop;    /* Abbruch: Blockzuordnung verloren */
	bool active;           /* false = Blockinterrupt tut nichts */
} run;

/* Auftrag vom Blockinterrupt an den Prüf-Thread */
struct work_item {
	uint32_t j;         /* Blocknummer oder WORK_FLUSH */
	const uint8_t *src; /* N_BLOCK Rahmen im DMA-Puffer */
};

/* Kennung im Feld j: alle Einträge davor sind abgearbeitet */
#define WORK_FLUSH UINT32_MAX

K_MSGQ_DEFINE(work_q, sizeof(struct work_item), 4, 4);
static K_SEM_DEFINE(done_sem, 0, 1); /* Blockinterrupt -> chain_run: Lauf fertig */
static K_SEM_DEFINE(idle_sem, 0, 1); /* Prüf-Thread -> chain_run: WORK_FLUSH erreicht */

/* --- TIMER ------------------------------------------------------------ */

/**
 * @brief TIMER als 32-bit-Ereigniszähler aufsetzen und bei 0 starten.
 *
 * @param[in] t TIMER-Instanz
 * @param[in] cc0 Zählerstand für COMPARE0
 * @param[in] cc1 Zählerstand für COMPARE1
 * @param[in] clear1 true = bei COMPARE1 per Short auf 0 zurück (Umlauf über zwei Blöcke)
 */
static void timer_counter_setup(NRF_TIMER_Type *t, uint32_t cc0, uint32_t cc1, bool clear1)
{
	nrf_timer_task_trigger(t, NRF_TIMER_TASK_STOP);
	nrf_timer_task_trigger(t, NRF_TIMER_TASK_CLEAR);
	nrf_timer_int_disable(t, UINT32_MAX);
	nrf_timer_shorts_disable(t, UINT32_MAX);
	nrf_timer_mode_set(t, NRF_TIMER_MODE_COUNTER);
	nrf_timer_bit_width_set(t, NRF_TIMER_BIT_WIDTH_32);
	nrf_timer_cc_set(t, NRF_TIMER_CC_CHANNEL0, cc0);
	nrf_timer_cc_set(t, NRF_TIMER_CC_CHANNEL1, cc1);
	if (clear1) {
		nrf_timer_shorts_enable(t, NRF_TIMER_SHORT_COMPARE1_CLEAR_MASK);
	}
	nrf_timer_event_clear(t, NRF_TIMER_EVENT_COMPARE0);
	nrf_timer_event_clear(t, NRF_TIMER_EVENT_COMPARE1);
	nrf_timer_task_trigger(t, NRF_TIMER_TASK_START);
}

/**
 * @brief Zählerstand lesen. Belegt dafür das CC-Register 5.
 *
 * @param[in] t TIMER-Instanz
 * @return gezählte Ereignisse
 */
static uint32_t timer_read(NRF_TIMER_Type *t)
{
	nrf_timer_task_trigger(t, nrf_timer_capture_task_get(NRF_TIMER_CC_CHANNEL5));
	return nrf_timer_cc_get(t, NRF_TIMER_CC_CHANNEL5);
}

/**
 * @brief TIMER anhalten, Interrupts und Shorts aus. Der Zählerstand bleibt stehen.
 *
 * @param[in] t TIMER-Instanz
 */
static void timer_off(NRF_TIMER_Type *t)
{
	nrf_timer_int_disable(t, UINT32_MAX);
	nrf_timer_task_trigger(t, NRF_TIMER_TASK_STOP);
	nrf_timer_shorts_disable(t, UINT32_MAX);
}

/* --- DPPI über GPPI ----------------------------------------------------- */

/**
 * @brief DPPI-Verbindung von einem Ereignis zu einer Aufgabe holen, noch gesperrt.
 *
 * @param[out] c Verbindung
 * @param[in] eep Registeradresse des Ereignisses
 * @param[in] tep Registeradresse der Aufgabe
 * @return 0 oder negativer Fehler von nrfx
 */
static int conn_make(struct gppi_conn *c, uint32_t eep, uint32_t tep)
{
	int rc = nrfx_gppi_conn_alloc(eep, tep, &c->h);

	if (rc) {
		return rc;
	}
	c->eep = eep;
	c->tep = tep;
	c->n_extra = 0;
	c->used = true;
	return 0;
}

/**
 * @brief Weiteres Ereignis oder weitere Aufgabe an eine Verbindung hängen.
 *
 * @param[in,out] c Verbindung aus conn_make()
 * @param[in] ep Registeradresse des Ereignisses oder der Aufgabe
 * @return 0, -ENOMEM bei mehr als 3 zusätzlichen Endpunkten, sonst Fehler von nrfx
 */
static int conn_attach(struct gppi_conn *c, uint32_t ep)
{
	if (c->n_extra >= ARRAY_SIZE(c->extra)) {
		return -ENOMEM;
	}
	int rc = nrfx_gppi_ep_attach(ep, c->h);

	if (rc == 0) {
		c->extra[c->n_extra++] = ep;
	}
	return rc;
}

/**
 * @brief Verbindung sperren, alle Endpunkte lösen und den Kanal freigeben.
 *
 * Ohne Wirkung, wenn die Verbindung nicht belegt ist; darf nach halb fertigem Aufbau laufen.
 *
 * @param[in,out] c Verbindung
 */
static void conn_release(struct gppi_conn *c)
{
	if (!c->used) {
		return;
	}
	nrfx_gppi_conn_disable(c->h);
	for (uint8_t i = 0; i < c->n_extra; i++) {
		nrfx_gppi_ep_clear(c->extra[i]);
	}
	nrfx_gppi_conn_free(c->eep, c->tep, c->h);
	c->used = false;
}

/* --- Schutzblock ------------------------------------------------------ */

/**
 * @brief Schutzblock scharf machen: ersten Rahmen mit GUARD_MARK füllen.
 *
 * @param[out] g Anfang des Schutzblocks
 */
static void guard_mark(uint8_t *g)
{
	memset(g, GUARD_MARK, FRAME);
}

/**
 * @brief Prüfen, ob die DMA in den Schutzblock geschrieben hat.
 *
 * @param[in] g Anfang des Schutzblocks
 * @return true, wenn das Füllmuster noch steht
 */
static bool guard_intact(const uint8_t *g)
{
	for (uint32_t i = 0; i < FRAME; i++) {
		if (g[i] != GUARD_MARK) {
			return false;
		}
	}
	return true;
}

/* --- Blockinterrupt (TIMER_B) ----------------------------------------- */

/**
 * @brief Blockinterrupt: das N. bzw. 2N. SPIM-END ist da (TIMER_B COMPARE0/1).
 *
 * Der einzige Eingriff der CPU in die laufende Kette: Ringzeiger zurücksetzen, Zähler vergleichen,
 * Anker A1 und A2 protokollieren, Block an den Prüf-Thread geben. Nach dem letzten Block sperrt er
 * DRDY -> START und weckt chain_run().
 *
 * @param[in] arg unbenutzt
 */
static void timer_b_isr(const void *arg)
{
	ARG_UNUSED(arg);
	const uint64_t t_isr = k_cycle_get_64(); /* Anker A2, deshalb als Erstes */
	const bool c0 = nrf_timer_event_check(TIMER_B, NRF_TIMER_EVENT_COMPARE0);
	const bool c1 = nrf_timer_event_check(TIMER_B, NRF_TIMER_EVENT_COMPARE1);

	if (c0) {
		nrf_timer_event_clear(TIMER_B, NRF_TIMER_EVENT_COMPARE0);
	}
	if (c1) {
		nrf_timer_event_clear(TIMER_B, NRF_TIMER_EVENT_COMPARE1);
	}
	if ((!c0 && !c1) || !run.active) {
		return;
	}

	const uint32_t j = run.blk;
	const uint32_t half = c1 ? 1u : 0u;
	uint8_t flags = 0;

	if (c0 && c1) {
		/* Ein ganzer Block ohne IRQ: Zuordnung nicht mehr sicher, Lauf beenden */
		res.isr_double++;
		run.stop = true;
	}

	if (j < 2u) {
		/* In beiden Modi: gerade der lineare Lauf soll die Fortschaltung allein zeigen */
		res.ptr_seen[half] = ACQ_SPIM->DMA.RX.PTR;
	}
	if (run.mode == CHAIN_RING) {
		/* Zeitkritisch: nach dem 2N. END vor dem nächsten START zurück an den Ringanfang */
		if (half == 1u) {
			nrf_spim_rx_ptr_set(ACQ_SPIM, ring);
		} else if (!guard_intact(GUARD)) {
			/*
			 * Erst hier prüfen: ein verspäteter Rahmen ist sicher fertig
			 * geschrieben. Er war der erste Rahmen dieses Blocks j (Zeiger
			 * nach Block j-1 zu spät zurückgesetzt), also ist Block j verschoben.
			 */
			res.late++;
			flags |= CHAIN_BLK_LATE;
			guard_mark(GUARD);
		}
	}

	/* Plan 4.4: beide Zähler vergleichen; nach dem N. END darf höchstens ein neuer Transfer laufen */
	const uint32_t n_drdy = timer_read(TIMER_C);
	const uint32_t n_end = timer_read(TIMER_D);

	if (n_drdy - n_end > 1u) {
		res.cnt_mismatch++;
		flags |= CHAIN_BLK_CNT;
	}

	/* Anker A1: GRTC-Erfassung bei der N. DRDY-Flanke dieses Blocks */
	uint64_t a1 = 0;
	int rc = z_nrf_grtc_timer_capture_read(grtc_ch, &a1);

	if (rc == 0) {
		flags |= CHAIN_BLK_A1_OK;
	} else if (rc == -EBUSY) {
		res.grtc_busy++;
	} else {
		res.grtc_err++;
	}
	/* Erfassung für den nächsten Block neu scharf machen */
	(void)z_nrf_grtc_timer_capture_prepare(grtc_ch);

	if (j < CONFIG_ACQTEST_MAX_BLOCKS) {
		rec_a1[j] = k_cyc_to_us_floor64(a1);
		rec_a2[j] = k_cyc_to_us_floor64(t_isr);
		rec_ok1[j] = (flags & CHAIN_BLK_A1_OK) ? 1u : 0u;
		rec_flags[j] |= flags;
	}

	const struct work_item it = {
		.j = j,
		.src = (run.mode == CHAIN_RING) ? ring + half * BLK_B : big + j * BLK_B,
	};

	if (k_msgq_put(&work_q, &it, K_NO_WAIT) != 0) {
		res.queue_full++;
	}

	run.blk = j + 1u;
	if (run.blk >= run.target || run.stop) {
		nrfx_gppi_conn_disable(c_drdy.h); /* keine neuen Transfers mehr */
		run.active = false;
		k_sem_give(&done_sem);
	}
}

/* --- Prüf-Thread ------------------------------------------------------- */

/**
 * @brief Kanäle der Maske aus einem Rahmen in den großen Puffer kopieren.
 *
 * Nur im Ring-Modus (linear liegen die Rahmen schon dort). Ist der Puffer voll, bleibt es beim
 * Prüfen ohne Speichern. Läuft im Prüf-Thread.
 *
 * @param[in] fr Rahmen mit ADS_FRAME_BYTES Byte
 */
static void store_frame(const uint8_t *fr)
{
	if (run.mode != CHAIN_RING || res.stored >= run.store_cap) {
		return;
	}
	uint8_t *dst = big + res.stored * (3u * run.nch);

	for (uint32_t k = 0; k < ADS_CHANNELS; k++) {
		if (run.mask & BIT(k)) {
			memcpy(dst, fr + 3u * (1u + k), 3u);
			dst += 3;
		}
	}
	res.stored++;
}

/**
 * @brief Prüf-Thread: jeden Rahmen eines Blocks prüfen, Fehler zählen, Kanäle speichern.
 *
 * Kooperativ. WORK_FLUSH beantwortet er mit idle_sem, dann sind alle Blöcke davor fertig.
 *
 * @param[in] p1 unbenutzt
 * @param[in] p2 unbenutzt
 * @param[in] p3 unbenutzt
 */
static void worker(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	struct work_item it;

	for (;;) {
		/*
		 * Ohne Zeitgrenze warten: ein periodisches Aufwachen würde den
		 * SYSCOUNTER wecken und die Messung der A1-Anker im Schlaf
		 * (T-ACQ-0 c) verfälschen.
		 */
		(void)k_msgq_get(&work_q, &it, K_FOREVER);
		if (it.j == WORK_FLUSH) {
			k_sem_give(&idle_sem);
			continue;
		}
		bool bad = false;

		for (uint32_t f = 0; f < N_BLOCK; f++) {
			const uint8_t *fr = it.src + f * FRAME;
			uint32_t chk = ads_frame_check(fr, dev.ch_mask);

			res.crc += (chk & ADS_CHK_CRC) ? 1u : 0u;
			res.reset += (chk & ADS_CHK_RESET) ? 1u : 0u;
			res.rx_crc += (chk & ADS_CHK_RX_CRC) ? 1u : 0u;
			res.regmap += (chk & ADS_CHK_REG_MAP) ? 1u : 0u;
			res.drdy_miss += (chk & ADS_CHK_DRDY) ? 1u : 0u;
			res.clip += (chk & ADS_CHK_CLIP) ? 1u : 0u;
			bad |= (chk & (ADS_CHK_CRC | ADS_CHK_RESET | ADS_CHK_RX_CRC)) != 0u;
			store_frame(fr);
		}
		res.frames_checked += N_BLOCK;

		/* Im Ring wird die Hälfte ab dem übernächsten Blockinterrupt überschrieben */
		bool wlate = (run.mode == CHAIN_RING) && (run.blk >= it.j + 2u);

		if (wlate) {
			res.worker_late++;
		}
		if (it.j < CONFIG_ACQTEST_MAX_BLOCKS) {
			rec_flags[it.j] |= (bad ? CHAIN_BLK_ERR : 0u) | (wlate ? CHAIN_BLK_WLATE : 0u);
		}
	}
}

K_THREAD_DEFINE(chain_worker, 2048, worker, NULL, NULL, NULL, K_PRIO_COOP(2), 0, 0);

/* --- Auswertung --------------------------------------------------------- */

/**
 * @brief Blockprotokoll auswerten: Histogramme und Latenz A2 - A1 nach res schreiben.
 *
 * Läuft nach dem Abbau der Kette. Ohne gültigen Anker A1 bleiben h_a1, h_lat und h_fit leer.
 */
static void evaluate(void)
{
	const uint32_t n = MIN(res.blocks, (uint32_t)CONFIG_ACQTEST_MAX_BLOCKS);
	const int32_t nominal = (int32_t)ADC_BLOCK_US;
	int64_t lat_sum = 0;
	uint32_t lat_n = 0;

	as_hist_init(&res.h_a1);
	as_hist_init(&res.h_a2);
	as_hist_init(&res.h_lat);
	as_hist_init(&res.h_fit);
	res.lat_min_us = INT32_MAX;
	res.lat_max_us = INT32_MIN;

	for (uint32_t j = 0; j < n; j++) {
		if (j > 0u) {
			if (rec_ok1[j] && rec_ok1[j - 1u]) {
				as_hist_add(&res.h_a1, (int32_t)(rec_a1[j] - rec_a1[j - 1u]) - nominal);
			}
			as_hist_add(&res.h_a2, (int32_t)(rec_a2[j] - rec_a2[j - 1u]) - nominal);
		}
		if (rec_ok1[j]) {
			int32_t lat = (int32_t)(int64_t)(rec_a2[j] - rec_a1[j]);

			lat_sum += lat;
			lat_n++;
			res.lat_min_us = MIN(res.lat_min_us, lat);
			res.lat_max_us = MAX(res.lat_max_us, lat);
		}
	}
	if (lat_n == 0u) {
		res.lat_mean_us = 0.0;
		res.lat_min_us = 0;
		res.lat_max_us = 0;
		return;
	}
	res.lat_mean_us = (double)lat_sum / (double)lat_n;
	const int64_t lat0 = (int64_t)(res.lat_mean_us + (res.lat_mean_us >= 0.0 ? 0.5 : -0.5));

	for (uint32_t j = 0; j < n; j++) {
		if (!rec_ok1[j]) {
			continue;
		}
		as_hist_add(&res.h_lat, (int32_t)((int64_t)(rec_a2[j] - rec_a1[j]) - lat0));

		double est;

		/* Erst mit vollem Fenster: geglättetes A2 (rec_a2 + est) gegen A1 */
		if (j + 1u >= CHAIN_FIT_W && as_fit_at(rec_a2, NULL, j, CHAIN_FIT_W, &est)) {
			double d = (double)(int64_t)(rec_a2[j] - rec_a1[j]) + est - (double)lat0;

			as_hist_add(&res.h_fit, (int32_t)(d + (d >= 0.0 ? 0.5 : -0.5)));
		}
	}
}

/* --- Ablauf --------------------------------------------------------------- */

int chain_init(void)
{
	int rc = hal_bus_init();

	if (rc) {
		return rc;
	}
	adc_init(&dev, hal_bus());

	rc = nrfx_gpiote_channel_alloc(hal_bus_pins()->gpiote, &cs_ch);
	if (rc) {
		return rc;
	}
	grtc_ch = z_nrf_grtc_timer_chan_alloc();
	if (grtc_ch < 0) {
		return -ENOMEM;
	}
	IRQ_CONNECT(DT_IRQN(TIMER_B_NODE), 1, timer_b_isr, NULL, 0);
	return 0;
}

/**
 * @brief CS vom GPIO an GPIOTE übergeben (B-CS1), Anfangspegel high.
 *
 * Pegel setzen danach nur noch die Aufgaben SET und CLR, die chain_build() an DPPI hängt.
 *
 * @return 0 oder negativer Fehler von nrfx
 */
static int cs_gpiote_on(void)
{
	const struct hal_pins *p = hal_bus_pins();
	const nrfx_gpiote_output_config_t out = NRFX_GPIOTE_DEFAULT_OUTPUT_CONFIG;
	const nrfx_gpiote_task_config_t task = {
		.task_ch = cs_ch,
		.polarity = NRF_GPIOTE_POLARITY_TOGGLE,
		.init_val = NRF_GPIOTE_INITIAL_VALUE_HIGH,
	};
	int rc = nrfx_gpiote_output_configure(p->gpiote, p->cs, &out, &task);

	if (rc == 0) {
		nrfx_gpiote_out_task_enable(p->gpiote, p->cs);
	}
	return rc;
}

/**
 * @brief CS von GPIOTE lösen.
 *
 * hal_bus_polled_mode() muss folgen und setzt CS wieder als GPIO-Ausgang high.
 */
static void cs_gpiote_off(void)
{
	const struct hal_pins *p = hal_bus_pins();

	nrfx_gpiote_out_task_disable(p->gpiote, p->cs);
	(void)nrfx_gpiote_pin_uninit(p->gpiote, p->cs);
}

/**
 * @brief Alle DPPI-Verbindungen der Kette anlegen, noch gesperrt (Bild in chain.h).
 *
 * Bei einem Fehler bleiben die bis dahin belegten Kanäle stehen; chain_teardown() gibt sie frei.
 *
 * @param[in] cfg Einstellungen, benutzt wird die CS-Variante
 * @return 0 oder negativer Fehler
 */
static int chain_build(const struct chain_cfg *cfg)
{
	const struct hal_pins *p = hal_bus_pins();
	int rc;

	/* Beide Blockgrenzen von TIMER_A lösen dieselbe GRTC-Erfassung aus */
	rc = conn_make(&c_cap, nrf_timer_event_address_get(TIMER_A, NRF_TIMER_EVENT_COMPARE0),
		       z_nrf_grtc_timer_capture_task_address_get(grtc_ch));
	rc = rc ? rc : conn_attach(&c_cap,
				   nrf_timer_event_address_get(TIMER_A, NRF_TIMER_EVENT_COMPARE1));

	rc = rc ? rc : conn_make(&c_end, nrf_spim_event_address_get(ACQ_SPIM, NRF_SPIM_EVENT_END),
				 nrf_timer_task_address_get(TIMER_B, NRF_TIMER_TASK_COUNT));
	rc = rc ? rc : conn_attach(&c_end, nrf_timer_task_address_get(TIMER_D, NRF_TIMER_TASK_COUNT));

	rc = rc ? rc : conn_make(&c_drdy, p->drdy_evt_addr,
				 nrf_spim_task_address_get(ACQ_SPIM, NRF_SPIM_TASK_START));
	rc = rc ? rc : conn_attach(&c_drdy, nrf_timer_task_address_get(TIMER_A, NRF_TIMER_TASK_COUNT));
	rc = rc ? rc : conn_attach(&c_drdy, nrf_timer_task_address_get(TIMER_C, NRF_TIMER_TASK_COUNT));

	/*
	 * CS fällt mit demselben DPPI-Ereignis, das den Transfer startet. Ob der Abstand zur
	 * ersten SCLK-Flanke reicht (t_d(CSSC)), misst T-ACQ-0 am Logikanalysator.
	 */
	if (rc == 0 && cfg->cs == CHAIN_CS1) {
		rc = conn_attach(&c_drdy, nrfx_gpiote_clr_task_address_get(p->gpiote, p->cs));
		rc = rc ? rc : conn_attach(&c_end, nrfx_gpiote_set_task_address_get(p->gpiote, p->cs));
	}
	return rc;
}

/**
 * @brief Kette abbauen: DPPI zuerst, dann Zähler und SPIM23 anhalten, GRTC-Anforderung lösen.
 *
 * Auch nach einem unvollständigen Aufbau zulässig. CS und SPIM-Einstellungen setzt chain_run()
 * danach zurück.
 */
static void chain_teardown(void)
{
	conn_release(&c_drdy);
	conn_release(&c_end);
	conn_release(&c_cap);
	irq_disable(DT_IRQN(TIMER_B_NODE));
	timer_off(TIMER_A);
	timer_off(TIMER_B);
	timer_off(TIMER_C);
	timer_off(TIMER_D);
	nrf_spim_task_trigger(ACQ_SPIM, NRF_SPIM_TASK_STOP);
	nrfx_grtc_active_request_set(false);
}

int chain_run(const struct chain_cfg *cfg, uint32_t ms, uint8_t mask)
{
	const struct hal_pins *p = hal_bus_pins();
	const uint32_t presc = hal_bus_prescaler(cfg->sclk_hz);
	struct adc_config acfg;
	int rc;

	memset(&res, 0, sizeof(res));
	res.n_block = N_BLOCK;
	if (presc == 0u || mask == 0u || cfg->rxdelay > 7u || grtc_ch < 0) {
		res.err = -EINVAL;
		return res.err;
	}

	/* 1. ADC gepollt starten (CS als GPIO, Konfiguration mit 2 MHz) */
	hal_bus_polled_mode();
	hal_bus_errata_set(cfg->errata);
	adc_config_default(&acfg);
	acfg.rx_crc = (cfg->cs == CHAIN_CS2);
	rc = adc_start(&dev, &acfg);
	if (rc) {
		res.err = rc;
		return rc;
	}

	/* 2. Umfang */
	uint32_t want = (uint32_t)ADC_DIV_CEIL((uint64_t)ms * 1000u, ADC_BLOCK_US);

	want = CLAMP(want, 1u, (uint32_t)CONFIG_ACQTEST_MAX_BLOCKS);
	run.mode = cfg->mode;
	run.mask = mask;
	run.nch = (uint8_t)capout_nch(mask);
	run.blk = 0;
	run.stop = false;
	uint8_t *dma_base;

	if (cfg->mode == CHAIN_LIN) {
		uint32_t cap_blocks = (uint32_t)(sizeof(big) / BLK_B);

		if (cap_blocks < 2u) {
			res.err = -ENOMEM;
			return res.err;
		}
		want = MIN(want, cap_blocks - 1u); /* letzter Block ist Schutz */
		guard_mark(big + want * BLK_B);
		dma_base = big;
		run.store_cap = 0;
	} else {
		guard_mark(GUARD);
		dma_base = ring;
		run.store_cap = (uint32_t)(sizeof(big) / (3u * run.nch));
	}
	run.target = want;
	memset(rec_flags, 0, sizeof(rec_flags));
	memset(rec_ok1, 0, sizeof(rec_ok1));
	k_msgq_purge(&work_q);
	k_sem_reset(&done_sem);

	/* 3. SPIM23 für die Kette: RX-Liste, ORC = 0, kein PSEL.CSN */
	nrf_spim_disable(ACQ_SPIM);
	nrf_spim_prescaler_set(ACQ_SPIM, presc);
	nrf_spim_iftiming_set(ACQ_SPIM, cfg->rxdelay);
	nrf_spim_rx_buffer_set(ACQ_SPIM, dma_base, FRAME);
	nrf_spim_rx_list_enable(ACQ_SPIM);
	nrf_spim_tx_list_disable(ACQ_SPIM);
	if (cfg->cs == CHAIN_CS2) {
		/* CS dauerhaft low: jeder Rahmen trägt das Eingangs-CRC (NULL + CRC) */
		adc_null_frame(&dev, txbuf);
		nrf_spim_tx_buffer_set(ACQ_SPIM, txbuf, FRAME);
	} else {
		nrf_spim_tx_buffer_set(ACQ_SPIM, txbuf, 0); /* nur ORC = 0x00 = NULL */
	}
	nrf_spim_event_clear(ACQ_SPIM, NRF_SPIM_EVENT_END);
	nrf_spim_event_clear(ACQ_SPIM, NRF_SPIM_EVENT_STARTED);
	nrf_spim_enable(ACQ_SPIM);
	/* Errata-Umgehung 55/69 bleibt den ganzen Lauf gesetzt, siehe errata_reg() in hal_bus.c */
	*(volatile uint32_t *)((uint8_t *)ACQ_SPIM + 0xC80) = cfg->errata ? 0x82u : 0u;
	res.ptr_expect[0] = (uint32_t)(uintptr_t)(dma_base + BLK_B);
	res.ptr_expect[1] = (uint32_t)(uintptr_t)(dma_base + 2u * BLK_B);

	/* 4. CS */
	if (cfg->cs == CHAIN_CS1) {
		rc = cs_gpiote_on();
	} else {
		nrf_gpio_pin_clear(p->cs);
	}

	/* 5. Zähler */
	timer_counter_setup(TIMER_A, N_BLOCK, 2u * N_BLOCK, true);
	timer_counter_setup(TIMER_B, N_BLOCK, 2u * N_BLOCK, true);
	timer_counter_setup(TIMER_C, UINT32_MAX, UINT32_MAX, false);
	timer_counter_setup(TIMER_D, UINT32_MAX, UINT32_MAX, false);
	nrf_timer_int_enable(TIMER_B, NRF_TIMER_INT_COMPARE0_MASK | NRF_TIMER_INT_COMPARE1_MASK);
	NVIC_ClearPendingIRQ(DT_IRQN(TIMER_B_NODE));
	irq_enable(DT_IRQN(TIMER_B_NODE));

	/* 6. GRTC */
	nrfx_grtc_active_request_set(cfg->anchor == CHAIN_A1);
	if (rc == 0) {
		rc = z_nrf_grtc_timer_capture_prepare(grtc_ch);
	}

	/* 7. Verbindungen; DRDY -> START zuletzt freigeben */
	rc = rc ? rc : chain_build(cfg);
	if (rc) {
		res.err = rc;
		goto out;
	}
	run.active = true;
	nrfx_gppi_conn_enable(c_cap.h);
	nrfx_gppi_conn_enable(c_end.h);
	/*
	 * SYNC-Puls direkt vor der Freigabe: nach der Pause seit adc_start stimmt
	 * die Zuordnung DRDY <-> Daten sonst nicht (zwei interne Datensätze,
	 * Plan 4.3); der erste Block enthält das Einschwingen des Sinc3 (Plan 4.4).
	 */
	{
		const struct adc_bus *b = hal_bus();

		b->sync_set(b, true);
		k_busy_wait(ADC_SYNC_PULSE_US);
		b->sync_set(b, false);
	}
	/* Ereignis aus dem gepollten Betrieb löschen, dann die Kette freigeben */
	*(volatile uint32_t *)p->drdy_evt_addr = 0u;
	nrfx_gppi_conn_enable(c_drdy.h);

	/* 8. Warten: Solldauer, 3 DRDY-Wartezeiten und 500 ms Reserve */
	const uint32_t wait_ms = (uint32_t)((uint64_t)want * ADC_BLOCK_US / 1000u) +
				 3u * ADC_DRDY_TIMEOUT_US / 1000u + 500u;

	if (k_sem_take(&done_sem, K_MSEC(wait_ms)) != 0) {
		res.err = (run.blk == 0u) ? -ENODEV : -ETIMEDOUT;
	}
	nrfx_gppi_conn_disable(c_drdy.h);
	run.active = false;
	k_busy_wait(2u * ADC_DRDY_PERIOD_NS / 1000u + 200u); /* laufenden Transfer abschließen */
	res.drdy_total = timer_read(TIMER_C);
	res.end_total = timer_read(TIMER_D);
	res.blocks = run.blk;
	if (run.stop && res.err == 0) {
		res.err = -EIO;
	}
	/* Linear: Rahmen nach dem letzten Block, der Blockinterrupt hat zu spät abgeschaltet */
	if (!guard_intact(run.mode == CHAIN_RING ? GUARD : big + want * BLK_B)) {
		res.late++;
	}

	/* Prüf-Thread leerlaufen lassen, sonst fehlen die letzten Blöcke in den Zählern */
	{
		const struct work_item flush = { .j = WORK_FLUSH, .src = NULL };

		k_sem_reset(&idle_sem);
		if (k_msgq_put(&work_q, &flush, K_MSEC(500)) == 0) {
			(void)k_sem_take(&idle_sem, K_MSEC(500));
		}
	}

	if (run.mode == CHAIN_LIN) {
		res.stored = res.blocks * N_BLOCK;
	}

out:
	chain_teardown();
	if (cfg->cs == CHAIN_CS1) {
		cs_gpiote_off();
	}
	hal_bus_polled_mode(); /* CS high, Liste aus, Errata-Register 0 */
	if (cfg->cs == CHAIN_CS2) {
		/* CS high hat die Schnittstelle zurückgesetzt; Eingangs-CRC bleibt im ADC aktiv */
		dev.rx_crc = true;
	}
	evaluate();
	return res.err;
}

const struct chain_result *chain_result_get(void)
{
	return &res;
}

uint32_t chain_records(const uint64_t **a1, const uint64_t **a2, const uint8_t **flags)
{
	*a1 = rec_a1;
	*a2 = rec_a2;
	*flags = rec_flags;
	return MIN(res.blocks, (uint32_t)CONFIG_ACQTEST_MAX_BLOCKS);
}

bool chain_capture(struct capout_hdr *hdr, struct capout_src *src)
{
	if (res.stored == 0u) {
		return false;
	}
	memset(hdr, 0, sizeof(*hdr));
	hdr->frames = res.stored;
	hdr->mask = run.mask;
	hdr->period_ns = ADC_DRDY_PERIOD_NS;
	hdr->lsb_fv = (uint32_t)(ADS_LSB_NV_GAIN1 * 1000000.0); /* Gain 1 (adc_config_default) */
	hdr->ratio = CONFIG_NILM_CT_RATIO;
	hdr->burden_mohm = CONFIG_NILM_BURDEN_MOHM;
	hdr->pre = 0;
	hdr->trig = -1;
	hdr->trig_ma = 0;
	hdr->crc = res.crc;
	hdr->clip = res.clip;
	hdr->missed = (int32_t)(res.drdy_total - res.end_total);
	hdr->fdata_mhz = ADC_F_DATA_MHZ;

	memset(src, 0, sizeof(*src));
	src->buf = big;
	src->ring_frames = res.stored;
	src->start = 0;
	if (run.mode == CHAIN_LIN) {
		/* volle ADC-Rahmen: Statuswort, 8 Kanäle, CRC */
		src->stride = FRAME;
		for (uint32_t k = 0; k < ADS_CHANNELS; k++) {
			src->ch_off[k] = (uint8_t)(3u * (1u + k));
		}
	} else {
		/* gepackt von store_frame(): nur die Kanäle der Maske */
		src->stride = 3u * run.nch;
		uint8_t off = 0;

		for (uint32_t k = 0; k < ADS_CHANNELS; k++) {
			src->ch_off[k] = off;
			if (run.mask & BIT(k)) {
				off += 3u;
			}
		}
	}
	return true;
}
