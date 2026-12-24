/*
 * Modul acq: Erfassung in Blöcken zu ADC_N_BLOCK Rahmen (Softwareplan 4.4).
 * Heute Stufe A (DRDY-Interrupt + Zephyr-SPI, ein Rahmen je DRDY); die
 * Übergabe an den Verbraucher (det) ist schon die von Stufe B:
 * {block_no, anchor_us, anchor_ok, p_data, flags}. Stufe B ersetzt nur die
 * Quelle der Blöcke, nicht diese Schnittstelle.
 *
 * Gelesen wird im eigenen Thread acq_tid (kooperativ, Priorität 2). Starten
 * und Anhalten dürfen main, pwr, det und die Shell; eine Sperre ordnet sie.
 * Blöcke abholen darf nur ein Thread, det.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_ACQ_H
#define NILM_ACQ_H

#include <stdbool.h>
#include <stdint.h>
#include <zephyr/kernel.h>

#include "acq_time.h"
#include "adc.h"
#include "adc_raster.h"

/** Erster Block nach Start oder Neuaufsetzen: liefert nur A_0, für det verwerfen */
#define ACQ_BLK_F_FIRST      (1u << 0)
/** Anker aus der ISR-Zeit (Stufe A, Variante A2), nicht aus dem GRTC-Capture */
#define ACQ_BLK_F_ANCHOR_ISR (1u << 1)
/** Verbraucher war zu langsam, mindestens ein Block davor wurde verworfen */
#define ACQ_BLK_F_OVERRUN    (1u << 2)

/**
 * Abgezogene Filterlaufzeit in us: Sinc3 (1,5 Datenperioden, aus dem Takt)
 * + interne Verarbeitung + RC-Filter [Schätzung, Plan 4.4; T-TIME-1].
 * 413 us bei 4 kSPS, 422 us bei 3906,25 SPS.
 */
#define ACQ_FILTER_DELAY_US \
	((uint32_t)ADC_DIV_ROUND(ADC_SINC3_DELAY_NS, 1000u) + ACQ_T_PROC_US + ACQ_T_RC_US)

/** Übergabe eines Blocks an den Verbraucher, siehe acq_block_get(). */
struct acq_block {
	uint32_t block_no;     /**< fortlaufend seit acq_start() */
	uint64_t anchor_us;    /**< GRTC-Zeit (us) des DRDY zum letzten Rahmen des Blocks */
	bool anchor_ok;        /**< anchor_us ist gültig (Stufe A: immer) */
	uint16_t flags;        /**< ACQ_BLK_F_* */
	const uint8_t *p_data; /**< ADC_N_BLOCK Rahmen zu ADS_FRAME_BYTES, Rohdaten wie vom ADC */
};

/** Zähler der Erfassung seit dem Einschalten; sie laufen über acq_stop() hinweg weiter. */
struct acq_stats {
	uint32_t blocks;        /**< fertige Blöcke, auch später verworfene */
	uint32_t frames;        /**< gelesene Rahmen */
	uint32_t frames_missed; /**< DRDY-Flanken ohne gelesenen Rahmen */
	uint32_t drdy_timeouts; /**< kein DRDY in 3 Blockdauern -> pwr */
	uint32_t spi_errors;    /**< fehlgeschlagene SPI-Transfers */
	uint32_t resyncs;       /**< nach Lücken: SYNC und neuer Block */
	uint32_t overruns;      /**< verworfene Blöcke, Verbraucher zu langsam */
	uint32_t restarts;       /* Neuaufbau nach RESET-Bit oder unbrauchbarem Block (acq_recover) */
	/* aus acq_block_check() */
	uint32_t crc_errors; /**< Rahmen mit falschem Ausgangs-CRC */
	uint32_t reset_frames; /**< STATUS.RESET: ADC hat neu gestartet */
	uint32_t rx_crc_errors; /**< STATUS.CRC_ERR: ADC bekam einen Befehl mit falschem CRC */
	uint32_t regmap_frames; /**< STATUS.REG_MAP: Registerinhalt hat sich geändert */
	uint32_t drdy_missing; /**< Statusbits DRDYn nicht für alle Kanäle gesetzt */
	uint32_t clip_frames; /**< Rahmen mit einem Kanal am Vollausschlag */
	bool running; /**< Erfassungsthread liest gerade Rahmen */
};

/**
 * @brief SPI, Pins und ADC-Zustand vorbereiten. Einmal beim Start, vor acq_start().
 *
 * @return 0 oder Fehler von adc_bus_zephyr_init()
 */
int acq_init(void);

/**
 * @brief Erfassung (neu) starten: adc_start(), Offset-Kurzmessung, dann Blöcke liefern.
 *
 * Läuft die Erfassung schon, wird sie vorher angehalten. Das Ergebnis meldet die Funktion selbst an
 * pwr. Blockiert bis etwa 1 s.
 *
 * @retval 0 Erfassung läuft
 * @retval -ENODEV kein DRDY: Analogteil aus, X1 wird wieder abgeschaltet
 * @retval -ERANGE DRDY-Periode passt nicht zur Build-Konfiguration
 * @retval andere digitaler Fehler, siehe adc_start()
 */
int acq_start(void);

/**
 * @brief Erfassung anhalten. X1 und ADC bleiben an.
 */
void acq_stop(void);

/**
 * @brief PGA-Verstärkungen für den nächsten acq_start() vormerken (aus cfg).
 *
 * @param[in] gain Verstärkung je Kanal: 1, 2, 4 ... 128
 */
void acq_gain_set(const uint8_t gain[ADS_CHANNELS]);

/**
 * @brief Erfassung anhalten und den ADC für Registerzugriffe sperren.
 *
 * Hält die Sperre, bis acq_resume() sie freigibt; auch ein Startversuch von pwr wartet so lange.
 * Jedes acq_pause() braucht genau ein acq_resume() im selben Thread.
 *
 * @return true, wenn die Erfassung lief; diesen Wert an acq_resume() geben
 */
bool acq_pause(void);

/**
 * @brief Sperre von acq_pause() freigeben und die Erfassung bei Bedarf fortsetzen.
 *
 * Beim Fortsetzen synchronisiert der Erfassungsthread den ADC neu.
 *
 * @param[in] was_running true = Erfassung fortsetzen (Rückgabewert von acq_pause())
 */
void acq_resume(bool was_running);

/**
 * @brief ADC-Zustand holen. Zugriffe nur zwischen acq_pause() und acq_resume().
 *
 * @return Zeiger auf die einzige Instanz
 */
struct adc_dev *acq_adc(void);

/**
 * @brief Nächsten Block mit ADC_N_BLOCK Rahmen holen; wartet, wenn keiner da ist.
 *
 * blk->p_data bleibt gültig, bis der nächste Block fertig ist (eine Blockdauer nach der Übergabe;
 * zwei Puffer wie in Stufe B).
 *
 * @param[out] blk Block mit Nummer, Anker, Flags und Zeiger auf die Rohdaten
 * @param[in] timeout höchste Wartezeit, z. B. K_MSEC(1000)
 * @return 0, -EAGAIN nach Ablauf der Zeit, -ENOMSG mit K_NO_WAIT ohne Block
 */
int acq_block_get(struct acq_block *blk, k_timeout_t timeout);

/**
 * @brief Alle Rahmen eines Blocks prüfen (CRC, Statusbits) und zählen.
 *
 * Ein Block ohne RESET-Bit und mit mindestens einem gültigen Rahmen setzt den Zähler von
 * acq_recover() zurück.
 *
 * @param[in] blk Block aus acq_block_get()
 * @param[out] n_crc Anzahl der Rahmen mit falschem Ausgangs-CRC; NULL erlaubt
 * @return ODER aller ADS_CHK_* des Blocks, 0 = alles in Ordnung
 */
uint32_t acq_block_check(const struct acq_block *blk, uint32_t *n_crc);

/**
 * @brief Laufende Erfassung mit den vorgemerkten Verstärkungen neu starten.
 *
 * Steht sie (ANALOG_AUS, AKKU_LEER, acq stop), geschieht nichts: Der Analogteil soll dann
 * ausbleiben, und der nächste acq_start() nimmt die neuen Werte ohnehin.
 *
 * @return Ergebnis von acq_start() oder -ECANCELED, wenn die Erfassung steht
 */
int acq_restart(void);

/** Neuaufbauten ohne brauchbaren Block dazwischen, danach ANALOG_AUS (acq_recover()) */
#define ACQ_RECOVER_MAX 3

/**
 * @brief Kette neu aufbauen, wenn der ADC neu gestartet hat oder kein Rahmen brauchbar war.
 *
 * Der Verbraucher ruft sie beim RESET-Bit oder bei einem Block ohne gültigen Rahmen auf (Plan 4.3,
 * 4.9). Nach ACQ_RECOVER_MAX Neuaufbauten ohne brauchbaren Block dazwischen: Erfassung stoppen, X1
 * aus, pwr meldet ANALOG_AUS; kein Neustart-Kreislauf (F-SE-09).
 *
 * @return Ergebnis von acq_restart() oder -ENODEV, wenn aufgegeben wurde
 */
int acq_recover(void);

/**
 * @brief Zähler der Erfassung kopieren.
 *
 * @param[out] st Zähler seit dem Einschalten und ob die Erfassung läuft
 */
void acq_stats_get(struct acq_stats *st);

/**
 * @brief Prüfen, ob ein Block zeitlich direkt an den vorigen anschließt.
 *
 * Ankerabstand ADC_BLOCK_US ± 0,5 % (Plan 4.4).
 *
 * @param[in] prev_anchor_us Anker des vorigen Blocks in us
 * @param[in] blk aktueller Block
 * @return true, wenn keine Lücke dazwischen liegt
 */
static inline bool acq_block_delta_ok(uint64_t prev_anchor_us, const struct acq_block *blk)
{
	return blk->anchor_ok &&
	       acq_anchor_delta_ok(prev_anchor_us, blk->anchor_us, ADC_BLOCK_US, ACQ_ANCHOR_TOL_PPM);
}

/**
 * @brief Zeit eines Rahmens im Block ausrechnen, Filterlaufzeit abgezogen (Plan 4.4, 7.2).
 *
 * @param[in] prev_anchor_us Anker des vorigen Blocks in us
 * @param[in] blk aktueller Block
 * @param[in] k Rahmen im Block, 0 bis ADC_N_BLOCK - 1
 * @return Einheitenzeit in us
 */
static inline uint64_t acq_frame_time_us(uint64_t prev_anchor_us, const struct acq_block *blk,
					 uint32_t k)
{
	return acq_sample_time_us(prev_anchor_us, blk->anchor_us, k, ADC_N_BLOCK,
				  ACQ_FILTER_DELAY_US);
}

/**
 * @brief Ergebnis der Offset-Kurzmessung beim letzten Start holen.
 *
 * @return Messergebnis; frames = 0 heißt: keine Messung
 */
const struct adc_offset *acq_start_offset(void);

/**
 * @brief Erfolgreiche acq_start() zählen.
 *
 * Damit erkennt det, ob acq_start_offset() seit dem letzten Lesen neu ist. ACQ_BLK_F_FIRST genügt
 * dafür nicht, es steht auch nach einem bloßen Resync.
 *
 * @return Anzahl seit dem Einschalten
 */
uint32_t acq_start_count(void);

#endif /* NILM_ACQ_H */
