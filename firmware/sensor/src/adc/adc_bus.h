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

/** Zugriffe des Moduls adc auf die Hardware; Aufrufer ist der Thread, der adc_*() aufruft. */
struct adc_bus {
	/**
	 * @brief Einen Rahmen senden und empfangen, CS für die Dauer aktiv.
	 *
	 * @param[in] bus Busschicht
	 * @param[in] tx zu sendende Bytes
	 * @param[out] rx empfangene Bytes
	 * @param[in] len Länge in Byte
	 * @return 0 oder negativer Fehler
	 */
	int (*xfer)(const struct adc_bus *bus, const uint8_t *tx, uint8_t *rx, size_t len);

	/**
	 * @brief Auf die nächste fallende DRDY-Flanke warten.
	 *
	 * @param[in] bus Busschicht
	 * @param[in] timeout_us höchste Wartezeit in us
	 * @return 0 oder -EAGAIN nach Ablauf der Zeit
	 */
	int (*drdy_wait)(const struct adc_bus *bus, uint32_t timeout_us);

	/**
	 * @brief Bereits gemeldete DRDY-Flanken verwerfen.
	 *
	 * @param[in] bus Busschicht
	 */
	void (*drdy_clear)(const struct adc_bus *bus);

	/**
	 * @brief Pin ADC_SYNC_RST_N schalten.
	 *
	 * @param[in] bus Busschicht
	 * @param[in] low true = low (aktiv), false = high
	 */
	void (*sync_set)(const struct adc_bus *bus, bool low);

	/**
	 * @brief Taktgeber X1 über MCU_CLK_EN schalten.
	 *
	 * @param[in] bus Busschicht
	 * @param[in] on true = X1 an
	 */
	void (*clk_en_set)(const struct adc_bus *bus, bool on);

	/**
	 * @brief Warten; ab 1 ms darf die Umsetzung schlafen statt aktiv zu warten.
	 *
	 * @param[in] bus Busschicht
	 * @param[in] us Wartezeit in us
	 */
	void (*delay_us)(const struct adc_bus *bus, uint32_t us);

	/**
	 * @brief Zeit lesen (GRTC, k_cycle_get_64()).
	 *
	 * Für die Prüfung der DRDY-Periode beim Start (Plan 4.3); NULL = Prüfung entfällt.
	 *
	 * @param[in] bus Busschicht
	 * @return Zeit in us
	 */
	uint64_t (*now_us)(const struct adc_bus *bus);

	/**
	 * @brief Zahl und Zeit der letzten DRDY-Flanke zusammen lesen. NULL erlaubt.
	 *
	 * Mit Interrupt-Zeitstempel genauer als now_us() nach drdy_wait() und ohne
	 * Fehlzählung, wenn der wartende Thread eine Flanke verpasst.
	 *
	 * @param[in] bus Busschicht
	 * @param[out] edges Flanken seit dem Start
	 * @param[out] t_us Zeit der letzten Flanke in us
	 */
	void (*drdy_snapshot)(const struct adc_bus *bus, uint32_t *edges, uint64_t *t_us);

	void *ctx; /* frei für die Umsetzung */
};

#endif /* NILM_ADC_BUS_H */
