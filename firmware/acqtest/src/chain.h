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

/* CS-Variante der Kette (Shell: acq cs) */
enum chain_cs {
	CHAIN_CS1 = 1, /* CS über GPIOTE: low auf DRDY, high auf END */
	CHAIN_CS2 = 2, /* CS dauerhaft low, Eingangs-CRC (RX_CRC_EN) aktiv */
};

/* Zustand des GRTC-SYSCOUNTER während des Laufs (Shell: acq anchor) */
enum chain_anchor {
	CHAIN_A1 = 1, /* GRTC aktiv gehalten (nrfx_grtc_active_request_set(true)) */
	CHAIN_A2 = 2, /* ohne Anforderung; A1 wird trotzdem erfasst */
};

/* DMA-Ziel der Kette (Shell: acq mode) */
enum chain_mode {
	CHAIN_RING = 0, /* DMA in einen Ring aus 2 Blöcken + Schutzblock, Zeiger im IRQ zurück */
	CHAIN_LIN = 1,  /* DMA linear in den großen Puffer (kein Zeigereingriff) */
};

/* Einstellungen eines Laufs */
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

/* Zähler und Auswertung des letzten Laufs; chain_run() setzt alles zu Beginn auf 0 */
struct chain_result {
	int err;                 /* 0, -ENODEV (kein DRDY), -ETIMEDOUT, -EIO ... */
	uint32_t blocks;         /* abgeschlossene Blöcke (IRQs von TIMER_B) */
	uint32_t n_block;        /* Rahmen je Block (ADC_N_BLOCK) */
	uint32_t drdy_total;     /* TIMER_C: DRDY-Flanken, die die Kette gesehen hat */
	uint32_t end_total;      /* TIMER_D: abgeschlossene SPI-Transfers */
	uint32_t frames_checked; /* vom Prüf-Thread geprüfte Rahmen */
	uint32_t stored;         /* Rahmen im großen Puffer */
	uint32_t crc;            /* Ausgangs-CRC falsch */
	uint32_t rx_crc;         /* STATUS.CRC_ERR (Eingangs-CRC, B-CS2) */
	uint32_t reset;          /* STATUS.RESET */
	uint32_t drdy_miss;      /* nicht alle Kanäle neu */
	uint32_t regmap;         /* STATUS.REG_MAP */
	uint32_t clip;           /* Rahmen mit einem Kanal am Rand des 24-bit-Bereichs */
	uint32_t late;           /* Schutzblock beschrieben */
	uint32_t worker_late;    /* Prüf-Thread zu spät */
	uint32_t queue_full;     /* Block nicht übergeben: Warteschlange zum Prüf-Thread voll */
	uint32_t isr_double;     /* COMPARE0 und COMPARE1 gleichzeitig: IRQ > 1 Block verspätet */
	uint32_t cnt_mismatch;   /* Blöcke mit DRDY ohne END (Zählerabweichung > 1, Plan 4.4) */
	uint32_t grtc_busy;      /* -EBUSY: keine GRTC-Erfassung im Block */
	uint32_t grtc_err;       /* andere Fehler beim Lesen der GRTC-Erfassung */
	uint32_t ptr_seen[2];    /* DMA.RX.PTR im IRQ nach Block 0 bzw. 1; 0 = Block fehlt */
	uint32_t ptr_expect[2];  /* erwartet bei Zeigerfortschaltung nach END */
	struct as_hist h_a1;     /* A1_j - A1_(j-1) - ADC_BLOCK_US */
	struct as_hist h_a2;     /* A2_j - A2_(j-1) - ADC_BLOCK_US */
	struct as_hist h_lat;    /* A2 - A1 - lat_mean (Streuung der IRQ-Latenz) */
	struct as_hist h_fit;    /* Gerade(A2) - A1 - lat_mean (Güte von A2 mit Ausgleich) */
	double lat_mean_us;      /* mittlere Verzögerung A2 - A1 */
	int32_t lat_min_us;      /* kleinste Verzögerung A2 - A1 */
	int32_t lat_max_us;      /* größte Verzögerung A2 - A1 */
};

/**
 * @brief Busschicht, GPIOTE-Kanal für CS, GRTC-Kanal und Blockinterrupt einrichten.
 *
 * Einmal beim Start. Die DPPI-Kanäle holt erst chain_run().
 *
 * @retval 0 bereit
 * @retval -ENOMEM kein GRTC-Kanal frei
 * @retval andere negativer Fehler von hal_bus_init() oder nrfx
 */
int chain_init(void);

/**
 * @brief Einen Lauf ausführen: ADC starten, Kette aufbauen, erfassen, abbauen, auswerten.
 *
 * Der ADC wird gepollt gestartet (adc_start). Blockiert bis zum Ende oder zur Zeitüberschreitung;
 * nur aus einem Thread aufrufen, nicht mehrfach gleichzeitig. Das Ergebnis steht danach in
 * chain_result_get(), auch bei einem Fehler. X1 bleibt an.
 *
 * @param[in] cfg Einstellungen
 * @param[in] ms Dauer in ms; auf ganze Blöcke aufgerundet, begrenzt auf CONFIG_ACQTEST_MAX_BLOCKS
 *            und bei CHAIN_LIN auf den großen Puffer
 * @param[in] mask Kanäle, die gespeichert werden, Bit k = Kanal k
 * @retval 0 Lauf vollständig; ob er fehlerfrei war, sagen die Zähler
 * @retval -EINVAL Einstellung ungültig oder chain_init() fehlgeschlagen
 * @retval -ENODEV kein DRDY oder kein einziger Block
 * @retval -ETIMEDOUT Kette unterwegs stehen geblieben
 * @retval -EIO Blockinterrupt um mehr als einen Block verspätet
 * @retval andere Fehler von adc_start(), nrfx oder der GRTC
 */
int chain_run(const struct chain_cfg *cfg, uint32_t ms, uint8_t mask);

/**
 * @brief Ergebnis des letzten Laufs holen.
 *
 * @return Ergebnis; der nächste chain_run() überschreibt es
 */
const struct chain_result *chain_result_get(void);

/**
 * @brief Blockprotokoll des letzten Laufs holen, ein Eintrag je Block.
 *
 * @param[out] a1 Anker A1 in us (GRTC); nur mit CHAIN_BLK_A1_OK gültig
 * @param[out] a2 Anker A2 in us (GRTC), Eintritt in den Blockinterrupt
 * @param[out] flags Kennungen CHAIN_BLK_*
 * @return Anzahl der Einträge
 */
uint32_t chain_records(const uint64_t **a1, const uint64_t **a2, const uint8_t **flags);

/**
 * @brief Mitschnitt des letzten Laufs für capout beschreiben (acq out).
 *
 * @param[out] hdr Kopfdaten
 * @param[out] src Lage der Rohdaten im großen Puffer; gültig bis zum nächsten chain_run()
 * @return false, wenn nichts gespeichert ist
 */
bool chain_capture(struct capout_hdr *hdr, struct capout_src *src);

/* Fenster der Ausgleichsgeraden für A2 (Blöcke) */
#define CHAIN_FIT_W 50u

#endif /* ACQTEST_CHAIN_H */
