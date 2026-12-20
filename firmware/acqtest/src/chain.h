/*
 * Erfassungskette Stufe B für T-ACQ-0 (Softwareplan 4.4, 4.5, 11.1 AP4):
 *
 *   DRDY P3.07 (fallend) -> GPIOTE20 IN -> DPPI -> SPIM23 START
 *                                              -> TIMER_A COUNT (Blockanker)
 *                                              -> TIMER_C COUNT (DRDY gesamt)
 *                                             [-> GPIOTE CLR CS   (B-CS1)]
 *   SPIM23 END                          -> DPPI -> TIMER_B COUNT (Blockende, IRQ)
 *                                              -> TIMER_D COUNT (END gesamt)
 *                                             [-> GPIOTE SET CS   (B-CS1)]
 *   TIMER_A COMPARE0/1 (N., 2N. DRDY)   -> DPPI -> GRTC CAPTURE (Anker A1)
 *
 * TIMER_A = TIMER22, TIMER_B = TIMER23, TIMER_C = TIMER24, TIMER_D = TIMER21.
 * Die CPU greift nur im Blockinterrupt von TIMER_B ein (Ringzeiger, Anker A2,
 * Übergabe an den Prüf-Thread).
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef ACQTEST_CHAIN_H
#define ACQTEST_CHAIN_H

#include <stdbool.h>
#include <stdint.h>

#include <nrfx.h>

#include "anchor_stats.h"
#include "capout.h"

enum chain_cs {
	CHAIN_CS1 = 1, /* CS über GPIOTE: low auf DRDY, high auf END */
	CHAIN_CS2 = 2, /* CS dauerhaft low, Eingangs-CRC (RX_CRC_EN) aktiv */
};

enum chain_anchor {
	CHAIN_A1 = 1, /* GRTC aktiv gehalten (nrfx_grtc_active_request_set(true)) */
	CHAIN_A2 = 2, /* ohne Anforderung; A1 wird trotzdem erfasst */
};

enum chain_mode {
	CHAIN_RING = 0, /* DMA in einen Ring aus 2 Blöcken + Schutzblock, Zeiger im IRQ zurück */
	CHAIN_LIN = 1,  /* DMA linear in den großen Puffer (kein Zeigereingriff) */
};

struct chain_cfg {
	uint8_t cs;        /* enum chain_cs */
	bool errata;       /* SPIM+0xC80 = 0x82 während des Laufs */
	uint8_t anchor;    /* enum chain_anchor */
	uint32_t sclk_hz;  /* 2, 4 oder 8 MHz */
	uint8_t mode;      /* enum chain_mode */
	uint8_t rxdelay;   /* SPIM IFTIMING.RXDELAY, 0..7 */
};

/* Reset-Wert von IFTIMING.RXDELAY für SPIM23 [belegt, MDK nrf54lm20a_application_peripherals.h] */
#define CHAIN_RXDELAY_RESET SPIM23_RXDELAY_RESET_VALUE

/* Kennungen je Block (chain_records) */
#define CHAIN_BLK_A1_OK  (1u << 0) /* GRTC-Erfassung gültig */
#define CHAIN_BLK_LATE   (1u << 1) /* Ringzeiger zu spät gesetzt (Rahmen im Schutzblock) */
#define CHAIN_BLK_WLATE  (1u << 2) /* Prüf-Thread zu langsam, Daten evtl. überschrieben */
#define CHAIN_BLK_ERR    (1u << 3) /* mindestens ein Rahmen mit CRC-/Statusfehler */
#define CHAIN_BLK_CNT    (1u << 4) /* DRDY-Zähler - END-Zähler > 1 im Blockinterrupt */

struct chain_result {
	int err;                 /* 0, -ENODEV (kein DRDY), -ETIMEDOUT, -EIO ... */
	uint32_t blocks;         /* abgeschlossene Blöcke (IRQs von TIMER_B) */
	uint32_t n_block;
	uint32_t drdy_total;     /* TIMER_C: DRDY-Flanken, die die Kette gesehen hat */
	uint32_t end_total;      /* TIMER_D: abgeschlossene SPI-Transfers */
	uint32_t frames_checked;
	uint32_t stored;         /* Rahmen im großen Puffer */
	uint32_t crc;            /* Ausgangs-CRC falsch */
	uint32_t rx_crc;         /* STATUS.CRC_ERR (Eingangs-CRC, B-CS2) */
	uint32_t reset;          /* STATUS.RESET */
	uint32_t drdy_miss;      /* nicht alle Kanäle neu */
	uint32_t regmap;         /* STATUS.REG_MAP */
	uint32_t clip;
	uint32_t late;           /* Schutzblock beschrieben */
	uint32_t worker_late;    /* Prüf-Thread zu spät */
	uint32_t queue_full;
	uint32_t isr_double;     /* COMPARE0 und COMPARE1 gleichzeitig: IRQ > 1 Block verspätet */
	uint32_t cnt_mismatch;   /* Blöcke mit DRDY ohne END (Zählerabweichung > 1, Plan 4.4) */
	uint32_t grtc_busy;      /* -EBUSY: keine GRTC-Erfassung im Block */
	uint32_t grtc_err;
	uint32_t ptr_seen[2];    /* DMA.RX.PTR im IRQ nach Block 0 bzw. 1 (erster Ringumlauf) */
	uint32_t ptr_expect[2];  /* erwartet bei Zeigerfortschaltung nach END */
	struct as_hist h_a1;     /* A1_j - A1_(j-1) - ADC_BLOCK_US */
	struct as_hist h_a2;     /* A2_j - A2_(j-1) - ADC_BLOCK_US */
	struct as_hist h_lat;    /* A2 - A1 - lat_mean (Streuung der IRQ-Latenz) */
	struct as_hist h_fit;    /* Gerade(A2) - A1 - lat_mean (Güte von A2 mit Ausgleich) */
	double lat_mean_us;      /* mittlere Verzögerung A2 - A1 */
	int32_t lat_min_us;
	int32_t lat_max_us;
};

int chain_init(void);

/*
 * Einen Lauf ausführen (blockiert bis Ende oder Zeitüberschreitung):
 * ADC starten (adc_start, gepollt), Kette aufbauen, ms Millisekunden erfassen,
 * abbauen, auswerten. mask wählt die Kanäle, die gespeichert werden.
 */
int chain_run(const struct chain_cfg *cfg, uint32_t ms, uint8_t mask);

const struct chain_result *chain_result_get(void);

/* Blockprotokoll des letzten Laufs: Anker in us (GRTC), Kennungen */
uint32_t chain_records(const uint64_t **a1, const uint64_t **a2, const uint8_t **flags);

/* Kopf und Quelle für capout (acq out) */
bool chain_capture(struct capout_hdr *hdr, struct capout_src *src);

/* Fenster der Ausgleichsgeraden für A2 (Blöcke) */
#define CHAIN_FIT_W 50u

#endif /* ACQTEST_CHAIN_H */
