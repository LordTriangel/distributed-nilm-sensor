/*
 * Modul pwr (Stub für M1): Zustand des Analogteils (Softwareplan 4.9).
 * Hier nur, was acq heute braucht: Meldung "Analogteil da/weg/fehlerhaft"
 * und ein gelegentlicher neuer Startversuch. Zustandsautomat, nPM1300,
 * EH_ON und LAGER kommen in M5.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_PWR_H
#define NILM_PWR_H

enum pwr_analog {
	PWR_ANALOG_UNKNOWN = 0,
	PWR_ANALOG_OK,        /* MESSEN */
	PWR_ANALOG_OFF,       /* ANALOG_AUS: kein DRDY (nie angelaufen oder ausgefallen) */
	PWR_ANALOG_FAULT,     /* ADC_FEHLER: DRDY da, aber ID/Register/CRC falsch */
};

/* Startversuch; liefert 0 oder den Fehler von acq_start() */
typedef int (*pwr_start_fn)(void);

void pwr_init(pwr_start_fn start);

/* Meldung von acq/main; bei OFF/FAULT plant pwr einen neuen Startversuch */
void pwr_report_analog(enum pwr_analog state);

enum pwr_analog pwr_analog_get(void);
const char *pwr_analog_str(enum pwr_analog state);

#endif /* NILM_PWR_H */
