/*
 * Reine Zeitstempel- und Anker-Helfer für acq (ohne Zephyr-Abhängigkeit,
 * damit auf native_sim testbar).
 *
 * Formel nach Software-Umsetzungsplan v1.4, Abschnitt 4.4:
 *   t(k) = A_(j-1) + (k + 1) / 80 * (A_j - A_(j-1)) - t_Filter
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

#define ACQ_BLOCK_FRAMES            80u    /* 20 ms bei 4 kSPS */
#define ACQ_NOMINAL_BLOCK_US        20000u /* 80 * 250 us */
#define ACQ_ANCHOR_TOL_PERMILLE     5u     /* +-0,5 % (19900..20100 us) */
/*
 * Geschätzte Filterlaufzeit [Schätzung, Plan 4.4; in M2 / T-TIME-1 messen]:
 * Sinc3 375 us (1,5 Perioden) + intern ~11 us + RC-Filter (6,8 nF) ~27 us.
 */
#define ACQ_DEFAULT_FILTER_DELAY_US 413u

/* Block-Flags */
#define ACQ_FLAG_FIRST_BLOCK  (1u << 0) /* Erster Block nach Start: liefert A_0 */
#define ACQ_FLAG_NO_ANCHOR    (1u << 1) /* GRTC-Capture lieferte -EBUSY */
#define ACQ_FLAG_BAD_DELTA    (1u << 2) /* A_j - A_(j-1) außerhalb 20 ms +-0,5 % */
#define ACQ_FLAG_CNT_MISMATCH (1u << 3) /* DRDY-Zähler != END-Zähler */
#define ACQ_FLAG_OVERRUN      (1u << 4) /* Zeiger-Rücksetzung bzw. DMA zu spät */

/* Prüft, ob der Ankerabstand innerhalb von 20 ms +-0,5 % liegt */
bool acq_anchor_delta_ok(uint64_t prev_anchor_us, uint64_t cur_anchor_us);

/*
 * Berechnet den Zeitstempel (us seit Start, Filterlaufzeit abgezogen) für
 * Abtastwert sample_idx (0..ACQ_BLOCK_FRAMES-1) im Block [prev, cur].
 * Rundet mathematisch auf ganze us und klemmt bei Unterlauf auf 0.
 */
uint64_t acq_sample_time_us(uint64_t prev_anchor_us, uint64_t cur_anchor_us,
			    uint32_t sample_idx, uint32_t filter_delay_us);

#ifdef __cplusplus
}
#endif

#endif /* NILM_ACQ_TIME_H */
