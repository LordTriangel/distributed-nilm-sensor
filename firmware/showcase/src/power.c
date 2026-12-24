/*
 * Umsetzung zu power.h; dort steht die Beschreibung der öffentlichen Funktionen.
 *
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/drivers/sensor/npm13xx_charger.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/poweroff.h>

#include "acq.h"
#include "power.h"
#include "pwr.h"

LOG_MODULE_REGISTER(power, LOG_LEVEL_WRN);

#define MEASURE_PERIOD K_SECONDS(2)
#define RETRY_PERIOD   K_SECONDS(5) /* kurz: jemand steht davor und überbrückt gerade */
#define CHARGE_MIN_MA  3            /* darunter lädt der Akku nicht mehr nennenswert */
#define WQ_STACK       3072

K_THREAD_STACK_DEFINE(wq_stack, WQ_STACK);
static struct k_work_q wq;

static const struct device *const charger = DEVICE_DT_GET(DT_NODELABEL(pmic_charger));
static const struct device *const temp_dev = DEVICE_DT_GET(DT_NODELABEL(temp));
static const struct gpio_dt_spec eh_on = GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), eh_on_gpios);
static const struct gpio_dt_spec btn_ok = GPIO_DT_SPEC_GET(DT_NODELABEL(btn_ok), gpios);
static const struct gpio_dt_spec leds[] = {
	GPIO_DT_SPEC_GET(DT_NODELABEL(red_led), gpios),
	GPIO_DT_SPEC_GET(DT_NODELABEL(green_led), gpios),
	GPIO_DT_SPEC_GET(DT_NODELABEL(blue_led), gpios),
};

static atomic_t analog = ATOMIC_INIT(PWR_ANALOG_UNKNOWN);
static K_MUTEX_DEFINE(lock); /* schützt cur und vbat_acc */
static struct app_sys cur = { .soc_pct = PWR_SOC_UNKNOWN };
static uint32_t vbat_acc;

static void retry_handler(struct k_work *work);
static void measure_handler(struct k_work *work);
static void led_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(retry_work, retry_handler);
static K_WORK_DELAYABLE_DEFINE(measure_work, measure_handler);
static K_WORK_DELAYABLE_DEFINE(led_work, led_handler);

/**
 * @brief Alle drei Farben der LED setzen.
 *
 * @param[in] color Summe aus LED_*
 */
static void led_set(uint8_t color)
{
	for (uint32_t i = 0; i < ARRAY_SIZE(leds); i++) {
		if (gpio_is_ready_dt(&leds[i])) {
			(void)gpio_pin_configure_dt(&leds[i], (color >> i) & 1u
								      ? GPIO_OUTPUT_ACTIVE
								      : GPIO_OUTPUT_INACTIVE);
		}
	}
}

/**
 * @brief LED nach Ablauf der Zeit ausschalten.
 *
 * @param[in] work Workqueue-Eintrag, unbenutzt
 */
static void led_handler(struct k_work *work)
{
	ARG_UNUSED(work);
	led_set(0);
}

void power_led(uint8_t color, uint32_t ms)
{
	led_set(color);
	(void)k_work_reschedule_for_queue(&wq, &led_work, K_MSEC(ms));
}

/**
 * @brief Startversuch des Analogteils. acq_start() meldet das Ergebnis selbst.
 *
 * @param[in] work Workqueue-Eintrag, unbenutzt
 */
static void retry_handler(struct k_work *work)
{
	ARG_UNUSED(work);
	(void)acq_start();
}

/**
 * @brief Akku, USB, Ernte und Temperatur lesen und die nächste Messung planen.
 *
 * @param[in] work Workqueue-Eintrag, unbenutzt
 */
static void measure_handler(struct k_work *work)
{
	struct sensor_value v, usb = { 0 };
	int32_t mv = 0, ma = 0;
	int8_t t;

	ARG_UNUSED(work);
	if (device_is_ready(charger) && sensor_sample_fetch(charger) == 0) {
		if (sensor_channel_get(charger, SENSOR_CHAN_GAUGE_VOLTAGE, &v) == 0) {
			mv = v.val1 * 1000 + v.val2 / 1000;
		}
		if (sensor_channel_get(charger, SENSOR_CHAN_GAUGE_AVG_CURRENT, &v) == 0) {
			ma = v.val1 * 1000 + v.val2 / 1000; /* positiv = Laden */
		}
	}
	(void)sensor_attr_get(charger,
			      (enum sensor_channel)SENSOR_CHAN_NPM13XX_CHARGER_VBUS_STATUS,
			      (enum sensor_attribute)SENSOR_ATTR_NPM13XX_CHARGER_VBUS_PRESENT, &usb);
	k_mutex_lock(&lock, K_FOREVER);
	t = cur.temp_c;
	if (device_is_ready(temp_dev) && sensor_sample_fetch(temp_dev) == 0 &&
	    sensor_channel_get(temp_dev, SENSOR_CHAN_DIE_TEMP, &v) == 0) {
		t = (int8_t)CLAMP(v.val1, -128, 127);
	}
	cur.vbat_mv = pwr_vbat_smooth(&vbat_acc, (uint16_t)CLAMP(mv, 0, UINT16_MAX),
				      cur.usb != (usb.val1 != 0));
	cur.usb = usb.val1 != 0;
	cur.ibat_ma = (int16_t)CLAMP(ma, INT16_MIN, INT16_MAX);
	cur.charging = cur.usb && ma >= CHARGE_MIN_MA;
	cur.soc_pct = pwr_soc_pct(cur.vbat_mv, cur.usb);
	cur.harvest = gpio_pin_get_dt(&eh_on) > 0;
	cur.temp_c = t;
	k_mutex_unlock(&lock);
	(void)k_work_reschedule_for_queue(&wq, &measure_work, MEASURE_PERIOD);
}

void power_start(void)
{
	static const struct k_work_queue_config cfg = { .name = "power" };

	led_set(0);
	(void)gpio_pin_configure_dt(&eh_on, GPIO_INPUT);
	k_work_queue_start(&wq, wq_stack, K_THREAD_STACK_SIZEOF(wq_stack),
			   K_LOWEST_APPLICATION_THREAD_PRIO, &cfg);
	(void)k_work_schedule_for_queue(&wq, &measure_work, K_NO_WAIT);
	if (acq_init() == 0) {
		(void)k_work_schedule_for_queue(&wq, &retry_work, K_NO_WAIT);
	} else {
		LOG_ERR("SPI/GPIO zum ADS131M08 nicht bereit");
		atomic_set(&analog, PWR_ANALOG_FAULT);
	}
}

void pwr_report_analog(enum pwr_analog s)
{
	atomic_set(&analog, s);
	if (s == PWR_ANALOG_OK) {
		(void)k_work_cancel_delayable(&retry_work);
	} else {
		(void)k_work_reschedule_for_queue(&wq, &retry_work, RETRY_PERIOD);
	}
}

void power_get(struct app_sys *sys)
{
	static const enum app_analog map[] = {
		[PWR_ANALOG_UNKNOWN] = APP_AN_START, [PWR_ANALOG_OK] = APP_AN_OK,
		[PWR_ANALOG_OFF] = APP_AN_OFF,       [PWR_ANALOG_FAULT] = APP_AN_FAULT,
	};

	k_mutex_lock(&lock, K_FOREVER);
	sys->vbat_mv = cur.vbat_mv;
	sys->soc_pct = cur.soc_pct;
	sys->ibat_ma = cur.ibat_ma;
	sys->usb = cur.usb;
	sys->charging = cur.charging;
	sys->harvest = cur.harvest;
	sys->temp_c = cur.temp_c;
	k_mutex_unlock(&lock);
	sys->analog = map[atomic_get(&analog)];
}

void power_off(void)
{
	struct k_work_sync sync;

	(void)k_work_cancel_delayable_sync(&retry_work, &sync);
	(void)k_work_cancel_delayable_sync(&measure_work, &sync);
	(void)k_work_cancel_delayable_sync(&led_work, &sync);
	if (acq_pause()) {
		(void)adc_standby(acq_adc()); /* spart den Strom der Eingangsstufe */
	}
	adc_clock_off(acq_adc());
	acq_resume(false);
	led_set(0);
	/* losgelassen, sonst weckt derselbe Tastendruck sofort wieder */
	while (gpio_pin_get_dt(&btn_ok) > 0) {
		k_msleep(20);
	}
	k_msleep(100);
	(void)gpio_pin_interrupt_configure_dt(&btn_ok, GPIO_INT_LEVEL_ACTIVE);
	sys_poweroff();
}
