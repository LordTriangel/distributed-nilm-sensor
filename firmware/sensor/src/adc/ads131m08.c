/*
 * Produktiver ADS131M08-Treiber (Plan Abschnitt 4.3).
 * Kein eigener Thread: Aufrufe erfolgen aus acq/pwr/diag vor dem Start der
 * Hardware-Erfassungskette (bzw. nach deren Stopp).
 *
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <string.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include "ads131m08.h"

LOG_MODULE_REGISTER(nilm_adc, CONFIG_LOG_DEFAULT_LEVEL);

#define ADS_NODE DT_NODELABEL(ads131m08)

static const struct gpio_dt_spec pin_drdy =
	GPIO_DT_SPEC_GET(ADS_NODE, drdy_gpios);
static const struct gpio_dt_spec pin_sync =
	GPIO_DT_SPEC_GET(ADS_NODE, sync_reset_gpios);
static const struct gpio_dt_spec pin_clk_en =
	GPIO_DT_SPEC_GET(ADS_NODE, clk_en_gpios);

#if DT_NODE_HAS_STATUS_OKAY(DT_NODELABEL(spi23))
#define ADS_HAS_ZEPHYR_SPI 1
#define ADS_SPI_OP (SPI_OP_MODE_MASTER | SPI_WORD_SET(8) | \
		    SPI_TRANSFER_MSB | SPI_MODE_CPHA)
static const struct spi_dt_spec zephyr_spi = SPI_DT_SPEC_GET(ADS_NODE, ADS_SPI_OP);

static int zephyr_spi_transceive(void *ctx,
				 const uint8_t tx[ADS_FRAME_BYTES],
				 uint8_t rx[ADS_FRAME_BYTES])
{
	const struct spi_buf txb = { .buf = (void *)tx, .len = ADS_FRAME_BYTES };
	struct spi_buf rxb = { .buf = rx, .len = ADS_FRAME_BYTES };
	const struct spi_buf_set txs = { .buffers = &txb, .count = 1 };
	const struct spi_buf_set rxs = { .buffers = &rxb, .count = 1 };

	ARG_UNUSED(ctx);
	return spi_transceive_dt(&zephyr_spi, &txs, &rxs);
}

static const struct ads131m08_bus_ops default_bus_ops = {
	.transceive = zephyr_spi_transceive,
	.ctx = NULL,
};
#else
#define ADS_HAS_ZEPHYR_SPI 0
#endif

static const struct ads131m08_bus_ops *active_bus;
static bool active_rx_crc;
static bool gpio_ready;
static K_MUTEX_DEFINE(adc_lock);

static int ensure_gpios(void)
{
	int err;

	if (gpio_ready) {
		return 0;
	}
	if (!gpio_is_ready_dt(&pin_clk_en) ||
	    !gpio_is_ready_dt(&pin_sync) ||
	    !gpio_is_ready_dt(&pin_drdy)) {
		return -ENODEV;
	}
	/* Ausgänge zusätzlich als Eingang konfigurieren, damit Rücklesen klappt */
	err = gpio_pin_configure_dt(&pin_clk_en, GPIO_OUTPUT_ACTIVE | GPIO_INPUT);
	err |= gpio_pin_configure_dt(&pin_sync, GPIO_OUTPUT_INACTIVE | GPIO_INPUT);
	err |= gpio_pin_configure_dt(&pin_drdy, GPIO_INPUT);
	if (err != 0) {
		return -EIO;
	}
	gpio_ready = true;
	return 0;
}

static const struct ads131m08_bus_ops *get_bus(void)
{
	if (active_bus != NULL) {
		return active_bus;
	}
#if ADS_HAS_ZEPHYR_SPI
	if (spi_is_ready_dt(&zephyr_spi)) {
		return &default_bus_ops;
	}
#endif
	return NULL;
}

static int frame_cmd(uint16_t cmd, const uint16_t *data, size_t n,
		     uint8_t rx[ADS_FRAME_BYTES])
{
	uint8_t tx[ADS_FRAME_BYTES];
	uint8_t dummy[ADS_FRAME_BYTES];
	const struct ads131m08_bus_ops *bus = get_bus();

	if (bus == NULL || bus->transceive == NULL) {
		return -ENODEV;
	}
	ads_frame_build_ex(tx, cmd, data, n, active_rx_crc);
	return bus->transceive(bus->ctx, tx, rx ? rx : dummy);
}

/* Auf fallende DRDY-Flanke warten (Polling, logischer Pegel 1 = DRDY_N low) */
static int wait_drdy_edge(uint32_t timeout_ms)
{
	int64_t deadline = k_uptime_get() + timeout_ms;

	/* Falls schon aktiv, kurz warten bis high (logisch 0) */
	while (gpio_pin_get_dt(&pin_drdy) > 0) {
		if (k_uptime_get() >= deadline) {
			return -ETIMEDOUT;
		}
		k_busy_wait(5);
	}
	while (gpio_pin_get_dt(&pin_drdy) == 0) {
		if (k_uptime_get() >= deadline) {
			return -ETIMEDOUT;
		}
		k_busy_wait(5);
	}
	return 0;
}

void ads131m08_cfg_defaults(struct ads131m08_cfg *cfg, uint32_t clk_hz)
{
	memset(cfg, 0, sizeof(*cfg));
	cfg->clk_hz = clk_hz;
	cfg->ch_mask = 0xFFu;
	for (unsigned int k = 0; k < ADS_CHANNELS; k++) {
		cfg->gain[k] = 1u;
		cfg->gcal[k] = ADS_GCAL_UNITY;
	}
	cfg->write_cal_regs = false;
	cfg->reg_crc_en = true;
	cfg->rx_crc_en = false;
	cfg->global_chop = false;
	cfg->drdy_tol_permille = 10u; /* +-1 % gemäß Plan 4.3 */
	cfg->bus = NULL;
}

void ads131m08_set_bus(const struct ads131m08_bus_ops *bus)
{
	k_mutex_lock(&adc_lock, K_FOREVER);
	active_bus = bus;
	k_mutex_unlock(&adc_lock);
}

int ads131m08_clk_enable(bool enable)
{
	int err = ensure_gpios();

	if (err != 0) {
		return err;
	}
	/* pin_clk_en ist GPIO_ACTIVE_HIGH: logisch 1 = X1 ein */
	err = gpio_pin_set_dt(&pin_clk_en, enable ? 1 : 0);
	if (err == 0 && enable) {
		/* Anlaufzeit X1 laut ECS-Datenblatt <= 5 ms [belegt] */
		k_msleep(10);
	}
	return err;
}

int ads131m08_pin_reset(uint16_t *out_status)
{
	int err = ensure_gpios();

	if (err != 0) {
		return err;
	}
	/* pin_sync ist GPIO_ACTIVE_LOW: logisch 1 = RESET aktiv (low am Pin) */
	err = gpio_pin_set_dt(&pin_sync, 1);
	k_msleep(2); /* >= 2048 t_CLKIN (1 ms bei 2,048 MHz) */
	err |= gpio_pin_set_dt(&pin_sync, 0);
	k_busy_wait(ADS_T_REGACQ_US); /* t_REGACQ >= 5 us [belegt, SBAS950B 6.7] */
	(void)wait_drdy_edge(10);
	if (err != 0) {
		return -EIO;
	}
	if (out_status != NULL) {
		return ads131m08_status(out_status);
	}
	return 0;
}

int ads131m08_cmd_reset(uint16_t *out_ack)
{
	uint8_t rx[ADS_FRAME_BYTES];
	int err;

	k_mutex_lock(&adc_lock, K_FOREVER);
	err = frame_cmd(ADS_CMD_RESET, NULL, 0, NULL);
	/* t_REGACQ >= 5 us vor dem nächsten Rahmen, sonst Antwort 0x0011 */
	k_busy_wait(ADS_T_REGACQ_US);
	if (err == 0) {
		/* Nach RESET ist RX_CRC_EN im ADC wieder 0 */
		active_rx_crc = false;
		err = frame_cmd(ADS_CMD_NULL, NULL, 0, rx);
	}
	k_mutex_unlock(&adc_lock);
	if (err != 0) {
		return err;
	}
	uint16_t ack = ads_word16(rx, 0u);

	if (out_ack != NULL) {
		*out_ack = ack;
	}
	return (ack == ADS_RESET_ACK) ? 0 : -EIO;
}

int ads131m08_sync_pulse(void)
{
	int err = ensure_gpios();

	if (err != 0) {
		return err;
	}
	/* 1..2047 t_CLKIN: 20 us = 41..164 Perioden bei 2,048..8,192 MHz */
	err = gpio_pin_set_dt(&pin_sync, 1);
	k_busy_wait(20);
	err |= gpio_pin_set_dt(&pin_sync, 0);
	return err ? -EIO : 0;
}

int ads131m08_frame(const uint8_t tx[ADS_FRAME_BYTES], uint8_t rx[ADS_FRAME_BYTES])
{
	const struct ads131m08_bus_ops *bus;
	int err;

	k_mutex_lock(&adc_lock, K_FOREVER);
	bus = get_bus();
	if (bus == NULL || bus->transceive == NULL) {
		k_mutex_unlock(&adc_lock);
		return -ENODEV;
	}
	err = bus->transceive(bus->ctx, tx, rx);
	k_mutex_unlock(&adc_lock);
	return err;
}

int ads131m08_rreg(uint8_t addr, uint16_t *val)
{
	uint8_t rx[ADS_FRAME_BYTES];
	int err;

	if (val == NULL) {
		return -EINVAL;
	}
	k_mutex_lock(&adc_lock, K_FOREVER);
	err = frame_cmd(ads_cmd_rreg(addr, 1u), NULL, 0, NULL);
	if (err == 0) {
		err = frame_cmd(ADS_CMD_NULL, NULL, 0, rx);
	}
	k_mutex_unlock(&adc_lock);
	if (err == 0) {
		*val = ads_word16(rx, 0u);
	}
	return err;
}

int ads131m08_wreg(uint8_t addr, uint16_t val)
{
	uint8_t rx[ADS_FRAME_BYTES];
	int err;

	k_mutex_lock(&adc_lock, K_FOREVER);
	err = frame_cmd(ads_cmd_wreg(addr, 1u), &val, 1u, NULL);
	if (err == 0) {
		err = frame_cmd(ADS_CMD_NULL, NULL, 0, rx);
	}
	k_mutex_unlock(&adc_lock);
	if (err != 0) {
		return err;
	}
	return (ads_word16(rx, 0u) == ads_ack_wreg(addr, 1u)) ? 0 : -EIO;
}

int ads131m08_status(uint16_t *status)
{
	uint8_t rx[ADS_FRAME_BYTES];
	int err;

	if (status == NULL) {
		return -EINVAL;
	}
	k_mutex_lock(&adc_lock, K_FOREVER);
	err = frame_cmd(ADS_CMD_NULL, NULL, 0, NULL);
	if (err == 0) {
		err = frame_cmd(ADS_CMD_NULL, NULL, 0, rx);
	}
	k_mutex_unlock(&adc_lock);
	if (err == 0) {
		*status = ads_word16(rx, 0u);
	}
	return err;
}

int ads131m08_standby(void)
{
	int err;

	k_mutex_lock(&adc_lock, K_FOREVER);
	err = frame_cmd(ADS_CMD_STANDBY, NULL, 0, NULL);
	k_mutex_unlock(&adc_lock);
	return err;
}

int ads131m08_wakeup(void)
{
	int err;

	k_mutex_lock(&adc_lock, K_FOREVER);
	err = frame_cmd(ADS_CMD_WAKEUP, NULL, 0, NULL);
	k_mutex_unlock(&adc_lock);
	return err;
}

int ads131m08_measure_drdy_period(uint32_t window_ms, uint32_t *out_period_ns,
				  uint32_t *out_edges)
{
	uint64_t t_first = 0u;
	uint64_t t_last = 0u;
	uint32_t edges = 0u;
	int err = ensure_gpios();

	if (err != 0) {
		return err;
	}
	if (window_ms == 0u) {
		return -EINVAL;
	}

	/* Erste steigende Flanke (logisch 1 = DRDY_N fallend) synchronisiert den Start */
	err = wait_drdy_edge(20);
	if (err != 0) {
		return err;
	}
	t_first = k_cycle_get_64();
	int64_t deadline = k_uptime_get() + window_ms;

	while (k_uptime_get() < deadline) {
		if (wait_drdy_edge(10) != 0) {
			break;
		}
		t_last = k_cycle_get_64();
		edges++;
	}
	if (edges < 2u || t_last <= t_first) {
		return -ETIMEDOUT;
	}
	uint64_t elapsed_ns = k_cyc_to_ns_near64(t_last - t_first);

	if (out_period_ns != NULL) {
		*out_period_ns = (uint32_t)(elapsed_ns / edges);
	}
	if (out_edges != NULL) {
		*out_edges = edges;
	}
	return 0;
}

static int wreg_and_verify(uint8_t addr, uint16_t expected)
{
	uint16_t rd = 0u;
	int err = ads131m08_wreg(addr, expected);

	if (err != 0) {
		LOG_ERR("WREG 0x%02x = 0x%04x fehlgeschlagen (%d)", addr, expected, err);
		return err;
	}
	err = ads131m08_rreg(addr, &rd);
	if (err != 0) {
		return err;
	}
	if (rd != expected) {
		LOG_ERR("Verify 0x%02x: erwartet 0x%04x, gelesen 0x%04x",
			addr, expected, rd);
		return -EIO;
	}
	return 0;
}

int ads131m08_init(const struct ads131m08_cfg *cfg, struct ads131m08_info *out_info)
{
	uint16_t clock_val = 0u;
	uint16_t gain1 = 0u;
	uint16_t gain2 = 0u;
	uint16_t cfg_val;
	uint16_t mode_no_rxcrc;
	uint16_t mode_final;
	uint32_t osr = 0u;
	uint32_t expected_ns;
	uint32_t measured_ns = 0u;
	uint16_t id = 0u;
	uint16_t st = 0u;
	int err;

	if (cfg == NULL) {
		return -EINVAL;
	}
	if (!ads_clock_for_hz(cfg->clk_hz, cfg->ch_mask, false, &clock_val, &osr)) {
		LOG_ERR("Nicht unterstützte ADC-Taktfrequenz: %u Hz", cfg->clk_hz);
		return -EINVAL;
	}
	if (!ads_gain_regs_build(cfg->gain, &gain1, &gain2)) {
		LOG_ERR("Ungültiger PGA-Gain in Konfiguration");
		return -EINVAL;
	}
	expected_ns = ads_expected_period_ns(cfg->clk_hz, osr);
	cfg_val = ads_cfg_build(cfg->global_chop);
	mode_no_rxcrc = ads_mode_build(cfg->reg_crc_en, false);
	mode_final = ads_mode_build(cfg->reg_crc_en, cfg->rx_crc_en);

	if (cfg->bus != NULL) {
		ads131m08_set_bus(cfg->bus);
	}
	active_rx_crc = false;

	err = ensure_gpios();
	if (err != 0) {
		return err;
	}
	/* 1. X1 einschalten und Anlaufzeit warten */
	err = ads131m08_clk_enable(true);
	if (err != 0) {
		return err;
	}
	/* 2. Hardware-Reset (lässt DRDY garantiert in Standard-Modus loslaufen) */
	err = ads131m08_pin_reset(&st);
	if (err != 0) {
		LOG_ERR("SYNC/RESET fehlgeschlagen (%d)", err);
		return err;
	}
	if ((st & ADS_STATUS_RESET) == 0u) {
		LOG_WRN("STATUS nach Pin-Reset ohne RESET-Bit: 0x%04x", st);
	}
	/* 3. DRDY-Periode gegen GRTC prüfen (Plan 4.3: +-1 % gegen 250 us) */
	err = ads131m08_measure_drdy_period(50u, &measured_ns, NULL);
	if (err != 0) {
		LOG_ERR("DRDY-Periodenmessung fehlgeschlagen (%d)", err);
		return err;
	}
	if (cfg->drdy_tol_permille > 0u &&
	    !ads_drdy_period_ok(measured_ns, expected_ns, cfg->drdy_tol_permille)) {
		LOG_ERR("DRDY-Periode %u ns außerhalb +- %u ‰ von %u ns",
			measured_ns, cfg->drdy_tol_permille, expected_ns);
		return -ERANGE;
	}
	/* 4. Chip-ID prüfen */
	err = ads131m08_rreg(ADS_REG_ID, &id);
	if (err != 0) {
		return err;
	}
	if (!ads_id_is_m08(id)) {
		LOG_ERR("Unerwartete ADS131M08-ID: 0x%04x (erwartet 0x28xx)", id);
		return -ENODEV;
	}
	/* 5. & 6. Register schreiben und zurücklesen (Verify) */
	err = wreg_and_verify(ADS_REG_MODE, mode_no_rxcrc);
	err = err ? err : wreg_and_verify(ADS_REG_CLOCK, clock_val);
	err = err ? err : wreg_and_verify(ADS_REG_GAIN1, gain1);
	err = err ? err : wreg_and_verify(ADS_REG_GAIN2, gain2);
	err = err ? err : wreg_and_verify(ADS_REG_CFG, cfg_val);
	if (err == 0 && cfg->write_cal_regs) {
		for (unsigned int k = 0; k < ADS_CHANNELS && err == 0; k++) {
			uint16_t msb, lsb;
			uint32_t gcal = cfg->gcal[k] ? cfg->gcal[k] : ADS_GCAL_UNITY;

			ads_cal_pack_u24((uint32_t)cfg->ocal[k], &msb, &lsb);
			err = wreg_and_verify(ADS_REG_CH_OCAL_MSB(k), msb);
			err = err ? err : wreg_and_verify(ADS_REG_CH_OCAL_LSB(k), lsb);

			ads_cal_pack_u24(gcal, &msb, &lsb);
			err = err ? err : wreg_and_verify(ADS_REG_CH_GCAL_MSB(k), msb);
			err = err ? err : wreg_and_verify(ADS_REG_CH_GCAL_LSB(k), lsb);
		}
	}
	/* RX_CRC_EN erst als letztes aktivieren, danach mit RX-CRC verifizieren */
	if (err == 0 && cfg->rx_crc_en) {
		err = ads131m08_wreg(ADS_REG_MODE, mode_final);
		if (err == 0) {
			active_rx_crc = true;
			uint16_t rd = 0u;

			err = ads131m08_rreg(ADS_REG_MODE, &rd);
			if (err == 0 && rd != mode_final) {
				LOG_ERR("Verify MODE mit RX_CRC: 0x%04x != 0x%04x",
					rd, mode_final);
				err = -EIO;
			}
		}
	}
	if (err != 0) {
		return err;
	}
	/* 7. Kurzer SYNC-Puls + 3 Einschwingrahmen verwerfen (Sinc3) */
	err = ads131m08_sync_pulse();
	if (err != 0) {
		return err;
	}
	for (int i = 0; i < 3; i++) {
		if (wait_drdy_edge(10) == 0) {
			(void)frame_cmd(ADS_CMD_NULL, NULL, 0, NULL);
		}
	}

	if (out_info != NULL) {
		out_info->id = id;
		out_info->mode_val = mode_final;
		out_info->clock_val = clock_val;
		out_info->gain1_val = gain1;
		out_info->gain2_val = gain2;
		out_info->cfg_val = cfg_val;
		out_info->expected_period_ns = expected_ns;
		out_info->measured_period_ns = measured_ns;
	}
	LOG_INF("ADS131M08 bereit: ID=0x%04x MODE=0x%04x CLOCK=0x%04x CFG=0x%04x "
		"DRDY=%u ns (Soll %u ns)",
		id, mode_final, clock_val, cfg_val, measured_ns, expected_ns);
	return 0;
}
