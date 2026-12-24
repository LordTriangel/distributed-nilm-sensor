/*
 * ADS131M08: Rahmen, Befehle, CRC, Registerfelder. Ohne Zephyr-Abhängigkeit,
 * damit der Code auf native_sim testbar ist. Gemeinsame Quelle für
 * firmware/bringup, firmware/sensor (Modul adc) und firmware/acqtest.
 *
 * Quellen: TI SBAS950B (ADS131M08-Datenblatt).
 *   Befehle und Wortformat: Abschnitt 8.4.1.3 / 8.5.1.
 *   Registerwerte nach Reset: Abschnitt 8.6 (Registertabelle).
 *   CRC: CCITT x^16 + x^12 + x^5 + 1, Startwert 0xFFFF (Abschnitt 8.3.12).
 * Auf Einheit 01 erprobt (docs/bringup/einheit-01-protokoll.md): Befehle,
 * Rahmen, Ausgangs-CRC, RESET-Antwort, ID 0x2801, MODE 0x0110, CLOCK 0xFF8E,
 * CFG 0x0600/0x0700, Reset-Wert CH0_CFG 0x0000.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef ADS131M08_LL_H
#define ADS131M08_LL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ADS_WORD_BYTES   3u /**< Wortlänge 24 bit (Reset-Wert WLENGTH = 01) */
#define ADS_FRAME_WORDS 10u /**< Status/Antwort + 8 Kanäle + CRC */
#define ADS_FRAME_BYTES (ADS_WORD_BYTES * ADS_FRAME_WORDS) /**< Länge eines Rahmens, 30 Byte */
#define ADS_CHANNELS     8u /**< Messkanäle, gezählt ab 0 */

/* Befehle (SBAS950B 8.4.1.3) */
#define ADS_CMD_NULL    0x0000u /**< nichts tun; Antwort ist das Statuswort */
#define ADS_CMD_RESET   0x0011u /**< Neustart, Antwort ADS_RESET_ACK */
#define ADS_CMD_STANDBY 0x0022u /**< Wandlung anhalten, Strom sparen */
#define ADS_CMD_WAKEUP  0x0033u /**< STANDBY verlassen */
#define ADS_CMD_LOCK    0x0555u /**< Register gegen Schreiben sperren */
#define ADS_CMD_UNLOCK  0x0655u /**< Sperre aufheben */

/** Antwort auf RESET [belegt, SBAS950B 8.6: "FF28h"; Einheit 01: 0xFF28] */
#define ADS_RESET_ACK   0xFF28u

/* Register und Reset-Werte [belegt, SBAS950B 8.6] */
#define ADS_REG_ID      0x00u /**< 0x28xx, CHANCNT (Bits 11:8) = 8 */
#define ADS_REG_STATUS  0x01u /**< 0x0500 */
#define ADS_REG_MODE    0x02u /**< 0x0510 */
#define ADS_REG_CLOCK   0x03u /**< 0xFF0E */
#define ADS_REG_GAIN1   0x04u /**< 0x0000, PGA CH0..CH3 */
#define ADS_REG_GAIN2   0x05u /**< 0x0000, PGA CH4..CH7 */
#define ADS_REG_CFG     0x06u /**< 0x0600 */

/*
 * Je Kanal fünf Register ab 0x09: CHn_CFG, OCAL_MSB, OCAL_LSB, GCAL_MSB,
 * GCAL_LSB [belegt für CH0/CH1: Zephyr drivers/adc/adc_ads131m02.c
 * (0x09..0x12); für CH2..CH7 gleiche Schrittweite laut Plan 4.3, prüfen
 * gegen SBAS950B 8.6]. REGMAP_CRC = 0x3E [belegt, ebd.].
 */
#define ADS_REG_CH_BASE        0x09u
#define ADS_REG_CH_STRIDE      5u
#define ADS_REG_CH_CFG(n)      ((uint8_t)(ADS_REG_CH_BASE + ADS_REG_CH_STRIDE * (n)))
#define ADS_REG_CH_OCAL_MSB(n) ((uint8_t)(ADS_REG_CH_CFG(n) + 1u))
#define ADS_REG_CH_OCAL_LSB(n) ((uint8_t)(ADS_REG_CH_CFG(n) + 2u))
#define ADS_REG_CH_GCAL_MSB(n) ((uint8_t)(ADS_REG_CH_CFG(n) + 3u))
#define ADS_REG_CH_GCAL_LSB(n) ((uint8_t)(ADS_REG_CH_CFG(n) + 4u))
#define ADS_REG_REGMAP_CRC     0x3Eu

#define ADS_RESET_STATUS 0x0500u
#define ADS_RESET_MODE   0x0510u
#define ADS_RESET_CLOCK  0xFF0Eu
#define ADS_RESET_GAIN1  0x0000u
#define ADS_RESET_CFG    0x0600u /**< [belegt, Registerdump Einheit 01] */
#define ADS_RESET_CH_CFG 0x0000u /**< [belegt, Registerdump Einheit 01, reg 0x09] */

/* STATUS-Bits; stehen auch in Wort 0 jedes Rahmens, ausgewertet von ads_frame_check() */
#define ADS_STATUS_LOCK     (1u << 15) /**< Register gesperrt */
#define ADS_STATUS_F_RESYNC (1u << 14) /**< Wandlung wurde neu synchronisiert */
#define ADS_STATUS_REG_MAP  (1u << 13) /**< Registerinhalt geändert */
#define ADS_STATUS_CRC_ERR  (1u << 12) /**< Eingangs-CRC war falsch */
#define ADS_STATUS_CRC_TYPE (1u << 11)
#define ADS_STATUS_RESET    (1u << 10) /**< ADC hat neu gestartet */
#define ADS_STATUS_DRDY_MSK 0x00FFu    /**< je Kanal ein Bit: neuer Wert liegt vor */

/*
 * MODE-Bits (Reset 0x0510: RESET = 1, WLENGTH = 01, TIMEOUT = 1).
 * Bitlage REG_CRC_EN 13, RX_CRC_EN 12, CRC_TYPE 11, RESET 10, WLENGTH 9:8,
 * TIMEOUT 4, DRDY_SEL 3:2, DRDY_HiZ 1, DRDY_FMT 0 [belegt laut Plan 4.3:
 * am 30.11.2026 gegen SBAS950B S. 53 geprüft]. Erprobt ist nur 0x0110.
 */
#define ADS_MODE_REG_CRC_EN (1u << 13) /**< CRC über die Register einschalten */
#define ADS_MODE_RX_CRC_EN  (1u << 12) /**< Eingangs-CRC verlangen */
#define ADS_MODE_CRC_TYPE   (1u << 11) /**< 0 = CCITT (bleibt 0) */
#define ADS_MODE_RESET      (1u << 10) /**< 0 schreiben löscht die Reset-Anzeige */
#define ADS_MODE_WLEN_24    (1u << 8)  /**< Wortlänge 24 bit */
#define ADS_MODE_TIMEOUT    (1u << 4)  /**< SPI-Zeitüberwachung des ADC */
/** Startwert der Bring-Up: wie Reset, aber RESET-Bit gelöscht [belegt, Einheit 01] */
#define ADS_MODE_BRINGUP    (ADS_MODE_WLEN_24 | ADS_MODE_TIMEOUT) /**< 0x0110 */

/*
 * CLOCK-Bits: 15:8 CH7_EN..CH0_EN, 7 XTAL_DIS, 6 EXTREF_EN, 4:2 OSR, 1:0 PWR,
 * Reset 0xFF0E [belegt, SBAS950B Registertabelle 8-12: Reset FF0Eh, oberes
 * Byte CHn_EN, OSR/PWR unten; Bitlage XTAL_DIS = 7 und EXTREF_EN = 6 zusätzlich
 * aus dem Linux-Treiber drivers/iio/adc/ti-ads131m02.c, der beide Bits nur bei
 * den 32-Pin-Varianten M06/M08 setzt]. XTAL_DIS = 1, weil CLKIN von außen kommt.
 * OSR-Kodierung 000 = 128 ... 111 = 16384, PWR 00 = VLP, 01 = LP, 1x = HR
 * [belegt, Zephyr drivers/adc/adc_ads131m02.c: OSR_256 = 1 << 2 ...
 * OSR_16384 = 7 << 2, PWR_LP = 1, PWR_HR = 3; HR = 2 erprobt auf Einheit 01].
 */
#define ADS_CLOCK_CH_ALL    0xFF00u
#define ADS_CLOCK_XTAL_DIS  (1u << 7)
#define ADS_CLOCK_OSR_POS   2u
#define ADS_CLOCK_OSR_MSK   (7u << ADS_CLOCK_OSR_POS)
#define ADS_CLOCK_OSR_1024  (3u << ADS_CLOCK_OSR_POS)
#define ADS_CLOCK_PWR_MSK   3u
#define ADS_CLOCK_PWR_VLP   0u
#define ADS_CLOCK_PWR_LP    1u
#define ADS_CLOCK_PWR_HR    2u
#define ADS_CLOCK_BRINGUP   (ADS_CLOCK_CH_ALL | ADS_CLOCK_XTAL_DIS | \
			     ADS_CLOCK_OSR_1024 | ADS_CLOCK_PWR_HR) /**< 0xFF8E */

/*
 * GAIN1/GAIN2: je Kanal 3 bit im Abstand 4, PGAGAIN0 = Bits 2:0, PGAGAIN1 =
 * Bits 6:4 [belegt für CH0/CH1: Zephyr adc_ads131m02.c GAIN0_MASK/GAIN1_MASK];
 * PGAGAIN2 = 10:8, PGAGAIN3 = 14:12, GAIN2 für CH4..CH7 [prüfen, SBAS950B
 * 8.6]. Kode 0..7 = Gain 1, 2, 4 ... 128 [belegt, ebd. ADS131M02_GAIN_1..128].
 */
/** Bitlage des Gain-Felds von Kanal ch in GAIN1 (CH0 bis CH3) oder GAIN2 (CH4 bis CH7) */
#define ADS_GAIN_FIELD_POS(ch) (4u * ((ch) % 4u))

/* CFG: Bit 8 GC_EN [belegt, Einheit 01: 0x0700 = GC_EN], 12:9 GC_DLY [belegt,
 * Zephyr adc_ads131m02.c GC_DELAY_MASK]. Current-Detect bleibt aus.
 */
#define ADS_CFG_GC_EN       (1u << 8)

/*
 * CHn_CFG: PHASE 15:6, DCBLK_DIS 2, MUX 1:0 mit 00 = AINnP/AINnN,
 * 01 = Eingänge intern kurzgeschlossen, 10 = positives, 11 = negatives
 * DC-Testsignal [prüfen: Kodierung und Wirkung gegen SBAS950B 8.6, Test
 * T-ADC-1; in keiner geprüften Quelle der Repositories belegt].
 */
#define ADS_CHCFG_MUX_MSK      3u
#define ADS_CHCFG_MUX_NORMAL   0u
#define ADS_CHCFG_MUX_SHORTED  1u

/*
 * OCAL/GCAL: 24-bit-Wert, obere 16 bit in *_MSB, untere 8 bit in den Bits
 * 15:8 von *_LSB; OCAL vorzeichenbehaftet, GCAL vorzeichenlos mit
 * 0x800000 = Faktor 1 [prüfen, SBAS950B 8.6; Reset GCAL_MSB = 0x8000 passt].
 */
#define ADS_GCAL_UNITY 0x800000u /**< GCAL für Faktor 1 */

/**
 * @brief Befehlswort RREG (Register lesen) bilden: 101a aaaa annn nnnn.
 *
 * @param[in] addr erste Registeradresse, ADS_REG_*
 * @param[in] count Anzahl der Register ab addr, mindestens 1
 * @return Befehlswort für ads_frame_build()
 */
static inline uint16_t ads_cmd_rreg(uint8_t addr, uint8_t count)
{
	return (uint16_t)(0xA000u | ((addr & 0x3Fu) << 7) | ((count - 1u) & 0x7Fu));
}

/**
 * @brief Befehlswort WREG (Register schreiben) bilden: 011a aaaa annn nnnn.
 *
 * @param[in] addr erste Registeradresse, ADS_REG_*
 * @param[in] count Anzahl der Register ab addr, mindestens 1
 * @return Befehlswort für ads_frame_build()
 */
static inline uint16_t ads_cmd_wreg(uint8_t addr, uint8_t count)
{
	return (uint16_t)(0x6000u | ((addr & 0x3Fu) << 7) | ((count - 1u) & 0x7Fu));
}

/**
 * @brief Quittung, die der ADC auf ein WREG zurückgibt: 010a aaaa ammm mmmm.
 *
 * @param[in] addr erste Registeradresse des WREG
 * @param[in] count Anzahl der geschriebenen Register
 * @return erwartetes Antwortwort im nächsten Rahmen
 */
static inline uint16_t ads_ack_wreg(uint8_t addr, uint8_t count)
{
	return (uint16_t)(0x4000u | ((addr & 0x3Fu) << 7) | ((count - 1u) & 0x7Fu));
}

/**
 * @brief Prüfen, ob ein ID-Register zu einem ADS131M08 gehört.
 *
 * Gültig ist 0x28xx (Bits 15:12 = 0010, CHANCNT = 8) [belegt, Einheit 01: 0x2801].
 *
 * @param[in] id gelesener Inhalt von ADS_REG_ID
 * @return true, wenn die ID passt
 */
static inline bool ads_id_valid(uint16_t id)
{
	return (id & 0xFF00u) == 0x2800u;
}

/**
 * @brief CRC-16/CCITT rechnen: Polynom 0x1021, MSB zuerst, ohne Spiegelung.
 *
 * @param[in] data Bytes, über die gerechnet wird
 * @param[in] len Anzahl der Bytes
 * @param[in] seed Startwert (ADS131M08: 0xFFFF) oder Ergebnis des vorigen Teilstücks
 * @return Prüfsumme
 */
uint16_t ads_crc16(const uint8_t *data, size_t len, uint16_t seed);

/**
 * @brief Sende-Rahmen aufbauen: Befehlswort, dann n Datenworte (WREG), Rest 0.
 *
 * Jedes 16-bit-Wort steht linksbündig im 24-bit-Wort. Ohne Eingangs-CRC, denn das ist nach einem
 * Reset aus (RX_CRC_EN = 0).
 *
 * @param[out] frame fertiger Rahmen, ADS_FRAME_BYTES Byte
 * @param[in] cmd Befehlswort, ADS_CMD_* oder ads_cmd_rreg() / ads_cmd_wreg()
 * @param[in] data Datenworte; NULL erlaubt, wenn n = 0
 * @param[in] n Anzahl der Datenworte
 */
void ads_frame_build(uint8_t frame[ADS_FRAME_BYTES], uint16_t cmd,
		     const uint16_t *data, size_t n);

/**
 * @brief Wie ads_frame_build(), dazu das Eingangs-CRC (RX_CRC_EN = 1).
 *
 * Das CRC steht im Wort nach Befehl und Daten, gerechnet über alle Bytes dieser 1 + n Worte
 * einschließlich der Füllbytes [prüfen, SBAS950B 8.3.12/8.5.1.10; ungeprüft auf Einheit 01].
 *
 * @param[out] frame fertiger Rahmen, ADS_FRAME_BYTES Byte
 * @param[in] cmd Befehlswort
 * @param[in] data Datenworte; NULL erlaubt, wenn n = 0
 * @param[in] n Anzahl der Datenworte, höchstens 8
 */
void ads_frame_build_crc(uint8_t frame[ADS_FRAME_BYTES], uint16_t cmd,
			 const uint16_t *data, size_t n);

/**
 * @brief Ein Wort des Rahmens als 24-bit-Wert lesen.
 *
 * @param[in] frame Rahmen mit ADS_FRAME_BYTES Byte
 * @param[in] idx Wort 0 bis 9: 0 = Status/Antwort, 1 bis 8 = Kanäle, 9 = CRC
 * @return Wert in den unteren 24 Bit
 */
uint32_t ads_word(const uint8_t frame[ADS_FRAME_BYTES], unsigned int idx);

/**
 * @brief Oberste 16 Bit eines Worts lesen: Status, Registerinhalt oder Quittung.
 *
 * @param[in] frame Rahmen mit ADS_FRAME_BYTES Byte
 * @param[in] idx Wort 0 bis 9
 * @return 16-bit-Inhalt
 */
static inline uint16_t ads_word16(const uint8_t frame[ADS_FRAME_BYTES], unsigned int idx)
{
	return (uint16_t)(ads_word(frame, idx) >> 8);
}

/**
 * @brief Messwert eines Kanals lesen.
 *
 * @param[in] frame Rahmen mit ADS_FRAME_BYTES Byte
 * @param[in] k Kanal 0 bis 7
 * @return Messwert in LSB, vorzeichenrichtig
 */
int32_t ads_channel(const uint8_t frame[ADS_FRAME_BYTES], unsigned int k);

/**
 * @brief Ausgangs-CRC eines empfangenen Rahmens prüfen.
 *
 * Das CRC über Wort 0 bis 8 muss den oberen 16 Bit von Wort 9 entsprechen [belegt, SBAS950B 8.3.12:
 * es deckt alle Worte des Rahmens ab, einschließlich Füllbits].
 *
 * @param[in] frame Rahmen mit ADS_FRAME_BYTES Byte
 * @return true, wenn der Rahmen unverfälscht ist
 */
bool ads_frame_crc_ok(const uint8_t frame[ADS_FRAME_BYTES]);

/**
 * @brief Überabtastrate (OSR) in den Feldwert des CLOCK-Registers umrechnen.
 *
 * @param[in] osr 128 bis 16384, Zweierpotenz
 * @return Feldwert 0 bis 7; -1, wenn es die OSR nicht gibt
 */
int ads_osr_code(uint32_t osr);

/**
 * @brief PGA-Verstärkung in den Kode der GAIN-Register umrechnen.
 *
 * @param[in] gain 1, 2, 4 ... 128
 * @return Kode 0 bis 7; -1, wenn es die Verstärkung nicht gibt
 */
int ads_gain_code(uint32_t gain);

/**
 * @brief Inhalt von GAIN1 und GAIN2 aus den Kodes der acht Kanäle bilden.
 *
 * @param[in] code Kode je Kanal aus ads_gain_code()
 * @param[out] gain1 Registerwert für CH0 bis CH3
 * @param[out] gain2 Registerwert für CH4 bis CH7
 */
void ads_gain_regs(const uint8_t code[ADS_CHANNELS], uint16_t *gain1, uint16_t *gain2);

/**
 * @brief 24-bit-Kalibrierwert (OCAL, GCAL) auf die Register MSB und LSB aufteilen.
 *
 * @param[in] v24 Kalibrierwert in den unteren 24 Bit
 * @param[out] msb Inhalt von *_MSB
 * @param[out] lsb Inhalt von *_LSB
 */
static inline void ads_cal24_split(uint32_t v24, uint16_t *msb, uint16_t *lsb)
{
	*msb = (uint16_t)((v24 >> 8) & 0xFFFFu);
	*lsb = (uint16_t)((v24 & 0xFFu) << 8);
}

/*
 * Rahmenprüfung für den Messbetrieb. Ist das Ausgangs-CRC falsch, wird nur
 * ADS_CHK_CRC gemeldet (Statuswort und Werte sind dann nicht verlässlich).
 */
#define ADS_CHK_CRC     (1u << 0) /**< Ausgangs-CRC falsch */
#define ADS_CHK_RESET   (1u << 1) /**< STATUS.RESET: ADC hat neu gestartet */
#define ADS_CHK_RX_CRC  (1u << 2) /**< STATUS.CRC_ERR: Eingangs-CRC falsch */
#define ADS_CHK_RESYNC  (1u << 3) /**< STATUS.F_RESYNC */
#define ADS_CHK_REG_MAP (1u << 4) /**< STATUS.REG_MAP: Registerinhalt geändert */
#define ADS_CHK_DRDY    (1u << 5) /**< nicht alle freigegebenen Kanäle neu */
#define ADS_CHK_CLIP    (1u << 6) /**< ein Kanal am Rand des 24-bit-Bereichs */

/**
 * @brief Empfangenen Rahmen im Messbetrieb prüfen: CRC, Statusbits, Übersteuerung.
 *
 * Ist das Ausgangs-CRC falsch, kommt nur ADS_CHK_CRC zurück, denn Statuswort und Werte sind dann
 * nicht verlässlich.
 *
 * @param[in] frame Rahmen mit ADS_FRAME_BYTES Byte
 * @param[in] ch_mask freigegebene Kanäle, Bit k = Kanal k
 * @return ODER der zutreffenden ADS_CHK_*, 0 = alles in Ordnung
 */
uint32_t ads_frame_check(const uint8_t frame[ADS_FRAME_BYTES], uint8_t ch_mask);

/** 1 LSB in Nanovolt bei Gain 1: 1,2 V / 2^23 = 143,05 nV */
#define ADS_LSB_NV_GAIN1 143.0511474609375

#endif /* ADS131M08_LL_H */
