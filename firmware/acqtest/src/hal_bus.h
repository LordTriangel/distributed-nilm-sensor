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

/* Pins und GPIOTE-Daten, die auch chain.c für die DPPI-Verbindungen braucht */
struct hal_pins {
	uint32_t cs;    /* ADC_CS_N P3.06, absolute Pinnummer */
	uint32_t drdy;  /* ADC_DRDY_N P3.07 */
	nrfx_gpiote_t *gpiote;   /* GPIOTE20 (zuständig für P1 und P3) */
	uint8_t drdy_ch;         /* GPIOTE-Kanal für das IN-Ereignis von DRDY */
	uint32_t drdy_evt_addr;  /* Adresse des IN-Ereignisses (für DPPI) */
};

/**
 * @brief Pins, GPIOTE-Kanal für DRDY und SPIM23 einrichten.
 *
 * Einmal beim Start, nach dem GPIO-Treiber von Zephyr (der initialisiert GPIOTE20). Lässt X1
 * ausgeschaltet und SYNC/RESET high; SPIM23 steht danach im gepollten Betrieb.
 *
 * @retval 0 bereit
 * @retval -EINVAL CONFIG_NILM_ADC_SPI_HZ mit dem PRESCALER nicht erreichbar
 * @retval -ENODEV GPIO oder GPIOTE nicht bereit
 * @retval andere negativer Fehler von GPIO, Pinctrl oder nrfx
 */
int hal_bus_init(void);

/**
 * @brief Busschicht für das Modul adc holen.
 *
 * Transfers setzen den gepollten Betrieb voraus, also nicht während eines Laufs der Kette
 * benutzen.
 *
 * @return Busschicht, gültig bis zum Ausschalten
 */
const struct adc_bus *hal_bus(void);
/**
 * @brief Pinnummern, GPIOTE-Instanz und Ereignisadresse von DRDY holen.
 *
 * @return Pindaten; drdy_ch und drdy_evt_addr sind erst nach hal_bus_init() gültig
 */
const struct hal_pins *hal_bus_pins(void);

/**
 * @brief SPIM23 in den gepollten Betrieb zurücksetzen.
 *
 * CS als GPIO (high), Listenmodus aus, SCLK = CONFIG_NILM_ADC_SPI_HZ (2 MHz), Errata-Register 0.
 * Nach jedem Lauf der Kette aufrufen.
 */
void hal_bus_polled_mode(void);

/**
 * @brief Errata-Umgehung für den gepollten Betrieb wählen (SPIM+0xC80, wie nrfx_spim.c).
 *
 * Wirkt ab dem nächsten Transfer; das Register selbst wird hier nicht geschrieben.
 *
 * @param[in] on true = Register während jedes Transfers auf 0x82 setzen
 */
void hal_bus_errata_set(bool on);

/**
 * @brief PRESCALER von SPIM23 für eine SCLK-Frequenz ausrechnen.
 *
 * @param[in] sclk_hz gewünschte Frequenz in Hz
 * @return Teiler; 0, wenn nicht erreichbar (16 MHz / geradzahliger Teiler 2..126)
 */
uint32_t hal_bus_prescaler(uint32_t sclk_hz);

/**
 * @brief Zeitüberschreitungen im gepollten Transfer lesen (END kam nicht).
 *
 * @return Anzahl seit dem Start
 */
uint32_t hal_bus_timeouts(void);

#endif /* ACQTEST_HAL_BUS_H */
