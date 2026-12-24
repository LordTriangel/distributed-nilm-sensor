/*
 * Raster der Erfassung, zur Bauzeit aus Takt, OSR und Leistungsmodus
 * abgeleitet (Softwareplan 4.3 "Datenrate ungleich 4 kSPS"). Nirgends im
 * Code steht 4000, 80 oder 40 als Literal; alles kommt von hier.
 *
 *   f_DATA     = f_CLKIN / (2 * OSR)
 *   N_BLOCK    = round(0,020 s * f_DATA)   Rahmen je Block (Übergabe acq -> det)
 *   N_HALF     = N_BLOCK / 2               Halbschritt der Erkennung
 *   N_PERIOD   = round(f_DATA / 50 Hz)     Vorperiodenabzug
 *   N_RMS_1S   = round(f_DATA)             1-s-Effektivwert
 *   N_RING     = round(0,2 s * f_DATA)     Rohdaten-Ring
 *   t_Sinc3    = 1,5 / f_DATA
 *
 * Beispiele [Rechnung]: 8,192 MHz/HR/OSR 1024 -> 4000 SPS, 80/40/80/4000/800,
 * 375 us; 2,000 MHz/VLP/OSR 256 -> 3906,25 SPS, 78/39/78/3906/781, 384 us.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_ADC_RASTER_H
#define NILM_ADC_RASTER_H

#include <stdint.h>
#include <zephyr/toolchain.h>

#include "ads131m08_ll.h"

#define ADC_DIV_ROUND(n, d) (((n) + (d) / 2u) / (d)) /**< Division, kaufmännisch gerundet */
#define ADC_DIV_CEIL(n, d)  (((n) + (d) - 1u) / (d)) /**< Division, aufgerundet */

#define ADC_CLKIN_HZ ((uint32_t)CONFIG_NILM_ADC_CLK_HZ) /**< Takt am ADC (X1) in Hz */
#define ADC_OSR      ((uint32_t)CONFIG_NILM_ADC_OSR)    /**< Überabtastrate */
#define ADC_MAINS_HZ 50u                                /**< Nennfrequenz des Netzes in Hz */

/*
 * Leistungsmodus und zulässiger CLKIN-Bereich [belegt, SBAS950B 6.3 laut
 * docs/bringup/BRINGUP-FIRMWARE-PLAN.md Abschnitt 5]. Startwert cal_gain =
 * 1 / G0 mit dem Verstärkungsfehler der Eingangsstufe je Modus
 * (-1,21 % HR, -0,61 % LP, -0,30 % VLP) [Vorschlag, Plan 4.3 Skalierung].
 * ADC_PWR_CODE ist zugleich adc_mode im Status und cal_mode in cfg.
 */
#if defined(CONFIG_NILM_ADC_PWR_HR)
#define ADC_PWR_CODE       ADS_CLOCK_PWR_HR
#define ADC_CLKIN_MAX_HZ   8400000u
#define ADC_CAL_GAIN_START (1.0f / 0.9879f)
#elif defined(CONFIG_NILM_ADC_PWR_LP)
#define ADC_PWR_CODE       ADS_CLOCK_PWR_LP
#define ADC_CLKIN_MAX_HZ   4150000u
#define ADC_CAL_GAIN_START (1.0f / 0.9939f)
#else
#define ADC_PWR_CODE       ADS_CLOCK_PWR_VLP
#define ADC_CLKIN_MAX_HZ   2080000u
#define ADC_CAL_GAIN_START (1.0f / 0.9970f)
#endif
#define ADC_CLKIN_MIN_HZ   300000u

/** Datenrate in Milli-Hertz (Plan 7.2: fdata_mhz, 4 kSPS = 4 000 000) */
#define ADC_F_DATA_MHZ \
	((uint32_t)ADC_DIV_ROUND((uint64_t)ADC_CLKIN_HZ * 1000u, 2u * ADC_OSR))

/** DRDY-Periode 2 * OSR / f_CLKIN in ns (Sollwert der Startprüfung) */
#define ADC_DRDY_PERIOD_NS \
	((uint32_t)ADC_DIV_ROUND(2ull * ADC_OSR * 1000000000ull, ADC_CLKIN_HZ))

/** Rahmen je Block (20 ms) */
#define ADC_N_BLOCK  ((uint32_t)ADC_DIV_ROUND(ADC_F_DATA_MHZ, 1000u * ADC_MAINS_HZ))
/** Rahmen je Halbschritt der Erkennung (10 ms) */
#define ADC_N_HALF   (ADC_N_BLOCK / 2u)
/** Rahmen je Netzperiode */
#define ADC_N_PERIOD ((uint32_t)ADC_DIV_ROUND(ADC_F_DATA_MHZ, 1000u * ADC_MAINS_HZ))
/** Rahmen je 1-s-Effektivwert */
#define ADC_N_RMS_1S ((uint32_t)ADC_DIV_ROUND(ADC_F_DATA_MHZ, 1000u))
/** Rahmen in 200 ms */
#define ADC_N_RING   ((uint32_t)ADC_DIV_ROUND(ADC_F_DATA_MHZ, 5000u))

/** Sinc3-Laufzeit 1,5 / f_DATA in ns */
#define ADC_SINC3_DELAY_NS ((uint32_t)ADC_DIV_ROUND(1500000000000ull, ADC_F_DATA_MHZ))

/** Solldauer eines Blocks in us (20 ms bei 4 kSPS, 19,968 ms bei 3906,25 SPS) */
#define ADC_BLOCK_US \
	((uint32_t)ADC_DIV_ROUND((uint64_t)ADC_N_BLOCK * 1000000000ull, ADC_F_DATA_MHZ))

/** Kein DRDY innerhalb von 3 Blockdauern = Analogteil weg (Plan 4.3 Schritt 2, 4.9) */
#define ADC_DRDY_TIMEOUT_US (3u * ADC_BLOCK_US)

/**
 * Startprüfung der DRDY-Periode (Plan 4.3): Abweichung höchstens 1 % vom
 * Sollwert ADC_DRDY_PERIOD_NS, gemessen über 5 Blockdauern (100 ms). Die
 * Weckzeit des wartenden Threads geht nur an den beiden Enden ein (einige
 * 10 us auf 100 ms, < 0,1 %) [Schätzung].
 */
#define ADC_DRDY_TOL_PPM      10000u
#define ADC_DRDY_CHECK_FRAMES (5u * ADC_N_BLOCK) /**< Messdauer der Startprüfung in Rahmen */

/** Anlauf X1 <= 5 ms laut ECS-Datenblatt, gewartet werden 10 ms (Plan 4.3 Schritt 1) */
#define ADC_CLK_STARTUP_US 10000u

/*
 * Reset über SYNC/RESET: > 2048 CLKIN-Perioden low (SBAS950B 8.4.1.2).
 * Doppelte Mindestdauer, wenigstens 2 ms wie in der Bring-Up erprobt.
 */
#define ADC_RESET_LOW_MIN_US ((uint32_t)ADC_DIV_CEIL(2ull * 2048u * 1000000u, ADC_CLKIN_HZ))
#define ADC_RESET_LOW_US     (ADC_RESET_LOW_MIN_US > 2000u ? ADC_RESET_LOW_MIN_US : 2000u)

/** Synchronisationspuls: 1 bis 2047 CLKIN-Perioden; 20 us wie in der Bring-Up */
#define ADC_SYNC_PULSE_US 20u

/** Nach SYNC verworfene Rahmen (Einschwingen Sinc3, zwei interne Datensätze) */
#define ADC_SETTLE_FRAMES 3u

BUILD_ASSERT(ADC_CLKIN_HZ >= ADC_CLKIN_MIN_HZ && ADC_CLKIN_HZ <= ADC_CLKIN_MAX_HZ,
	     "CONFIG_NILM_ADC_CLK_HZ liegt außerhalb des CLKIN-Bereichs des Leistungsmodus");
BUILD_ASSERT(ADC_OSR >= 128u && ADC_OSR <= 16384u && (ADC_OSR & (ADC_OSR - 1u)) == 0u,
	     "CONFIG_NILM_ADC_OSR muss eine Zweierpotenz von 128 bis 16384 sein");
BUILD_ASSERT((ADC_N_BLOCK % 2u) == 0u, "N_BLOCK muss gerade sein (zwei Halbschritte)");
BUILD_ASSERT(ADC_N_BLOCK >= 2u && ADC_N_BLOCK <= 1024u, "N_BLOCK unplausibel");
BUILD_ASSERT((uint64_t)ADC_SYNC_PULSE_US * ADC_CLKIN_HZ < 2047ull * 1000000u &&
	     (uint64_t)ADC_SYNC_PULSE_US * ADC_CLKIN_HZ >= 1000000u,
	     "SYNC-Puls muss 1..2047 CLKIN-Perioden lang sein");

#endif /* NILM_ADC_RASTER_H */
