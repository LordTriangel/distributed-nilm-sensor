/*
 * Simulierter ADS131M08 hinter der Busschicht adc_bus (nur für Tests).
 * Bildet nach, was das Modul adc benutzt: Befehle NULL/RREG/WREG/RESET/
 * STANDBY/WAKEUP mit Antwort im nächsten Rahmen (kein DRDY im Standby),
 * Ausgangs-CRC, Eingangs-CRC bei RX_CRC_EN,
 * RESET-Bit, Reset und Synchronisation über SYNC/RESET, CHn_CFG.MUX,
 * CFG.GC_EN, fehlender Analogteil (kein DRDY) und falsche ID.
 * Das Verhalten folgt dem Plan 4.3, nicht einer geprüften Datenblattstelle.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef SIM_ADS_H
#define SIM_ADS_H

#include <stdbool.h>
#include <stdint.h>

#include "adc_bus.h"
#include "ads131m08_ll.h"

/** Zustand des Simulators; Tests dürfen alles lesen und die Einstellungen setzen. */
struct sim_ads {
	/* Einstellungen des Tests */
	bool analog_on;               /* false: kein DRDY (ANALOG_AUS) */
	uint16_t id;                  /* Antwort auf RREG ID */
	int32_t offset[ADS_CHANNELS]; /* Offset in LSB (auch bei kurzgeschlossenem MUX) */
	int32_t gc_offset[ADS_CHANNELS]; /* Restoffset mit Global-Chop */
	int32_t amp[ADS_CHANNELS];    /* Amplitude eines 50-Hz-Sinus in LSB */
	uint32_t period_ns;           /* DRDY-Periode; 0 = Sollwert (falscher Oszillator: != 0) */

	/* Zustand */
	uint16_t regs[64];
	uint16_t resp;                /* Antwortwort für den nächsten Rahmen */
	bool rx_crc;
	bool reset_flag;
	bool crc_err;
	bool reg_map;                 /* STATUS.REG_MAP: Register geändert seit letztem Lesen von REGMAP_CRC */
	bool clk_on;
	bool standby;                 /* nach STANDBY bis WAKEUP oder Reset */
	bool sync_low;
	uint64_t sync_t0_us;
	uint64_t now_us;
	uint64_t sample;              /* Abtastwerte seit Reset/SYNC */
	uint32_t edges;               /* DRDY-Flanken insgesamt */
	uint64_t frac_ns;             /* Rest beim Weiterzählen in delay_us */

	/* Zähler */
	uint32_t frames;
	uint32_t rx_crc_errors;
	uint32_t resets;
	uint32_t syncs;
};

extern struct sim_ads sim;

/**
 * @brief Simulator auf Standard (Analogteil an, ID 0x2801, Offsets 0) und Register auf Reset.
 */
void sim_ads_init(void);

/**
 * @brief Busschicht des Simulators ohne Flankenzähler.
 *
 * @return Busschicht für adc_init()
 */
const struct adc_bus *sim_ads_bus(void);

/**
 * @brief Wie sim_ads_bus(), zusätzlich mit drdy_snapshot (Flankenzähler wie adc_bus_zephyr).
 *
 * @return Busschicht für adc_init()
 */
const struct adc_bus *sim_ads_bus_snapshot(void);

#endif /* SIM_ADS_H */
