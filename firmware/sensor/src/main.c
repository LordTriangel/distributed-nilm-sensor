/*
 * NILM-Sensoreinheit, M0 "Hello": Konsole über den Onboard-Debugger und
 * blinkende LED. Prüft, dass Board-Definition, Toolchain und Flashen
 * funktionieren. Die Module (acq, adc, det, store, net, ...) kommen in
 * src/<modul>/ dazu.
 *
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/kernel.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/logging/log.h>

#include "acq.h"

LOG_MODULE_REGISTER(main, LOG_LEVEL_INF);

static const struct gpio_dt_spec led = GPIO_DT_SPEC_GET(DT_ALIAS(led0), gpios);

int main(void)
{
	LOG_INF("NILM-Sensoreinheit, Board %s, ADC-Takt %d Hz, %s",
		CONFIG_BOARD_TARGET, CONFIG_NILM_ADC_CLK_HZ, acq_backend_name());

	if (!gpio_is_ready_dt(&led) ||
	    gpio_pin_configure_dt(&led, GPIO_OUTPUT_INACTIVE) != 0) {
		LOG_ERR("LED nicht verfügbar");
		return 0;
	}

	uint32_t n = 0;

	while (true) {
		gpio_pin_toggle_dt(&led);
		if ((n++ % 10) == 0) {
			LOG_INF("Hello, Laufzeit %lld ms", k_uptime_get());
		}
		k_msleep(500);
	}

	return 0;
}
