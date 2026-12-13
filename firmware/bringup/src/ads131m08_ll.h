/*
 * ADS131M08: Rahmen, Befehle, CRC. Ohne Zephyr-Abhängigkeit, damit der
 * Code auf native_sim testbar ist und später nach firmware/sensor/src/adc/
 * wandern kann.
 *
 * Quellen: TI SBAS950B (ADS131M08-Datenblatt).
 *   Befehle und Wortformat: Abschnitt 8.4.1.3 / 8.5.1.
 *   Registerwerte nach Reset: Abschnitt 8.6 (Registertabelle).
 *   CRC: CCITT x^16 + x^12 + x^5 + 1, Startwert 0xFFFF (Abschnitt 8.3.12).
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef ADS131M08_LL_H
#define ADS131M08_LL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ADS_WORD_BYTES   3u   /* Wortlänge 24 bit (Reset-Wert WLENGTH = 01) */
#define ADS_FRAME_WORDS 10u   /* Status/Antwort + 8 Kanäle + CRC */
#define ADS_FRAME_BYTES (ADS_WORD_BYTES * ADS_FRAME_WORDS)
#define ADS_CHANNELS     8u

/* Befehle (SBAS950B 8.4.1.3) */
#define ADS_CMD_NULL    0x0000u
#define ADS_CMD_RESET   0x0011u
#define ADS_CMD_STANDBY 0x0022u
#define ADS_CMD_WAKEUP  0x0033u
#define ADS_CMD_LOCK    0x0555u
#define ADS_CMD_UNLOCK  0x0655u

/* Antwort auf RESET [belegt, SBAS950B 8.6: "FF28h"] */
#define ADS_RESET_ACK   0xFF28u

/* Register und Reset-Werte [belegt, SBAS950B 8.6] */
#define ADS_REG_ID      0x00u /* 0x28xx, CHANCNT (Bits 11:8) = 8 */
#define ADS_REG_STATUS  0x01u /* 0x0500 */
#define ADS_REG_MODE    0x02u /* 0x0510 */
#define ADS_REG_CLOCK   0x03u /* 0xFF0E */
#define ADS_REG_GAIN1   0x04u /* 0x0000 */
#define ADS_REG_GAIN2   0x05u /* 0x0000 */
#define ADS_REG_CFG     0x06u /* 0x0600 */

#define ADS_RESET_STATUS 0x0500u
#define ADS_RESET_MODE   0x0510u
#define ADS_RESET_CLOCK  0xFF0Eu
#define ADS_RESET_GAIN1  0x0000u

/* STATUS-Bits */
#define ADS_STATUS_LOCK     (1u << 15)
#define ADS_STATUS_F_RESYNC (1u << 14)
#define ADS_STATUS_REG_MAP  (1u << 13)
#define ADS_STATUS_CRC_ERR  (1u << 12)
#define ADS_STATUS_CRC_TYPE (1u << 11)
#define ADS_STATUS_RESET    (1u << 10)
#define ADS_STATUS_DRDY_MSK 0x00FFu

/* MODE-Bits (Reset 0x0510: RESET = 1, WLENGTH = 01, TIMEOUT = 1) */
#define ADS_MODE_RESET      (1u << 10)
#define ADS_MODE_WLEN_24    (1u << 8)
#define ADS_MODE_TIMEOUT    (1u << 4)
/* Startwert für die Bring-Up: wie Reset, aber RESET-Bit gelöscht */
#define ADS_MODE_BRINGUP    (ADS_MODE_WLEN_24 | ADS_MODE_TIMEOUT) /* 0x0110 */

/*
 * CLOCK-Bits: 15:8 CH7_EN..CH0_EN, 7 XTAL_DIS, 6 EXTREF_EN, 4:2 OSR, 1:0 PWR,
 * Reset 0xFF0E [belegt, SBAS950B Registertabelle 8-12: Reset FF0Eh, oberes
 * Byte CHn_EN, OSR/PWR unten; Bitlage XTAL_DIS = 7 und EXTREF_EN = 6 zusätzlich
 * aus dem Linux-Treiber drivers/iio/adc/ti-ads131m02.c, der beide Bits nur bei
 * den 32-Pin-Varianten M06/M08 setzt]. XTAL_DIS = 1, weil CLKIN von außen kommt.
 */
#define ADS_CLOCK_CH_ALL    0xFF00u
#define ADS_CLOCK_XTAL_DIS  (1u << 7)
#define ADS_CLOCK_OSR_1024  (3u << 2)
#define ADS_CLOCK_PWR_HR    (2u << 0)
#define ADS_CLOCK_BRINGUP   (ADS_CLOCK_CH_ALL | ADS_CLOCK_XTAL_DIS | \
			     ADS_CLOCK_OSR_1024 | ADS_CLOCK_PWR_HR) /* 0xFF8E */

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

/* CRC-16/CCITT, Polynom 0x1021, MSB zuerst, ohne Spiegelung */
uint16_t ads_crc16(const uint8_t *data, size_t len, uint16_t seed);

/*
 * Rahmen aufbauen: Befehlswort, danach `n` 16-bit-Datenworte (WREG),
 * jeweils linksbündig im 24-bit-Wort; Rest mit 0 gefüllt.
 * Eingangs-CRC ist nach Reset aus (RX_CRC_EN = 0), daher kein CRC-Wort.
 */
void ads_frame_build(uint8_t frame[ADS_FRAME_BYTES], uint16_t cmd,
		     const uint16_t *data, size_t n);

/* Wort `idx` (0..9) als 24-bit-Wert */
uint32_t ads_word(const uint8_t frame[ADS_FRAME_BYTES], unsigned int idx);

/* Oberste 16 bit eines Worts: Status, Registerinhalt, Quittung */
static inline uint16_t ads_word16(const uint8_t frame[ADS_FRAME_BYTES], unsigned int idx)
{
	return (uint16_t)(ads_word(frame, idx) >> 8);
}

/* Kanalwert k (0..7), vorzeichenrichtig */
int32_t ads_channel(const uint8_t frame[ADS_FRAME_BYTES], unsigned int k);

/*
 * Ausgangs-CRC prüfen: CRC über Wort 0..8 muss den oberen 16 bit von
 * Wort 9 entsprechen [belegt, SBAS950B 8.3.12: der CRC deckt alle Worte des
 * Rahmens ab, einschließlich Füllbits].
 */
bool ads_frame_crc_ok(const uint8_t frame[ADS_FRAME_BYTES]);

/* 1 LSB in Nanovolt bei Gain 1: 1,2 V / 2^23 = 143,05 nV */
#define ADS_LSB_NV_GAIN1 143.0511474609375

#endif /* ADS131M08_LL_H */
