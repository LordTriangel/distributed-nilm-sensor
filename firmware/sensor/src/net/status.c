/*
 * Umsetzung zu status.h; dort steht die Beschreibung der öffentlichen Funktionen.
 *
 * SPDX-License-Identifier: MIT
 */

#include <math.h>
#include <string.h>
#include <app_version.h>
#include <zephyr/kernel.h>

#include "acq.h"
#include "cfg.h"
#include "det.h"
#include "diag.h"
#include "net.h"
#include "pwr.h"
#include "rec.h"
#include "status.h"
#include "store.h"

void status_fill(struct nilm_status *m, uint8_t kind)
{
	static struct cfg cfg;
	struct store_stats ss;
	struct acq_stats as;
	struct det_info di;
	struct net_info ni;
	struct pwr_info pi;

	cfg_get(&cfg);
	store_stats_get(&ss);
	acq_stats_get(&as);
	det_info_get(&di);
	net_info_get(&ni);
	pwr_info_get(&pi, true);
	memset(m, 0, sizeof(*m));
	m->unit_id = cfg.unit.unit_id;
	m->boot_id = store_boot_id();
	m->seq = store_status_seq_next();
	m->kind = kind;
	m->state = (uint8_t)pi.state;
	m->reset_reason = diag_reset_reason();
	m->soc_pct = pi.soc_pct;
	m->t_now_us = diag_now_us();
	m->uptime_s = (uint32_t)(k_uptime_get() / 1000);
	m->vbat_mv = pi.vbat_mv;
	m->cfg_ver = cfg.cfg_ver;
	/* Byte 0 = 0 heißt laut FORMAT.md Release; APP_TWEAK zählt Zwischenstände */
	m->fw_ver = ((uint32_t)APP_VERSION_MAJOR << 24) | ((uint32_t)APP_VERSION_MINOR << 16) |
		    ((uint32_t)APP_PATCHLEVEL << 8) | (uint32_t)APP_TWEAK;
	m->eh_on_pct = pi.eh_on_pct;
	m->rssi_dbm = ni.rssi_dbm;
	m->parent_rloc16 = ni.parent_rloc16;
	/* u16-Zähler laufen über, der Pi bildet Differenzen */
	m->cnt_crc = (uint16_t)as.crc_errors;
	/*
	 * Nach einer verpassten DRDY-Flanke verwirft acq den angefangenen Block und setzt neu auf
	 * (resyncs). det sieht davon nur einen ersten Block und zählt nichts, deshalb hier.
	 */
	m->cnt_lost_blocks = (uint16_t)(di.lost_blocks + as.overruns + as.resyncs);
	m->cnt_chain_restart = (uint16_t)as.restarts;
	m->cnt_overflow = (uint16_t)(ss.lost[STORE_EV] + ss.lost[STORE_RMS] + ss.lost[STORE_RAW] +
				     rec_dropped());
	m->cnt_tx_fail = (uint16_t)(ni.tx_timeout + ni.tx_errors + ni.tx_rejected);
	m->cnt_mac_retry = (uint16_t)ni.mac_retry;
	m->cnt_cca_fail = (uint16_t)ni.cca_fail;
	m->fill_ev_pct = ss.fill_pct[STORE_EV];
	m->fill_rms_pct = ss.fill_pct[STORE_RMS];
	m->fill_raw_pct = ss.fill_pct[STORE_RAW];
	m->temp_c = pi.temp_c;
	m->filter_delay_us = (uint16_t)ACQ_FILTER_DELAY_US;
	m->adc_mode = ADC_PWR_CODE;
	m->pwr_flags = pi.flags;
	m->fdata_mhz = ADC_F_DATA_MHZ;
	for (unsigned int i = 0; i < NILM_N_CH; i++) {
		m->channels[i] = (struct nilm_status_ch){
			.pga = cfg.ch[i].pga,
			.cal_gain = cfg.ch[i].cal_gain,
			.enabled = cfg.ch[i].enabled,
			.cal_offset = (int32_t)lrintf(di.offset[i]),
		};
	}
}
