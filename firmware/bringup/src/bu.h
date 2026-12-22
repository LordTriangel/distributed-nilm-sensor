/*
 * Gemeinsame Deklarationen der Bring-Up-Firmware.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef BU_H
#define BU_H

#include <stdbool.h>
#include <stdint.h>
#include <zephyr/drivers/gpio.h>

/* --- bu_pins.c --- */
extern const struct gpio_dt_spec bu_clk_en;  /* P3.01 MCU_CLK_EN -> R16 -> X1 OE */
extern const struct gpio_dt_spec bu_sync;    /* P3.05 ADC_SYNC_RST_N (aktiv low) */
extern const struct gpio_dt_spec bu_cs;      /* P3.06 ADC_CS_N (aktiv low) */
extern const struct gpio_dt_spec bu_drdy;    /* P3.07 ADC_DRDY_N (aktiv low) */
extern const struct gpio_dt_spec bu_eh_on;   /* P3.00 EH_ON_3V3 */
int bu_pins_init(void);
/* Physikalischen Pegel setzen (Ausgang) */
int bu_pin_set_raw(const struct gpio_dt_spec *s, int level);
/* Physikalischen Pegel eines Signals aus der Tabelle lesen, <0 = unbekannt */
int bu_pin_get_by_name(const char *name);
/* OLED-Versorgung über den regulator-fixed an P3.04 */
int bu_oled_power(bool on);

/* --- bu_selftest.c --- */
int bu_oled_probe(void);

/* --- bu_drdy.c --- */
int bu_drdy_init(void);
/* Flanken in `ms` zählen; Periode in ns (0, wenn < 2 Flanken) */
uint32_t bu_drdy_count(uint32_t ms, uint32_t *period_ns);
/* Auf die nächste fallende DRDY-Flanke warten */
int bu_drdy_wait(uint32_t timeout_ms);
/* Ausstehende DRDY-Meldung verwerfen */
void bu_drdy_flush(void);
/* Gesamtzahl der Flanken seit dem Start */
uint32_t bu_drdy_total(void);

/* --- bu_ads.c --- */
int bu_ads_init(void);
int bu_ads_frame(uint16_t cmd, const uint16_t *data, unsigned int n, uint8_t *rx);
int bu_ads_rreg(uint8_t addr, uint16_t *val);
int bu_ads_wreg(uint8_t addr, uint16_t val);
int bu_ads_status(uint16_t *status);
int bu_ads_pin_reset(void);
int bu_ads_configure(void);

struct bu_ads_stats {
	uint32_t frames;
	uint32_t crc_errors;
	uint32_t drdy_edges;
	double mean[8];
	double rms[8];  /* Effektivwert um den Mittelwert (Rauschen), LSB */
	int32_t min[8];
	int32_t max[8];
};
int bu_ads_collect(uint32_t ms, struct bu_ads_stats *st);

/* --- bu_clkout.c --- */
bool bu_clkout_available(void);
bool bu_clkout_active(void);
int bu_clkout_set(bool on);

/* --- bu_power.c --- */
int bu_power_read(int32_t *vbat_mv, int32_t *ibat_ua, int32_t *temp_dc, int32_t *status);

/*
 * CLOCK-Register aus Kconfig: alle Kanäle, XTAL_DIS (CLKIN von X1), OSR, PWR.
 * OSR-Kode = log2(OSR / 128), also 1024 -> 3 (wie ADS_CLOCK_OSR_1024).
 * Standard (OSR 1024, HR) ergibt 0xFF8E wie bisher.
 */
#define BU_OSR_CODE (__builtin_ctz(CONFIG_BRINGUP_ADC_OSR) - 7)
#define BU_ADS_CLOCK ((uint16_t)(ADS_CLOCK_CH_ALL | ADS_CLOCK_XTAL_DIS | \
		      (BU_OSR_CODE << ADS_CLOCK_OSR_POS) | CONFIG_BRINGUP_ADC_PWR))

/* Erwartete DRDY-Periode in ns, abhängig vom aktiven Takt (OSR 1024) */
uint32_t bu_expected_drdy_ns(void);

#endif /* BU_H */
