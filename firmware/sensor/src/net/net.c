/*
 * Thread, CoAP und Zeitabgleich, Beschreibung in net.h.
 *
 * Der net-Thread wartet auf jede Antwort (höchstens CoAP-Timeout mal
 * Versuche); die Rückrufe von OpenThread laufen in dessen Workqueue und
 * reichen nur Daten und ein Semaphor weiter. Ein laufender Austausch lässt
 * sich in OpenThread nicht abbrechen, deshalb trägt jeder eine Nummer
 * (gen): eine verspätete Antwort auf einen alten Austausch zählt nicht.
 *
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/random/random.h>

#include <openthread.h>
#include <openthread/coap.h>
#include <openthread/dataset.h>
#include <openthread/ip6.h>
#include <openthread/link.h>
#include <openthread/message.h>
#include <openthread/platform/radio.h>
#include <openthread/thread.h>
#include <openthread/udp.h>

#include "cfg.h"
#include "diag.h"
#include "net.h"
#include "net_plan.h"
#include "status.h"
#include "store.h"
#include "tsync.h"

LOG_MODULE_REGISTER(net, LOG_LEVEL_INF);

#define NET_STACK      4096
#define NET_PRIORITY   K_PRIO_PREEMPT(5)
#define COAP_PORT      5683u
#define COAP_TOKEN_LEN 4u
#define ACK_TIMEOUT_MS 2000u /* Plan 4.8: 2-3 s je Versuch, keine wachsende Wartezeit */
#define ACK_RETRANSMIT 1u
#define EXCHANGE_MS    (ACK_TIMEOUT_MS * (ACK_RETRANSMIT + 1u) + 2000u)
#define WDT_FEED_MS    10000u

static otInstance *ot;
static otUdpSocket sync_sock;
static K_SEM_DEFINE(wake, 0, 1);
static K_SEM_DEFINE(resp_sem, 0, 1);
static K_SEM_DEFINE(radio_off_sem, 0, 1);

/* Zustand und Aufträge zwischen den Threads; attached setzt nur der Rückruf on_state() */
static atomic_t attached, radio_on, provisioned, req_sync;
/*
 * Statusanforderungen als Nummern statt als Merker: So bleibt eine Anforderung gültig, die
 * während eines noch offenen, älteren Status kommt, und net_radio() erkennt die Quittung genau
 * der Meldung, die es verlangt hat.
 */
static atomic_t status_req;  /* zuletzt vergebene Anforderung */
static atomic_t status_done; /* letzte Anforderung, deren Meldung quittiert ist */
static atomic_t gen; /* Nummer des laufenden Austauschs */

/* ab hier nur im net-Thread (nach net_start()) */
static struct cfg cfg;
static uint32_t cfg_seen;
static struct net_plan plan;
static struct net_plan_cfg pcfg;
static struct tsync ts;           /* nur unter der OpenThread-Sperre */

/* Zustand und Zähler; die Werte aus OpenThread und tsync ergänzt net_info_get() */
static struct net_info st = { .rloc16 = 0xFFFE, .parent_rloc16 = 0xFFFE, .rssi_dbm = 127 };

/* Letzte Antwort: on_response() schreibt, der net-Thread liest nach resp_sem */
static struct {
	otCoapCode code;
	otError err;
	uint16_t len;
	uint8_t buf[NILM_MAX_PAYLOAD + 1u]; /* ein Byte mehr: zu lange Antworten erkennen */
} resp;

const char *net_state_str(enum net_state s)
{
	static const char *const n[] = { "aus", "GETRENNT", "ANMELDEN", "ZEIT", "BETRIEB" };

	return (unsigned int)s < ARRAY_SIZE(n) ? n[s] : "?";
}

/* ------------------------------------------------------------ OpenThread */

/**
 * @brief Nach einem Wechsel des Parent einen Zeitabgleich anfordern (Plan 8.4).
 *
 * Mit dem Parent ändern sich Hop-Zahl und Laufzeit zum Pi. Ein Wechsel ohne Abriss führt nicht
 * über GETRENNT, sonst käme der nächste Abgleich erst zum regulären Termin. Nur im Rückruf
 * on_state() aufrufen, also mit der OpenThread-Sperre.
 */
static void check_parent(void)
{
	static uint16_t last = 0xFFFE;
	otRouterInfo parent;

	if (otThreadGetParentInfo(ot, &parent) == OT_ERROR_NONE && parent.mRloc16 != last) {
		last = parent.mRloc16;
		atomic_set(&req_sync, 1);
		k_sem_give(&wake);
	}
}

/**
 * @brief Rückruf von OpenThread: Anmeldung am Netz, Abriss oder neuen Parent festhalten.
 *
 * @param[in] flags was sich geändert hat, OT_CHANGED_*
 * @param[in] ctx unbenutzt
 */
static void on_state(otChangedFlags flags, void *ctx)
{
	otDeviceRole role;
	bool up;

	ARG_UNUSED(ctx);
	/* die RLOC16 eines Kindes enthält die Router-ID des Parent, wechselt also mit ihm */
	if ((flags & (OT_CHANGED_THREAD_ROLE | OT_CHANGED_ACTIVE_DATASET |
		      OT_CHANGED_THREAD_RLOC_ADDED)) == 0u) {
		return;
	}
	role = otThreadGetDeviceRole(ot);
	up = role == OT_DEVICE_ROLE_CHILD || role == OT_DEVICE_ROLE_ROUTER ||
	     role == OT_DEVICE_ROLE_LEADER;
	if (atomic_set(&attached, up) != (atomic_val_t)up) {
		if (!up) {
			st.detaches++;
		}
		k_sem_give(&wake);
	}
	if (up) {
		check_parent();
	}
}

static struct openthread_state_changed_callback state_cb = { .otCallback = on_state };

/**
 * @brief Rückruf von OpenThread: CoAP-Antwort nach resp kopieren und exchange() wecken.
 *
 * @param[in] ctx Nummer des Austauschs (gen); eine Antwort auf einen alten zählt nicht
 * @param[in] msg Antwort, nur bei OT_ERROR_NONE gültig
 * @param[in] info unbenutzt
 * @param[in] err OT_ERROR_NONE oder Grund, warum keine Antwort kam
 */
static void on_response(void *ctx, otMessage *msg, const otMessageInfo *info, otError err)
{
	ARG_UNUSED(info);
	if ((atomic_val_t)(uintptr_t)ctx != atomic_get(&gen)) {
		return;
	}
	resp.err = err;
	resp.len = 0;
	if (err == OT_ERROR_NONE) {
		resp.code = otCoapMessageGetCode(msg);
		resp.len = otMessageRead(msg, otMessageGetOffset(msg), resp.buf, sizeof(resp.buf));
	}
	k_sem_give(&resp_sem);
}

/**
 * @brief Rückruf von OpenThread: Antwort des Zeitabgleichs mit Empfangszeit an tsync geben.
 *
 * @param[in] ctx unbenutzt
 * @param[in] msg empfangenes UDP-Paket
 * @param[in] info unbenutzt
 */
static void on_sync(void *ctx, otMessage *msg, const otMessageInfo *info)
{
	uint64_t t4 = diag_now_us();
	uint8_t buf[NILM_SYNC_RESP_LEN + 1u];
	uint16_t n;

	ARG_UNUSED(ctx);
	ARG_UNUSED(info);
	n = otMessageRead(msg, otMessageGetOffset(msg), buf, sizeof(buf));
	(void)tsync_response(&ts, buf, n, t4); /* zählt ts.answered, darauf wartet sync_series() */
}

/**
 * @brief Adresse des Pi bestimmen: aus cfg, sonst CONFIG_NILM_SERVER_ADDR.
 *
 * @param[out] a Adresse
 * @return false, wenn keine hinterlegt ist
 */
static bool server_addr(otIp6Address *a)
{
	static const uint8_t none[16];

	if (memcmp(cfg.unit.server, none, sizeof(none)) != 0) {
		memcpy(a->mFields.m8, cfg.unit.server, sizeof(cfg.unit.server));
		return true;
	}
	return sizeof(CONFIG_NILM_SERVER_ADDR) > 1u &&
	       otIp6AddressFromString(CONFIG_NILM_SERVER_ADDR, a) == OT_ERROR_NONE;
}

/**
 * @brief Prüfen, ob Zugangsdaten zum Thread-Netz da sind (im Flash oder aus secrets.conf).
 *
 * @return true, wenn vorhanden
 */
static bool has_dataset(void)
{
	bool ok;

	openthread_mutex_lock();
	ok = otDatasetIsCommissioned(ot);
	openthread_mutex_unlock();
	/* ohne Datensatz im Flash gilt der aus secrets.conf, sofern gesetzt (E14) */
	return ok || sizeof(CONFIG_OPENTHREAD_NETWORKKEY) > 1u;
}

/**
 * @brief Abfrageabstand beim Parent setzen: kurz = schnelle Antworten, lang = wenig Strom.
 *
 * @param[in] ms Abstand in ms
 */
static void poll_period(uint32_t ms)
{
	openthread_mutex_lock();
	(void)otLinkSetPollPeriod(ot, ms);
	openthread_mutex_unlock();
}

/* ------------------------------------------------------------ CoAP */

/**
 * @brief CoAP-Nachricht mit Kopf, Pfad, Abfrage und Nutzlast füllen.
 *
 * @param[in,out] m leere Nachricht
 * @param[in] method OT_COAP_CODE_GET oder OT_COAP_CODE_POST
 * @param[in] path Ressource auf dem Pi, z. B. "e"
 * @param[in] query Abfrage oder NULL
 * @param[in] payload Nutzlast; NULL erlaubt, wenn len = 0
 * @param[in] len Länge der Nutzlast in Byte
 * @return OT_ERROR_NONE oder ein Fehler, dann muss der Aufrufer m freigeben
 */
static otError fill_request(otMessage *m, otCoapCode method, const char *path, const char *query,
			    const uint8_t *payload, uint16_t len)
{
	otError e;

	otCoapMessageInit(m, OT_COAP_TYPE_CONFIRMABLE, method);
	otCoapMessageGenerateToken(m, COAP_TOKEN_LEN);
	/* Reihenfolge der Optionen ist vorgeschrieben: Pfad (11), Format (12), Abfrage (15) */
	e = otCoapMessageAppendUriPathOptions(m, path);
	if (e == OT_ERROR_NONE && len > 0u) {
		e = otCoapMessageAppendContentFormatOption(
			m, OT_COAP_OPTION_CONTENT_FORMAT_OCTET_STREAM);
	}
	if (e == OT_ERROR_NONE && query != NULL) {
		e = otCoapMessageAppendUriQueryOptions(m, query);
	}
	if (e != OT_ERROR_NONE || len == 0u) {
		return e;
	}
	e = otCoapMessageSetPayloadMarker(m);
	return e == OT_ERROR_NONE ? otMessageAppend(m, payload, len) : e;
}

/**
 * @brief CoAP-Anfrage senden und auf die Antwort warten. Sie steht danach in resp.
 *
 * @param[in] method OT_COAP_CODE_GET oder OT_COAP_CODE_POST
 * @param[in] path Ressource auf dem Pi
 * @param[in] query Abfrage oder NULL
 * @param[in] payload Nutzlast oder NULL
 * @param[in] len Länge der Nutzlast in Byte
 * @retval 0 Antwort in resp, der CoAP-Code ist noch nicht geprüft
 * @retval -EIO nicht gesendet
 * @retval -ETIMEDOUT keine Antwort
 */
static int exchange(otCoapCode method, const char *path, const char *query, const uint8_t *payload,
		    uint16_t len)
{
	static const otCoapTxParameters tx = {
		.mAckTimeout = ACK_TIMEOUT_MS,
		.mAckRandomFactorNumerator = 1,
		.mAckRandomFactorDenominator = 1,
		.mMaxRetransmit = ACK_RETRANSMIT,
	};
	otMessageInfo mi = { .mPeerPort = COAP_PORT };
	otError e = OT_ERROR_NO_BUFS;
	uintptr_t g;
	otMessage *m;

	/*
	 * Neue Nummer und Semaphor unter der Sperre setzen: on_response() läuft unter derselben
	 * Sperre, also kann keine alte Antwort dazwischen das frisch geleerte Semaphor geben.
	 */
	openthread_mutex_lock();
	g = (uintptr_t)(atomic_inc(&gen) + 1);
	k_sem_reset(&resp_sem);
	/* die Antwort wartet beim Parent, bis die Einheit fragt; zurück stellt connected_step() */
	(void)otLinkSetPollPeriod(ot, cfg.op.poll_active_ms);
	m = server_addr(&mi.mPeerAddr) ? otCoapNewMessage(ot, NULL) : NULL;
	if (m != NULL) {
		e = fill_request(m, method, path, query, payload, len);
		if (e == OT_ERROR_NONE) {
			e = otCoapSendRequestWithParameters(ot, m, &mi, on_response, (void *)g, &tx);
		}
		if (e != OT_ERROR_NONE) {
			otMessageFree(m);
		}
	}
	openthread_mutex_unlock();

	if (e != OT_ERROR_NONE) {
		st.tx_errors++;
		LOG_WRN("POST/GET %s nicht gesendet (%d)", path, e);
		return -EIO;
	}
	if (k_sem_take(&resp_sem, K_MSEC(EXCHANGE_MS)) != 0 || resp.err != OT_ERROR_NONE) {
		(void)atomic_inc(&gen); /* eine noch eintreffende Antwort ist damit veraltet */
		st.tx_timeout++;
		return -ETIMEDOUT;
	}
	st.last_ack_us = diag_now_us();
	return 0;
}

/**
 * @brief CoAP-Code der letzten Antwort einordnen: 2.xx, 4.xx oder 5.xx.
 *
 * @return NET_OK, NET_REJECTED oder NET_LATER
 */
static enum net_result code_result(void)
{
	unsigned int class = (unsigned int)resp.code >> 5;

	return class == 2u ? NET_OK : class == 4u ? NET_REJECTED : NET_LATER;
}

/**
 * @brief Paket an den Pi senden und die Quittung lesen. Führt die Zähler.
 *
 * @param[in] path Ressource auf dem Pi
 * @param[in] payload kodiertes Paket
 * @param[in] len Länge aus nilm_*_encode(); negativ = Kodierfehler
 * @param[out] ack Quittung, nur bei NET_OK gültig
 * @return Ergebnis des Austauschs
 */
static enum net_result post(const char *path, const uint8_t *payload, int len, struct nilm_ack *ack)
{
	enum net_result r;
	int err;

	if (len < 0) {
		LOG_ERR("%s: Paket nicht kodierbar (%d)", path, len);
		return NET_REJECTED;
	}
	err = exchange(OT_COAP_CODE_POST, path, NULL, payload, (uint16_t)len);
	if (err) {
		return err == -EIO ? NET_LATER : NET_NO_ANSWER;
	}
	r = code_result();
	/* 2.xx ohne lesbare Quittung: nicht als gespeichert werten, später noch einmal */
	if (r == NET_OK && nilm_ack_decode(resp.buf, resp.len, ack) != NILM_PROTO_OK) {
		r = NET_LATER;
	}
	if (r != NET_OK) {
		st.tx_rejected++;
		LOG_WRN("%s: Antwort %u.%02u", path, (unsigned int)resp.code >> 5,
			(unsigned int)resp.code & 0x1Fu);
		return r;
	}
	st.tx_ok++;
	if (ack->flags & NILM_ACK_STATUS_REQUEST) {
		plan.want_status = true;
	}
	if (ack->flags & NILM_ACK_SYNC_NOW) {
		plan.want_sync = true;
	}
	return r;
}

/* ------------------------------------------------------------ Datenarten */
static uint8_t tx[NILM_MAX_PAYLOAD];
static uint32_t cur_seq;         /* letzte Nummer der Nachricht in Arbeit */
static struct nilm_status status; /* zuletzt erzeugte Statusmeldung */
static bool status_open;         /* sie ist noch nicht quittiert und nicht verworfen */
static atomic_val_t status_no;   /* Anforderung (status_req), die sie erfüllt */
static uint32_t hello_cfg;       /* cfg_gen(), dessen Werte das letzte Hello trägt */
static uint32_t rms_seq;         /* RMS-Reihe in Arbeit */
static uint8_t rms_first;        /* ihr erster noch nicht quittierter Zeitpunkt */
static uint32_t raw_id;          /* Fenster in Arbeit */
static uint16_t raw_offset;
static uint16_t cfg_ver_wanted;  /* Stand, den der Pi zuletzt angekündigt hat */
static uint16_t cfg_ver_refused; /* Stand, den diese Firmware nicht annehmen kann */

/**
 * @brief Neue Konfiguration anfordern, wenn der Pi einen anderen Stand meldet.
 *
 * @param[in] ack letzte Quittung des Pi
 */
static void check_cfg_ver(const struct nilm_ack *ack)
{
	if (ack->cfg_ver != 0u && ack->cfg_ver != cfg.cfg_ver && ack->cfg_ver != cfg_ver_refused) {
		cfg_ver_wanted = ack->cfg_ver;
		plan.want_config = true;
	}
}

/**
 * @brief Statusmeldung in status senden, neu erzeugt oder als Wiederholung.
 *
 * Sie bleibt offen, bis der Pi sie quittiert oder drop_message() sie verwirft.
 *
 * @return Ergebnis des Austauschs
 */
static enum net_result post_status(void)
{
	struct nilm_ack ack;
	enum net_result r = post("s", tx, nilm_status_encode(&status, tx, sizeof(tx)), &ack);

	if (r == NET_OK) {
		status_open = false;
		atomic_set(&status_done, status_no);
		check_cfg_ver(&ack);
	}
	return r;
}

/**
 * @brief Statusmeldung senden.
 *
 * Eine noch offene Meldung geht zuerst unverändert mit ihrer Nummer hinaus, sonst zählte der Pi
 * diese als Lücke. Was inzwischen neu angefordert wurde, holt connected_step() danach nach.
 *
 * @param[in] hello true = Hello, sonst regelmäßig oder Zustandswechsel
 * @return Ergebnis des Austauschs
 */
static enum net_result send_status(bool hello)
{
	enum net_result r;
	uint8_t before;

	/* Rest von vor einem Abriss; wird er abgelehnt, soll er das Hello nicht aufhalten */
	if (status_open && hello && status.kind != NILM_ST_HELLO) {
		r = post_status();
		if (r == NET_NO_ANSWER || r == NET_LATER) {
			return r;
		}
		status_open = false;
	}
	if (!status_open) {
		/* beides vor dem Füllen lesen: was danach kommt, braucht eine neue Meldung */
		status_no = atomic_get(&status_req);
		if (hello) {
			hello_cfg = cfg_gen();
		}
		before = status.state;
		status_fill(&status, hello ? NILM_ST_HELLO : NILM_ST_REGULAR);
		if (!hello && status.state != before) {
			status.kind = NILM_ST_CHANGE;
		}
		status_open = true;
	}
	return post_status();
}

/**
 * @brief Quittung in den Speicher übernehmen.
 *
 * Der Pi quittiert die letzte Nummer des Pakets; weniger heißt, er hat nicht alles gespeichert.
 *
 * @param[in] kind Ring, aus dem das Paket kam
 * @param[in] ack letzte Quittung des Pi
 * @return NET_OK oder NET_LATER, wenn die Nummer nicht passt
 */
static enum net_result settle(enum store_kind kind, const struct nilm_ack *ack)
{
	check_cfg_ver(ack);
	if (ack->ack_seq != cur_seq) {
		LOG_WRN("Quittung %u statt %u", ack->ack_seq, cur_seq);
		return NET_LATER;
	}
	store_ack(kind, cur_seq);
	return NET_OK;
}

/**
 * @brief Nächstes Bündel Events senden.
 *
 * @return Ergebnis; NET_OK auch, wenn nichts wartet
 */
static enum net_result send_events(void)
{
	static struct nilm_events m;
	struct nilm_ack ack;
	enum net_result r;

	if (store_events_peek(&m, net_plan_ev_max(cfg.op.max_payload)) != 0) {
		return store_pending(STORE_EV) ? NET_UNREADABLE : NET_OK;
	}
	m.unit_id = cfg.unit.unit_id;
	cur_seq = m.first_seq + m.count - 1u;
	r = post("e", tx, nilm_events_encode(&m, tx, sizeof(tx)), &ack);
	return r == NET_OK ? settle(STORE_EV, &ack) : r;
}

/**
 * @brief Nächste Reihe von Effektivwerten oder den nächsten Teil davon senden.
 *
 * Bei kleinem max_payload passt ein Eintrag nicht in ein Paket. Er geht dann in mehreren mit
 * derselben Nummer hinaus und gilt erst nach dem letzten als quittiert. Wie weit er ist, steht nur
 * im RAM: nach einem Neustart beginnt er von vorn, doppelte Zeitpunkte verwirft der Pi.
 *
 * @return Ergebnis; NET_OK auch, wenn nichts wartet
 */
static enum net_result send_rms(void)
{
	static struct nilm_rms m, part;
	struct nilm_ack ack;
	enum net_result r;

	if (store_rms_peek(&m) != 0) {
		return store_pending(STORE_RMS) ? NET_UNREADABLE : NET_OK;
	}
	m.unit_id = cfg.unit.unit_id;
	cur_seq = m.seq;
	if (m.seq != rms_seq || rms_first >= m.n) {
		rms_seq = m.seq;
		rms_first = 0;
	}
	net_plan_rms_part(&m, rms_first, net_plan_rms_max(cfg.op.max_payload, m.ch_mask), &part);
	r = post("r", tx, nilm_rms_encode(&part, tx, sizeof(tx)), &ack);
	if (r != NET_OK) {
		return r;
	}
	if (ack.ack_seq == cur_seq && rms_first + part.n < m.n) {
		rms_first += part.n;
		check_cfg_ver(&ack);
		return NET_OK;
	}
	return settle(STORE_RMS, &ack);
}

/**
 * @brief Nächstes Stück des ältesten Rohdatenfensters senden.
 *
 * Wo es weitergeht, sagt der Pi in der Quittung (FORMAT.md 5).
 *
 * @return Ergebnis; NET_OK auch, wenn nichts wartet
 */
static enum net_result send_raw(void)
{
	static struct nilm_raw m;
	struct store_raw_info w;
	struct nilm_ack ack;
	enum net_result r;

	if (store_raw_peek(&w) != 0) {
		return store_pending(STORE_RAW) ? NET_UNREADABLE : NET_OK;
	}
	if (w.raw_id != raw_id) {
		raw_id = w.raw_id;
		raw_offset = 0;
	}
	cur_seq = w.raw_id;
	m = (struct nilm_raw){
		.unit_id = cfg.unit.unit_id, .boot_id = w.boot_id, .raw_id = w.raw_id, .ch = w.ch,
		.fmt = NILM_RAW_FMT_INT24, .n_samples = w.n_samples, .t_first_us = w.t_first_us,
		.lsb_na = w.lsb_na, .offset = raw_offset,
		.count = MIN(net_plan_raw_max(cfg.op.max_payload), w.n_samples - raw_offset),
	};
	if (store_raw_read(raw_id, raw_offset, m.count, m.samples) != 0) {
		return NET_UNREADABLE;
	}
	r = post("w", tx, nilm_raw_encode(&m, tx, sizeof(tx)), &ack);
	if (r != NET_OK) {
		return r;
	}
	if (ack.ack_seq == raw_id) {
		return settle(STORE_RAW, &ack);
	}
	check_cfg_ver(&ack);
	/* Pi sagt, wo es weitergeht (FORMAT.md 5) */
	if (!ack.has_next_offset || ack.next_offset >= w.n_samples ||
	    ack.next_offset == raw_offset) {
		return NET_LATER;
	}
	raw_offset = ack.next_offset;
	return NET_OK;
}

/**
 * @brief Konfiguration vom Pi holen und übernehmen.
 *
 * Eine unlesbare oder ungültige wird vermerkt und nicht noch einmal geholt, sonst stieße jede
 * Quittung den Abruf wieder an. Erst ein neuer Stand auf dem Pi oder ein Neustart hebt das auf.
 *
 * @return Ergebnis des Austauschs
 */
static enum net_result fetch_config(void)
{
	static struct nilm_cfg m;
	const char *why = NULL;
	char query[24];
	int err;

	(void)snprintf(query, sizeof(query), "u=%u&v=%u", cfg.unit.unit_id, cfg.cfg_ver);
	err = exchange(OT_COAP_CODE_GET, "c", query, NULL, 0);
	if (err) {
		return err == -EIO ? NET_LATER : NET_NO_ANSWER;
	}
	if (resp.code != OT_COAP_CODE_CONTENT) {
		/* 2.03 aktuell, 4.04 nichts hinterlegt: nichts zu tun */
		return ((unsigned int)resp.code >> 5) == 5u ? NET_LATER : NET_OK;
	}
	err = nilm_cfg_decode(resp.buf, resp.len, &m);
	if (err != NILM_PROTO_OK) {
		LOG_ERR("Konfiguration %u unlesbar (%d)", cfg_ver_wanted, err);
		cfg_ver_refused = cfg_ver_wanted;
		return NET_OK;
	}
	err = cfg_apply_remote(&m, &why);
	if (err == -EINVAL) {
		LOG_ERR("Konfiguration %u abgelehnt: %s", m.cfg_ver, why);
		cfg_ver_refused = cfg_ver_wanted;
	} else if (err) {
		LOG_ERR("Konfiguration %u nicht gespeichert (%d), gilt nur bis zum Neustart",
			m.cfg_ver, err);
	} else {
		LOG_INF("Konfiguration %u übernommen", m.cfg_ver);
	}
	return NET_OK;
}

/* ------------------------------------------------------------ Zeitabgleich */

/**
 * @brief Ein Paket des Zeitabgleichs senden.
 *
 * @param[in] followup true = Nachtrag am Ende der Serie, false = Anfrage
 * @return true, wenn gesendet
 */
static bool sync_send(bool followup)
{
	otMessageInfo mi = { .mPeerPort = TSYNC_PORT };
	uint8_t buf[NILM_SYNC_REQ_LEN];
	otError e = OT_ERROR_NO_BUFS;
	otMessage *m;
	int n;

	openthread_mutex_lock();
	m = server_addr(&mi.mPeerAddr) ? otUdpNewMessage(ot, NULL) : NULL;
	/* t1 so spät wie möglich, nach dem Warten auf die Sperre */
	n = followup ? tsync_followup(&ts, buf, sizeof(buf))
		     : tsync_request(&ts, diag_now_us(), buf, sizeof(buf));
	if (m != NULL) {
		e = n > 0 ? otMessageAppend(m, buf, (uint16_t)n) : OT_ERROR_INVALID_ARGS;
		if (e == OT_ERROR_NONE) {
			e = otUdpSend(ot, &sync_sock, m, &mi);
		}
		if (e != OT_ERROR_NONE) {
			otMessageFree(m);
		}
	}
	openthread_mutex_unlock();
	return e == OT_ERROR_NONE;
}

/**
 * @brief Serie von TSYNC_N Anfragen für den Zeitabgleich senden, dann den Nachtrag.
 *
 * @return NET_OK, wenn mindestens eine Antwort kam, sonst NET_NO_ANSWER
 */
static enum net_result sync_series(void)
{
	uint32_t before = ts.answered;

	poll_period(TSYNC_POLL_MS);
	for (uint32_t i = 0; i < TSYNC_N && atomic_get(&attached); i++) {
		(void)sync_send(false);
		k_msleep((int32_t)(TSYNC_GAP_MS + sys_rand32_get() % (TSYNC_JITTER_MS + 1u)));
	}
	if (ts.answered == before) {
		return NET_NO_ANSWER;
	}
	(void)sync_send(true);
	return NET_OK;
}

/* ------------------------------------------------------------ Ablauf */

/**
 * @brief Geänderte Konfiguration übernehmen. Das neue Hello dazu löst connected_step() aus.
 */
static void reload_cfg(void)
{
	if (cfg_seen == cfg_gen()) {
		return;
	}
	cfg_seen = cfg_gen();
	cfg_get(&cfg);
	pcfg = (struct net_plan_cfg){
		.bundle_ms = cfg.op.bundle_ms, .sync_ms = cfg.op.sync_interval_s * 1000u,
		.status_ms = cfg.op.status_interval_s * 1000u, .max_payload = cfg.op.max_payload,
	};
}

/**
 * @brief Warten, bis die Zeit um ist oder jemand weckt. Füttert dabei den Watchdog.
 *
 * @param[in] ms höchste Wartezeit in ms
 */
static void wait_wake(uint32_t ms)
{
	int64_t end = k_uptime_get() + ms;

	for (;;) {
		int64_t left = end - k_uptime_get();

		diag_alive(DIAG_WDT_NET);
		if (left <= 0 || k_sem_take(&wake, K_MSEC(MIN(left, WDT_FEED_MS))) == 0) {
			return;
		}
	}
}

/**
 * @brief Thread-Netz einschalten: Link-Modus, Datensatz, Sendeleistung, Abfrageabstand.
 *
 * @return false ohne Datensatz oder Kennung oder bei einem Fehler
 */
static bool start_thread_stack(void)
{
	if (!has_dataset() || cfg.unit.unit_id == 0u) {
		return false;
	}
	/* openthread_run() setzt Link-Modus, Datensatz und schaltet IPv6 und Thread ein */
	if (openthread_run() != 0) {
		return false;
	}
	openthread_mutex_lock();
	(void)otPlatRadioSetTransmitPower(ot, CONFIG_NILM_NET_TX_POWER_DBM);
	(void)otLinkSetPollPeriod(ot, cfg.op.poll_idle_ms);
	openthread_mutex_unlock();
	return true;
}

/**
 * @brief Zustand GETRENNT: Anmeldung mit wachsendem Abstand versuchen, bis sie gelingt oder der
 *     Funk aus soll.
 */
static void detached_loop(void)
{
	uint32_t attempt = 0;

	st.state = NET_ST_DETACHED;
	while (!atomic_get(&attached) && atomic_get(&radio_on)) {
		int64_t end = k_uptime_get() + net_plan_backoff_ms(attempt);
		int64_t left = end - k_uptime_get();

		/* net_kick() weckt mit jedem neuen Eintrag, das darf den Abstand nicht verkürzen */
		while (left > 0 && !atomic_get(&attached) && atomic_get(&radio_on)) {
			wait_wake((uint32_t)left);
			left = end - k_uptime_get();
		}
		if (!atomic_get(&attached) && atomic_get(&radio_on)) {
			attempt++;
			openthread_mutex_lock();
			(void)otThreadBecomeChild(ot); /* BUSY, wenn OpenThread schon dabei ist */
			openthread_mutex_unlock();
		}
	}
}

/**
 * @brief Die von net_plan_next() gewählte Aufgabe ausführen.
 *
 * @param[in] a Aufgabe, nicht NET_WAIT
 * @return Ergebnis für net_plan_done()
 */
static enum net_result run_action(enum net_action a)
{
	switch (a) {
	case NET_HELLO:
		return send_status(true);
	case NET_STATUS:
		return send_status(false);
	case NET_CONFIG:
		return fetch_config();
	case NET_EVENTS:
		return send_events();
	case NET_SYNC:
		return sync_series();
	case NET_RMS:
		return send_rms();
	default:
		return send_raw();
	}
}

/**
 * @brief Dreimal abgelehnte Nachricht verwerfen, damit sie die folgenden nicht aufhält.
 *
 * @param[in] a Aufgabe, deren Nachricht verworfen wird
 */
static void drop_message(enum net_action a)
{
	st.tx_dropped++;
	if (a == NET_HELLO || a == NET_STATUS) {
		LOG_ERR("Status %u dreimal abgelehnt, verworfen", status.seq);
		status_open = false; /* der nächste bekommt eine neue Nummer */
		return;
	}
	LOG_ERR("Nachricht (Art %d, bis Nummer %u) dreimal abgelehnt, verworfen", a, cur_seq);
	if (a == NET_EVENTS) {
		store_ack(STORE_EV, cur_seq);
	} else if (a == NET_RMS) {
		store_ack(STORE_RMS, cur_seq);
	} else if (a == NET_RAW) {
		store_ack(STORE_RAW, cur_seq);
	}
}

/**
 * @brief Einen Schritt im angemeldeten Zustand ausführen: Hello, erster Zeitabgleich, dann die
 *     Sendeplanung.
 */
static void connected_step(void)
{
	enum net_action a;
	enum net_result r;
	uint32_t wait_ms;

	reload_cfg();
	if (st.state == NET_ST_DETACHED) {
		net_plan_attached(&plan);
		st.state = NET_ST_HELLO;
	} else if (hello_cfg != cfg_seen) {
		/* Kalibrierwerte stehen nur im Hello; der Pi braucht sie zu den neuen Daten */
		st.state = NET_ST_HELLO;
	}
	if (st.state == NET_ST_TIME) {
		/* auch ohne Antwort weiter: die Daten warten nicht auf die Uhr */
		atomic_clear(&req_sync); /* die Anmeldung zählt schon als neuer Parent */
		r = sync_series();
		(void)net_plan_done(&plan, &pcfg, NET_SYNC, r, k_uptime_get());
		st.state = NET_ST_RUN;
		return;
	}

	plan.want_hello = st.state == NET_ST_HELLO;
	if (atomic_get(&status_req) != status_no) {
		plan.want_status = true;
		plan.want_send = true;
	}
	if (atomic_clear(&req_sync)) {
		plan.want_sync = true;
	}
	plan.pending_ev = store_pending(STORE_EV);
	plan.pending_rms = store_pending(STORE_RMS);
	plan.pending_raw = store_pending(STORE_RAW);
	a = net_plan_next(&plan, &pcfg, k_uptime_get(), &wait_ms);
	if (a == NET_WAIT) {
		poll_period(cfg.op.poll_idle_ms);
		wait_wake(wait_ms);
		return;
	}
	r = run_action(a);
	if (net_plan_done(&plan, &pcfg, a, r, k_uptime_get())) {
		drop_message(a);
	}
	if (a == NET_HELLO && !plan.want_hello) {
		/* auch nach drei Ablehnungen: die Messdaten sollen nicht am Hello hängen */
		if (r == NET_OK) {
			LOG_INF("bei der Zentrale angemeldet");
		}
		st.state = NET_ST_TIME;
	}
}

/**
 * @brief Thread des Moduls: schaltet zwischen Funk aus, GETRENNT und angemeldet um.
 *
 * @param[in] p1 unbenutzt
 * @param[in] p2 unbenutzt
 * @param[in] p3 unbenutzt
 */
static void net_thread(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	for (;;) {
		diag_alive(DIAG_WDT_NET);
		if (!atomic_get(&radio_on)) {
			if (st.state != NET_ST_OFF) {
				openthread_mutex_lock();
				(void)otThreadSetEnabled(ot, false);
				openthread_mutex_unlock();
				st.state = NET_ST_OFF;
			}
			k_sem_give(&radio_off_sem);
			wait_wake(WDT_FEED_MS);
			continue;
		}
		if (st.state == NET_ST_OFF) {
			reload_cfg();
			if (!start_thread_stack()) {
				atomic_clear(&provisioned);
				wait_wake(WDT_FEED_MS); /* Shell setzt vielleicht gerade Datensatz oder Kennung */
				continue;
			}
			atomic_set(&provisioned, 1);
			openthread_mutex_lock();
			ts.unit_id = cfg.unit.unit_id;
			openthread_mutex_unlock();
			st.state = NET_ST_DETACHED;
		}
		if (!atomic_get(&attached)) {
			detached_loop();
			continue;
		}
		connected_step();
	}
}

static K_THREAD_STACK_DEFINE(net_stack, NET_STACK);
static struct k_thread net_tcb;

int net_start(void)
{
	otSockAddr local = { .mPort = 0 };
	k_tid_t tid;
	otError e;

	cfg_get(&cfg);
	tsync_init(&ts, cfg.unit.unit_id, store_boot_id());
	net_plan_init(&plan, k_uptime_get());
	atomic_set(&radio_on, 1);
	ot = openthread_get_default_instance();
	if (ot == NULL) {
		return -ENODEV;
	}
	openthread_mutex_lock();
	e = otCoapStart(ot, COAP_PORT);
	if (e == OT_ERROR_NONE) {
		e = otUdpOpen(ot, &sync_sock, on_sync, NULL);
	}
	if (e == OT_ERROR_NONE) {
		e = otUdpBind(ot, &sync_sock, &local, OT_NETIF_THREAD);
	}
	openthread_mutex_unlock();
	if (e != OT_ERROR_NONE) {
		LOG_ERR("CoAP/UDP nicht gestartet (%d)", e);
		return -EIO;
	}
	(void)openthread_state_changed_callback_register(&state_cb);
	atomic_set(&provisioned, has_dataset());
	tid = k_thread_create(&net_tcb, net_stack, K_THREAD_STACK_SIZEOF(net_stack), net_thread, NULL,
			      NULL, NULL, NET_PRIORITY, 0, K_NO_WAIT);
	(void)k_thread_name_set(tid, "net");
	return 0;
}

bool net_provisioned(void)
{
	return atomic_get(&provisioned) != 0;
}

void net_kick(void)
{
	k_sem_give(&wake);
}

void net_send_now(bool with_sync)
{
	if (with_sync) {
		atomic_set(&req_sync, 1);
	}
	(void)atomic_inc(&status_req);
	k_sem_give(&wake);
}

void net_radio(bool on, uint32_t timeout_ms)
{
	if (on) {
		atomic_set(&radio_on, 1);
		k_sem_give(&wake);
		return;
	}
	if (st.state == NET_ST_RUN) {
		/*
		 * Auf die Quittung genau dieser Meldung warten: Eine zu Events oder zu einem
		 * älteren Status hieße nicht, dass der Pi den letzten Zustand kennt.
		 */
		atomic_val_t no = atomic_inc(&status_req) + 1;
		int64_t end = k_uptime_get() + timeout_ms;

		k_sem_give(&wake);
		while ((int32_t)(atomic_get(&status_done) - no) < 0 && k_uptime_get() < end) {
			k_msleep(100);
		}
	}
	k_sem_reset(&radio_off_sem);
	atomic_clear(&radio_on);
	k_sem_give(&wake);
	(void)k_sem_take(&radio_off_sem, K_MSEC(EXCHANGE_MS + 1000u));
}

void net_info_get(struct net_info *info)
{
	otRouterInfo parent;
	uint64_t now;

	*info = st;
	if (ot == NULL) {
		return;
	}
	openthread_mutex_lock();
	now = diag_now_us(); /* erst mit Sperre: sonst kann last_ok_us jünger sein als now */
	info->mac_retry = otLinkGetCounters(ot)->mTxRetry;
	info->cca_fail = otLinkGetCounters(ot)->mTxErrCca;
	info->rloc16 = otThreadGetRloc16(ot);
	info->last_sync_us = ts.last_ok_us;
	info->sync_sent = ts.sent;
	info->sync_answered = ts.answered;
	info->utc_ns = ts.last_ok_us ? ts.last_utc_ns + (now - ts.last_ok_us) * 1000u : 0u;
	if (atomic_get(&attached) && otThreadGetParentInfo(ot, &parent) == OT_ERROR_NONE) {
		info->parent_rloc16 = parent.mRloc16;
		(void)otThreadGetParentAverageRssi(ot, &info->rssi_dbm);
	}
	openthread_mutex_unlock();
}
