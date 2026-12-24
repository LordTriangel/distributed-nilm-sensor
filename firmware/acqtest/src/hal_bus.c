/*
 * Busschicht über die nrfx-HAL, Beschreibung in hal_bus.h.
 *
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/pinctrl.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

#include <gpiote_nrfx.h>
#include <hal/nrf_gpio.h>
#include <hal/nrf_spim.h>

#include "chain.h"
#include "hal_bus.h"

#define ADS_NODE   DT_NODELABEL(ads131m08)
#define SPI_NODE   DT_NODELABEL(spi23)
#define GPIO3_NODE DT_GPIO_CTLR(ADS_NODE, drdy_gpios)
#define ACQ_SPIM       NRF_SPIM23

/* Der Zephyr-Treiber darf SPIM23 nicht halten (Overlay boards/...overlay) */
BUILD_ASSERT(!DT_NODE_HAS_STATUS_OKAY(SPI_NODE),
	     "acqtest braucht spi23 abgeschaltet (status = \"disabled\" im Overlay)");
BUILD_ASSERT(DT_REG_ADDR(SPI_NODE) == (uint32_t)NRF_SPIM23, "spi23 ist nicht SPIM23");
BUILD_ASSERT(DT_PROP(ADS_NODE, clock_frequency) == CONFIG_NILM_ADC_CLK_HZ,
	     "CONFIG_NILM_ADC_CLK_HZ passt nicht zu clock-frequency des ads131m08-Knotens");

/* SCK, MOSI, MISO aus dem Board-Pinctrl (spi23_default), die eine Quelle der Pins */
PINCTRL_DT_DEFINE(SPI_NODE);

static const struct gpio_dt_spec sync = GPIO_DT_SPEC_GET(ADS_NODE, sync_reset_gpios);
static const struct gpio_dt_spec clk_en = GPIO_DT_SPEC_GET(ADS_NODE, clk_en_gpios);

static struct hal_pins pins = {
	.cs = NRF_DT_GPIOS_TO_PSEL_BY_IDX(SPI_NODE, cs_gpios, 0),
	.drdy = NRF_DT_GPIOS_TO_PSEL(ADS_NODE, drdy_gpios),
	.gpiote = &GPIOTE_NRFX_INST_BY_NODE(DT_PHANDLE(GPIO3_NODE, gpiote_instance)),
};

static bool errata; /* Umgehung 55/69 im gepollten Transfer, siehe errata_reg() */
static uint32_t timeouts; /* gepollte Transfers ohne END seit dem Start */

uint32_t hal_bus_prescaler(uint32_t sclk_hz)
{
	uint32_t base = NRF_SPIM_BASE_FREQUENCY_GET(ACQ_SPIM);

	if (sclk_hz == 0u || (base % sclk_hz) != 0u) {
		return 0u;
	}
	uint32_t p = base / sclk_hz;

	if ((p & 1u) || p < NRF_SPIM_PRESCALER_MIN_GET(ACQ_SPIM) || p > NRF_SPIM_PRESCALER_MAX_GET(ACQ_SPIM)) {
		return 0u;
	}
	return p;
}

/**
 * @brief Adresse des Registers der Errata-Umgehung (SPIM23 + 0xC80) bilden.
 *
 * nrf54L Errata 55/69, Umgehung wie nrfx_spim.c (NCS v3.4.2) [belegt].
 *
 * @return Registeradresse
 */
static inline volatile uint32_t *errata_reg(void)
{
	return (volatile uint32_t *)((uint8_t *)ACQ_SPIM + 0xC80);
}

void hal_bus_errata_set(bool on)
{
	errata = on;
}

uint32_t hal_bus_timeouts(void)
{
	return timeouts;
}

/**
 * @brief Hängenden Transfer abbrechen und auf das Ende der DMA warten.
 *
 * Der Empfangspuffer liegt oft auf dem Stack des Aufrufers: schriebe die DMA nach der Rückkehr
 * weiter, träfe sie fremde Daten. Wartezeit wie spim_abort() in nrfx_spim.c (100 x 1 us)
 * [belegt, NCS v3.4.2]. Bleibt STOPPED aus, wird SPIM23 kurz abgeschaltet.
 */
static void spim_stop_wait(void)
{
	nrf_spim_event_clear(ACQ_SPIM, NRF_SPIM_EVENT_STOPPED);
	nrf_spim_task_trigger(ACQ_SPIM, NRF_SPIM_TASK_STOP);
	if (!WAIT_FOR(nrf_spim_event_check(ACQ_SPIM, NRF_SPIM_EVENT_STOPPED), 100, k_busy_wait(1))) {
		nrf_spim_disable(ACQ_SPIM);
		nrf_spim_enable(ACQ_SPIM);
	}
	nrf_spim_event_clear(ACQ_SPIM, NRF_SPIM_EVENT_STOPPED);
}

/**
 * @brief adc_bus.xfer: einen Rahmen gepollt übertragen, CS als GPIO.
 *
 * Wartet aktiv auf END. Nur im gepollten Betrieb zulässig, die Kette benutzt dieselben Register.
 *
 * @param[in] bus unbenutzt
 * @param[in] tx zu sendende Bytes, im RAM (EasyDMA)
 * @param[out] rx empfangene Bytes, im RAM
 * @param[in] len Länge in Byte
 * @return 0 oder -ETIMEDOUT, wenn END nach 2 ms fehlt
 */
static int bus_xfer(const struct adc_bus *bus, const uint8_t *tx, uint8_t *rx, size_t len)
{
	ARG_UNUSED(bus);

	/* Notbremse: 30 Byte brauchen bei 2 MHz 120 us, bei 125 kHz 1,92 ms [Rechnung] */
	const uint32_t limit_us = 2000u;
	int rc = 0;

	nrf_gpio_pin_clear(pins.cs);
	nrf_spim_tx_buffer_set(ACQ_SPIM, tx, len);
	nrf_spim_rx_buffer_set(ACQ_SPIM, rx, len);
	nrf_spim_event_clear(ACQ_SPIM, NRF_SPIM_EVENT_END);
	if (errata) {
		*errata_reg() = 0x82u;
	}
	nrf_spim_task_trigger(ACQ_SPIM, NRF_SPIM_TASK_START);

	uint32_t t0 = k_cycle_get_32();

	while (!nrf_spim_event_check(ACQ_SPIM, NRF_SPIM_EVENT_END)) {
		if (k_cyc_to_us_floor32(k_cycle_get_32() - t0) > limit_us) {
			spim_stop_wait();
			timeouts++;
			rc = -ETIMEDOUT;
			break;
		}
	}
	if (errata) {
		*errata_reg() = 0u;
	}
	nrf_spim_event_clear(ACQ_SPIM, NRF_SPIM_EVENT_END);
	nrf_gpio_pin_set(pins.cs);
	return rc;
}

/**
 * @brief Ereignisregister EVENTS_IN des DRDY-Kanals: 1 = fallende Flanke seit dem Löschen.
 *
 * @return Registeradresse, gültig nach hal_bus_init()
 */
static inline volatile uint32_t *drdy_evt(void)
{
	return (volatile uint32_t *)pins.drdy_evt_addr;
}

/**
 * @brief adc_bus.drdy_wait: aktiv auf das GPIOTE-Ereignis von DRDY warten und es löschen.
 *
 * Eine Flanke vor dem Aufruf zählt mit, solange sie nicht gelöscht wurde.
 *
 * @param[in] bus unbenutzt
 * @param[in] timeout_us höchste Wartezeit in us
 * @return 0 oder -EAGAIN nach Ablauf der Zeit
 */
static int bus_drdy_wait(const struct adc_bus *bus, uint32_t timeout_us)
{
	ARG_UNUSED(bus);
	uint64_t t0 = k_cycle_get_64();

	while (*drdy_evt() == 0u) {
		if (k_cyc_to_us_floor64(k_cycle_get_64() - t0) >= timeout_us) {
			return -EAGAIN;
		}
	}
	*drdy_evt() = 0u;
	return 0;
}

/**
 * @brief adc_bus.drdy_clear: gemerkte DRDY-Flanke verwerfen.
 *
 * @param[in] bus unbenutzt
 */
static void bus_drdy_clear(const struct adc_bus *bus)
{
	ARG_UNUSED(bus);
	*drdy_evt() = 0u;
}

/**
 * @brief adc_bus.sync_set: Pin SYNC/RESET schalten, physikalischer Pegel.
 *
 * @param[in] bus unbenutzt
 * @param[in] low true = low (aktiv), false = high
 */
static void bus_sync_set(const struct adc_bus *bus, bool low)
{
	ARG_UNUSED(bus);
	(void)gpio_pin_set_raw(sync.port, sync.pin, low ? 0 : 1);
}

/**
 * @brief adc_bus.clk_en_set: Taktgeber X1 schalten.
 *
 * @param[in] bus unbenutzt
 * @param[in] on true = X1 an
 */
static void bus_clk_en_set(const struct adc_bus *bus, bool on)
{
	ARG_UNUSED(bus);
	(void)gpio_pin_set_raw(clk_en.port, clk_en.pin, on ? 1 : 0);
}

/**
 * @brief adc_bus.delay_us: warten, ab 1 ms schlafend, darunter aktiv.
 *
 * @param[in] bus unbenutzt
 * @param[in] us Wartezeit in us
 */
static void bus_delay_us(const struct adc_bus *bus, uint32_t us)
{
	ARG_UNUSED(bus);
	if (us >= 1000u) {
		k_sleep(K_USEC(us));
	} else {
		k_busy_wait(us);
	}
}

/**
 * @brief adc_bus.now_us: Systemzeit (GRTC) lesen.
 *
 * @param[in] bus unbenutzt
 * @return Zeit in us
 */
static uint64_t bus_now_us(const struct adc_bus *bus)
{
	ARG_UNUSED(bus);
	return k_cyc_to_us_floor64(k_cycle_get_64());
}

/* drdy_wait() pollt das GPIOTE-Ereignis aktiv, Flanken gehen dabei nicht verloren */
static const struct adc_bus bus = {
	.xfer = bus_xfer,
	.drdy_wait = bus_drdy_wait,
	.drdy_clear = bus_drdy_clear,
	.sync_set = bus_sync_set,
	.clk_en_set = bus_clk_en_set,
	.delay_us = bus_delay_us,
	.now_us = bus_now_us,
	.drdy_snapshot = NULL,
};

const struct adc_bus *hal_bus(void)
{
	return &bus;
}

const struct hal_pins *hal_bus_pins(void)
{
	return &pins;
}

void hal_bus_polled_mode(void)
{
	uint32_t presc = hal_bus_prescaler(CONFIG_NILM_ADC_SPI_HZ);

	nrf_spim_disable(ACQ_SPIM);
	nrf_spim_int_disable(ACQ_SPIM, UINT32_MAX);
	nrf_spim_shorts_disable(ACQ_SPIM, UINT32_MAX);
	nrf_spim_rx_list_disable(ACQ_SPIM);
	nrf_spim_tx_list_disable(ACQ_SPIM);
	nrf_spim_configure(ACQ_SPIM, NRF_SPIM_MODE_1, NRF_SPIM_BIT_ORDER_MSB_FIRST);
	nrf_spim_prescaler_set(ACQ_SPIM, presc);
	/* Füllbyte 0: ohne TX-Puffer (Kette, B-CS1) sendet SPIM23 damit den Befehl NULL */
	nrf_spim_orc_set(ACQ_SPIM, 0x00u);
	/* Instanzwert, nicht NRF_SPIM_RXDELAY_DEFAULT (allgemeiner Typwert 2) */
	nrf_spim_iftiming_set(ACQ_SPIM, CHAIN_RXDELAY_RESET);
	*errata_reg() = 0u;
	nrf_spim_event_clear(ACQ_SPIM, NRF_SPIM_EVENT_END);
	nrf_spim_event_clear(ACQ_SPIM, NRF_SPIM_EVENT_STARTED);
	nrf_spim_enable(ACQ_SPIM);

	/* CS zurück an den GPIO, inaktiv high; erst der Pegel, dann die Richtung: kein Puls */
	nrf_gpio_pin_set(pins.cs);
	nrf_gpio_cfg_output(pins.cs);
}

int hal_bus_init(void)
{
	int rc;

	BUILD_ASSERT(CONFIG_NILM_ADC_SPI_HZ <= 8000000, "SPIM23 kann höchstens 8 MHz");

	if (hal_bus_prescaler(CONFIG_NILM_ADC_SPI_HZ) == 0u) {
		return -EINVAL;
	}
	if (!gpio_is_ready_dt(&sync) || !gpio_is_ready_dt(&clk_en)) {
		return -ENODEV;
	}
	/* X1 aus, SYNC/RESET inaktiv (high), wie im Board-Grundzustand */
	rc = gpio_pin_configure_dt(&clk_en, GPIO_OUTPUT_INACTIVE);
	rc = rc ? rc : gpio_pin_configure_dt(&sync, GPIO_OUTPUT_INACTIVE);
	if (rc) {
		return rc;
	}

	rc = pinctrl_apply_state(PINCTRL_DT_DEV_CONFIG_GET(SPI_NODE), PINCTRL_STATE_DEFAULT);
	if (rc) {
		return rc;
	}

	/* DRDY: GPIOTE-IN-Kanal, fallende Flanke, ohne Interrupt (Ereignis für DPPI und Polling) */
	if (!nrfx_gpiote_init_check(pins.gpiote)) {
		return -ENODEV; /* initialisiert der Zephyr-GPIO-Treiber */
	}
	rc = nrfx_gpiote_channel_alloc(pins.gpiote, &pins.drdy_ch);
	if (rc) {
		return rc;
	}
	static const nrf_gpio_pin_pull_t pull = NRF_GPIO_PIN_NOPULL;
	const nrfx_gpiote_trigger_config_t trig = {
		.trigger = NRFX_GPIOTE_TRIGGER_HITOLO,
		.p_in_channel = &pins.drdy_ch,
	};
	const nrfx_gpiote_input_pin_config_t in_cfg = {
		.p_pull_config = &pull,
		.p_trigger_config = &trig,
		.p_handler_config = NULL,
	};

	rc = nrfx_gpiote_input_configure(pins.gpiote, pins.drdy, &in_cfg);
	if (rc) {
		return rc;
	}
	nrfx_gpiote_trigger_enable(pins.gpiote, pins.drdy, false);
	pins.drdy_evt_addr = nrfx_gpiote_in_event_address_get(pins.gpiote, pins.drdy);

	hal_bus_polled_mode();
	return 0;
}
