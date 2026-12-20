/*
 * Busschicht für firmware/acqtest: SPIM23 direkt über die nrfx-HAL, ohne
 * Zephyr-SPI-Treiber (spi23 ist im Overlay abgeschaltet, damit kein Treiber
 * die Instanz, ihren Interrupt oder die Pins hält). Für die Konfiguration
 * des ADC (adc_start) arbeitet SPIM23 gepollt mit CS als GPIO; die Kette
 * Stufe B (chain.c) übernimmt danach dieselben Register.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef ACQTEST_HAL_BUS_H
#define ACQTEST_HAL_BUS_H

#include <stdbool.h>
#include <stdint.h>

#include <nrfx_gpiote.h>

#include "adc_bus.h"

struct hal_pins {
	uint32_t cs;    /* ADC_CS_N P3.06, absolute Pinnummer */
	uint32_t drdy;  /* ADC_DRDY_N P3.07 */
	nrfx_gpiote_t *gpiote;   /* GPIOTE20 (zuständig für P1 und P3) */
	uint8_t drdy_ch;         /* GPIOTE-Kanal für das IN-Ereignis von DRDY */
	uint32_t drdy_evt_addr;  /* Adresse des IN-Ereignisses (für DPPI) */
};

/* Pins, GPIOTE-Kanal und SPIM23 einrichten. 0 oder negativer Fehler. */
int hal_bus_init(void);

const struct adc_bus *hal_bus(void);
const struct hal_pins *hal_bus_pins(void);

/*
 * SPIM23 in den gepollten Betrieb (CS als GPIO, Liste aus, 2 MHz bzw.
 * CONFIG_NILM_ADC_SPI_HZ) zurücksetzen. Nach jedem Lauf der Kette aufrufen.
 */
void hal_bus_polled_mode(void);

/* Errata-Schalter für den gepollten Betrieb (SPIM+0xC80, wie nrfx_spim.c) */
void hal_bus_errata_set(bool on);

/* PRESCALER für sclk_hz, 0 wenn nicht erreichbar (16 MHz / geradzahliger Teiler 2..126) */
uint32_t hal_bus_prescaler(uint32_t sclk_hz);

/* Zahl der Zeitüberschreitungen im gepollten Transfer (END kam nicht) */
uint32_t hal_bus_timeouts(void);

#endif /* ACQTEST_HAL_BUS_H */
