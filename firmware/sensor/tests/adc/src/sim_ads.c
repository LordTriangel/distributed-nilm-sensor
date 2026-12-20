/*
 * Simulierter ADS131M08 (siehe sim_ads.h).
 *
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <math.h>
#include <string.h>

#include "adc_raster.h"
#include "sim_ads.h"

#define SIM_PI 3.14159265358979323846

struct sim_ads sim;

static void regs_reset(void)
{
	memset(sim.regs, 0, sizeof(sim.regs));
	sim.regs[ADS_REG_MODE] = ADS_RESET_MODE;
	sim.regs[ADS_REG_CLOCK] = ADS_RESET_CLOCK;
	sim.regs[ADS_REG_CFG] = ADS_RESET_CFG;
	for (unsigned int k = 0; k < ADS_CHANNELS; k++) {
		sim.regs[ADS_REG_CH_GCAL_MSB(k)] = (uint16_t)(ADS_GCAL_UNITY >> 8);
	}
	sim.rx_crc = false;
	sim.reset_flag = true;
	sim.crc_err = false;
	sim.reg_map = false;
	sim.sample = 0;
	sim.resets++;
}

void sim_ads_init(void)
{
	memset(&sim, 0, sizeof(sim));
	sim.analog_on = true;
	sim.id = 0x2801;
	regs_reset();
	sim.resets = 0;
}

static uint16_t status(void)
{
	uint16_t st = ADS_MODE_WLEN_24; /* WLENGTH = 01 (Bits 9:8) wie im Registerdump 0x01ff */

	st |= (uint16_t)(sim.regs[ADS_REG_CLOCK] >> 8); /* DRDY der freigegebenen Kanäle */
	if (sim.reset_flag) {
		st |= ADS_STATUS_RESET;
	}
	if (sim.crc_err) {
		st |= ADS_STATUS_CRC_ERR;
	}
	if (sim.reg_map) {
		st |= ADS_STATUS_REG_MAP;
	}
	return st;
}

static int32_t channel_value(unsigned int k)
{
	bool shorted = (sim.regs[ADS_REG_CH_CFG(k)] & ADS_CHCFG_MUX_MSK) == ADS_CHCFG_MUX_SHORTED;
	bool gc = (sim.regs[ADS_REG_CFG] & ADS_CFG_GC_EN) != 0;
	double fs = ADC_F_DATA_MHZ / 1000.0;
	int32_t v = gc ? sim.gc_offset[k] : sim.offset[k];

	if (!shorted) {
		v += (int32_t)lround(sim.amp[k] * sin(2.0 * SIM_PI * 50.0 * (double)sim.sample / fs));
	}
	return v;
}

static void put_word(uint8_t *p, uint32_t w24)
{
	p[0] = (uint8_t)(w24 >> 16);
	p[1] = (uint8_t)(w24 >> 8);
	p[2] = (uint8_t)w24;
}

static void build_output(uint8_t *rx)
{
	uint16_t crc;

	put_word(&rx[0], (uint32_t)sim.resp << 8);
	for (unsigned int k = 0; k < ADS_CHANNELS; k++) {
		put_word(&rx[ADS_WORD_BYTES * (1u + k)], (uint32_t)channel_value(k) & 0xFFFFFFu);
	}
	crc = ads_crc16(rx, (ADS_FRAME_WORDS - 1u) * ADS_WORD_BYTES, 0xFFFFu);
	put_word(&rx[ADS_WORD_BYTES * (ADS_FRAME_WORDS - 1u)], (uint32_t)crc << 8);
}

static bool input_crc_ok(const uint8_t *tx, unsigned int data_words)
{
	unsigned int words = 1u + data_words;

	return ads_crc16(tx, words * ADS_WORD_BYTES, 0xFFFFu) == ads_word16(tx, words);
}

static void reg_write(uint8_t addr, uint16_t val)
{
	if (addr == ADS_REG_MODE) {
		if (!(val & ADS_MODE_RESET)) {
			sim.reset_flag = false;
		}
		/* gilt ab dem nächsten Rahmen */
		sim.rx_crc = (val & ADS_MODE_RX_CRC_EN) != 0;
	}
	if (addr != ADS_REG_ID && addr != ADS_REG_STATUS) {
		sim.regs[addr] = val;
	}
	/* Annahme wie im Plan 4.3 [prüfen]: REG_MAP meldet jede Änderung bei REG_CRC_EN */
	if (sim.regs[ADS_REG_MODE] & ADS_MODE_REG_CRC_EN) {
		sim.reg_map = true;
	}
}

static void execute(const uint8_t *tx)
{
	uint16_t cmd = ads_word16(tx, 0);
	uint8_t addr = (uint8_t)((cmd >> 7) & 0x3Fu);
	bool wreg = (cmd & 0xE000u) == 0x6000u;

	if (sim.rx_crc && !input_crc_ok(tx, wreg ? 1u : 0u)) {
		/* Befehl wird verworfen, CRC_ERR im Status */
		sim.rx_crc_errors++;
		sim.crc_err = true;
		sim.resp = status();
		return;
	}
	if (cmd == ADS_CMD_NULL) {
		sim.resp = status();
	} else if (cmd == ADS_CMD_RESET) {
		regs_reset();
		sim.standby = false;
		sim.resp = ADS_RESET_ACK;
	} else if (cmd == ADS_CMD_STANDBY || cmd == ADS_CMD_WAKEUP) {
		/* Antwort = Befehlswort [prüfen, SBAS950B Tabelle Befehle] */
		sim.standby = (cmd == ADS_CMD_STANDBY);
		sim.resp = cmd;
	} else if ((cmd & 0xE000u) == 0xA000u) {
		sim.resp = (addr == ADS_REG_STATUS) ? status()
			   : (addr == ADS_REG_ID)   ? sim.id
						    : sim.regs[addr];
		if (addr == ADS_REG_REGMAP_CRC) {
			sim.reg_map = false;
		}
	} else if (wreg) {
		reg_write(addr, ads_word16(tx, 1));
		sim.resp = ads_ack_wreg(addr, 1);
	} else {
		sim.resp = status();
	}
}

static int bus_xfer(const struct adc_bus *bus, const uint8_t *tx, uint8_t *rx, size_t len)
{
	(void)bus;
	if (len != ADS_FRAME_BYTES) {
		return -EINVAL;
	}
	if (!sim.analog_on) {
		memset(rx, 0, len); /* MISO ohne Treiber */
		return 0;
	}
	build_output(rx);
	sim.frames++;
	execute(tx);
	return 0;
}

static uint32_t period_ns(void)
{
	return sim.period_ns ? sim.period_ns : ADC_DRDY_PERIOD_NS;
}

static bool converting(void)
{
	return sim.analog_on && sim.clk_on && !sim.sync_low && !sim.standby;
}

static int bus_drdy_wait(const struct adc_bus *bus, uint32_t timeout_us)
{
	(void)bus;
	if (!converting()) {
		sim.now_us += timeout_us;
		return -EAGAIN;
	}
	sim.now_us += period_ns() / 1000u;
	sim.sample++;
	sim.edges++;
	return 0;
}

static void bus_drdy_snapshot(const struct adc_bus *bus, uint32_t *edges, uint64_t *t_us)
{
	(void)bus;
	*edges = sim.edges;
	*t_us = sim.now_us;
}

static uint64_t bus_now_us(const struct adc_bus *bus)
{
	(void)bus;
	return sim.now_us;
}

static void bus_drdy_clear(const struct adc_bus *bus)
{
	(void)bus;
}

static void bus_sync_set(const struct adc_bus *bus, bool low)
{
	(void)bus;
	if (low && !sim.sync_low) {
		sim.sync_t0_us = sim.now_us;
	} else if (!low && sim.sync_low) {
		/* > 2048 CLKIN-Perioden = Reset, sonst Synchronisation */
		if ((sim.now_us - sim.sync_t0_us) * ADC_CLKIN_HZ > 2048ull * 1000000u) {
			regs_reset();
		} else {
			sim.sample = 0;
			sim.syncs++;
		}
	}
	sim.sync_low = low;
}

static void bus_clk_en_set(const struct adc_bus *bus, bool on)
{
	(void)bus;
	sim.clk_on = on;
}

static void bus_delay_us(const struct adc_bus *bus, uint32_t us)
{
	(void)bus;
	sim.now_us += us;
	if (converting()) {
		/* der ADC wandelt weiter, während der Aufrufer wartet */
		uint64_t ns = sim.frac_ns + (uint64_t)us * 1000u;
		uint32_t k = (uint32_t)(ns / period_ns());

		sim.frac_ns = ns % period_ns();
		sim.edges += k;
		sim.sample += k;
	}
}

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

static const struct adc_bus bus_snap = {
	.xfer = bus_xfer,
	.drdy_wait = bus_drdy_wait,
	.drdy_clear = bus_drdy_clear,
	.sync_set = bus_sync_set,
	.clk_en_set = bus_clk_en_set,
	.delay_us = bus_delay_us,
	.now_us = bus_now_us,
	.drdy_snapshot = bus_drdy_snapshot,
};

const struct adc_bus *sim_ads_bus(void)
{
	return &bus;
}

const struct adc_bus *sim_ads_bus_snapshot(void)
{
	return &bus_snap;
}
