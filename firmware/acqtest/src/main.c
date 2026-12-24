/*
 * T-ACQ-0: Minimalprogramm für die Erfassungskette Stufe B
 * (Softwareplan 4.4/4.5, AP4 in 11.1). Bedienung über die Shell (`acq ...`),
 * Ablauf siehe firmware/acqtest/README.md.
 *
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "adc_raster.h"
#include "chain.h"

LOG_MODULE_REGISTER(acqtest, LOG_LEVEL_INF);

/**
 * @brief Kette einrichten und bereit melden; danach läuft alles über die Shell.
 *
 * Ein Fehler von chain_init() wird nur gemeldet, die Shell bleibt erreichbar.
 *
 * @return immer 0
 */
int main(void)
{
	int rc = chain_init();

	if (rc) {
		LOG_ERR("chain_init: %d (Kette nicht verfügbar)", rc);
		return 0;
	}
	LOG_INF("T-ACQ-0 bereit: f_DATA %u mHz, N_BLOCK %u, Block %u us. 'acq cfg', 'acq run 10000'",
		ADC_F_DATA_MHZ, ADC_N_BLOCK, ADC_BLOCK_US);
	return 0;
}
