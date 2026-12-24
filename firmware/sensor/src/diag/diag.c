/*
 * Umsetzung zu diag.h; dort steht die Beschreibung der öffentlichen Funktionen.
 *
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/random/random.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/task_wdt/task_wdt.h>

#include "diag.h"
#include "proto/nilm_proto.h"
#include "rec.h"
#include "reset_reason.h"

LOG_MODULE_REGISTER(diag, LOG_LEVEL_INF);

/*
 * det: ein Neuaufbau der Kette dauert bis etwa 1 s, dreimal hintereinander
 * und mit Reserve 10 s. net meldet sich mindestens alle 10 s, eine
 * Zeitabgleich-Serie und ein unbeantworteter Austausch dauern weniger.
 */
static const uint32_t wdt_ms[DIAG_WDT_COUNT] = { 10000, 60000 };
static int wdt_id[DIAG_WDT_COUNT] = { -1, -1 };
static struct k_spinlock wdt_lock;
static bool wdt_ready;

static uint32_t boot_id;
static uint8_t reason;

/*
 * Marke des Task-Watchdogs für den nächsten Start. Sie liegt im RAM, das der Startcode nicht
 * löscht; nach dem Einschalten steht dort Zufall, deshalb die Magic. Ob das RAM den
 * Software-Reset des nRF54LM20A übersteht: [prüfen am Gerät]. Falls nicht, meldet die Einheit wie
 * bisher "Software".
 */
#define WDT_MAGIC 0x5744544Du /* "WDTM" */
static __noinit struct {
	uint32_t magic;
	uint32_t ch; /* enum diag_wdt */
} wdt_mark;

/**
 * @brief Rückruf des Task-Watchdogs: Marke setzen und neu starten.
 *
 * Läuft im Timer-Interrupt. Ohne Rückruf startet Zephyr selbst neu, aber ohne Spur, welcher Thread
 * hing. Loggen hilft hier nicht, die Ausgabe käme vor dem Neustart nicht mehr heraus.
 *
 * @param[in] id Kanal in task_wdt, unbenutzt
 * @param[in] arg überwachter Thread, enum diag_wdt
 */
static void wdt_expired(int id, void *arg)
{
	ARG_UNUSED(id);
	wdt_mark.ch = (uint32_t)(uintptr_t)arg;
	wdt_mark.magic = WDT_MAGIC;
	sys_reboot(SYS_REBOOT_COLD);
}

const char *diag_reset_str(uint8_t r)
{
	static const char *const n[] = { "unbekannt", "Einschalten", "Reset-Pin", "Watchdog",
					 "Software", "Unterspannung", "CPU-Fehler",
					 "Wecken aus System OFF" };

	return r < ARRAY_SIZE(n) ? n[r] : "?";
}

void diag_init(void)
{
	const struct device *hw = DEVICE_DT_GET_OR_NULL(DT_ALIAS(watchdog0));
	bool expired = wdt_mark.magic == WDT_MAGIC;
	uint32_t cause = 0;
	int err;

	wdt_mark.magic = 0; /* gilt nur für diesen einen Neustart */

	if (hwinfo_get_reset_cause(&cause) == 0) {
		reason = (uint8_t)reset_reason_map(cause, expired);
		(void)hwinfo_clear_reset_cause();
	}
	do {
		boot_id = sys_rand32_get();
	} while (boot_id == 0u);
	err = task_wdt_init(hw != NULL && device_is_ready(hw) ? hw : NULL);
	wdt_ready = err == 0;
	if (err) {
		LOG_ERR("Watchdog startet nicht (%d)", err);
	}
	if (expired) {
		LOG_ERR("Watchdog: Thread %s hat sich nicht gemeldet",
			wdt_mark.ch == DIAG_WDT_DET ? "det" : "net");
	}
	LOG_INF("Neustart: %s (0x%x), boot_id %08x", diag_reset_str(reason), cause, boot_id);
}

uint32_t diag_boot_id(void)
{
	return boot_id;
}

uint8_t diag_reset_reason(void)
{
	return reason;
}

void diag_alive(enum diag_wdt ch)
{
	k_spinlock_key_t key;

	if (!wdt_ready) {
		return;
	}
	key = k_spin_lock(&wdt_lock);
	if (wdt_id[ch] < 0) {
		wdt_id[ch] = task_wdt_add(wdt_ms[ch], wdt_expired, (void *)(uintptr_t)ch);
	} else {
		(void)task_wdt_feed(wdt_id[ch]);
	}
	k_spin_unlock(&wdt_lock, key);
}

void diag_wdt_suspend(enum diag_wdt ch)
{
	k_spinlock_key_t key = k_spin_lock(&wdt_lock);

	if (wdt_id[ch] >= 0) {
		(void)task_wdt_delete(wdt_id[ch]);
		wdt_id[ch] = -1;
	}
	k_spin_unlock(&wdt_lock, key);
}

#if defined(CONFIG_NILM_DIAG_TRIGGER)

#define TRIG_MIN_US 20000u /* Prellen */

static const struct gpio_dt_spec trig = GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), trig_gpios);
static struct gpio_callback trig_cb;

/**
 * @brief Interrupt am Prüfeingang: Pseudo-Event mit det = DIAG_DET_TRIGGER erzeugen.
 *
 * Flanken innerhalb von TRIG_MIN_US gelten als Prellen und zählen nicht.
 *
 * @param[in] port GPIO-Port, unbenutzt
 * @param[in] cb Rückruf-Eintrag, unbenutzt
 * @param[in] pins auslösende Pins, unbenutzt
 */
static void trig_isr(const struct device *port, struct gpio_callback *cb, uint32_t pins)
{
	static uint64_t last;
	struct nilm_event ev = {
		.t_start_us = diag_now_us(),
		.kind = NILM_EV_RISING,
		.det = DIAG_DET_TRIGGER,
	};

	ARG_UNUSED(port);
	ARG_UNUSED(cb);
	ARG_UNUSED(pins);
	if (ev.t_start_us - last >= TRIG_MIN_US) {
		last = ev.t_start_us;
		rec_event(&ev, NULL);
	}
}

int diag_trigger_init(void)
{
	int err;

	if (!gpio_is_ready_dt(&trig)) {
		return -ENODEV;
	}
	err = gpio_pin_configure_dt(&trig, GPIO_INPUT);
	if (!err) {
		gpio_init_callback(&trig_cb, trig_isr, BIT(trig.pin));
		err = gpio_add_callback(trig.port, &trig_cb);
	}
	return err ? err : gpio_pin_interrupt_configure_dt(&trig, GPIO_INT_EDGE_TO_ACTIVE);
}

#else

int diag_trigger_init(void)
{
	return 0;
}

#endif
