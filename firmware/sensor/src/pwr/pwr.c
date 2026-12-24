/*
 * Umsetzung zu pwr.h; dort steht die Beschreibung der öffentlichen Funktionen.
 *
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/drivers/sensor/npm13xx_charger.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/pm/device.h>
#include <zephyr/sys/poweroff.h>

#include "acq.h"
#include "det.h"
#include "diag.h"
#include "net.h"
#include "pwr.h"
#include "rec.h"
#include "store.h"

LOG_MODULE_REGISTER(pwr, LOG_LEVEL_INF);

#define FAULT_QUICK_RETRIES 3
#define FAULT_QUICK_DELAY   K_SECONDS(1)
#define MEASURE_PERIOD      K_SECONDS(60)
#define BATT_LOW_PERIOD     K_MINUTES(30)
#define EH_RETRY_MIN_MS     10000   /* EH_ON kann flattern */
#define LAST_STATUS_MS      5000u
/* det bemerkt den Stillstand nach 1 s; danach bis zu 32 Aufträge samt Löschen von Sektoren */
#define DET_IDLE_MAX        K_MSEC(2500)
#define REC_SYNC_MAX        K_SECONDS(5)

/*
 * Eigene Workqueue mit niedriger Priorität: ein Startversuch blockiert bis
 * etwa 1 s (X1-Anlauf, Reset, DRDY-Prüfung 100 ms, Offset-Kurzmessung) und
 * soll die System-Workqueue nicht aufhalten (Plan 4.1: pwr als Workqueue).
 */
#define PWR_WQ_STACK 3072
#define PWR_WQ_PRIO  K_LOWEST_APPLICATION_THREAD_PRIO
K_THREAD_STACK_DEFINE(pwr_wq_stack, PWR_WQ_STACK);
static struct k_work_q pwr_wq;

static const struct device *const charger = DEVICE_DT_GET(DT_NODELABEL(pmic_charger));
static const struct device *const temp_dev = DEVICE_DT_GET(DT_NODELABEL(temp));
static const struct device *const flash_dev = DEVICE_DT_GET(DT_NODELABEL(py25q64));
static const struct gpio_dt_spec eh_on = GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), eh_on_gpios);
static const struct gpio_dt_spec btn_ok = GPIO_DT_SPEC_GET(DT_NODELABEL(btn_ok), gpios);
static struct gpio_callback eh_cb;

static pwr_start_fn start_fn;
static atomic_t analog = ATOMIC_INIT(PWR_ANALOG_UNKNOWN);
static atomic_t fault_retries; /* schnelle Startversuche seit dem letzten Erfolg */

/* lock schützt alles bis eh; Spinlock, weil auch eh_isr() zugreift */
static struct k_spinlock lock;
static struct pwr_in in;
static enum pwr_state state;
static uint32_t vbat_acc;             /* Zustand von pwr_vbat_smooth() */
static int8_t temp_c;
/* Erntezeit; Zeiten in ms wie k_uptime_get() */
static struct {
	bool on;               /* EH_ON zuletzt */
	int64_t since, window; /* Beginn der laufenden Ernte, Beginn des Zeitfensters */
	int64_t on_ms;         /* abgeschlossene Erntezeit im Fenster */
} eh;

static void retry_handler(struct k_work *work);
static void measure_handler(struct k_work *work);
static void update_handler(struct k_work *work);
static void storage_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(retry_work, retry_handler);
static K_WORK_DELAYABLE_DEFINE(measure_work, measure_handler);
static K_WORK_DEFINE(update_work, update_handler);
static K_WORK_DEFINE(storage_work, storage_handler);

const char *pwr_analog_str(enum pwr_analog s)
{
	switch (s) {
	case PWR_ANALOG_OK:
		return "MESSEN";
	case PWR_ANALOG_OFF:
		return "ANALOG_AUS (kein DRDY: nicht angelaufen oder ausgefallen, Anlaufhilfe nötig)";
	case PWR_ANALOG_FAULT:
		return "ADC_FEHLER (DRDY da, ID/Register/CRC falsch)";
	default:
		return "unbekannt";
	}
}

/* ------------------------------------------------------------ Messwerte */

/**
 * @brief Akkuspannung, USB und Chiptemperatur lesen und glätten.
 *
 * Die Glättung beginnt neu, wenn USB ein- oder ausgesteckt wurde (Spannungssprung). In AKKU_LEER
 * gilt jeder Messwert für sich: Dort liegen 30 min dazwischen, ein Mittelwert über vier Messungen
 * hielte die Einheit nach dem Laden noch Stunden aus.
 */
static void read_sensors(void)
{
	struct sensor_value v, usb = { 0 };
	int32_t mv = 0;
	int8_t t = temp_c;
	k_spinlock_key_t key;

	if (device_is_ready(charger) && sensor_sample_fetch(charger) == 0 &&
	    sensor_channel_get(charger, SENSOR_CHAN_GAUGE_VOLTAGE, &v) == 0) {
		mv = v.val1 * 1000 + v.val2 / 1000;
	}
	(void)sensor_attr_get(charger,
			      (enum sensor_channel)SENSOR_CHAN_NPM13XX_CHARGER_VBUS_STATUS,
			      (enum sensor_attribute)SENSOR_ATTR_NPM13XX_CHARGER_VBUS_PRESENT, &usb);
	if (device_is_ready(temp_dev) && sensor_sample_fetch(temp_dev) == 0 &&
	    sensor_channel_get(temp_dev, SENSOR_CHAN_DIE_TEMP, &v) == 0) {
		t = (int8_t)CLAMP(v.val1, -128, 127);
	}

	key = k_spin_lock(&lock);
	in.vbat_mv = pwr_vbat_smooth(&vbat_acc, (uint16_t)CLAMP(mv, 0, UINT16_MAX),
				     state == PWR_ST_BATT_LOW || in.vbus != (usb.val1 != 0));
	in.vbus = usb.val1 != 0;
	temp_c = t;
	k_spin_unlock(&lock, key);
}

/**
 * @brief Interrupt an EH_ON: Erntezeit zählen; bei neuer Ernte einen Startversuch planen.
 *
 * @param[in] port GPIO-Port, unbenutzt
 * @param[in] cb Rückruf-Eintrag, unbenutzt
 * @param[in] pins auslösende Pins, unbenutzt
 */
static void eh_isr(const struct device *port, struct gpio_callback *cb, uint32_t pins)
{
	bool on = gpio_pin_get_dt(&eh_on) > 0;
	int64_t now = k_uptime_get();
	k_spinlock_key_t key = k_spin_lock(&lock);

	ARG_UNUSED(port);
	ARG_UNUSED(cb);
	ARG_UNUSED(pins);
	if (eh.on && !on) {
		eh.on_ms += now - eh.since;
	}
	if (!eh.on && on) {
		static int64_t last_retry = -EH_RETRY_MIN_MS;

		eh.since = now;
		/* Mit Ernte kann der LTC3331 den Analogteil wieder zuschalten (Plan 4.9) */
		if (state == PWR_ST_ANALOG_OFF && now - last_retry >= EH_RETRY_MIN_MS) {
			last_retry = now;
			(void)k_work_reschedule_for_queue(&pwr_wq, &retry_work, K_SECONDS(1));
		}
	}
	eh.on = on;
	k_spin_unlock(&lock, key);
}

/* ------------------------------------------------------------ Zustände */

/**
 * @brief Erfassung beenden, ADC in STANDBY, X1 aus.
 */
static void analog_shutdown(void)
{
	if (acq_pause()) {
		/* spart den Strom der Eingangsstufe, solange der LTC-Zweig versorgt bleibt */
		int err = adc_standby(acq_adc());

		if (err) {
			LOG_WRN("ADC STANDBY nicht quittiert (%d)", err);
		}
	}
	adc_clock_off(acq_adc());
	acq_resume(false);
}

/**
 * @brief Betriebszustand unter der Sperre setzen, ohne weitere Wirkung.
 *
 * @param[in] next neuer Zustand
 */
static void state_set(enum pwr_state next)
{
	k_spinlock_key_t key = k_spin_lock(&lock);

	state = next;
	k_spin_unlock(&lock, key);
}

/**
 * @brief In einen Betriebszustand wechseln und alles Nötige veranlassen. Tut nichts ohne Änderung.
 *
 * @param[in] next neuer Zustand
 */
static void enter(enum pwr_state next)
{
	enum pwr_state old = state;

	if (next == old) {
		return;
	}
	LOG_INF("Zustand %s -> %s", pwr_state_str(old), pwr_state_str(next));
	state_set(next); /* zuerst: der letzte Status unten meldet schon den neuen Zustand */
	if (next == PWR_ST_BATT_LOW) {
		(void)k_work_cancel_delayable(&retry_work);
		analog_shutdown();
		atomic_set(&analog, PWR_ANALOG_OFF);
		store_flush();
		net_radio(false, LAST_STATUS_MS);
		return;
	}
	if (old == PWR_ST_BATT_LOW) {
		/* der Analogteil bleibt aus, bis der Startversuch gelingt */
		net_radio(true, 0);
		(void)k_work_reschedule_for_queue(&pwr_wq, &retry_work, K_SECONDS(1));
	}
	net_send_now(false);
}

/**
 * @brief Betriebszustand aus den aktuellen Eingängen neu bestimmen.
 *
 * @param[in] work Workqueue-Eintrag, unbenutzt
 */
static void update_handler(struct k_work *work)
{
	struct pwr_in cur;
	k_spinlock_key_t key;

	ARG_UNUSED(work);
	key = k_spin_lock(&lock);
	in.analog = (enum pwr_analog)atomic_get(&analog);
	in.analog_was_ok |= in.analog == PWR_ANALOG_OK;
	cur = in;
	k_spin_unlock(&lock, key);
	cur.provisioned = net_provisioned(); /* außerhalb der Sperre, gehört net */
	enter(pwr_next_state(state, &cur));
}

/**
 * @brief Messwerte lesen, Zustand neu bestimmen, nächste Messung planen.
 *
 * Alle 60 s, bei leerem Akku alle 30 min.
 *
 * @param[in] work Workqueue-Eintrag, unbenutzt
 */
static void measure_handler(struct k_work *work)
{
	ARG_UNUSED(work);
	read_sensors();
	update_handler(NULL);
	(void)k_work_reschedule_for_queue(&pwr_wq, &measure_work,
					  state == PWR_ST_BATT_LOW ? BATT_LOW_PERIOD : MEASURE_PERIOD);
}

/**
 * @brief Startversuch des Analogteils ausführen, außer in AKKU_LEER und LAGER.
 *
 * @param[in] work Workqueue-Eintrag, unbenutzt
 */
static void retry_handler(struct k_work *work)
{
	ARG_UNUSED(work);
	if (start_fn == NULL || state == PWR_ST_BATT_LOW || state == PWR_ST_STORAGE) {
		return;
	}
	LOG_INF("Startversuch Analogteil");
	(void)start_fn(); /* meldet sein Ergebnis selbst über pwr_report_analog() */
}

/**
 * @brief LAGER ausführen: Messung beenden, Daten sichern, letzter Status, System OFF. Kehrt nicht
 *     zurück.
 *
 * @param[in] work Workqueue-Eintrag, unbenutzt
 */
static void storage_handler(struct k_work *work)
{
	int err;

	ARG_UNUSED(work);
	LOG_INF("LAGER: Taste OK weckt");
	state_set(PWR_ST_STORAGE); /* zuerst: der letzte Status meldet schon den neuen Zustand */
	(void)k_work_cancel_delayable(&retry_work);
	(void)k_work_cancel_delayable(&measure_work);
	analog_shutdown();
	/*
	 * Letzte Events und die angefangene RMS-Reihe liegen noch im RAM und wären nach System OFF
	 * weg. Mit Zeitgrenze: Ein defekter Flash darf das Abschalten nicht verhindern. Erst danach
	 * der Funk, so gehen sie mit etwas Glück noch mit dem letzten Status hinaus.
	 */
	err = det_idle_wait(DET_IDLE_MAX);
	err |= rec_sync(REC_SYNC_MAX); /* auch wenn det hängt: sichern, was schon da ist */
	if (err) {
		LOG_WRN("nicht alle Messdaten vor LAGER gespeichert");
	}
	net_radio(false, LAST_STATUS_MS);
	store_flush(); /* nach dem Funk: er kann noch Quittungen gebracht haben */
	(void)pm_device_action_run(flash_dev, PM_DEVICE_ACTION_SUSPEND);
	/* losgelassen, sonst weckt derselbe Tastendruck sofort wieder */
	while (gpio_pin_get_dt(&btn_ok) > 0) {
		k_msleep(20);
	}
	k_msleep(100);
	(void)gpio_pin_interrupt_configure_dt(&btn_ok, GPIO_INT_LEVEL_ACTIVE);
	(void)gpio_pin_interrupt_configure_dt(&eh_on, GPIO_INT_DISABLE);
	sys_poweroff();
}

void pwr_storage_request(void)
{
	(void)k_work_submit_to_queue(&pwr_wq, &storage_work);
}

/* ------------------------------------------------------------ Schnittstelle */
void pwr_init(pwr_start_fn start)
{
	static const struct k_work_queue_config wq_cfg = { .name = "pwr" };

	start_fn = start;
	eh.window = k_uptime_get();
	if (gpio_is_ready_dt(&eh_on) && gpio_pin_configure_dt(&eh_on, GPIO_INPUT) == 0) {
		gpio_init_callback(&eh_cb, eh_isr, BIT(eh_on.pin));
		(void)gpio_add_callback(eh_on.port, &eh_cb);
		(void)gpio_pin_interrupt_configure_dt(&eh_on, GPIO_INT_EDGE_BOTH);
		eh.on = gpio_pin_get_dt(&eh_on) > 0;
		eh.since = eh.window;
	}
	k_work_queue_start(&pwr_wq, pwr_wq_stack, K_THREAD_STACK_SIZEOF(pwr_wq_stack),
			   PWR_WQ_PRIO, &wq_cfg);
	(void)k_work_schedule_for_queue(&pwr_wq, &measure_work, K_NO_WAIT);
}

void pwr_report_analog(enum pwr_analog s)
{
	enum pwr_analog old = (enum pwr_analog)atomic_set(&analog, s);

	if (s != old) {
		LOG_INF("Analogteil: %s", pwr_analog_str(s));
	}
	if (start_fn == NULL) {
		return; /* vor pwr_init(): keine Workqueue, keine Versuche */
	}
	(void)k_work_submit_to_queue(&pwr_wq, &update_work);
	switch (s) {
	case PWR_ANALOG_OK:
		atomic_clear(&fault_retries);
		(void)k_work_cancel_delayable(&retry_work);
		break;
	case PWR_ANALOG_FAULT:
		/*
		 * DRDY kommt, also ist der Analogteil versorgt: Ein gestörter Registerzugriff
		 * kann sich sofort geben. Erst danach der lange Abstand wie ohne Versorgung.
		 */
		if (atomic_inc(&fault_retries) < FAULT_QUICK_RETRIES) {
			(void)k_work_reschedule_for_queue(&pwr_wq, &retry_work, FAULT_QUICK_DELAY);
			break;
		}
		atomic_clear(&fault_retries);
		__fallthrough;
	case PWR_ANALOG_OFF:
		(void)k_work_reschedule_for_queue(&pwr_wq, &retry_work,
						  K_SECONDS(CONFIG_NILM_PWR_RETRY_S));
		break;
	default:
		break;
	}
}

enum pwr_analog pwr_analog_get(void)
{
	return (enum pwr_analog)atomic_get(&analog);
}

void pwr_info_get(struct pwr_info *info, bool reset_eh)
{
	int64_t now = k_uptime_get(), on;
	k_spinlock_key_t key = k_spin_lock(&lock);
	struct pwr_in cur = in;

	cur.analog = (enum pwr_analog)atomic_get(&analog);
	on = eh.on_ms + (eh.on ? now - eh.since : 0);
	*info = (struct pwr_info){
		.state = state, .analog = cur.analog, .vbat_mv = cur.vbat_mv, .eh_on = eh.on,
		.temp_c = temp_c, .soc_pct = pwr_soc_pct(cur.vbat_mv, cur.vbus),
		.flags = pwr_status_flags(state, &cur),
		.eh_on_pct = now > eh.window ? (uint8_t)(on * 100 / (now - eh.window)) : 0u,
	};
	if (reset_eh) {
		eh.window = now;
		eh.on_ms = 0;
		eh.since = now;
	}
	k_spin_unlock(&lock, key);
}
