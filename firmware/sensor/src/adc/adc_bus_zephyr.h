/*
 * Busschicht Stufe A: Zephyr-SPI + GPIO (Softwareplan 4.4).
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_ADC_BUS_ZEPHYR_H
#define NILM_ADC_BUS_ZEPHYR_H

#include <stdint.h>

#include "adc_bus.h"

/* Pins und DRDY-Interrupt einrichten; X1 bleibt aus */
int adc_bus_zephyr_init(void);
const struct adc_bus *adc_bus_zephyr(void);

/*
 * SCLK für Stufe A ändern (nur bei angehaltener Erfassung, acq_pause).
 * Erlaubt sind 16 MHz / gerader Teiler bis 8 MHz; -EINVAL sonst.
 */
int adc_bus_zephyr_sclk_set(uint32_t hz);
uint32_t adc_bus_zephyr_sclk_get(void);

/* DRDY-Flanken seit dem Start */
uint32_t adc_bus_zephyr_drdy_edges(void);

/*
 * Flankenzahl und GRTC-Zeit (us) der letzten Flanke, zusammen unter
 * Interruptsperre gelesen: die Zeit gehört genau zu dieser Flanke.
 */
void adc_bus_zephyr_drdy_snapshot(uint32_t *edges, uint64_t *t_us);

#endif /* NILM_ADC_BUS_ZEPHYR_H */
