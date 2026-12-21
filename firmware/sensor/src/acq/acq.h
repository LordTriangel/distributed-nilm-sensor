/*
 * Modul acq: Erfassung in Blöcken zu ADC_N_BLOCK Rahmen (Softwareplan 4.4).
 * Heute Stufe A (DRDY-Interrupt + Zephyr-SPI, ein Rahmen je DRDY); die
 * Übergabe an den Verbraucher (später det) ist schon die von Stufe B:
 * {block_no, anchor_us, anchor_ok, p_data, flags}. Stufe B ersetzt nur die
 * Quelle der Blöcke, nicht diese Schnittstelle.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_ACQ_H
#define NILM_ACQ_H

#include <stdbool.h>
#include <stdint.h>
#include <zephyr/kernel.h>

#include "acq_time.h"
#include "adc.h"
#include "adc_raster.h"

/* Erster Block nach Start oder Neuaufsetzen: liefert nur A_0, für det verwerfen */
#define ACQ_BLK_F_FIRST      (1u << 0)
/* Anker aus der ISR-Zeit (Stufe A, Variante A2), nicht aus dem GRTC-Capture */
#define ACQ_BLK_F_ANCHOR_ISR (1u << 1)
/* Verbraucher war zu langsam, mindestens ein Block davor wurde verworfen */
#define ACQ_BLK_F_OVERRUN    (1u << 2)

/*
 * Abgezogene Filterlaufzeit in us: Sinc3 (1,5 Datenperioden, aus dem Takt)
 * + interne Verarbeitung + RC-Filter [Schätzung, Plan 4.4; T-TIME-1].
 * 413 us bei 4 kSPS, 422 us bei 3906,25 SPS.
 */
#define ACQ_FILTER_DELAY_US \
	((uint32_t)ADC_DIV_ROUND(ADC_SINC3_DELAY_NS, 1000u) + ACQ_T_PROC_US + ACQ_T_RC_US)

struct acq_block {
	uint32_t block_no;     /* fortlaufend seit acq_start() */
	uint64_t anchor_us;    /* GRTC-Zeit (us) des DRDY zum letzten Rahmen des Blocks */
	bool anchor_ok;
	uint16_t flags;        /* ACQ_BLK_F_* */
	const uint8_t *p_data; /* ADC_N_BLOCK Rahmen zu ADS_FRAME_BYTES, Rohdaten wie vom ADC */
};

struct acq_stats {
	uint32_t blocks;
	uint32_t frames;
	uint32_t frames_missed;  /* DRDY-Flanken ohne gelesenen Rahmen */
	uint32_t drdy_timeouts;  /* kein DRDY in 3 Blockdauern -> pwr */
	uint32_t spi_errors;
	uint32_t resyncs;        /* nach Lücken: SYNC und neuer Block */
	uint32_t overruns;       /* verworfene Blöcke, Verbraucher zu langsam */
	uint32_t restarts;       /* Neuaufbau nach RESET-Bit oder unbrauchbarem Block (acq_recover) */
	/* aus acq_block_check() */
	uint32_t crc_errors;
	uint32_t reset_frames;   /* STATUS.RESET: ADC hat neu gestartet */
	uint32_t rx_crc_errors;  /* STATUS.CRC_ERR */
	uint32_t regmap_frames;  /* STATUS.REG_MAP */
	uint32_t drdy_missing;   /* Statusbits DRDYn nicht für alle Kanäle gesetzt */
	uint32_t clip_frames;
	bool running;
};

int acq_init(void);

/*
 * Startsequenz (adc_start), Offset-Kurzmessung, dann Erfassung. Rückgabe wie
 * adc_start(): -ENODEV = kein DRDY (Analogteil aus, X1 wird wieder
 * abgeschaltet), -EIO = digitaler Fehler, -ERANGE = DRDY-Periode passt nicht
 * zur Build-Konfiguration. Meldet das Ergebnis selbst an pwr.
 */
int acq_start(void);
void acq_stop(void);

/* PGA-Verstärkung je Kanal für den nächsten acq_start() (aus cfg) */
void acq_gain_set(const uint8_t gain[ADS_CHANNELS]);

/*
 * Erfassung anhalten und den ADC für Registerzugriffe der Shell sperren.
 * acq_pause() liefert true, wenn die Erfassung lief, und hält die Sperre,
 * bis acq_resume() sie freigibt (auch ein Startversuch von pwr wartet so
 * lange). Jedes acq_pause() braucht genau ein acq_resume(). Beim
 * Fortsetzen synchronisiert der Erfassungsthread den ADC neu.
 */
bool acq_pause(void);
void acq_resume(bool was_running);

/* ADC-Zugriff nur zwischen acq_pause() und acq_resume() */
struct adc_dev *acq_adc(void);

/*
 * Nächsten Block holen. p_data bleibt gültig, bis der nächste Block fertig
 * ist (eine Blockdauer nach der Übergabe; zwei Puffer wie in Stufe B).
 */
int acq_block_get(struct acq_block *blk, k_timeout_t timeout);

/*
 * Rahmen eines Blocks prüfen (CRC, Statusbits) und zählen; ODER aller
 * ADS_CHK_*. *n_crc (darf NULL sein) = Rahmen mit falschem Ausgangs-CRC.
 * Ein Block ohne RESET-Bit und mit mindestens einem gültigen Rahmen setzt
 * den Zähler von acq_recover() zurück.
 */
uint32_t acq_block_check(const struct acq_block *blk, uint32_t *n_crc);

/*
 * Reaktion des Verbrauchers auf RESET-Bit (ADC neu gestartet) oder einen
 * Block ohne gültigen Rahmen (Plan 4.3, 4.9): Kette neu aufbauen
 * (acq_start). Nach ACQ_RECOVER_MAX Neuaufbauten ohne brauchbaren Block
 * dazwischen: Erfassung stoppen, X1 aus, pwr meldet ANALOG_AUS; kein
 * Neustart-Kreislauf (F-SE-09). Rückgabe von acq_start() bzw. -ENODEV.
 */
#define ACQ_RECOVER_MAX 3
int acq_recover(void);

void acq_stats_get(struct acq_stats *st);

/* Ankerabstand zweier aufeinanderfolgender Blöcke: ADC_BLOCK_US ± 0,5 % (Plan 4.4) */
static inline bool acq_block_delta_ok(uint64_t prev_anchor_us, const struct acq_block *blk)
{
	return blk->anchor_ok &&
	       acq_anchor_delta_ok(prev_anchor_us, blk->anchor_us, ADC_BLOCK_US, ACQ_ANCHOR_TOL_PPM);
}

/* Zeit des Rahmens k im Block, Filterlaufzeit abgezogen (Plan 4.4, 7.2) */
static inline uint64_t acq_frame_time_us(uint64_t prev_anchor_us, const struct acq_block *blk,
					 uint32_t k)
{
	return acq_sample_time_us(prev_anchor_us, blk->anchor_us, k, ADC_N_BLOCK,
				  ACQ_FILTER_DELAY_US);
}

/* Ergebnis der Offset-Kurzmessung beim letzten Start (frames = 0: keine) */
const struct adc_offset *acq_start_offset(void);

#endif /* NILM_ACQ_H */
