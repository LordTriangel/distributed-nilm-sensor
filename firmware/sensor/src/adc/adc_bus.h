/*
 * Dünne Busschicht zwischen dem Modul adc und der Hardware. Das Modul adc
 * selbst ist frei von Zephyr- und nrfx-Aufrufen; es gibt drei Umsetzungen:
 *   - adc_bus_zephyr.c   Stufe A: Zephyr-SPI, CS als GPIO, DRDY-Interrupt
 *   - firmware/acqtest   nrfx/HAL direkt (SPIM23 gepollt, DRDY über GPIOTE)
 *   - tests/adc          simulierter ADS131M08 auf native_sim
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_ADC_BUS_H
#define NILM_ADC_BUS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct adc_bus {
	/* Ein Rahmen, CS für die Dauer des Transfers aktiv. 0 oder negativer Fehler. */
	int (*xfer)(const struct adc_bus *bus, const uint8_t *tx, uint8_t *rx, size_t len);
	/* Auf die nächste fallende DRDY-Flanke warten: 0 oder -EAGAIN nach timeout_us */
	int (*drdy_wait)(const struct adc_bus *bus, uint32_t timeout_us);
	/* Bereits gemeldete DRDY-Flanken verwerfen */
	void (*drdy_clear)(const struct adc_bus *bus);
	/* ADC_SYNC_RST_N: true = Pin low (aktiv) */
	void (*sync_set)(const struct adc_bus *bus, bool low);
	/* MCU_CLK_EN: true = X1 an */
	void (*clk_en_set)(const struct adc_bus *bus, bool on);
	/* Warten; ab 1 ms darf die Umsetzung schlafen statt aktiv zu warten */
	void (*delay_us)(const struct adc_bus *bus, uint32_t us);
	/*
	 * Zeit in us (GRTC, k_cycle_get_64). Für die Prüfung der DRDY-Periode
	 * beim Start (Plan 4.3); NULL = Prüfung entfällt.
	 */
	uint64_t (*now_us)(const struct adc_bus *bus);
	/*
	 * Optional (NULL erlaubt): Zahl der DRDY-Flanken seit dem Start und
	 * Zeit (us) der letzten, zusammen gelesen. Mit Interrupt-Zeitstempel
	 * genauer als now_us() nach drdy_wait() und ohne Fehlzählung, wenn der
	 * wartende Thread eine Flanke verpasst.
	 */
	void (*drdy_snapshot)(const struct adc_bus *bus, uint32_t *edges, uint64_t *t_us);
	void *ctx;
};

#endif /* NILM_ADC_BUS_H */
