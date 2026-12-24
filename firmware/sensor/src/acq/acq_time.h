/*
 * Zeit der Abtastwerte aus den Blockankern (Softwareplan 4.4). Reine
 * Rechenfunktionen ohne Zephyr, damit sie auf native_sim und am PC testbar
 * sind; Blocklänge und Sollabstand kommen als Argument (aus adc_raster.h),
 * damit jeder Takt aus dem Raster passt, nicht nur 4 kSPS.
 *
 *   t(k) = A_(j-1) + (k + 1) / N_BLOCK * (A_j - A_(j-1)) - t_Filter
 *
 * A_j ist der Anker des Blocks j (DRDY zum letzten Rahmen, acq_block.anchor_us),
 * k = 0 .. N_BLOCK-1 der Rahmen im Block. Der letzte Rahmen (k = N_BLOCK-1)
 * fällt damit genau auf A_j.
 *
 * Benutzt von acq.h und det_core.c, jeweils im Thread des Aufrufers.
 *
 * Übernommen aus dem Zweig gemini/sensor-m1-m2-adc-acq (acq_time.c),
 * angepasst: N_BLOCK, Sollabstand und Toleranz als Parameter.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_ACQ_TIME_H
#define NILM_ACQ_TIME_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Ankerabstand Soll ± 0,5 %, sonst Lücke (Plan 4.4, T-ACQ-1) */
#define ACQ_ANCHOR_TOL_PPM 5000u

/*
 * Anteile der Filterlaufzeit außer Sinc3 [Schätzung, Plan 4.4; in M2 mit
 * T-TIME-1 messen]: interne Verarbeitung ≈ 11 us, RC-Filter 6,8 nF ≈ 27 us.
 * Die Sinc3-Laufzeit (1,5 Datenperioden) hängt vom Takt ab und kommt aus
 * ADC_SINC3_DELAY_NS (acq.h: ACQ_FILTER_DELAY_US).
 */
#define ACQ_T_PROC_US 11u /**< interne Verarbeitung des ADC in us [Schätzung] */
#define ACQ_T_RC_US   27u /**< Laufzeit des RC-Filters am Eingang in us [Schätzung] */

/**
 * @brief Abstand zweier Blockanker gegen den Sollwert prüfen.
 *
 * @param[in] prev_anchor_us Anker des vorigen Blocks in us
 * @param[in] cur_anchor_us Anker dieses Blocks in us
 * @param[in] nominal_us Sollabstand in us
 * @param[in] tol_ppm zulässige Abweichung in ppm
 * @return true, wenn der Abstand passt; ein Anker, der nicht nach dem vorigen liegt, ist immer
 *     ungültig
 */
bool acq_anchor_delta_ok(uint64_t prev_anchor_us, uint64_t cur_anchor_us,
			 uint32_t nominal_us, uint32_t tol_ppm);

/**
 * @brief Zeit eines Rahmens zwischen zwei Blockankern ausrechnen, Filterlaufzeit abgezogen.
 *
 * Gerundet auf ganze us in der GRTC-Zeitbasis.
 *
 * @param[in] prev_anchor_us Anker des vorigen Blocks in us
 * @param[in] cur_anchor_us Anker dieses Blocks in us
 * @param[in] k Rahmen im Block, 0 bis n_block - 1
 * @param[in] n_block Rahmen je Block
 * @param[in] filter_delay_us abzuziehende Filterlaufzeit in us
 * @return Zeit in us; 0 bei Unterlauf (sehr früh nach dem Start) oder ungültigen Argumenten
 */
uint64_t acq_sample_time_us(uint64_t prev_anchor_us, uint64_t cur_anchor_us,
			    uint32_t k, uint32_t n_block, uint32_t filter_delay_us);

#ifdef __cplusplus
}
#endif

#endif /* NILM_ACQ_TIME_H */
