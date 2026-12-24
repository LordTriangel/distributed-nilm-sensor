/*
 * DRDY (P3.07, aktiv low) zählen und Periode gegen den Systemzähler
 * (GRTC, k_cycle_get_64) messen.
 *
 * Verhalten laut SBAS950B 8.5.1.5 (DRDY_FMT = 0, Reset-Wert): DRDY geht bei
 * neuen Daten auf low und bleibt low, bis gelesen wird, oder geht vor der
 * nächsten Wandlung kurz auf high. Es entsteht also in jeder Periode eine
 * fallende Flanke, auch ohne Auslesen. Nach dem Einschalten ohne CLKIN
 * bleibt DRDY high (8.4.1.1, nach t_POR).
 *
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/atomic.h>
#include <stdlib.h>

#include "bu.h"

static struct gpio_callback drdy_cb;
static atomic_t edges; /* alle Flanken seit dem Start */
/* Höchstens eine Meldung: verpasst der Leser eine Flanke, holt er sie nicht nach */
static K_SEM_DEFINE(drdy_sem, 0, 1);

/*
 * Fenster für die Periodenmessung. bu_drdy_count() öffnet und schließt es, dazwischen schreibt
 * nur der ISR. Zeiten in Takten von k_cycle_get_64().
 */
static volatile bool win_active;
static volatile uint32_t win_n;
static volatile uint64_t win_first;
static volatile uint64_t win_last;

/**
 * @brief Interrupt je fallender DRDY-Flanke: zählen, Zeit fürs Messfenster merken, Leser wecken.
 *
 * @param[in] port unbenutzt
 * @param[in] cb unbenutzt
 * @param[in] pins unbenutzt
 */
static void drdy_isr(const struct device *port, struct gpio_callback *cb, uint32_t pins)
{
	ARG_UNUSED(port);
	ARG_UNUSED(cb);
	ARG_UNUSED(pins);

	uint64_t now = k_cycle_get_64();

	atomic_inc(&edges);
	if (win_active) {
		if (win_n == 0) {
			win_first = now;
		}
		win_last = now;
		win_n++;
	}
	k_sem_give(&drdy_sem);
}

int bu_drdy_init(void)
{
	int err = gpio_pin_configure_dt(&bu_drdy, GPIO_INPUT);

	if (err) {
		return err;
	}
	/* GPIO_ACTIVE_LOW im DT: "to active" = fallende Flanke */
	err = gpio_pin_interrupt_configure_dt(&bu_drdy, GPIO_INT_EDGE_TO_ACTIVE);
	if (err) {
		return err;
	}
	gpio_init_callback(&drdy_cb, drdy_isr, BIT(bu_drdy.pin));
	return gpio_add_callback_dt(&bu_drdy, &drdy_cb);
}

uint32_t bu_drdy_count(uint32_t ms, uint32_t *period_ns)
{
	win_n = 0;
	win_active = true;
	k_msleep(ms);
	win_active = false;

	uint32_t n = win_n;

	if (period_ns) {
		*period_ns = 0;
		if (n >= 2) {
			uint64_t cyc = win_last - win_first;
			uint64_t ns = cyc * 1000000000ull / sys_clock_hw_cycles_per_sec();

			/* n Flanken begrenzen n - 1 Perioden */
			*period_ns = (uint32_t)(ns / (n - 1));
		}
	}
	return n;
}

int bu_drdy_wait(uint32_t timeout_ms)
{
	return k_sem_take(&drdy_sem, K_MSEC(timeout_ms));
}

void bu_drdy_flush(void)
{
	k_sem_reset(&drdy_sem);
}

uint32_t bu_drdy_total(void)
{
	return (uint32_t)atomic_get(&edges);
}

uint32_t bu_drdy_ns(uint32_t osr)
{
	/* Periode = 2 * OSR / f_CLKIN (f_MOD = f_CLKIN / 2) */
	uint32_t f = bu_clkout_active() ? CONFIG_BRINGUP_CLKOUT_HZ : CONFIG_BRINGUP_ADC_CLK_HZ;

	return (uint32_t)(2ull * osr * 1000000000ull / f);
}

uint32_t bu_expected_drdy_ns(void)
{
	return bu_drdy_ns(CONFIG_BRINGUP_ADC_OSR);
}

/**
 * @brief `bu drdy [ms]`: DRDY-Flanken zählen und die Periode gegen den Sollwert zeigen.
 *
 * @param[in] sh Shell für die Ausgabe
 * @param[in] argc Anzahl der Argumente mit Kommando
 * @param[in] argv argv[1] = Messdauer in ms (Standard 100)
 * @return 0, auch ohne Flanke
 */
static int cmd_drdy(const struct shell *sh, size_t argc, char **argv)
{
	uint32_t ms = (argc > 1) ? (uint32_t)strtoul(argv[1], NULL, 0) : 100;
	uint32_t period;
	uint32_t n = bu_drdy_count(ms, &period);
	uint32_t soll = bu_expected_drdy_ns();

	shell_print(sh, "DRDY: %u Flanken in %u ms, Periode %u ns (Soll %u ns), Pegel jetzt %d",
		    n, ms, period, soll, gpio_pin_get_raw(bu_drdy.port, bu_drdy.pin));
	if (CONFIG_BRINGUP_ADC_OSR != BU_OSR_RESET) {
		shell_print(sh, "Soll gilt nach 'bu ads init'; nach einem Reset (OSR 1024) %u ns",
			    bu_drdy_ns(BU_OSR_RESET));
	}
	if (n == 0) {
		shell_print(sh, "Keine Flanke: kein Takt an CLKIN (X1/Ersatztakt), AVDD/DVDD, "
				"SYNC/RESET low oder Pad D18 offen");
	}
	return 0;
}
SHELL_SUBCMD_ADD((bu), drdy, NULL, "bu drdy [ms]: DRDY-Flanken zählen, Periode messen",
		 cmd_drdy, 1, 1);
