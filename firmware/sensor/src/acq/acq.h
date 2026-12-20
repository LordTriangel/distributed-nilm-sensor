/*
 * Schnittstelle der Erfassungskette (Plan Abschnitt 4.4).
 *
 * Zwei sauber getrennte Backends per Kconfig-Auswahl:
 * - Stufe A (CONFIG_NILM_ACQ_STAGE_A, Labor-Build): Zephyr-SPI + DRDY-IRQ.
 * - Stufe B (CONFIG_NILM_ACQ_STAGE_B, Feld-Build): Hardware-Kette mit nrfx
 *   (GPIOTE20, DPPIC20, SPIM23 ArrayList, TIMER21/TIMER22, GRTC-Capture).
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_ACQ_H
#define NILM_ACQ_H

#include <stdbool.h>
#include <stdint.h>
#include <zephyr/kernel.h>

#include "acq_time.h"
#include "ads131m08.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ACQ_BLOCK_BYTES (ACQ_BLOCK_FRAMES * ADS_FRAME_BYTES) /* 2400 Byte */

/* Übergabestruktur von acq an det (Plan 4.4) */
struct acq_block {
	uint32_t block_no;        /* laufende Blocknummer seit acq_start() */
	uint64_t anchor_us;       /* GRTC-Capture (falls anchor_ok) bzw. ISR-Zeit */
	uint64_t isr_time_us;     /* k_cycle_get_64() in us in der ISR/Thread */
	bool anchor_ok;           /* true = gültiger Hardware-GRTC-Anker */
	uint8_t buf_idx;          /* 0 = Block A, 1 = Block B */
	uint8_t flags;            /* ACQ_FLAG_* */
	uint32_t cnt_drdy;        /* Zählerstand DRDY */
	uint32_t cnt_end;         /* Zählerstand END */
	const uint8_t *p_data;    /* Zeiger auf ACQ_BLOCK_BYTES im Doppelpuffer */
};

/* Diagnosezähler der Erfassungskette */
struct acq_stats {
	uint32_t blocks_total;
	uint32_t blocks_dropped;
	uint32_t anchor_miss;
	uint32_t cnt_mismatch;
	uint32_t overruns;
	uint32_t restarts;
	uint32_t last_cnt_drdy;
	uint32_t last_cnt_end;
	uint64_t last_anchor_us;
	bool running;
};

/*
 * Optionales SPI-Backend für ads131m08_init() vor Start der Kette.
 * - Stufe A: NULL (ads131m08 nutzt Zephyr spi23).
 * - Stufe B: blockierender Einzelrahmen-Transfer über NRF_SPIM23.
 */
const struct ads131m08_bus_ops *acq_get_init_bus(void);

/* Einmalige Initialisierung der Peripherie / Queues */
int acq_init(void);

/* Startet die kontinuierliche Erfassung (erster Block trägt ACQ_FLAG_FIRST_BLOCK) */
int acq_start(void);

/* Stoppt die Erfassung sauber und gibt ggf. GRTC-Active-Request frei */
int acq_stop(void);

/* Stoppt, führt einen SYNC-Puls aus und startet die Kette neu */
int acq_restart(void);

/* Nächsten vollständigen Block aus der Queue holen */
int acq_get_block(struct acq_block *out, k_timeout_t timeout);

/* Aktuelle Zähler kopieren */
void acq_get_stats(struct acq_stats *out);

/* Kurzer Name des aktiven Backends für Logs/Diagnose */
const char *acq_backend_name(void);

#ifdef __cplusplus
}
#endif

#endif /* NILM_ACQ_H */
