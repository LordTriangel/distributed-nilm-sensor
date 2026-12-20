/*
 * Modul pwr, Stub für M1 (Softwareplan 4.9): merkt sich den Zustand des
 * Analogteils und versucht in ANALOG_AUS bzw. ADC_FEHLER in festen Abständen
 * einen neuen Start. Kein Neustart der Einheit, keine Schleife: ein Versuch
 * je Intervall (F-SE-09). ADC_FEHLER nach 3 Versuchen erst nach dem
 * Intervall erneut (Plan 4.9, Tabelle).
 *
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "pwr.h"

LOG_MODULE_REGISTER(pwr, LOG_LEVEL_INF);

#define FAULT_QUICK_RETRIES 3
#define FAULT_QUICK_DELAY   K_SECONDS(1)

/*
 * Eigene Workqueue mit niedriger Priorität: ein Startversuch blockiert bis
 * etwa 1 s (X1-Anlauf, Reset, DRDY-Prüfung 100 ms, Offset-Kurzmessung) und
 * soll die System-Workqueue nicht aufhalten (Plan 4.1: pwr als Workqueue).
 */
#define PWR_WQ_STACK 2048
#define PWR_WQ_PRIO  K_LOWEST_APPLICATION_THREAD_PRIO
K_THREAD_STACK_DEFINE(pwr_wq_stack, PWR_WQ_STACK);
static struct k_work_q pwr_wq;

static pwr_start_fn start_fn;
static atomic_t analog = ATOMIC_INIT(PWR_ANALOG_UNKNOWN);
static atomic_t fault_retries;

static void retry_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(retry_work, retry_handler);

const char *pwr_analog_str(enum pwr_analog state)
{
	switch (state) {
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

static void retry_handler(struct k_work *work)
{
	ARG_UNUSED(work);
	if (start_fn == NULL) {
		return;
	}
	LOG_INF("Startversuch Analogteil");
	(void)start_fn(); /* meldet sein Ergebnis selbst über pwr_report_analog() */
}

void pwr_init(pwr_start_fn start)
{
	static const struct k_work_queue_config wq_cfg = { .name = "pwr" };

	start_fn = start;
	k_work_queue_start(&pwr_wq, pwr_wq_stack, K_THREAD_STACK_SIZEOF(pwr_wq_stack),
			   PWR_WQ_PRIO, &wq_cfg);
}

void pwr_report_analog(enum pwr_analog state)
{
	enum pwr_analog old = (enum pwr_analog)atomic_set(&analog, state);

	if (state != old) {
		LOG_INF("Analogteil: %s", pwr_analog_str(state));
	}
	if (start_fn == NULL) {
		return; /* vor pwr_init(): keine Workqueue, keine Versuche */
	}
	switch (state) {
	case PWR_ANALOG_OK:
		atomic_clear(&fault_retries);
		(void)k_work_cancel_delayable(&retry_work);
		break;
	case PWR_ANALOG_FAULT:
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
