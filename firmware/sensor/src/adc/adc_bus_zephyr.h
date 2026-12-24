/*
 * Busschicht Stufe A: Zephyr-SPI + GPIO (Softwareplan 4.4). acq legt sie an
 * und liest im Erfassungsthread die Zeit der DRDY-Flanke; alles andere läuft
 * über adc_bus. Flanken zählt und stempelt der GPIO-Interrupt.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_ADC_BUS_ZEPHYR_H
#define NILM_ADC_BUS_ZEPHYR_H

#include <stdint.h>

#include "adc_bus.h"

/**
 * @brief SPI, Pins und DRDY-Interrupt einrichten. X1 bleibt aus.
 *
 * @return 0, -ENODEV, wenn SPI oder GPIO nicht bereit sind, sonst Fehler des GPIO-Treibers
 */
int adc_bus_zephyr_init(void);

/**
 * @brief Busschicht für adc_init() holen.
 *
 * @return Zeiger auf die einzige Instanz, immer gültig
 */
const struct adc_bus *adc_bus_zephyr(void);

/**
 * @brief SPI-Takt für Stufe A ändern. Nur bei angehaltener Erfassung (acq_pause()).
 *
 * @param[in] hz neuer Takt: 16 MHz / gerader Teiler, höchstens 8 MHz
 * @return 0 oder -EINVAL bei nicht einstellbarem Takt
 */
int adc_bus_zephyr_sclk_set(uint32_t hz);

/**
 * @brief Eingestellten SPI-Takt lesen.
 *
 * @return Takt in Hz
 */
uint32_t adc_bus_zephyr_sclk_get(void);

/**
 * @brief DRDY-Flanken seit dem Start zählen.
 *
 * @return Anzahl; läuft nach 2^32 über
 */
uint32_t adc_bus_zephyr_drdy_edges(void);

/**
 * @brief Zahl und Zeit der letzten DRDY-Flanke zusammen lesen.
 *
 * Gelesen wird unter Interruptsperre: die Zeit gehört genau zu dieser Flanke.
 *
 * @param[out] edges Flanken seit dem Start
 * @param[out] t_us GRTC-Zeit der letzten Flanke in us
 */
void adc_bus_zephyr_drdy_snapshot(uint32_t *edges, uint64_t *t_us);

#endif /* NILM_ADC_BUS_ZEPHYR_H */
