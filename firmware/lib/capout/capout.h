/*
 * Ausgabe eines Rohdaten-Mitschnitts im Format von `bu cap out` der
 * Bring-Up-Firmware (firmware/bringup/src/bu_cap.c), damit
 * tools/capture/capture.py Mitschnitte von Bring-Up, Sensor-Firmware
 * (`cap out`) und acqtest (`acq out`) gleich liest (Softwareplan 4.11):
 *
 *   CAP HDR v=1 frames=.. mask=0x.. nch=.. period_ns=.. lsb_nv=.. ratio=..
 *           burden_mohm=.. pre=.. trig=.. trig_ma=.. crc=.. clip=.. missed=..
 *           [weitere Schlüssel=Zahl]
 *   CAP D <Offset hex6> <bis 48 Byte hex> <Summe hex4>
 *   CAP END lines=.. bytes=..
 *
 * Gespeichert sind je Rahmen die 24-bit-Rohwörter der Kanäle aus `mask`
 * in aufsteigender Kanalfolge, MSB zuerst. Ohne Zephyr-Abhängigkeit.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef CAPOUT_H
#define CAPOUT_H

#include <stdint.h>

struct capout_hdr {
	uint32_t frames;
	uint8_t mask;
	uint32_t period_ns;
	uint32_t lsb_fv;      /* LSB in Femtovolt (143051147 bei Gain 1), ausgegeben als lsb_nv=143.051147 */
	uint32_t ratio;
	uint32_t burden_mohm;
	uint32_t pre;
	int32_t trig;
	uint32_t trig_ma;
	uint32_t crc;
	uint32_t clip;
	int32_t missed;
	uint32_t fdata_mhz;   /* zusätzlicher Schlüssel, Datenrate in mHz */
};

/*
 * Quelle: Ringpuffer für `ring_frames` Rahmen, ältester Rahmen bei `start`, je Rahmen
 * `stride` Byte; der Wert von Kanal k steht bei Byte `ch_off[k]` im Rahmen.
 * Gepackt (wie bu cap): stride = 3 * nch, ch_off = 0, 3, 6 ...
 * Volle ADC-Rahmen: stride = 30, ch_off[k] = 3 * (1 + k).
 */
struct capout_src {
	const uint8_t *buf;
	uint32_t ring_frames;
	uint32_t start;
	uint32_t stride;
	uint8_t ch_off[8];
};

/**
 * @brief Eine Zeile ausgeben.
 *
 * @param[in,out] ctx Zeiger, der capout_header() oder capout_data() mitgegeben wurde
 * @param[in] line Text ohne Zeilenende
 */
typedef void (*capout_line_fn)(void *ctx, const char *line);

/**
 * @brief Gesetzte Bits einer Kanalmaske zählen.
 *
 * @param[in] mask Kanalmaske, Bit k = Kanal k
 * @return Anzahl der Kanäle, 0 bis 8
 */
unsigned int capout_nch(uint8_t mask);

/**
 * @brief Kopfzeile "CAP HDR ..." ausgeben.
 *
 * @param[in] out Rückruf, der eine Zeile ausgibt
 * @param[in,out] ctx wird unverändert an out übergeben
 * @param[in] h Kopfdaten des Mitschnitts
 */
void capout_header(capout_line_fn out, void *ctx, const struct capout_hdr *h);

/**
 * @brief Datenzeilen "CAP D ..." und Schlusszeile "CAP END ..." ausgeben.
 *
 * Ausgegeben werden die Kanäle aus h->mask, ältester Rahmen zuerst.
 *
 * @param[in] out Rückruf, der eine Zeile ausgibt
 * @param[in,out] ctx wird unverändert an out übergeben
 * @param[in] h Kopfdaten des Mitschnitts
 * @param[in] src Ringpuffer mit den Rohdaten
 */
void capout_data(capout_line_fn out, void *ctx, const struct capout_hdr *h,
		 const struct capout_src *src);

#endif /* CAPOUT_H */
