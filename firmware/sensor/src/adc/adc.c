/*
 * Modul adc: Startsequenz, Register, Offset-Kurzmessung (Softwareplan 4.3).
 * Erprobte Teile laut docs/bringup/einheit-01-protokoll.md: Reset über Pin,
 * RESET-Bit im STATUS, ID 0x2801, MODE 0x0110, CLOCK 0xFF8E, SYNC-Puls 20 us,
 * 3 Rahmen verwerfen, Global-Chop über CFG 0x0700. Ungeprüft: REG_CRC_EN,
 * RX_CRC_EN, GAIN/OCAL/GCAL-Schreiben, CHn_CFG.MUX (T-ADC-1).
 *
 * Läuft im Thread des Aufrufers, siehe adc.h.
 *
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <math.h>
#include <string.h>
#include <zephyr/sys/util.h>

#include "adc.h"
#include "adc_raster.h"

void adc_config_default(struct adc_config *cfg)
{
	memset(cfg, 0, sizeof(*cfg));
	cfg->ch_mask = 0xFF;
	for (unsigned int k = 0; k < ADS_CHANNELS; k++) {
		cfg->gain[k] = 1;
		cfg->gcal[k] = ADS_GCAL_UNITY;
	}
	cfg->reg_crc = IS_ENABLED(CONFIG_NILM_ADC_REG_CRC);
	cfg->rx_crc = false;
}

void adc_init(struct adc_dev *dev, const struct adc_bus *bus)
{
	memset(dev, 0, sizeof(*dev));
	dev->bus = bus;
}

/**
 * @brief Sende-Rahmen bauen, mit Eingangs-CRC, falls es aktiv ist.
 *
 * @param[in] dev Zustand des ADC (rx_crc)
 * @param[out] tx Sende-Rahmen
 * @param[in] cmd Befehlswort
 * @param[in] data Datenworte; NULL erlaubt, wenn n = 0
 * @param[in] n Anzahl der Datenworte
 */
static void build(const struct adc_dev *dev, uint8_t tx[ADS_FRAME_BYTES], uint16_t cmd,
		  const uint16_t *data, size_t n)
{
	if (dev->rx_crc) {
		ads_frame_build_crc(tx, cmd, data, n);
	} else {
		ads_frame_build(tx, cmd, data, n);
	}
}

void adc_null_frame(const struct adc_dev *dev, uint8_t tx[ADS_FRAME_BYTES])
{
	build(dev, tx, ADS_CMD_NULL, NULL, 0);
}

/**
 * @brief Einen Rahmen senden und gleichzeitig empfangen.
 *
 * Empfangen wird die Antwort auf den vorigen Rahmen, nicht auf diesen.
 *
 * @param[in,out] dev Zustand des ADC
 * @param[in] cmd Befehlswort
 * @param[in] data Datenworte; NULL erlaubt, wenn n = 0
 * @param[in] n Anzahl der Datenworte
 * @param[out] rx empfangener Rahmen; NULL = verwerfen
 * @return 0 oder Fehler der Busschicht
 */
static int frame(struct adc_dev *dev, uint16_t cmd, const uint16_t *data, size_t n, uint8_t *rx)
{
	uint8_t tx[ADS_FRAME_BYTES];
	uint8_t dummy[ADS_FRAME_BYTES];

	build(dev, tx, cmd, data, n);
	return dev->bus->xfer(dev->bus, tx, rx ? rx : dummy, ADS_FRAME_BYTES);
}

int adc_frame_read(struct adc_dev *dev, uint8_t rx[ADS_FRAME_BYTES])
{
	return frame(dev, ADS_CMD_NULL, NULL, 0, rx);
}

/**
 * @brief Antwort auf den vorigen Befehl holen (SBAS950B 8.5.1.7: sie kommt im nächsten Rahmen).
 *
 * @param[in,out] dev Zustand des ADC
 * @param[out] word0 erstes Wort der Antwort: Status, Registerinhalt oder Quittung
 * @return 0, -EBADMSG bei falschem CRC, sonst Fehler der Busschicht
 */
static int response(struct adc_dev *dev, uint16_t *word0)
{
	uint8_t rx[ADS_FRAME_BYTES];
	int err = frame(dev, ADS_CMD_NULL, NULL, 0, rx);

	if (err) {
		return err;
	}
	*word0 = ads_word16(rx, 0);
	return ads_frame_crc_ok(rx) ? 0 : -EBADMSG;
}

/**
 * @brief Antwort auf den vorigen Befehl holen und mit der erwarteten Quittung vergleichen.
 *
 * @param[in,out] dev Zustand des ADC
 * @param[in] want erwartete Quittung
 * @return 0, -EIO bei falscher Quittung, sonst wie response()
 */
static int expect_ack(struct adc_dev *dev, uint16_t want)
{
	uint16_t ack;
	int err = response(dev, &ack);

	if (err) {
		return err;
	}
	return ack == want ? 0 : -EIO;
}

int adc_rreg(struct adc_dev *dev, uint8_t addr, uint16_t *val)
{
	int err = frame(dev, ads_cmd_rreg(addr, 1), NULL, 0, NULL);

	return err ? err : response(dev, val);
}

int adc_wreg(struct adc_dev *dev, uint8_t addr, uint16_t val)
{
	int err = frame(dev, ads_cmd_wreg(addr, 1), &val, 1, NULL);

	return err ? err : expect_ack(dev, ads_ack_wreg(addr, 1));
}

/**
 * @brief Befehl ohne Daten senden, dessen Quittung das Befehlswort ist (STANDBY, WAKEUP).
 *
 * @param[in,out] dev Zustand des ADC
 * @param[in] cmd Befehlswort, ADS_CMD_*
 * @return wie expect_ack()
 */
static int cmd_acked(struct adc_dev *dev, uint16_t cmd)
{
	int err = frame(dev, cmd, NULL, 0, NULL);

	return err ? err : expect_ack(dev, cmd);
}

/* Übernommen aus gemini/sensor-m1-m2-adc-acq, dort ohne Prüfung der Quittung */
int adc_standby(struct adc_dev *dev)
{
	return cmd_acked(dev, ADS_CMD_STANDBY);
}

int adc_wakeup(struct adc_dev *dev)
{
	return cmd_acked(dev, ADS_CMD_WAKEUP);
}

/**
 * @brief STATUS-Register lesen; es ist die Antwort auf den NULL-Befehl (SBAS950B 8.6).
 *
 * @param[in,out] dev Zustand des ADC
 * @param[out] st Statuswort, Bits ADS_STATUS_*
 * @return wie response()
 */
static int status_read(struct adc_dev *dev, uint16_t *st)
{
	int err = frame(dev, ADS_CMD_NULL, NULL, 0, NULL);

	return err ? err : response(dev, st);
}

/**
 * @brief Register lesen und mit dem Sollwert vergleichen.
 *
 * @param[in,out] dev Zustand des ADC
 * @param[in] addr Registeradresse, ADS_REG_*
 * @param[in] want erwarteter Inhalt
 * @return 0, -EIO bei anderem Inhalt, sonst wie adc_rreg()
 */
static int reg_expect(struct adc_dev *dev, uint8_t addr, uint16_t want)
{
	uint16_t back;
	int err = adc_rreg(dev, addr, &back);

	if (err) {
		return err;
	}
	return back == want ? 0 : -EIO;
}

/**
 * @brief Register schreiben und zur Kontrolle zurücklesen.
 *
 * @param[in,out] dev Zustand des ADC
 * @param[in] addr Registeradresse, ADS_REG_*
 * @param[in] val neuer Inhalt
 * @return 0, -EIO, wenn etwas anderes darin steht, sonst wie adc_wreg()
 */
static int wreg_verify(struct adc_dev *dev, uint8_t addr, uint16_t val)
{
	int err = adc_wreg(dev, addr, val);

	return err ? err : reg_expect(dev, addr, val);
}

/**
 * @brief Auf die nächste DRDY-Flanke warten, höchstens ADC_DRDY_TIMEOUT_US.
 *
 * @param[in,out] dev Zustand des ADC
 * @return 0 oder -ENODEV: kein DRDY, der Analogteil gilt als aus
 */
static int drdy_wait(struct adc_dev *dev)
{
	return dev->bus->drdy_wait(dev->bus, ADC_DRDY_TIMEOUT_US) ? -ENODEV : 0;
}

enum adc_probe_result adc_probe(struct adc_dev *dev, uint16_t *id)
{
	const struct adc_bus *bus = dev->bus;
	uint16_t v = 0;
	int err;

	bus->clk_en_set(bus, true);
	bus->delay_us(bus, ADC_CLK_STARTUP_US);
	bus->drdy_clear(bus);
	if (drdy_wait(dev)) {
		return ADC_PROBE_NO_DRDY;
	}
	err = adc_rreg(dev, ADS_REG_ID, &v);
	if (id) {
		*id = v;
	}
	if (err == -EBADMSG || (!err && !ads_id_valid(v))) {
		return ADC_PROBE_BAD_ID;
	}
	return err ? ADC_PROBE_BUS_ERR : ADC_PROBE_OK;
}

void adc_clock_off(struct adc_dev *dev)
{
	dev->bus->clk_en_set(dev->bus, false);
}

int adc_resync(struct adc_dev *dev)
{
	const struct adc_bus *bus = dev->bus;
	uint8_t rx[ADS_FRAME_BYTES];

	bus->sync_set(bus, true);
	bus->delay_us(bus, ADC_SYNC_PULSE_US);
	bus->sync_set(bus, false);
	bus->drdy_clear(bus);
	for (unsigned int i = 0; i < ADC_SETTLE_FRAMES; i++) {
		int err = drdy_wait(dev);

		err = err ? err : adc_frame_read(dev, rx);
		if (err) {
			return err;
		}
	}
	return 0;
}

/**
 * @brief Konfiguration prüfen und die Verstärkungen in Registerkodes umrechnen.
 *
 * @param[in] cfg zu prüfende Konfiguration
 * @param[out] code Verstärkungskode je Kanal für ads_gain_regs()
 * @return 0 oder -EINVAL
 */
static int config_check(const struct adc_config *cfg, uint8_t code[ADS_CHANNELS])
{
	if (cfg->ch_mask == 0) {
		return -EINVAL;
	}
	for (unsigned int k = 0; k < ADS_CHANNELS; k++) {
		int c = ads_gain_code(cfg->gain[k]);

		if (c < 0 || cfg->ocal[k] < -(INT32_C(1) << 23) ||
		    cfg->ocal[k] >= (INT32_C(1) << 23) || cfg->gcal[k] > 0xFFFFFFu) {
			return -EINVAL;
		}
		code[k] = (uint8_t)c;
	}
	return 0;
}

/**
 * @brief 24-bit-Kalibrierwert in zwei Register schreiben, mit Rücklesen.
 *
 * @param[in,out] dev Zustand des ADC
 * @param[in] msb_addr Adresse des MSB-Registers; das LSB-Register folgt direkt
 * @param[in] v24 Kalibrierwert, untere 24 Bit
 * @return wie wreg_verify()
 */
static int cal_write(struct adc_dev *dev, uint8_t msb_addr, uint32_t v24)
{
	uint16_t msb, lsb;
	int err;

	ads_cal24_split(v24 & 0xFFFFFFu, &msb, &lsb);
	err = wreg_verify(dev, msb_addr, msb);
	return err ? err : wreg_verify(dev, (uint8_t)(msb_addr + 1u), lsb);
}

/**
 * @brief Startschritt 2: Reset über SYNC/RESET, danach muss das RESET-Bit stehen.
 *
 * @param[in,out] dev Zustand des ADC
 * @return 0, -ENODEV ohne DRDY, -EIO ohne RESET-Bit, sonst wie response()
 */
static int pin_reset(struct adc_dev *dev)
{
	const struct adc_bus *bus = dev->bus;
	uint16_t st;
	int err;

	dev->rx_crc = false; /* nach Reset ist RX_CRC_EN = 0 */
	bus->sync_set(bus, true);
	bus->delay_us(bus, ADC_RESET_LOW_US);
	bus->sync_set(bus, false);
	bus->delay_us(bus, 10); /* t_REGACQ >= 5 us (SBAS950B 6.7) */
	bus->drdy_clear(bus);
	err = drdy_wait(dev);
	err = err ? err : status_read(dev, &st);
	if (!err && !(st & ADS_STATUS_RESET)) {
		err = -EIO;
	}
	return err;
}

/**
 * @brief Startschritt 4: MODE schreiben und zurücklesen.
 *
 * Mit RX_CRC_EN verlangt der ADC das Eingangs-CRC ab dem Rahmen nach dem WREG [prüfen, SBAS950B
 * 8.5.1.10]; die Quittung wird deshalb schon mit CRC abgeholt.
 *
 * @param[in,out] dev Zustand des ADC
 * @param[in] cfg Konfiguration (reg_crc, rx_crc)
 * @return wie wreg_verify()
 */
static int mode_write(struct adc_dev *dev, const struct adc_config *cfg)
{
	uint16_t mode = ADS_MODE_WLEN_24 | ADS_MODE_TIMEOUT;
	int err;

	if (cfg->reg_crc) {
		mode |= ADS_MODE_REG_CRC_EN;
	}
	if (cfg->rx_crc) {
		mode |= ADS_MODE_RX_CRC_EN;
	}
	err = frame(dev, ads_cmd_wreg(ADS_REG_MODE, 1), &mode, 1, NULL);
	if (err) {
		return err;
	}
	dev->rx_crc = cfg->rx_crc;
	dev->mode = mode;
	err = expect_ack(dev, ads_ack_wreg(ADS_REG_MODE, 1));
	return err ? err : reg_expect(dev, ADS_REG_MODE, mode);
}

int adc_regmap_refresh(struct adc_dev *dev)
{
	return dev->reg_crc ? adc_rreg(dev, ADS_REG_REGMAP_CRC, &dev->regmap_crc) : 0;
}

int adc_drdy_period_measure(struct adc_dev *dev, uint32_t n_frames, uint32_t *period_ns)
{
	const struct adc_bus *bus = dev->bus;
	uint32_t e0 = 0, e1 = 0;
	uint64_t t0, t1;

	if (bus->now_us == NULL) {
		return -ENOTSUP;
	}
	if (n_frames == 0u) {
		return -EINVAL;
	}
	bus->drdy_clear(bus);
	if (drdy_wait(dev)) {
		return -ENODEV;
	}
	if (bus->drdy_snapshot != NULL) {
		/* Flanken zählt der Interrupt; dazwischen darf der Thread schlafen */
		bus->drdy_snapshot(bus, &e0, &t0);
		bus->delay_us(bus, (uint32_t)(((uint64_t)n_frames * ADC_DRDY_PERIOD_NS) / 1000u));
		bus->drdy_clear(bus);
		if (drdy_wait(dev)) {
			return -ENODEV;
		}
		bus->drdy_snapshot(bus, &e1, &t1);
		n_frames = e1 - e0;
	} else {
		t0 = bus->now_us(bus);
		for (uint32_t i = 0; i < n_frames; i++) {
			if (drdy_wait(dev)) {
				return -ENODEV;
			}
		}
		t1 = bus->now_us(bus);
	}
	if (n_frames == 0u || t1 <= t0) {
		return -EIO;
	}
	*period_ns = (uint32_t)(((t1 - t0) * 1000u + n_frames / 2u) / n_frames);
	return 0;
}

/**
 * @brief Datenrate prüfen (Plan 4.3): DRDY-Periode höchstens ADC_DRDY_TOL_PPM neben 2 * OSR /
 *     f_CLKIN.
 *
 * Legt die gemessene Periode in dev->drdy_period_ns ab.
 *
 * @param[in,out] dev Zustand des ADC
 * @return 0 (auch ohne Zeitquelle), -ERANGE bei falscher Datenrate, sonst wie
 *     adc_drdy_period_measure()
 */
static int drdy_period_check(struct adc_dev *dev)
{
	uint32_t p = 0;
	int err = adc_drdy_period_measure(dev, ADC_DRDY_CHECK_FRAMES, &p);
	uint64_t dev_ppm;

	if (err == -ENOTSUP) {
		return 0;
	}
	if (err) {
		return err;
	}
	dev->drdy_period_ns = p;
	dev_ppm = (p > ADC_DRDY_PERIOD_NS) ? p - ADC_DRDY_PERIOD_NS : ADC_DRDY_PERIOD_NS - p;
	dev_ppm = dev_ppm * 1000000u / ADC_DRDY_PERIOD_NS;
	return (dev_ppm > ADC_DRDY_TOL_PPM) ? -ERANGE : 0;
}

int adc_start(struct adc_dev *dev, const struct adc_config *cfg)
{
	const struct adc_bus *bus = dev->bus;
	uint8_t code[ADS_CHANNELS];
	uint16_t gain1, gain2;
	int err = config_check(cfg, code);

	if (err) {
		return err;
	}
	dev->reg_crc = false;
	dev->drdy_period_ns = 0;
	/* Schritt 1: X1 an */
	bus->clk_en_set(bus, true);
	bus->delay_us(bus, ADC_CLK_STARTUP_US);

	err = pin_reset(dev);
	/* Schritt 3: ID */
	err = err ? err : adc_rreg(dev, ADS_REG_ID, &dev->id);
	if (!err && !ads_id_valid(dev->id)) {
		err = -EIO;
	}
	err = err ? err : mode_write(dev, cfg);

	/* Schritt 5: CLOCK, GAIN, OCAL/GCAL; CFG bleibt auf dem Reset-Wert (Global-Chop aus) */
	dev->clock = (uint16_t)(((uint16_t)cfg->ch_mask << 8) | ADS_CLOCK_XTAL_DIS |
				((uint16_t)ads_osr_code(ADC_OSR) << ADS_CLOCK_OSR_POS) |
				ADC_PWR_CODE);
	ads_gain_regs(code, &gain1, &gain2);
	/* Schritt 6: jedes geschriebene Register wird zurückgelesen (wreg_verify) */
	err = err ? err : wreg_verify(dev, ADS_REG_CLOCK, dev->clock);
	err = err ? err : wreg_verify(dev, ADS_REG_GAIN1, gain1);
	err = err ? err : wreg_verify(dev, ADS_REG_GAIN2, gain2);
	for (unsigned int k = 0; k < ADS_CHANNELS && !err; k++) {
		if (cfg->ocal[k] != 0) {
			err = cal_write(dev, ADS_REG_CH_OCAL_MSB(k), (uint32_t)cfg->ocal[k]);
		}
		if (!err && cfg->gcal[k] != ADS_GCAL_UNITY) {
			err = cal_write(dev, ADS_REG_CH_GCAL_MSB(k), cfg->gcal[k]);
		}
	}
	err = err ? err : reg_expect(dev, ADS_REG_CFG, ADS_RESET_CFG);
	/*
	 * Mit REG_CRC_EN: REGMAP_CRC einmal lesen. Danach meldet STATUS.REG_MAP
	 * jede Änderung der Registerinhalte [prüfen, SBAS950B 8.3.12]; ads_frame_check()
	 * wertet das Bit je Rahmen aus.
	 */
	dev->reg_crc = cfg->reg_crc;
	err = err ? err : adc_regmap_refresh(dev);
	if (err) {
		return err;
	}
	dev->ch_mask = cfg->ch_mask;
	memcpy(dev->gain, cfg->gain, sizeof(dev->gain));
	/* Datenrate gegen die Build-Konfiguration (falscher Oszillator bestückt?) */
	err = drdy_period_check(dev);
	/* Schritt 7: SYNC-Puls, Rahmen verwerfen */
	return err ? err : adc_resync(dev);
}

int adc_gc_set(struct adc_dev *dev, bool on)
{
	uint16_t v;
	int err = adc_rreg(dev, ADS_REG_CFG, &v);

	if (err) {
		return err;
	}
	v = on ? (uint16_t)(v | ADS_CFG_GC_EN) : (uint16_t)(v & ~ADS_CFG_GC_EN);
	err = wreg_verify(dev, ADS_REG_CFG, v);
	err = err ? err : adc_regmap_refresh(dev);
	return err ? err : adc_resync(dev);
}

/**
 * @brief Rahmen lesen und Mittelwert und Standardabweichung je Kanal bilden.
 *
 * @param[in,out] dev Zustand des ADC
 * @param[in] n_frames Anzahl der Rahmen; solche mit falschem CRC zählen nur als Fehler
 * @param[in,out] res Ergebnis; muss vorher genullt sein
 * @return 0, -EIO ohne gültigen Rahmen, sonst wie adc_resync()
 */
static int collect(struct adc_dev *dev, uint32_t n_frames, struct adc_offset *res)
{
	int64_t sum[ADS_CHANNELS] = { 0 };
	double sq[ADS_CHANNELS] = { 0 };
	uint8_t rx[ADS_FRAME_BYTES];

	dev->bus->drdy_clear(dev->bus);
	for (uint32_t i = 0; i < n_frames; i++) {
		int err = drdy_wait(dev);

		err = err ? err : adc_frame_read(dev, rx);
		if (err) {
			return err;
		}
		if (!ads_frame_crc_ok(rx)) {
			res->crc_errors++;
			continue;
		}
		for (unsigned int k = 0; k < ADS_CHANNELS; k++) {
			int32_t x = ads_channel(rx, k);

			sum[k] += x;
			sq[k] += (double)x * x;
		}
		res->frames++;
	}
	for (unsigned int k = 0; k < ADS_CHANNELS && res->frames > 0; k++) {
		double mean = (double)sum[k] / res->frames;
		double var = sq[k] / res->frames - mean * mean;

		res->mean[k] = (float)mean;
		res->noise[k] = var > 0.0 ? (float)sqrt(var) : 0.0f;
	}
	return res->frames > 0 ? 0 : -EIO;
}

/**
 * @brief Eingänge aller freigegebenen Kanäle kurzschließen oder zurückschalten, mit Resync.
 *
 * @param[in,out] dev Zustand des ADC
 * @param[in] saved ursprünglicher Inhalt von CHn_CFG je Kanal
 * @param[in] shorted true = intern kurzschließen, false = saved zurückschreiben
 * @return 0 oder ein negativer Fehler
 */
static int mux_set(struct adc_dev *dev, const uint16_t saved[ADS_CHANNELS], bool shorted)
{
	int err = 0;

	for (unsigned int k = 0; k < ADS_CHANNELS && !err; k++) {
		uint16_t v = saved[k];

		if (!(dev->ch_mask & (1u << k))) {
			continue;
		}
		if (shorted) {
			v = (uint16_t)((v & ~ADS_CHCFG_MUX_MSK) | ADS_CHCFG_MUX_SHORTED);
		}
		err = wreg_verify(dev, ADS_REG_CH_CFG(k), v);
	}
	err = err ? err : adc_regmap_refresh(dev);
	return err ? err : adc_resync(dev);
}

int adc_offset_measure(struct adc_dev *dev, enum adc_offset_mode mode, uint32_t n_frames,
		       struct adc_offset *res)
{
	uint16_t saved[ADS_CHANNELS] = { 0 };
	int err = 0, err2;

	memset(res, 0, sizeof(*res));
	if (n_frames == 0) {
		return -EINVAL;
	}
	switch (mode) {
	case ADC_OFFSET_MUX_SHORT:
		for (unsigned int k = 0; k < ADS_CHANNELS && !err; k++) {
			if (dev->ch_mask & (1u << k)) {
				err = adc_rreg(dev, ADS_REG_CH_CFG(k), &saved[k]);
			}
		}
		err = err ? err : mux_set(dev, saved, true);
		err = err ? err : collect(dev, n_frames, res);
		/* Eingänge in jedem Fall zurückschalten */
		err2 = mux_set(dev, saved, false);
		return err ? err : err2;
	case ADC_OFFSET_GLOBAL_CHOP:
		err = adc_gc_set(dev, true);
		err = err ? err : collect(dev, n_frames, res);
		err2 = adc_gc_set(dev, false);
		return err ? err : err2;
	case ADC_OFFSET_INPUT:
		err = adc_resync(dev);
		return err ? err : collect(dev, n_frames, res);
	default:
		return -EINVAL;
	}
}

float adc_lsb_na(uint8_t gain, float cal_gain)
{
	/* nV je LSB * Übersetzung / Bürde: 143,05 nV * 2000 / 32 Ohm = 8941 nA [Rechnung] */
	const double nominal = ADS_LSB_NV_GAIN1 * CONFIG_NILM_CT_RATIO * 1000.0 /
			       CONFIG_NILM_BURDEN_MOHM;

	return gain ? (float)(nominal / gain) * cal_gain : 0.0f;
}
