/*
 * Modul adc gegen den simulierten ADS131M08: Prüfung "ADC vorhanden",
 * Startsequenz (Plan 4.3), Eingangs-CRC, GAIN/OCAL/GCAL, Global-Chop,
 * Offset-Kurzmessung, Skalierung.
 *
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <zephyr/ztest.h>

#include "adc.h"
#include "adc_raster.h"
#include "sim_ads.h"

static struct adc_dev dev;
static struct adc_config cfg;

/**
 * @brief Vor jedem Test: Simulator im Reset-Zustand, Startwerte in cfg.
 *
 * @param[in] fixture unbenutzt
 */
static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	sim_ads_init();
	adc_init(&dev, sim_ads_bus());
	adc_config_default(&cfg);
}

ZTEST_SUITE(adc, NULL, NULL, before, NULL, NULL);

/**
 * @brief CLOCK-Register, das zur Build-Konfiguration gehört.
 *
 * @param[in] mask freigegebene Kanäle
 * @return erwarteter Registerwert
 */
static uint16_t expected_clock(uint8_t mask)
{
	return (uint16_t)((mask << 8) | ADS_CLOCK_XTAL_DIS |
			  (ads_osr_code(ADC_OSR) << ADS_CLOCK_OSR_POS) | ADC_PWR_CODE);
}

ZTEST(adc, test_probe_ok)
{
	uint16_t id = 0;

	zassert_equal(adc_probe(&dev, &id), ADC_PROBE_OK);
	zassert_equal(id, 0x2801);
	zassert_true(sim.clk_on);
	adc_clock_off(&dev);
	zassert_false(sim.clk_on);
}

ZTEST(adc, test_probe_no_drdy_is_bounded)
{
	uint16_t id = 0x1234;

	sim.analog_on = false;
	zassert_equal(adc_probe(&dev, &id), ADC_PROBE_NO_DRDY);
	/* höchstens Anlauf X1 + 3 Blockdauern, nie dauerhaft blockiert */
	zassert_true(sim.now_us <= ADC_CLK_STARTUP_US + ADC_DRDY_TIMEOUT_US);
}

ZTEST(adc, test_probe_bad_id)
{
	uint16_t id = 0x1234;

	sim.id = 0x0000;
	zassert_equal(adc_probe(&dev, &id), ADC_PROBE_BAD_ID);
	zassert_equal(id, 0x0000);
}

ZTEST(adc, test_start_default)
{
	uint8_t rx[ADS_FRAME_BYTES];

	zassert_ok(adc_start(&dev, &cfg));
	zassert_equal(sim.resets, 1, "Reset über SYNC/RESET");
	zassert_equal(dev.id, 0x2801);
	/* MODE: 24 bit, TIMEOUT, REG_CRC_EN, RESET = 0 */
	zassert_equal(sim.regs[ADS_REG_MODE], 0x2110);
	zassert_equal(sim.regs[ADS_REG_CLOCK], expected_clock(0xFF));
	zassert_equal(sim.regs[ADS_REG_CFG], ADS_RESET_CFG, "Global-Chop bleibt aus");
	zassert_false(sim.reset_flag);
	zassert_true(sim.syncs >= 1, "SYNC-Puls nach der Konfiguration");
	zassert_equal(sim.rx_crc_errors, 0);

	zassert_ok(adc_frame_read(&dev, rx));
	zassert_equal(ads_frame_check(rx, dev.ch_mask), 0);
}

#if CONFIG_NILM_ADC_CLK_HZ == 8192000
ZTEST(adc, test_start_clock_matches_bringup)
{
	/* auf Einheit 01 erprobter Wert (einheit-01-protokoll.md 3.3) */
	zassert_ok(adc_start(&dev, &cfg));
	zassert_equal(sim.regs[ADS_REG_CLOCK], ADS_CLOCK_BRINGUP);
}
#endif

ZTEST(adc, test_start_measures_drdy_period)
{
	zassert_ok(adc_start(&dev, &cfg));
	zassert_within(dev.drdy_period_ns, ADC_DRDY_PERIOD_NS, ADC_DRDY_PERIOD_NS / 1000u);
}

ZTEST(adc, test_start_drdy_period_with_snapshot)
{
	adc_init(&dev, sim_ads_bus_snapshot());
	zassert_ok(adc_start(&dev, &cfg));
	/* Flankenzähler statt Einzelwarten: Rundung der Simulation < 0,5 % */
	zassert_within(dev.drdy_period_ns, ADC_DRDY_PERIOD_NS, ADC_DRDY_PERIOD_NS / 200u);
}

/* Bestückter Oszillator passt nicht zum Build: alle Zeiten und Frequenzen wären falsch */
ZTEST(adc, test_start_wrong_oscillator)
{
	/* +0,4 % liegt innerhalb der Toleranz von 1 % */
	sim.period_ns = (ADC_DRDY_PERIOD_NS / 1000u + ADC_DRDY_PERIOD_NS / 250000u) * 1000u;
	zassert_ok(adc_start(&dev, &cfg));
	/* 2,048 statt 2,000 MHz bzw. umgekehrt: 2,4 % daneben, Messbetrieb verweigert */
	sim_ads_init();
	sim.period_ns = (uint32_t)(ADC_DRDY_PERIOD_NS * 1.024 / 1000.0) * 1000u;
	zassert_equal(adc_start(&dev, &cfg), -ERANGE);
	sim_ads_init();
	sim.period_ns = (uint32_t)(ADC_DRDY_PERIOD_NS / 1.024 / 1000.0) * 1000u;
	zassert_equal(adc_start(&dev, &cfg), -ERANGE);
}

/* Sonst meldete jeder Rahmen nach einer gewollten Änderung einen Registerfehler */
ZTEST(adc, test_regmap_flag_cleared_after_changes)
{
	uint8_t rx[ADS_FRAME_BYTES];

	zassert_ok(adc_start(&dev, &cfg));
	zassert_ok(adc_frame_read(&dev, rx));
	zassert_ok(adc_frame_read(&dev, rx));
	zassert_false(ads_frame_check(rx, dev.ch_mask) & ADS_CHK_REG_MAP);
	zassert_ok(adc_gc_set(&dev, true));
	zassert_ok(adc_gc_set(&dev, false));
	zassert_ok(adc_frame_read(&dev, rx));
	zassert_ok(adc_frame_read(&dev, rx));
	zassert_false(ads_frame_check(rx, dev.ch_mask) & ADS_CHK_REG_MAP,
		      "REGMAP_CRC nach Registeränderung neu gelesen");
}

ZTEST(adc, test_start_no_drdy)
{
	sim.analog_on = false;
	zassert_equal(adc_start(&dev, &cfg), -ENODEV);
}

ZTEST(adc, test_start_bad_id)
{
	sim.id = 0xFFFF;
	zassert_equal(adc_start(&dev, &cfg), -EIO);
}

ZTEST(adc, test_start_rx_crc)
{
	uint8_t rx[ADS_FRAME_BYTES];
	uint8_t tx[ADS_FRAME_BYTES];

	cfg.rx_crc = true;
	zassert_ok(adc_start(&dev, &cfg));
	zassert_true(sim.rx_crc);
	zassert_true(dev.rx_crc);
	zassert_equal(sim.regs[ADS_REG_MODE], 0x3110);
	zassert_equal(sim.rx_crc_errors, 0, "alle Rahmen nach MODE mit gültigem CRC");

	/* NULL-Rahmen für die Hardware-Kette trägt das CRC */
	adc_null_frame(&dev, tx);
	zassert_equal(ads_word16(tx, 1), ads_crc16(tx, 3, 0xFFFF));

	/* Gegenprobe: ohne CRC verwirft der ADC den Befehl und meldet CRC_ERR */
	dev.rx_crc = false;
	zassert_ok(adc_frame_read(&dev, rx));
	zassert_ok(adc_frame_read(&dev, rx));
	zassert_equal(sim.rx_crc_errors, 2);
	zassert_true(ads_frame_check(rx, dev.ch_mask) & ADS_CHK_RX_CRC);
}

ZTEST(adc, test_start_gain_and_cal)
{
	uint16_t v;

	cfg.gain[0] = 2;
	cfg.gain[5] = 128;
	cfg.ocal[1] = -5;
	cfg.gcal[2] = 0x7FF000;
	cfg.ch_mask = 0x3F;
	zassert_ok(adc_start(&dev, &cfg));
	zassert_equal(sim.regs[ADS_REG_GAIN1], 0x0001);
	zassert_equal(sim.regs[ADS_REG_GAIN2], 0x0070);
	zassert_equal(sim.regs[ADS_REG_CH_OCAL_MSB(1)], 0xFFFF);
	zassert_equal(sim.regs[ADS_REG_CH_OCAL_LSB(1)], 0xFB00);
	zassert_equal(sim.regs[ADS_REG_CH_GCAL_MSB(2)], 0x7FF0);
	zassert_equal(sim.regs[ADS_REG_CH_GCAL_LSB(2)], 0x0000);
	zassert_equal(sim.regs[ADS_REG_CLOCK], expected_clock(0x3F));
	zassert_ok(adc_rreg(&dev, ADS_REG_GAIN2, &v));
	zassert_equal(v, 0x0070);
}

ZTEST(adc, test_start_invalid_config)
{
	cfg.gain[3] = 3;
	zassert_equal(adc_start(&dev, &cfg), -EINVAL);
	adc_config_default(&cfg);
	cfg.ch_mask = 0;
	zassert_equal(adc_start(&dev, &cfg), -EINVAL);
}

ZTEST(adc, test_gc_set)
{
	zassert_ok(adc_start(&dev, &cfg));
	zassert_ok(adc_gc_set(&dev, true));
	zassert_equal(sim.regs[ADS_REG_CFG], 0x0700, "wie auf Einheit 01");
	zassert_ok(adc_gc_set(&dev, false));
	zassert_equal(sim.regs[ADS_REG_CFG], 0x0600);
}

ZTEST(adc, test_offset_measure)
{
	static const int32_t ofs[ADS_CHANNELS] = { 785, 1672, 908, 2255, 541, 541, 316, 5 };
	struct adc_offset res;

	for (unsigned int k = 0; k < ADS_CHANNELS; k++) {
		sim.offset[k] = ofs[k];
		sim.gc_offset[k] = ofs[k] / 16;
		sim.amp[k] = 100000; /* Sinus auf dem Eingang, darf bei MUX kurz nicht sichtbar sein */
	}
	zassert_ok(adc_start(&dev, &cfg));

	zassert_ok(adc_offset_measure(&dev, ADC_OFFSET_MUX_SHORT, ADC_N_RMS_1S / 2u, &res));
	zassert_equal(res.frames, ADC_N_RMS_1S / 2u);
	zassert_equal(res.crc_errors, 0);
	for (unsigned int k = 0; k < ADS_CHANNELS; k++) {
		zassert_within((double)res.mean[k], (double)ofs[k], 0.01);
		zassert_within((double)res.noise[k], 0.0, 0.01);
		zassert_equal(sim.regs[ADS_REG_CH_CFG(k)], ADS_RESET_CH_CFG, "MUX zurückgeschaltet");
	}

	zassert_ok(adc_offset_measure(&dev, ADC_OFFSET_GLOBAL_CHOP, ADC_N_PERIOD * 10u, &res));
	zassert_equal(sim.regs[ADS_REG_CFG], ADS_RESET_CFG, "Global-Chop wieder aus");
	for (unsigned int k = 0; k < ADS_CHANNELS; k++) {
		/* Sinus über ganze Perioden mittelt sich weg; Rest durch die Rundung des Rasters */
		zassert_within((double)res.mean[k], (double)(ofs[k] / 16), 2000.0);
		zassert_within((double)res.noise[k], 100000.0 / 1.41421356, 1000.0);
	}

	zassert_ok(adc_offset_measure(&dev, ADC_OFFSET_INPUT, ADC_N_PERIOD * 10u, &res));
	zassert_within((double)res.mean[3], (double)ofs[3], 2000.0);
}

ZTEST(adc, test_offset_measure_lost_drdy)
{
	struct adc_offset res;

	uint64_t t0;

	zassert_ok(adc_start(&dev, &cfg));
	sim.analog_on = false;
	t0 = sim.now_us;
	/* Fehler statt Hänger; Antworten ohne gültiges CRC oder fehlendes DRDY */
	zassert_true(adc_offset_measure(&dev, ADC_OFFSET_MUX_SHORT, 100, &res) < 0);
	zassert_true(sim.now_us - t0 <= 4u * ADC_DRDY_TIMEOUT_US);
}

ZTEST(adc, test_resync)
{
	uint32_t s = sim.syncs;

	zassert_ok(adc_start(&dev, &cfg));
	zassert_ok(adc_resync(&dev));
	zassert_equal(sim.syncs, s + 2);
	zassert_equal(sim.resets, 1, "kurzer SYNC-Puls ist kein Reset");
}

ZTEST(adc, test_lsb_scaling)
{
	/* 143,05 nV * 2000 / 32 Ohm = 8940,7 nA (Plan 4.3) */
	zassert_within((double)adc_lsb_na(1, 1.0f), 8940.7, 0.1);
	zassert_within((double)adc_lsb_na(2, 1.0f), 4470.35, 0.1);
	zassert_within((double)adc_lsb_na(1, 1.0f / 0.9879f), 9050.2, 0.1);
	zassert_equal(adc_lsb_na(0, 1.0f), 0.0f);
}

ZTEST(adc, test_standby_wakeup)
{
	zassert_equal(adc_start(&dev, &cfg), 0);
	zassert_equal(adc_standby(&dev), 0);
	zassert_true(sim.standby);
	/* im Standby kein DRDY */
	zassert_equal(adc_resync(&dev), -ENODEV);
	zassert_equal(adc_wakeup(&dev), 0);
	zassert_false(sim.standby);
	zassert_equal(adc_resync(&dev), 0);
}

ZTEST(adc, test_standby_with_rx_crc)
{
	cfg.rx_crc = true;
	zassert_equal(adc_start(&dev, &cfg), 0);
	zassert_equal(adc_standby(&dev), 0);
	zassert_equal(sim.rx_crc_errors, 0u);
	zassert_equal(adc_wakeup(&dev), 0);
}
