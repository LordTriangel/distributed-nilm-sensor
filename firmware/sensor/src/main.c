/*
 * NILM-Sensoreinheit: Start der Module (Softwareplan 4.1). Danach arbeitet
 * jedes Modul in seinem eigenen Thread; der Hauptthread loggt nur Zähler.
 *
 *   acq -> det -> rec -> store -> net -> Pi
 *
 * Feld-Build (prj.conf): ohne Shell. Labor-Build (prj_lab.conf): zusätzlich
 * die Shell mit adc, acq, cap, cal, cfg, det, store, net, pwr, ot.
 *
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "acq.h"
#include "adc_raster.h"
#include "cfg.h"
#include "det.h"
#include "diag.h"
#include "net.h"
#include "pwr.h"
#include "rec.h"
#include "store.h"
#include "ui.h"

LOG_MODULE_REGISTER(main, LOG_LEVEL_INF);

#define STATS_PERIOD K_SECONDS(60)

/*
 * RGB-LED auf dem XIAO ist aktiv low, das Board-DTS sagt noch active high
 * (Plan 4.2, Vorschlag wartet auf Freigabe). Bis dahin physikalisch 1 = aus.
 */
static const struct gpio_dt_spec leds[] = {
	GPIO_DT_SPEC_GET(DT_NODELABEL(red_led), gpios),
	GPIO_DT_SPEC_GET(DT_NODELABEL(green_led), gpios),
	GPIO_DT_SPEC_GET(DT_NODELABEL(blue_led), gpios),
};

/**
 * @brief RGB-LED des XIAO ausschalten.
 */
static void leds_off(void)
{
	for (size_t i = 0; i < ARRAY_SIZE(leds); i++) {
		if (gpio_is_ready_dt(&leds[i]) &&
		    gpio_pin_configure(leds[i].port, leds[i].pin, GPIO_OUTPUT) == 0) {
			(void)gpio_pin_set_raw(leds[i].port, leds[i].pin, 1);
		}
	}
}

/**
 * @brief Zähler der Module als eine Zeile loggen.
 */
static void log_stats(void)
{
	struct store_stats ss;
	struct acq_stats as;
	struct det_info di;

	acq_stats_get(&as);
	det_info_get(&di);
	store_stats_get(&ss);
	LOG_INF("%s: Blöcke %u, fehlende Rahmen %u, CRC %u, Neuaufbauten %u; Events %u, "
		"unquittiert %u, höchstens %u us je Block", pwr_analog_str(pwr_analog_get()),
		as.blocks, as.frames_missed, as.crc_errors, as.restarts, di.core.events,
		ss.next[STORE_EV] - 1u - ss.ack[STORE_EV], di.max_us);
}

/**
 * @brief Module in der Reihenfolge der Abhängigkeiten starten, danach jede Minute Zähler loggen.
 *
 * @return kehrt nicht zurück
 */
int main(void)
{
	int err;

	leds_off();
	LOG_INF("NILM-Sensoreinheit, Board %s, X1 %u Hz, %u mHz, %u Rahmen/Block",
		CONFIG_BOARD_TARGET, ADC_CLKIN_HZ, ADC_F_DATA_MHZ, ADC_N_BLOCK);
	diag_init();
	(void)cfg_init();
	/* Ohne Speicher misst und zeigt die Einheit trotzdem an, sie sendet nur keine Daten */
	err = store_init(diag_boot_id());
	if (err) {
		LOG_ERR("Speicher nicht verfügbar (%d)", err);
	}
	rec_start();
	(void)net_start();

	err = acq_init();
	if (err) {
		LOG_ERR("SPI/GPIO zum ADS131M08 nicht bereit (%d)", err);
	}
	det_start();
	pwr_init(err ? NULL : acq_start);
	if (!err) {
		/* meldet das Ergebnis (MESSEN, ANALOG_AUS, ADC_FEHLER) selbst an pwr */
		(void)acq_start();
	}
	(void)diag_trigger_init();
	ui_start();

	for (;;) {
		k_sleep(STATS_PERIOD);
		log_stats();
	}
	return 0;
}
