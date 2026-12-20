/*
 * Produktiver ADS131M08-Treiber (ohne eigenen Thread, Plan Abschnitt 4.1/4.3).
 *
 * Transport-unabhängig über ads131m08_bus_ops:
 * - Stufe A (Labor-Build, spi23 enabled): nutzt Zephyrs spi_dt_spec-Backend.
 * - Stufe B (Feld-Build, spi23 disabled): acq stellt einen blockierenden
 *   nrfx_spim-Einzelrahmentransfer vor dem Start der DPPI-Kette bereit.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_ADS131M08_H
#define NILM_ADS131M08_H

#include <stdbool.h>
#include <stdint.h>

#include "ads131m08_ll.h"

#ifdef __cplusplus
extern "C" {
#endif

/* SPI-Transport-Callback für einen einzelnen 30-Byte-Rahmen (Mode 1, 24 bit) */
struct ads131m08_bus_ops {
	int (*transceive)(void *ctx,
			  const uint8_t tx[ADS_FRAME_BYTES],
			  uint8_t rx[ADS_FRAME_BYTES]);
	void *ctx;
};

/* Konfiguration für ads131m08_init() */
struct ads131m08_cfg {
	uint32_t clk_hz;                   /* 8192000, 4096000 oder 2048000 (E1) */
	uint8_t ch_mask;                   /* Bit k = Kanal k aktiv (0xFF = alle) */
	uint8_t gain[ADS_CHANNELS];        /* PGA je Kanal: 1,2,4,8,16,32,64,128 */
	int32_t ocal[ADS_CHANNELS];        /* optionaler 24-bit-OCAL (0 = Aus) */
	uint32_t gcal[ADS_CHANNELS];       /* 24-bit-GCAL (0 oder 0x800000 = 1,0) */
	bool write_cal_regs;               /* OCAL/GCAL in den ADC schreiben */
	bool reg_crc_en;                   /* MODE.REG_CRC_EN */
	bool rx_crc_en;                    /* MODE.RX_CRC_EN (z. B. Variante B-CS2) */
	bool global_chop;                  /* CFG.GC_EN (Default false, senkt Rate!) */
	uint32_t drdy_tol_permille;        /* z. B. 10 = +-1 % gegen 250 us */
	const struct ads131m08_bus_ops *bus; /* NULL = Zephyr-spi23 (falls aktiv) */
};

/* Ergebnisse der Startsequenz (für Diagnose / Statusmeldung) */
struct ads131m08_info {
	uint16_t id;
	uint16_t mode_val;
	uint16_t clock_val;
	uint16_t gain1_val;
	uint16_t gain2_val;
	uint16_t cfg_val;
	uint32_t expected_period_ns;
	uint32_t measured_period_ns;
};

/* Default-Konfiguration (Gain 1, alle Kanäle, kein Global-Chop, +-1 %) */
void ads131m08_cfg_defaults(struct ads131m08_cfg *cfg, uint32_t clk_hz);

/*
 * Oszillator X1 ein-/ausschalten (MCU_CLK_EN = P3.01) und Anlaufzeit warten.
 * Wird beim Übergang in ANALOG_AUS / LAGER auf false gesetzt (Plan 4.9).
 */
int ads131m08_clk_enable(bool enable);

/* Hardware-Reset über SYNC/RESET-Pin (> 2048 t_CLKIN low, t_REGACQ >= 5 us) */
int ads131m08_pin_reset(uint16_t *out_status);

/* Software-Reset über RESET-Befehl (erwartet Quittung 0xFF28, t_REGACQ >= 5 us) */
int ads131m08_cmd_reset(uint16_t *out_ack);

/* Kurzer SYNC-Puls (20 us) zur Filter-Neusynchronisation */
int ads131m08_sync_pulse(void);

/* Einzelrahmen / Registerzugriffe */
int ads131m08_frame(const uint8_t tx[ADS_FRAME_BYTES], uint8_t rx[ADS_FRAME_BYTES]);
int ads131m08_rreg(uint8_t addr, uint16_t *val);
int ads131m08_wreg(uint8_t addr, uint16_t val);
int ads131m08_status(uint16_t *status);

/* STANDBY (0x0022) / WAKEUP (0x0033) für Zustand LAGER (Plan 4.9) */
int ads131m08_standby(void);
int ads131m08_wakeup(void);

/*
 * DRDY-Periode gegen GRTC (k_cycle_get_64) messen und gegen expected_ns prüfen.
 * Hinweis: DRDY wird dabei per Polling beobachtet (vor Start der Kette),
 * damit GPIO-Interrupts / GPIOTE20 nicht umkonfiguriert werden müssen.
 */
int ads131m08_measure_drdy_period(uint32_t window_ms, uint32_t *out_period_ns,
				  uint32_t *out_edges);

/*
 * Vollständige Startsequenz nach Plan 4.3:
 * 1. X1 an + 10 ms Anlaufzeit
 * 2. DRDY-Periode prüfen (+-tol_permille, sonst -ERANGE)
 * 3. SYNC/RESET-Pin-Reset + t_REGACQ
 * 4. ID lesen und auf 0x28xx prüfen
 * 5. MODE, CLOCK (XTAL_DIS = 1), GAIN1/GAIN2, CFG, optional OCAL/GCAL schreiben
 * 6. Alle geschriebenen Register zurücklesen und vergleichen
 * 7. Kurzer SYNC-Puls, 3 Einschwingrahmen verwerfen
 *
 * Hinweis: Vor dem Aufruf mit rx_crc_en = true muss ggf. noch ohne RX-CRC
 * geschrieben werden; ads131m08_init() aktiviert RX_CRC_EN daher als letztes
 * Register nach dem Verify.
 */
int ads131m08_init(const struct ads131m08_cfg *cfg, struct ads131m08_info *out_info);

/* GPIO-Spezifikationen freigeben bzw. Bus-Ops nachträglich setzen */
void ads131m08_set_bus(const struct ads131m08_bus_ops *bus);

#ifdef __cplusplus
}
#endif

#endif /* NILM_ADS131M08_H */
