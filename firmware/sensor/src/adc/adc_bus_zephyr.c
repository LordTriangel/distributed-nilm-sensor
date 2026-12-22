/*
 * Busschicht Stufe A (Softwareplan 4.4): Zephyr-SPI-Treiber auf SPIM23,
 * CS als GPIO P3.06 (cs-gpios im Board-DTS; Hardware-CSN ist wegen der
 * Port-Regel nicht möglich, Plan 4.2), DRDY P3.07 als GPIO-Interrupt mit
 * Zeitstempel k_cycle_get_64() (GRTC, 1 us). SPI Mode 1, MSB zuerst
 * [belegt, SBAS950B 8.5.1; Einheit 01 mit 2 MHz, 0 CRC-Fehler].
 *
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/kernel.h>

#include "adc_bus_zephyr.h"

#define ADS_NODE   DT_NODELABEL(ads131m08)

/*
 * Die Board-Definition ist die eine Quelle für den Takt (AGENTS.md); der
 * Kconfig-Default von CONFIG_NILM_ADC_CLK_HZ kommt aus clock-frequency.
 * Ein abweichender Wert in prj.conf ohne passendes Overlay ist ein Fehler.
 */
BUILD_ASSERT(DT_PROP(ADS_NODE, clock_frequency) == CONFIG_NILM_ADC_CLK_HZ,
	     "CONFIG_NILM_ADC_CLK_HZ passt nicht zu clock-frequency des ads131m08-Knotens");
#define ADS_SPI_OP (SPI_OP_MODE_MASTER | SPI_WORD_SET(8) | SPI_TRANSFER_MSB | SPI_MODE_CPHA)

/*
 * Zwei Kopien, damit SCLK unabhängig von spi-max-frequency (8 MHz im DTS)
 * und zur Laufzeit gesetzt werden kann: der nrfx-SPIM-Treiber erkennt eine
 * neue Konfiguration nur an einem anderen Zeiger (spi_context_configured).
 */
static struct spi_dt_spec spi_cfg[2] = {
	SPI_DT_SPEC_GET(ADS_NODE, ADS_SPI_OP),
	SPI_DT_SPEC_GET(ADS_NODE, ADS_SPI_OP),
};
static unsigned int spi_cur;
static const struct gpio_dt_spec drdy = GPIO_DT_SPEC_GET(ADS_NODE, drdy_gpios);
static const struct gpio_dt_spec sync = GPIO_DT_SPEC_GET(ADS_NODE, sync_reset_gpios);
static const struct gpio_dt_spec clk_en = GPIO_DT_SPEC_GET(ADS_NODE, clk_en_gpios);

static struct gpio_callback drdy_cb;
static K_SEM_DEFINE(drdy_sem, 0, 1);
static uint32_t drdy_count; /* Flanken, nur im ISR geschrieben */
static uint64_t drdy_time;  /* GRTC-Zeit der letzten Flanke, nur im ISR geschrieben */

/**
 * @brief Interrupt der fallenden DRDY-Flanke: Zeit nehmen, zählen, wartenden Thread wecken.
 *
 * @param[in] port GPIO-Port, unbenutzt
 * @param[in] cb Rückruf-Eintrag, unbenutzt
 * @param[in] pins auslösende Pins, unbenutzt
 */
static void drdy_isr(const struct device *port, struct gpio_callback *cb, uint32_t pins)
{
	ARG_UNUSED(port);
	ARG_UNUSED(cb);
	ARG_UNUSED(pins);

	drdy_time = k_cycle_get_64();
	drdy_count++;
	k_sem_give(&drdy_sem);
}

/**
 * @brief adc_bus.xfer: einen Rahmen über SPI tauschen, CS für die Dauer aktiv.
 *
 * @param[in] bus Busschicht, unbenutzt (es gibt nur eine)
 * @param[in] tx zu sendende Bytes
 * @param[out] rx empfangene Bytes
 * @param[in] len Länge in Byte
 * @return 0 oder Fehler des SPI-Treibers
 */
static int bus_xfer(const struct adc_bus *bus, const uint8_t *tx, uint8_t *rx, size_t len)
{
	const struct spi_buf txb = { .buf = (void *)tx, .len = len };
	struct spi_buf rxb = { .buf = rx, .len = len };
	const struct spi_buf_set txs = { .buffers = &txb, .count = 1 };
	const struct spi_buf_set rxs = { .buffers = &rxb, .count = 1 };

	ARG_UNUSED(bus);
	return spi_transceive_dt(&spi_cfg[spi_cur], &txs, &rxs);
}

/**
 * @brief adc_bus.drdy_wait: schlafen, bis die nächste DRDY-Flanke kommt.
 *
 * @param[in] bus Busschicht, unbenutzt (es gibt nur eine)
 * @param[in] timeout_us höchste Wartezeit in us
 * @return 0 oder -EAGAIN nach Ablauf der Zeit
 */
static int bus_drdy_wait(const struct adc_bus *bus, uint32_t timeout_us)
{
	ARG_UNUSED(bus);
	return k_sem_take(&drdy_sem, K_USEC(timeout_us)) ? -EAGAIN : 0;
}

/**
 * @brief adc_bus.drdy_clear: schon gemeldete DRDY-Flanken verwerfen.
 *
 * @param[in] bus Busschicht, unbenutzt (es gibt nur eine)
 */
static void bus_drdy_clear(const struct adc_bus *bus)
{
	ARG_UNUSED(bus);
	k_sem_reset(&drdy_sem);
}

/**
 * @brief adc_bus.sync_set: Pin ADC_SYNC_RST_N schalten.
 *
 * @param[in] bus Busschicht, unbenutzt (es gibt nur eine)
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
 * @param[in] bus Busschicht, unbenutzt (es gibt nur eine)
 * @param[in] on true = an
 */
static void bus_clk_en_set(const struct adc_bus *bus, bool on)
{
	ARG_UNUSED(bus);
	(void)gpio_pin_set_raw(clk_en.port, clk_en.pin, on ? 1 : 0);
}

/**
 * @brief adc_bus.delay_us: warten; ab 1 ms schläft der Thread, darunter wartet die CPU aktiv.
 *
 * @param[in] bus Busschicht, unbenutzt (es gibt nur eine)
 * @param[in] us Wartezeit in us
 */
static void bus_delay_us(const struct adc_bus *bus, uint32_t us)
{
	ARG_UNUSED(bus);
	if (us >= 1000u) {
		k_usleep((int32_t)us);
	} else {
		k_busy_wait(us);
	}
}

/**
 * @brief adc_bus.now_us: aktuelle Zeit lesen.
 *
 * @param[in] bus Busschicht, unbenutzt (es gibt nur eine)
 * @return GRTC-Zeit in us
 */
static uint64_t bus_now_us(const struct adc_bus *bus)
{
	ARG_UNUSED(bus);
	return k_cyc_to_us_floor64(k_cycle_get_64());
}

/**
 * @brief adc_bus.drdy_snapshot: siehe adc_bus_zephyr_drdy_snapshot().
 *
 * @param[in] bus Busschicht, unbenutzt (es gibt nur eine)
 * @param[out] edges Flanken seit dem Start
 * @param[out] t_us Zeit der letzten Flanke in us
 */
static void bus_drdy_snapshot(const struct adc_bus *bus, uint32_t *edges, uint64_t *t_us)
{
	ARG_UNUSED(bus);
	adc_bus_zephyr_drdy_snapshot(edges, t_us);
}

static const struct adc_bus bus = {
	.xfer = bus_xfer,
	.drdy_wait = bus_drdy_wait,
	.drdy_clear = bus_drdy_clear,
	.sync_set = bus_sync_set,
	.clk_en_set = bus_clk_en_set,
	.delay_us = bus_delay_us,
	.now_us = bus_now_us,
	.drdy_snapshot = bus_drdy_snapshot,
};

int adc_bus_zephyr_init(void)
{
	int err;

	spi_cfg[0].config.frequency = CONFIG_NILM_ADC_SPI_HZ;
	spi_cfg[1].config.frequency = CONFIG_NILM_ADC_SPI_HZ;
	if (!spi_is_ready_dt(&spi_cfg[0]) || !gpio_is_ready_dt(&drdy)) {
		return -ENODEV;
	}
	/* X1 aus bis zur Startsequenz (R13 hält ihn ohne MCU ohnehin aus), SYNC/RESET high */
	err = gpio_pin_configure_dt(&clk_en, GPIO_OUTPUT_INACTIVE);
	err = err ? err : gpio_pin_configure_dt(&sync, GPIO_OUTPUT_INACTIVE);
	err = err ? err : gpio_pin_configure_dt(&drdy, GPIO_INPUT);
	/* GPIO_ACTIVE_LOW im DTS: "to active" = fallende Flanke */
	err = err ? err : gpio_pin_interrupt_configure_dt(&drdy, GPIO_INT_EDGE_TO_ACTIVE);
	if (err) {
		return err;
	}
	gpio_init_callback(&drdy_cb, drdy_isr, BIT(drdy.pin));
	return gpio_add_callback_dt(&drdy, &drdy_cb);
}

int adc_bus_zephyr_sclk_set(uint32_t hz)
{
	unsigned int next = spi_cur ^ 1u;

	/* SPIM23: 16 MHz / geradzahliger Teiler 2..126 [belegt, MDK SPIM23_PRESCALER_*] */
	if (hz == 0u || hz > 8000000u || (16000000u % hz) != 0u || ((16000000u / hz) & 1u)) {
		return -EINVAL;
	}
	spi_cfg[next].config.frequency = hz;
	spi_cur = next;
	return 0;
}

uint32_t adc_bus_zephyr_sclk_get(void)
{
	return spi_cfg[spi_cur].config.frequency;
}

const struct adc_bus *adc_bus_zephyr(void)
{
	return &bus;
}

void adc_bus_zephyr_drdy_snapshot(uint32_t *edges, uint64_t *t_us)
{
	unsigned int key = irq_lock();
	uint32_t e = drdy_count;
	uint64_t t = drdy_time;

	irq_unlock(key);
	*edges = e;
	*t_us = k_cyc_to_us_floor64(t);
}

uint32_t adc_bus_zephyr_drdy_edges(void)
{
	return drdy_count;
}
