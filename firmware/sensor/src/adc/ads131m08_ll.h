/*
 * ADS131M08: Produktive Low-Level-Schicht (Rahmen, Befehle, Register, CRC,
 * Skalierung, Kalibrierhelfer). Ohne Zephyr-Abhängigkeit, damit der Code auf
 * native_sim testbar ist.
 *
 * Basis: firmware/bringup/src/ads131m08_ll.h (am 19.12.2026 auf Einheit 01
 * mit 0 CRC-Fehlern über > 25 000 Rahmen verifiziert).
 *
 * Quellen:
 *   TI SBAS950B (ADS131M08-Datenblatt): Befehle/Wortformat 8.4.1.3 / 8.5.1,
 *   Reset-Registerwerte 8.6, CRC-16/CCITT 8.3.12, t_REGACQ 6.7.
 *   Linux-Treiber drivers/iio/adc/ti-ads131m02.c (XTAL_DIS, EXTREF_EN,
 *   reset_ack = 0xFF28).
 *   Zephyr drivers/adc/adc_ads131m02.c (GAIN-Bitfelder, CHn-Stride 5,
 *   CFG GC_EN = Bit 8).
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_ADS131M08_LL_H
#define NILM_ADS131M08_LL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ADS_WORD_BYTES   3u   /* Wortlänge 24 bit (Reset-Wert WLENGTH = 01) */
#define ADS_FRAME_WORDS 10u   /* Status/Antwort + 8 Kanäle + CRC */
#define ADS_FRAME_BYTES (ADS_WORD_BYTES * ADS_FRAME_WORDS)
#define ADS_CHANNELS     8u

/* Befehle [belegt, SBAS950B 8.4.1.3] */
#define ADS_CMD_NULL    0x0000u
#define ADS_CMD_RESET   0x0011u
#define ADS_CMD_STANDBY 0x0022u
#define ADS_CMD_WAKEUP  0x0033u
#define ADS_CMD_LOCK    0x0555u
#define ADS_CMD_UNLOCK  0x0655u

/* Antwort auf RESET [belegt, SBAS950B 8.6: "FF28h"; gemessen Einheit 01] */
#define ADS_RESET_ACK   0xFF28u

/* Registeradressen [belegt, SBAS950B 8.6 / adc_ads131m02.c] */
#define ADS_REG_ID          0x00u /* 0x28xx, CHANCNT (Bits 11:8) = 8 */
#define ADS_REG_STATUS      0x01u /* Reset 0x0500 */
#define ADS_REG_MODE        0x02u /* Reset 0x0510 */
#define ADS_REG_CLOCK       0x03u /* Reset 0xFF0E */
#define ADS_REG_GAIN1       0x04u /* Reset 0x0000 (CH0..CH3) */
#define ADS_REG_GAIN2       0x05u /* Reset 0x0000 (CH4..CH7) */
#define ADS_REG_CFG         0x06u /* Reset 0x0600 */
#define ADS_REG_REGMAP_CRC  0x3Eu

#define ADS_REG_CH_BASE(k)      ((uint8_t)(0x09u + 5u * (k)))
#define ADS_REG_CH_CFG(k)       ((uint8_t)(ADS_REG_CH_BASE(k) + 0u))
#define ADS_REG_CH_OCAL_MSB(k)  ((uint8_t)(ADS_REG_CH_BASE(k) + 1u))
#define ADS_REG_CH_OCAL_LSB(k)  ((uint8_t)(ADS_REG_CH_BASE(k) + 2u))
#define ADS_REG_CH_GCAL_MSB(k)  ((uint8_t)(ADS_REG_CH_BASE(k) + 3u))
#define ADS_REG_CH_GCAL_LSB(k)  ((uint8_t)(ADS_REG_CH_BASE(k) + 4u))

/* Reset-Werte [belegt, SBAS950B 8.6] */
#define ADS_RESET_STATUS 0x0500u
#define ADS_RESET_MODE   0x0510u
#define ADS_RESET_CLOCK  0xFF0Eu
#define ADS_RESET_GAIN1  0x0000u
#define ADS_RESET_GAIN2  0x0000u
#define ADS_RESET_CFG    0x0600u

/* STATUS-Bits [belegt, SBAS950B 8.6] */
#define ADS_STATUS_LOCK      (1u << 15)
#define ADS_STATUS_F_RESYNC  (1u << 14)
#define ADS_STATUS_REG_MAP   (1u << 13)
#define ADS_STATUS_CRC_ERR   (1u << 12)
#define ADS_STATUS_CRC_TYPE  (1u << 11)
#define ADS_STATUS_RESET     (1u << 10)
#define ADS_STATUS_DRDY_MSK  0x00FFu
#define ADS_STATUS_FAULT_MSK (ADS_STATUS_F_RESYNC | ADS_STATUS_REG_MAP | \
			      ADS_STATUS_CRC_ERR | ADS_STATUS_RESET)

/* MODE-Bits [belegt, SBAS950B S. 53 / 8.6] */
#define ADS_MODE_REG_CRC_EN (1u << 13)
#define ADS_MODE_RX_CRC_EN  (1u << 12)
#define ADS_MODE_CRC_TYPE   (1u << 11)
#define ADS_MODE_RESET      (1u << 10)
#define ADS_MODE_WLEN_24    (1u << 8)
#define ADS_MODE_TIMEOUT    (1u << 4)
#define ADS_MODE_DRDY_HIZ   (1u << 1)
#define ADS_MODE_DRDY_FMT   (1u << 0)
/* Standardwert (wie Einheit-01-Bring-Up): 24 bit, TIMEOUT = 1, RESET = 0 */
#define ADS_MODE_DEFAULT    (ADS_MODE_WLEN_24 | ADS_MODE_TIMEOUT) /* 0x0110 */

/*
 * CLOCK-Bits: 15:8 CH7_EN..CH0_EN, 7 XTAL_DIS, 6 EXTREF_EN, 4:2 OSR, 1:0 PWR
 * [belegt, SBAS950B Registertabelle 8-12 / 8-17, Linux ti-ads131m02.c].
 * XTAL_DIS = 1, weil X1 als externer CMOS-Takt an CLKIN liegt.
 */
#define ADS_CLOCK_CH_ALL    0xFF00u
#define ADS_CLOCK_CH_EN(k)  ((uint16_t)(1u << (8u + (k))))
#define ADS_CLOCK_XTAL_DIS  (1u << 7)
#define ADS_CLOCK_EXTREF_EN (1u << 6)
#define ADS_CLOCK_OSR_256   (1u << 2)
#define ADS_CLOCK_OSR_512   (2u << 2)
#define ADS_CLOCK_OSR_1024  (3u << 2)
#define ADS_CLOCK_PWR_VLP   (0u << 0)
#define ADS_CLOCK_PWR_LP    (1u << 0)
#define ADS_CLOCK_PWR_HR    (2u << 0)
#define ADS_CLOCK_HR_8M192  (ADS_CLOCK_CH_ALL | ADS_CLOCK_XTAL_DIS | \
			     ADS_CLOCK_OSR_1024 | ADS_CLOCK_PWR_HR) /* 0xFF8E */

/* CFG-Bits [belegt, Einheit 01 gemessen 19.12.2026; adc_ads131m02.c] */
#define ADS_CFG_GC_EN       (1u << 8)
#define ADS_CFG_GLOBAL_CHOP (ADS_RESET_CFG | ADS_CFG_GC_EN) /* 0x0700 */

/* Nominal-Referenzspannung: 1 LSB in Nanovolt bei Gain 1 = 1,2 V / 2^23 */
#define ADS_LSB_NV_GAIN1    143.0511474609375

/* 24-bit-Gain-Kalibrierung: 0x800000 = Faktor 1,0 [prüfen: SBAS950B 8.6] */
#define ADS_GCAL_UNITY      0x800000u
#define ADS_U24_MAX         0xFFFFFFu

/* Zeitkonstanten aus SBAS950B 6.6 / 6.7 / 8.4.1.2 / 8.4.1.3 */
#define ADS_T_REGACQ_US_MIN 5u
#define ADS_T_REGACQ_US     10u   /* Sicherheitsmarge, wie auf Einheit 01 bewährt */

/* Dekodierter Messrahmen */
struct ads_frame_data {
	uint16_t status;
	int32_t ch[ADS_CHANNELS];
	bool crc_ok;
};

/* RREG: 101a aaaa annn nnnn, n = Anzahl - 1 */
static inline uint16_t ads_cmd_rreg(uint8_t addr, uint8_t count)
{
	return (uint16_t)(0xA000u | ((addr & 0x3Fu) << 7) | ((count - 1u) & 0x7Fu));
}

/* WREG: 011a aaaa annn nnnn */
static inline uint16_t ads_cmd_wreg(uint8_t addr, uint8_t count)
{
	return (uint16_t)(0x6000u | ((addr & 0x3Fu) << 7) | ((count - 1u) & 0x7Fu));
}

/* Quittung auf WREG: 010a aaaa ammm mmmm */
static inline uint16_t ads_ack_wreg(uint8_t addr, uint8_t count)
{
	return (uint16_t)(0x4000u | ((addr & 0x3Fu) << 7) | ((count - 1u) & 0x7Fu));
}

/* MODE-Registerwert zusammenbauen (RESET bleibt 0) */
static inline uint16_t ads_mode_build(bool reg_crc_en, bool rx_crc_en)
{
	uint16_t m = ADS_MODE_DEFAULT;

	if (reg_crc_en) {
		m |= ADS_MODE_REG_CRC_EN;
	}
	if (rx_crc_en) {
		m |= ADS_MODE_RX_CRC_EN;
	}
	return m;
}

/* CFG-Registerwert zusammenbauen (optional Global-Chop) */
static inline uint16_t ads_cfg_build(bool global_chop)
{
	return global_chop ? ADS_CFG_GLOBAL_CHOP : ADS_RESET_CFG;
}

/* Prüft, ob das ID-Wort ein ADS131M08 (0x28xx) ist */
static inline bool ads_id_is_m08(uint16_t id)
{
	return (id & 0xFF00u) == 0x2800u;
}

/* Fehlerbits im STATUS-Wort (RESET, CRC_ERR, REG_MAP, F_RESYNC) */
static inline bool ads_status_has_fault(uint16_t status)
{
	return (status & ADS_STATUS_FAULT_MSK) != 0u;
}

/*
 * Passendes CLOCK-Register für 4 kSPS und externen CMOS-Takt berechnen
 * (E1: 8,192 MHz -> HR/1024, 4,096 MHz -> LP/512, 2,048 MHz -> VLP/256).
 * XTAL_DIS wird immer gesetzt. Liefert false bei unbekanntem Takt.
 */
bool ads_clock_for_hz(uint32_t clk_hz, uint8_t ch_mask, bool ext_ref,
		      uint16_t *out_clock, uint32_t *out_osr);

/* Erwartete DRDY-Periode in ns: 2 * OSR / f_CLKIN */
uint32_t ads_expected_period_ns(uint32_t clk_hz, uint32_t osr);

/* Toleranzprüfung der gemessenen DRDY-Periode (z. B. tol_permille = 10 für ±1 %) */
bool ads_drdy_period_ok(uint32_t measured_ns, uint32_t expected_ns,
			uint32_t tol_permille);

/* PGA-Verstärkung (1, 2, 4, 8, 16, 32, 64, 128) in 3-bit-Code (0..7) umrechnen */
bool ads_gain_to_code(uint8_t gain, uint8_t *out_code);

/*
 * GAIN1/GAIN2 aus 8 Kanal-Verstärkungen bauen.
 * [belegt für Bitbreite/Stride 4: Zephyr adc_ads131m02.c GENMASK(2,0)/GENMASK(6,4);
 *  Kanalzuordnung CH0..CH3 -> GAIN1, CH4..CH7 -> GAIN2 prüfen: SBAS950B 8.6]
 */
bool ads_gain_regs_build(const uint8_t gains[ADS_CHANNELS],
			 uint16_t *out_gain1, uint16_t *out_gain2);

/* 24-bit-Wert auf MSB (Bits 23:8) und LSB (Bits 7:0 linksbündig) aufteilen [prüfen: SBAS950B 8.6] */
void ads_cal_pack_u24(uint32_t val24, uint16_t *out_msb, uint16_t *out_lsb);

/* Multiplikativen Kalibrierfaktor in 24-bit-GCAL-Wert umrechnen (1,0 -> 0x800000) */
bool ads_cal_gcal_from_float(double factor, uint32_t *out_gcal24);

/* Primärstrom je LSB in nA (bei Gain, Wandlerübersetzung, Bürde in mOhm) */
double ads_lsb_na(uint8_t pga_gain, uint32_t ct_ratio, uint32_t burden_mohm);

/* CRC-16/CCITT, Polynom 0x1021, MSB zuerst, ohne Spiegelung */
uint16_t ads_crc16(const uint8_t *data, size_t len, uint16_t seed);

/* Rahmen aufbauen ohne Eingangs-CRC (RX_CRC_EN = 0) */
void ads_frame_build(uint8_t frame[ADS_FRAME_BYTES], uint16_t cmd,
		     const uint16_t *data, size_t n);

/*
 * Rahmen aufbauen mit optionalem Eingangs-CRC (RX_CRC_EN = 1).
 * Hinweis: CRC-Wort folgt unmittelbar nach Befehl + Datenworten
 * [prüfen: SBAS950B 8.3.12 / 8.5.1.3 Position bei NULL vs. WREG].
 */
void ads_frame_build_ex(uint8_t frame[ADS_FRAME_BYTES], uint16_t cmd,
			const uint16_t *data, size_t n, bool rx_crc_en);

/* Wort `idx` (0..9) als 24-bit-Wert */
uint32_t ads_word(const uint8_t frame[ADS_FRAME_BYTES], unsigned int idx);

/* Oberste 16 bit eines Worts: Status, Registerinhalt, Quittung */
static inline uint16_t ads_word16(const uint8_t frame[ADS_FRAME_BYTES], unsigned int idx)
{
	return (uint16_t)(ads_word(frame, idx) >> 8);
}

/* Kanalwert k (0..7), vorzeichenrichtig (24-bit Zweierkomplement) */
int32_t ads_channel(const uint8_t frame[ADS_FRAME_BYTES], unsigned int k);

/* Ausgangs-CRC über Wort 0..8 prüfen gegen obere 16 bit von Wort 9 */
bool ads_frame_crc_ok(const uint8_t frame[ADS_FRAME_BYTES]);

/* Kompletten Rahmen prüfen und dekodieren */
bool ads_frame_decode(const uint8_t frame[ADS_FRAME_BYTES],
		      struct ads_frame_data *out);

#ifdef __cplusplus
}
#endif

#endif /* NILM_ADS131M08_LL_H */
