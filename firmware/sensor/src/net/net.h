/*
 * Modul net: Thread (Sleepy End Device), CoAP zum Pi, Sendeplanung und
 * Zeitabgleich (Softwareplan 4.8, 7, 8). Ein Thread, immer nur ein offener
 * Austausch.
 *
 * net_start() ruft main; net_kick() rec, sobald neue Daten im Flash
 * liegen; net_send_now() ui, pwr und Shell; net_radio() nur pwr.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_NET_H
#define NILM_NET_H

#include <stdbool.h>
#include <stdint.h>

/** Zustand des Funks: aus, GETRENNT, ANMELDEN (Hello), erster Zeitabgleich, BETRIEB. */
enum net_state { NET_ST_OFF = 0, NET_ST_DETACHED, NET_ST_HELLO, NET_ST_TIME, NET_ST_RUN };

/** Zustand und Zähler für Shell, Anzeige und Statusmeldung. Zähler laufen seit dem Start. */
struct net_info {
	enum net_state state;           /**< aktueller Zustand */
	uint16_t rloc16, parent_rloc16; /**< Kurzadressen im Mesh, 0xFFFE = keine */
	int8_t rssi_dbm;                /**< 127 = unbekannt */
	/**
	 * Austausche: quittiert, ohne Antwort, mit Fehlercode beantwortet, nach drei Ablehnungen
	 * verworfen, gar nicht gesendet; detaches: Abrisse der Verbindung zum Netz
	 */
	uint32_t tx_ok, tx_timeout, tx_rejected, tx_dropped, tx_errors, detaches;
	uint32_t mac_retry, cca_fail; /**< Funkebene: Wiederholungen, "Kanal belegt" */
	uint64_t last_ack_us;         /**< 0 = nie */
	uint64_t last_sync_us;        /**< Empfang der letzten Antwort des Zeitabgleichs, 0 = nie */
	uint32_t sync_sent, sync_answered; /**< Anfragen des Zeitabgleichs und ihre Antworten */
	/** Pi-Uhr laut letztem Zeitabgleich, nur zur Anzeige; 0 = unbekannt */
	uint64_t utc_ns;
};

#if defined(CONFIG_NILM_NET)

/**
 * @brief CoAP und Zeitabgleich öffnen und den net-Thread starten. Einmal beim Start, nach
 *     store_init().
 *
 * @return 0, -ENODEV ohne OpenThread, -EIO, wenn CoAP oder UDP nicht starten
 */
int net_start(void);

/**
 * @brief Prüfen, ob der Funk eingerichtet ist (Datensatz und Kennung, sonst INBETRIEBNAHME, Plan
 *     4.9).
 *
 * @return true, wenn eingerichtet
 */
bool net_provisioned(void);

/**
 * @brief Neue Daten in store melden, damit die Sendeplanung neu entscheidet.
 */
void net_kick(void);

/**
 * @brief Status sofort senden, wartende Events ohne Bündelzeit (Taste OK, Zustandswechsel).
 *
 * @param[in] with_sync true = zusätzlich ein Zeitabgleich
 */
void net_send_now(bool with_sync);

/**
 * @brief Funk ein- oder ausschalten (AKKU_LEER, LAGER).
 *
 * Beim Ausschalten geht vorher noch ein Status hinaus. Blockiert, bis der net-Thread den Funk
 * abgeschaltet hat (begrenzt).
 *
 * @param[in] on true = ein, false = aus
 * @param[in] timeout_ms höchste Zeit für den letzten Status; nur beim Ausschalten benutzt
 */
void net_radio(bool on, uint32_t timeout_ms);

/**
 * @brief Funkzustand und Zähler holen.
 *
 * @param[out] info Zustand, Zähler, Signalstärke, Zeitabgleich
 */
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

/**
 * @brief Funkzustand als Text.
 *
 * @param[in] s Zustand
 * @return Text, "?" bei unbekanntem Zustand
 */
const char *net_state_str(enum net_state s);

#endif /* NILM_NET_H */
