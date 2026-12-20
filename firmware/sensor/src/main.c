/*
 * NILM-Sensoreinheit, Stand M1: Erfassung Stufe A mit dem Modul adc
 * (Softwareplan 4.3, 4.4, 11.1 AP1/AP2). Der Hauptthread ist vorerst der
 * Verbraucher der Blöcke (Platzhalter für det): Rahmen prüfen, im
 * Labor-Build an cap weitergeben, Zähler alle 10 s ins Log.
 *
 * Feld-Build (prj.conf): startet die Erfassung und loggt Zähler.
 * Labor-Build (prj_lab.conf): zusätzlich Shell mit adc, acq, cap, pwr.
 *
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "acq.h"
#include "adc_raster.h"
#include "cap.h"
#include "pwr.h"

LOG_MODULE_REGISTER(main, LOG_LEVEL_INF);

#define STATS_PERIOD_MS 10000

/*
 * RGB-LED auf dem XIAO ist aktiv low, das Board-DTS sagt noch active high
 * (Plan 4.2, Vorschlag wartet auf Freigabe). Bis dahin physikalisch 1 = aus.
 */
static const struct gpio_dt_spec leds[] = {
	GPIO_DT_SPEC_GET(DT_NODELABEL(red_led), gpios),
	GPIO_DT_SPEC_GET(DT_NODELABEL(green_led), gpios),
	GPIO_DT_SPEC_GET(DT_NODELABEL(blue_led), gpios),
};

static void leds_off(void)
{
	for (size_t i = 0; i < ARRAY_SIZE(leds); i++) {
		if (gpio_is_ready_dt(&leds[i]) &&
		    gpio_pin_configure(leds[i].port, leds[i].pin, GPIO_OUTPUT) == 0) {
			(void)gpio_pin_set_raw(leds[i].port, leds[i].pin, 1);
		}
	}
}

static void log_stats(void)
{
	struct acq_stats st;

	acq_stats_get(&st);
	LOG_INF("%s: Blöcke %u, Rahmen %u, fehlend %u, CRC %u, RESET %u, Timeouts %u, "
		"Neuaufbauten %u", pwr_analog_str(pwr_analog_get()), st.blocks, st.frames,
		st.frames_missed, st.crc_errors, st.reset_frames, st.drdy_timeouts, st.restarts);
}

int main(void)
{
	int64_t next_log = k_uptime_get() + STATS_PERIOD_MS;
	struct acq_block blk;
	int err;

	leds_off();
	LOG_INF("NILM-Sensoreinheit, Board %s, X1 %u Hz, %u mHz, %u Rahmen/Block",
		CONFIG_BOARD_TARGET, ADC_CLKIN_HZ, ADC_F_DATA_MHZ, ADC_N_BLOCK);

	err = acq_init();
	if (err) {
		LOG_ERR("SPI/GPIO zum ADS131M08 nicht bereit (%d)", err);
		return 0;
	}
	pwr_init(acq_start);
	/* meldet das Ergebnis (MESSEN, ANALOG_AUS, ADC_FEHLER) selbst an pwr */
	(void)acq_start();

	for (;;) {
		if (acq_block_get(&blk, K_MSEC(STATS_PERIOD_MS)) == 0) {
			uint32_t n_crc;
			uint32_t chk = acq_block_check(&blk, &n_crc);

			if ((chk & ADS_CHK_RESET) || n_crc == ADC_N_BLOCK) {
				/*
				 * ADC hat neu gestartet (Register weg) oder kein Rahmen des
				 * Blocks ist brauchbar: Kette neu aufbauen; nach
				 * ACQ_RECOVER_MAX Versuchen ohne Erfolg ANALOG_AUS (Plan 4.3, 4.9)
				 */
				LOG_WRN("%s, Kette wird neu aufgebaut",
					(chk & ADS_CHK_RESET) ? "RESET-Bit im Statuswort"
							      : "kein Rahmen mit gültigem CRC");
				(void)acq_recover();
				continue;
			}
			IF_ENABLED(CONFIG_NILM_LAB, (cap_feed(&blk);))
		}
		if (k_uptime_get() >= next_log) {
			next_log += STATS_PERIOD_MS;
			log_stats();
		}
	}
	return 0;
}
