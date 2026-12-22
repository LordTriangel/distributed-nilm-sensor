/*
 * Modul net: Thread (Sleepy End Device), CoAP zum Pi, Sendeplanung und
 * Zeitabgleich (Softwareplan 4.8, 7, 8). Ein Thread, immer nur ein offener
 * Austausch.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_NET_H
#define NILM_NET_H

#include <stdbool.h>
#include <stdint.h>

enum net_state { NET_ST_OFF = 0, NET_ST_DETACHED, NET_ST_HELLO, NET_ST_TIME, NET_ST_RUN };

struct net_info {
	enum net_state state;
	uint16_t rloc16, parent_rloc16;
	int8_t rssi_dbm;             /* 127 = unbekannt */
	uint32_t tx_ok, tx_timeout, tx_rejected, tx_dropped, tx_errors, detaches;
	uint32_t mac_retry, cca_fail;
	uint64_t last_ack_us;        /* 0 = nie */
	uint64_t last_sync_us;
	uint32_t sync_sent, sync_answered;
	uint64_t utc_ns;             /* Pi-Uhr laut letztem Zeitabgleich, nur zur Anzeige; 0 = unbekannt */
};

#if defined(CONFIG_NILM_NET)

int net_start(void);

/* Datensatz und unit_id vorhanden (Zustand INBETRIEBNAHME, Plan 4.9) */
bool net_provisioned(void);

/* Neue Daten in store: Sendeplanung neu entscheiden lassen */
void net_kick(void);
/* Status und Zeitabgleich sofort, wartende Events ohne Bündelzeit (Taste OK, Zustandswechsel) */
void net_send_now(bool with_sync);

/*
 * Funk aus- oder einschalten (AKKU_LEER, LAGER). Beim Ausschalten geht
 * vorher noch ein Status hinaus, höchstens timeout_ms lang versucht.
 */
void net_radio(bool on, uint32_t timeout_ms);

void net_info_get(struct net_info *info);

#else

static inline int net_start(void) { return 0; }
static inline bool net_provisioned(void) { return false; }
static inline void net_kick(void) { }
static inline void net_send_now(bool with_sync) { (void)with_sync; }
static inline void net_radio(bool on, uint32_t timeout_ms) { (void)on; (void)timeout_ms; }
static inline void net_info_get(struct net_info *info)
{
	*info = (struct net_info){ .rssi_dbm = 127, .parent_rloc16 = 0xFFFE };
}

#endif

const char *net_state_str(enum net_state s);

#endif /* NILM_NET_H */
