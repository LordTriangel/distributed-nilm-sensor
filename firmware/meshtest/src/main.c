/*
 * Mesh-Testknoten (vorläufiger Architekturtest, 16.11.2026)
 *
 * - Zeitabgleich nach SOFTWARE-UMSETZUNGSPLAN 8.3 (UDP 5690, vier Zeitstempel,
 *   t4 reist mit der Folgeanfrage).
 * - Simulierte Schaltereignisse (UDP 5691): Zeitstempel auf der Einheitenuhr,
 *   Quittung vom Pi, Wiederholung bei Ausbleiben (Stop-and-wait).
 * - Herzschlag ohne Wiederholung (roher Paketverlust, Ausfallzeiten, Parent,
 *   RSSI). Der Pi quittiert ihn; das zeigt nur die Anzeige des Reichweitentests.
 * - Ereignisquelle: Trigger-Pin (Ausgang = Generator, Eingang = Flanken-ISR)
 *   oder Shell-Kommando.
 *
 * Netzsteuerung über die OpenThread-Shell ("ot ..."), Test über "mt ...".
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/logging/log.h>
#include <zephyr/random/random.h>
#include <zephyr/settings/settings.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/reboot.h>
#include <stdlib.h>
#include <string.h>

#include <openthread.h>
#include <openthread/dataset.h>
#include <openthread/ip6.h>
#include <openthread/link.h>
#include <openthread/message.h>
#include <openthread/platform/radio.h>
#include <zephyr/sys/util.h>
#include <openthread/thread.h>
#include <openthread/udp.h>

LOG_MODULE_REGISTER(mt, LOG_LEVEL_INF);

#define PORT_SYNC 5690
#define PORT_DATA 5691 /* Ereignisse und Herzschläge */
#define PROTO_VER 1    /* Testformat, nicht das Format aus proto/FORMAT.md */

/* Pakettypen, Gegenstelle: tools/meshtest/mt_server.py */
#define T_SYNC_REQ  1
#define T_SYNC_RSP  2
#define T_SYNC_FIN  3 /* Nachtrag: liefert nur das letzte t4 */
#define T_EVENT     10
#define T_EVENT_ACK 11
#define T_HB        12
#define T_HB_ACK    13

#define EVQ_LEN     128 /* Ereignisse, die ein Netzausfall überbrücken darf */
#define EV_MAX_TRY  6   /* Sendeversuche je Ereignis */

/* Einstellungen, liegen als Ganzes unter "mt/cfg" im Flash */
struct mt_cfg {
	otIp6Address server;
	uint8_t have_server;
	uint8_t pin_mode;        /* 0 aus, 1 Ausgang (Generator), 2 Eingang */
	uint16_t hb_ms;          /* Herzschlag, 0 = aus */
	uint16_t sync_period_s;  /* Abstand der Serien, 0 = aus */
	uint8_t sync_n;          /* Anfragen je Serie */
	uint16_t sync_gap_ms;    /* Abstand in der Serie */
	uint16_t sync_poll_ms;   /* Poll-Periode während der Serie (nur SED), 0 = nicht ändern */
	uint16_t fast_poll_ms;   /* Poll-Periode bei offenem Austausch (nur SED), 0 = nicht ändern */
	uint16_t ack_ms;         /* Wartezeit auf Quittung, erster Versuch */
	uint16_t gen_min_ms;     /* Generator: Abstand min/max, 0 = aus */
	uint16_t gen_max_ms;
	int8_t txpower;          /* dBm, beim Start gesetzt */
	uint8_t have_deny;       /* 1 = Nachbar mit dieser EUI-64 ignorieren (Parent-Wahl erzwingen) */
	uint8_t deny[8];
} __packed;

static struct mt_cfg cfg = {
	.hb_ms = 1000, .sync_period_s = 30, .sync_n = 8, .sync_gap_ms = 150,
	.sync_poll_ms = 20, .fast_poll_ms = 100, .ack_ms = 1500, .txpower = 8,
};

static struct otInstance *ot;

/**
 * @brief Sendeleistung und Nachbarfilter aus cfg in OpenThread übernehmen.
 *
 * Aufruf mit gehaltenem OT-Mutex. Löscht dabei jeden Filtereintrag, auch einen über
 * "ot macfilter" gesetzten.
 */
static void radio_apply(void)
{
	otExtAddress a;

	(void)otPlatRadioSetTransmitPower(ot, cfg.txpower);
	otLinkFilterClearAddresses(ot);
	if (cfg.have_deny) {
		memcpy(a.m8, cfg.deny, 8);
		(void)otLinkFilterAddAddress(ot, &a);
		otLinkFilterSetAddressMode(ot, OT_MAC_FILTER_ADDRESS_MODE_DENYLIST);
	} else {
		otLinkFilterSetAddressMode(ot, OT_MAC_FILTER_ADDRESS_MODE_DISABLED);
	}
}

/* Ein Schaltereignis */
struct ev {
	uint64_t t_us; /* Einheitenzeit in us */
	uint32_t seq;  /* fortlaufend ab 1 seit dem Start */
	uint16_t trig; /* laufende Nummer der Flanke bzw. des Markers */
	uint8_t src;   /* 1 Pin-Ausgang, 2 Pin-Eingang, 3 Shell, 4 Marker-Taster */
	uint8_t level; /* Pegel nach der Flanke */
};

static struct otInstance *ot;
static otUdpSocket sock;
static uint32_t boot_id; /* Zufallszahl je Start, trennt die Zeitepochen beim Auswerten */
static const uint16_t unit_id = CONFIG_MT_UNIT_ID;

static const struct gpio_dt_spec trig = GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), trig_gpios);
static struct gpio_callback trig_cb;

/* Ereignis-Warteschlange (ISR schreibt, Workqueue liest) */
K_MSGQ_DEFINE(evq, sizeof(struct ev), EVQ_LEN, 4);
static struct ev cur;       /* Ereignis, dessen Quittung aussteht */
static bool cur_valid;
static uint8_t cur_try;     /* 0 = erster Versuch */
static uint32_t ev_seq;
static uint16_t trig_cnt;

/* Zeitabgleich */
static uint16_t sync_seq;
static uint16_t sync_prev_seq = 0xFFFF; /* letzte beantwortete Anfrage, 0xFFFF = keine */
static uint64_t sync_prev_t4;           /* Empfangszeit ihrer Antwort in us */
static uint8_t sync_left;               /* offene Anfragen der Serie */
static bool sync_active;

/* Zähler seit dem Start */
static struct {
	uint32_t ev_tx, ev_retx, ev_acked, ev_failed, ev_dropped;
	uint32_t sync_tx, sync_rx, hb_tx, tx_err;
	uint32_t detach_cnt, parent_changes;
	uint64_t t_detach_us, t_attach_us;
	uint32_t last_outage_ms; /* Dauer des letzten Abrisses */
} cnt;

static uint32_t hb_seq;
/* Reichweitentest: Quittungen der letzten 20 Herzschläge, Laufzeit, Marker */
#define HB_WIN 20
static uint32_t hb_ack_mask; /* Bit k = Herzschlag vor k Schlägen quittiert, Bit 0 = jüngster */
static uint64_t hb_t_send;
static uint32_t hb_rtt_ms;
static uint16_t marker_cnt;
/* Poll-Periode ohne offenen Austausch, 0 = Standard; mit Anzeige kürzer, damit die
 * Quittungen der Herzschläge rechtzeitig für das Fenster ankommen
 */
#define BASE_POLL_MS (IS_ENABLED(CONFIG_MT_OLED) ? 300 : 0)
static uint8_t last_role;
static uint16_t last_parent = 0xFFFF; /* RLOC16, 0xFFFF = noch keiner */

static void ev_work_fn(struct k_work *w);
static void sync_work_fn(struct k_work *w);
static void hb_work_fn(struct k_work *w);
static void gen_work_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(ev_work, ev_work_fn);
static K_WORK_DELAYABLE_DEFINE(sync_work, sync_work_fn);
static K_WORK_DELAYABLE_DEFINE(hb_work, hb_work_fn);
static K_WORK_DELAYABLE_DEFINE(gen_work, gen_work_fn);

/**
 * @brief Einheitenzeit lesen; Grundlage aller Zeitstempel des Tests.
 *
 * Auch im Interrupt aufrufbar.
 *
 * @return Zeit seit dem Start in us (Auflösung: ein Tick des Kernels)
 */
static inline uint64_t now_us(void)
{
	return k_ticks_to_us_floor64(k_uptime_ticks());
}

/**
 * @brief Prüfen, ob der Knoten als Sleepy End Device (SED) läuft.
 *
 * @return true, wenn der Empfänger im Leerlauf aus ist und der Knoten beim Parent pollt
 */
static bool is_sleepy(void)
{
	return !otThreadGetLinkMode(ot).mRxOnWhenIdle;
}

/**
 * @brief Poll-Periode an den laufenden Austausch anpassen (nur SED, sonst ohne Wirkung).
 *
 * Aufruf mit gehaltenem OT-Mutex. Vorrang: Zeitabgleich, dann offenes Ereignis, dann
 * BASE_POLL_MS. Schnelles Pollen verkürzt nur die Wartezeit auf Antworten: der Parent hält sie
 * zurück, bis das SED fragt.
 */
static void poll_update(void)
{
	uint32_t p = BASE_POLL_MS;

	if (!is_sleepy()) {
		return;
	}
	if (sync_active && cfg.sync_poll_ms) {
		p = cfg.sync_poll_ms;
	} else if (cur_valid && cfg.fast_poll_ms) {
		p = cfg.fast_poll_ms;
	}
	(void)otLinkSetPollPeriod(ot, p); /* 0 = Standard aus dem Child-Timeout bzw. Kconfig */
}

/**
 * @brief Nutzlast als UDP-Paket an den Testserver (cfg.server) schicken.
 *
 * Aufruf mit gehaltenem OT-Mutex. Zählt Fehler in cnt.tx_err, außer wenn kein Server gesetzt ist.
 *
 * @param[in] port Zielport, PORT_SYNC oder PORT_DATA
 * @param[in] buf Nutzlast
 * @param[in] len Länge in Byte
 * @retval 0 an OpenThread übergeben; das heißt nicht, dass das Paket ankommt
 * @retval -ENOTCONN keine Serveradresse gesetzt
 * @retval -ENOMEM kein Nachrichtenpuffer frei
 * @retval -EIO OpenThread hat das Paket abgelehnt
 */
static int udp_send(uint16_t port, const uint8_t *buf, uint16_t len)
{
	otMessageInfo mi;
	otMessage *m;
	otError e;

	if (!cfg.have_server) {
		return -ENOTCONN;
	}
	m = otUdpNewMessage(ot, NULL);
	if (!m) {
		cnt.tx_err++;
		return -ENOMEM;
	}
	e = otMessageAppend(m, buf, len);
	if (e == OT_ERROR_NONE) {
		memset(&mi, 0, sizeof(mi));
		mi.mPeerAddr = cfg.server;
		mi.mPeerPort = port;
		e = otUdpSend(ot, &sock, m, &mi);
	}
	if (e != OT_ERROR_NONE) {
		otMessageFree(m);
		cnt.tx_err++;
		return -EIO;
	}
	return 0;
}

/**
 * @brief Gemeinsamen Paketkopf schreiben: Version, Typ, unit_id, boot_id (8 Byte, Little-Endian).
 *
 * @param[out] p Ziel, mindestens 8 Byte
 * @param[in] type Pakettyp, T_*
 * @return Zeiger hinter den Kopf
 */
static uint8_t *put_hdr(uint8_t *p, uint8_t type)
{
	*p++ = PROTO_VER;
	*p++ = type;
	sys_put_le16(unit_id, p);
	p += 2;
	sys_put_le32(boot_id, p);
	p += 4;
	return p;
}

/* ---------- Zeitabgleich ---------- */

/**
 * @brief Anfrage oder Nachtrag des Zeitabgleichs senden (28 Byte).
 *
 * t4 einer Antwort kennt nur die Einheit; es reist deshalb als sync_prev_t4 im nächsten Paket mit.
 * Aufruf aus der System-Workqueue, nimmt den OT-Mutex.
 *
 * @param[in] type T_SYNC_REQ (der Pi antwortet) oder T_SYNC_FIN (letztes t4, ohne Antwort)
 */
static void sync_send(uint8_t type)
{
	uint8_t b[28];
	uint8_t *p = put_hdr(b, type);

	sys_put_le16(sync_seq, p);
	p += 2;
	sys_put_le16(sync_prev_seq, p);
	p += 2;
	openthread_mutex_lock();
	sys_put_le64(now_us(), p); /* t1 unmittelbar vor dem Senden */
	p += 8;
	sys_put_le64(sync_prev_t4, p);
	if (udp_send(PORT_SYNC, b, sizeof(b)) == 0) {
		cnt.sync_tx++;
	}
	openthread_mutex_unlock();
}

/**
 * @brief Zeitabgleich-Serie abarbeiten; System-Workqueue, ein Schritt je Aufruf.
 *
 * Ablauf: Serie öffnen und Poll-Periode senken, cfg.sync_n Anfragen im Abstand
 * cfg.sync_gap_ms, dann Nachtrag und Pause von cfg.sync_period_s. Ohne Netz oder Server fällt
 * die Serie aus, und der nächste Versuch folgt nach der Pause.
 *
 * @param[in] w unbenutzt
 */
static void sync_work_fn(struct k_work *w)
{
	ARG_UNUSED(w);

	if (!sync_active) {
		if (cfg.sync_n == 0 || !cfg.have_server || last_role < OT_DEVICE_ROLE_CHILD) {
			goto resched;
		}
		sync_active = true;
		sync_left = cfg.sync_n;
		openthread_mutex_lock();
		poll_update();
		openthread_mutex_unlock();
		/* dem Parent Zeit geben, die neue Poll-Periode zu sehen */
		k_work_reschedule(&sync_work, K_MSEC(50));
		return;
	}

	if (sync_left > 0) {
		sync_left--;
		sync_seq++;
		sync_send(T_SYNC_REQ);
		/* Zufallsanteil, damit Knoten nicht im Gleichtakt senden */
		k_work_reschedule(&sync_work,
				  K_MSEC(cfg.sync_gap_ms + sys_rand32_get() % 40));
		return;
	}

	/* Abschluss: letztes t4 nachliefern */
	sync_send(T_SYNC_FIN);
	sync_active = false;
	openthread_mutex_lock();
	poll_update();
	openthread_mutex_unlock();
resched:
	if (cfg.sync_period_s) {
		k_work_reschedule(&sync_work, K_SECONDS(cfg.sync_period_s));
	}
}

/* ---------- Ereignisse ---------- */

/**
 * @brief Das offene Ereignis cur senden (36 Byte), Nummer des Versuchs aus cur_try.
 *
 * Jeder Versuch trägt denselben Ereignis-Zeitstempel, aber seine eigene Sendezeit. Aufruf aus
 * der System-Workqueue, nimmt den OT-Mutex.
 */
static void ev_send_cur(void)
{
	uint8_t b[36];
	uint8_t *p = put_hdr(b, T_EVENT);

	sys_put_le32(cur.seq, p);
	p += 4;
	sys_put_le64(cur.t_us, p);
	p += 8;
	*p++ = cur.src;
	*p++ = cur.level;
	sys_put_le16(cur.trig, p);
	p += 2;
	*p++ = cur_try;
	*p++ = (uint8_t)k_msgq_num_used_get(&evq);
	sys_put_le16(0, p);
	p += 2;
	openthread_mutex_lock();
	sys_put_le64(now_us(), p); /* Sendezeit dieses Versuchs */
	if (udp_send(PORT_DATA, b, sizeof(b)) == 0) {
		cnt.ev_tx++;
		if (cur_try) {
			cnt.ev_retx++;
		}
	}
	poll_update();
	openthread_mutex_unlock();
}

/**
 * @brief Ereignisse einzeln senden und auf Quittung warten (Stop-and-wait); System-Workqueue.
 *
 * Läuft sofort nach einem neuen Ereignis oder einer Quittung, sonst nach Ablauf der Wartezeit.
 * Nach EV_MAX_TRY Versuchen wird das Ereignis aufgegeben (cnt.ev_failed). Solange die Verbindung
 * fehlt, zählen Versuche nicht, und das Ereignis bleibt liegen.
 *
 * @param[in] w unbenutzt
 */
static void ev_work_fn(struct k_work *w)
{
	ARG_UNUSED(w);

	if (cur_valid) {
		/* Quittung blieb aus */
		if (++cur_try >= EV_MAX_TRY) {
			cnt.ev_failed++;
			cur_valid = false;
		}
	}
	if (!cur_valid) {
		if (k_msgq_get(&evq, &cur, K_NO_WAIT) != 0) {
			openthread_mutex_lock();
			poll_update();
			openthread_mutex_unlock();
			return;
		}
		cur_valid = true;
		cur_try = 0;
	}
	if (last_role < OT_DEVICE_ROLE_CHILD || !cfg.have_server) {
		/* nicht verbunden: Versuch nicht zählen, später erneut */
		if (cur_try) {
			cur_try--;
		}
		k_work_reschedule(&ev_work, K_MSEC(500));
		return;
	}
	ev_send_cur();
	/* Wartezeit verdoppelt sich je Versuch, höchstens auf das Achtfache */
	k_work_reschedule(&ev_work, K_MSEC((uint32_t)cfg.ack_ms << MIN(cur_try, 3)));
}

/**
 * @brief Ereignis nummerieren und in die Warteschlange stellen, ohne zu blockieren.
 *
 * Auch im Interrupt aufrufbar. Ist die Schlange voll, geht das Ereignis verloren
 * (cnt.ev_dropped); seine Nummer ist dann verbraucht, die Lücke ist beim Empfänger sichtbar.
 *
 * @param[in] t_us Zeitpunkt des Ereignisses, Einheitenzeit in us
 * @param[in] src Quelle: 1 Pin-Ausgang, 2 Pin-Eingang, 3 Shell, 4 Marker-Taster
 * @param[in] level Pegel nach der Flanke, 0 ohne Pin
 * @param[in] trig_no laufende Nummer der Flanke bzw. des Markers
 */
static void ev_push(uint64_t t_us, uint8_t src, uint8_t level, uint16_t trig_no)
{
	struct ev e = { .t_us = t_us, .src = src, .level = level, .trig = trig_no };

	e.seq = ++ev_seq;
	if (k_msgq_put(&evq, &e, K_NO_WAIT) != 0) {
		cnt.ev_dropped++;
		return;
	}
	if (!cur_valid) {
		k_work_reschedule(&ev_work, K_NO_WAIT);
	}
}

/**
 * @brief Interrupt: Flanke am Trigger-Pin (Eingang) als Ereignis mit Zeitstempel melden.
 *
 * Die Zeit wird als Erstes gelesen, damit der Rest der ISR sie nicht verschiebt.
 *
 * @param[in] dev unbenutzt
 * @param[in] cb unbenutzt
 * @param[in] pins unbenutzt
 */
static void trig_isr(const struct device *dev, struct gpio_callback *cb, uint32_t pins)
{
	uint64_t t = now_us();

	ARG_UNUSED(dev);
	ARG_UNUSED(cb);
	ARG_UNUSED(pins);
	ev_push(t, 2, gpio_pin_get_dt(&trig), ++trig_cnt);
}

/**
 * @brief Generator: Trigger-Pin umschalten und die Flanke als Ereignis melden; System-Workqueue.
 *
 * Plant sich mit zufälligem Abstand cfg.gen_min_ms bis cfg.gen_max_ms neu ein. Endet von
 * selbst, wenn der Pin kein Ausgang mehr ist oder der Generator abgeschaltet wurde.
 *
 * @param[in] w unbenutzt
 */
static void gen_work_fn(struct k_work *w)
{
	static uint8_t level;
	unsigned int key;
	uint64_t t;

	ARG_UNUSED(w);
	if (cfg.pin_mode != 1 || cfg.gen_max_ms == 0) {
		return;
	}
	level ^= 1;
	/* ohne Unterbrechung, damit der Zeitstempel zur Flanke passt */
	key = irq_lock();
	gpio_pin_set_dt(&trig, level);
	t = now_us();
	irq_unlock(key);
	ev_push(t, 1, level, ++trig_cnt);
	k_work_reschedule(&gen_work, K_MSEC(cfg.gen_min_ms +
		sys_rand32_get() % (cfg.gen_max_ms - cfg.gen_min_ms + 1)));
}

/**
 * @brief Trigger-Pin nach cfg.pin_mode einrichten und bei Bedarf den Generator starten.
 */
static void pin_apply(void)
{
	if (!gpio_is_ready_dt(&trig)) {
		return;
	}
	gpio_pin_interrupt_configure_dt(&trig, GPIO_INT_DISABLE);
	if (cfg.pin_mode == 1) {
		gpio_pin_configure_dt(&trig, GPIO_OUTPUT_INACTIVE);
		if (cfg.gen_max_ms) {
			k_work_reschedule(&gen_work, K_MSEC(cfg.gen_max_ms));
		}
	} else if (cfg.pin_mode == 2) {
		gpio_pin_configure_dt(&trig, GPIO_INPUT | GPIO_PULL_DOWN);
		gpio_pin_interrupt_configure_dt(&trig, GPIO_INT_EDGE_BOTH);
	} else {
		gpio_pin_configure_dt(&trig, GPIO_DISCONNECTED);
	}
}

/* ---------- Herzschlag ---------- */

/**
 * @brief Herzschlag mit Netzzustand und Zählern senden (54 Byte); System-Workqueue.
 *
 * Plant sich vor allem anderen neu ein, damit der Takt cfg.hb_ms nicht von der Sendedauer
 * abhängt. Ohne Netz oder Server wird nichts gesendet und keine Nummer verbraucht: Lücken in
 * hb_seq beim Empfänger sind also Paketverluste, keine Abrisse. Nimmt den OT-Mutex.
 *
 * @param[in] w unbenutzt
 */
static void hb_work_fn(struct k_work *w)
{
	uint8_t b[64];
	uint8_t *p = put_hdr(b, T_HB);
	int8_t rssi_avg = 127, rssi_last = 127; /* 127 = unbekannt */
	otRouterInfo pi;
	uint16_t parent = 0xFFFF;

	ARG_UNUSED(w);
	if (cfg.hb_ms == 0) {
		return;
	}
	k_work_reschedule(&hb_work, K_MSEC(cfg.hb_ms));
	if (last_role < OT_DEVICE_ROLE_CHILD || !cfg.have_server) {
		return;
	}
	openthread_mutex_lock();
	if (otThreadGetParentInfo(ot, &pi) == OT_ERROR_NONE) {
		parent = pi.mRloc16;
		(void)otThreadGetParentAverageRssi(ot, &rssi_avg);
		(void)otThreadGetParentLastRssi(ot, &rssi_last);
	}
	sys_put_le32(++hb_seq, p);
	p += 4;
	sys_put_le64(now_us(), p);
	p += 8;
	*p++ = last_role;
	*p++ = is_sleepy();
	sys_put_le16(otThreadGetRloc16(ot), p);
	p += 2;
	sys_put_le16(parent, p);
	p += 2;
	*p++ = (uint8_t)rssi_avg;
	*p++ = (uint8_t)rssi_last;
	sys_put_le16((uint16_t)cnt.detach_cnt, p);
	p += 2;
	sys_put_le16((uint16_t)cnt.parent_changes, p);
	p += 2;
	sys_put_le32(cnt.last_outage_ms, p);
	p += 4;
	sys_put_le16((uint16_t)cnt.ev_retx, p);
	p += 2;
	sys_put_le16((uint16_t)cnt.ev_failed, p);
	p += 2;
	sys_put_le16((uint16_t)cnt.tx_err, p);
	p += 2;
	sys_put_le16((uint16_t)cnt.ev_dropped, p);
	p += 2;
	sys_put_le16(marker_cnt, p);
	p += 2;
	{
		/* MAC-Zähler: trennt "Kanal belegt" (CCA) von "keine Quittung" (Wiederholung) */
		const otMacCounters *mc = otLinkGetCounters(ot);

		sys_put_le16((uint16_t)mc->mTxTotal, p);
		p += 2;
		sys_put_le16((uint16_t)mc->mTxRetry, p);
		p += 2;
		sys_put_le16((uint16_t)mc->mTxErrCca, p);
		p += 2;
		sys_put_le16((uint16_t)(mc->mTxErrAbort + mc->mTxErrBusyChannel), p);
		p += 2;
	}
	/* Fenster weiterschieben: der neue Herzschlag belegt Bit 0, noch ohne Quittung */
	hb_ack_mask <<= 1;
	hb_t_send = now_us();
	if (udp_send(PORT_DATA, b, (uint16_t)(p - b)) == 0) {
		cnt.hb_tx++;
	}
	openthread_mutex_unlock();
}

/* ---------- Empfang (OT-Thread, Mutex gehalten) ---------- */

/**
 * @brief Rückruf von OpenThread: Antworten des Testservers auswerten.
 *
 * Läuft im OT-Thread mit gehaltenem Mutex. Die Empfangszeit wird als Erstes gelesen; sie ist t4 des
 * Zeitabgleichs. Fremde oder zu kurze Pakete werden still verworfen.
 *
 * @param[in] ctx unbenutzt
 * @param[in] msg empfangenes Paket
 * @param[in] info Absender; der Quellport trennt Zeitabgleich und Daten
 */
static void udp_rx(void *ctx, otMessage *msg, const otMessageInfo *info)
{
	uint64_t t4 = now_us();
	uint8_t b[40];
	uint16_t n;

	ARG_UNUSED(ctx);
	n = otMessageRead(msg, otMessageGetOffset(msg), b, sizeof(b));
	if (n < 12 || b[0] != PROTO_VER) {
		return;
	}
	if (info->mPeerPort == PORT_SYNC && b[1] == T_SYNC_RSP) {
		sync_prev_seq = sys_get_le16(&b[8]);
		sync_prev_t4 = t4;
		cnt.sync_rx++;
	} else if (info->mPeerPort == PORT_DATA && b[1] == T_HB_ACK) {
		uint32_t age = hb_seq - sys_get_le32(&b[8]); /* wie viele Schläge zurück */

		if (age < 32) {
			hb_ack_mask |= BIT(age);
		}
		if (age == 0) {
			hb_rtt_ms = (uint32_t)((t4 - hb_t_send) / 1000);
		}
	} else if (info->mPeerPort == PORT_DATA && b[1] == T_EVENT_ACK) {
		/* verspätete Quittungen früherer Ereignisse passen nicht zu cur und zählen nicht */
		if (cur_valid && sys_get_le32(&b[8]) == cur.seq) {
			cnt.ev_acked++;
			cur_valid = false;
			k_work_reschedule(&ev_work, K_NO_WAIT);
		}
	}
}

/**
 * @brief Rückruf von OpenThread: Abrisse, Ausfalldauer und Wechsel des Parent zählen.
 *
 * Läuft im OT-Thread mit gehaltenem Mutex. Nach einem (Wieder-)Beitritt startet 200 ms später eine
 * Zeitabgleich-Serie.
 *
 * @param[in] flags was sich geändert hat, OT_CHANGED_*
 * @param[in] user unbenutzt
 */
static void state_cb(otChangedFlags flags, void *user)
{
	ARG_UNUSED(user);

	if (flags & OT_CHANGED_THREAD_ROLE) {
		uint8_t role = otThreadGetDeviceRole(ot);
		uint64_t t = now_us();

		if (role >= OT_DEVICE_ROLE_CHILD && last_role < OT_DEVICE_ROLE_CHILD) {
			cnt.t_attach_us = t;
			if (cnt.t_detach_us) {
				cnt.last_outage_ms = (uint32_t)((t - cnt.t_detach_us) / 1000);
			}
			/* nach (Wieder-)Beitritt sofort Zeit abgleichen */
			if (!sync_active) {
				k_work_reschedule(&sync_work, K_MSEC(200));
			}
		} else if (role < OT_DEVICE_ROLE_CHILD && last_role >= OT_DEVICE_ROLE_CHILD) {
			cnt.t_detach_us = t;
			cnt.detach_cnt++;
		}
		LOG_INF("Rolle %u -> %u bei %llu us", last_role, role, t);
		last_role = role;
	}
	if (flags & (OT_CHANGED_THREAD_ROLE | OT_CHANGED_THREAD_PARTITION_ID |
		     OT_CHANGED_THREAD_RLOC_ADDED)) {
		otRouterInfo pi;

		if (otThreadGetParentInfo(ot, &pi) == OT_ERROR_NONE &&
		    pi.mRloc16 != last_parent) {
			if (last_parent != 0xFFFF) {
				cnt.parent_changes++;
			}
			LOG_INF("Parent 0x%04x -> 0x%04x", last_parent, pi.mRloc16);
			last_parent = pi.mRloc16;
		}
	}
}

#if defined(CONFIG_MT_OLED)
/* ---------- Reichweitentest: OLED und Marker-Taster ---------- */
#include <zephyr/display/cfb.h>
#include <zephyr/drivers/display.h>
#include <stdio.h>

static const struct device *const oled = DEVICE_DT_GET(DT_NODELABEL(oled));
static const struct gpio_dt_spec btn = GPIO_DT_SPEC_GET(DT_ALIAS(sw2), gpios);
static struct gpio_callback btn_cb;
static bool oled_ok;

/**
 * @brief Interrupt des Marker-Tasters: Marker hochzählen und als Ereignis (Quelle 4) melden.
 *
 * Der Marker teilt den Reichweitentest in Abschnitte (Auswertung: tools/meshtest/mt_range.py).
 * Weitere Flanken innerhalb von 400 ms gelten als Prellen.
 *
 * @param[in] dev unbenutzt
 * @param[in] cb unbenutzt
 * @param[in] pins unbenutzt
 */
static void btn_isr(const struct device *dev, struct gpio_callback *cb, uint32_t pins)
{
	static int64_t last; /* letzte gültige Betätigung in ms */
	int64_t t = k_uptime_get();

	ARG_UNUSED(dev);
	ARG_UNUSED(cb);
	ARG_UNUSED(pins);
	if (t - last > 400) {
		last = t;
		marker_cnt++;
		ev_push(now_us(), 4, 0, marker_cnt);
	}
}

static void oled_work_fn(struct k_work *w);
static K_WORK_DELAYABLE_DEFINE(oled_work, oled_work_fn);

/**
 * @brief Anzeige des Reichweitentests alle 500 ms neu zeichnen; System-Workqueue.
 *
 * Vier Zeilen: Rolle und Parent, RSSI (letzter/Mittel), quittierte Herzschläge und Marker,
 * Urteil und Laufzeit. Nimmt den OT-Mutex für die RSSI-Werte.
 *
 * @param[in] w unbenutzt
 */
static void oled_work_fn(struct k_work *w)
{
	char l[4][16];
	int8_t rssi = 127, rssi_avg = 127;
	/* der jüngste Herzschlag ist noch offen und zählt nicht mit */
	uint32_t m = (hb_ack_mask >> 1) & (BIT(HB_WIN) - 1);
	int ok = __builtin_popcount(m);
	const char *q;

	ARG_UNUSED(w);
	k_work_reschedule(&oled_work, K_MSEC(500));
	if (!oled_ok) {
		return;
	}
	openthread_mutex_lock();
	(void)otThreadGetParentLastRssi(ot, &rssi);
	(void)otThreadGetParentAverageRssi(ot, &rssi_avg);
	openthread_mutex_unlock();

	if (last_role < OT_DEVICE_ROLE_CHILD) {
		snprintf(l[0], 16, "KEIN NETZ");
		snprintf(l[1], 16, "suche...");
		q = "AUS";
	} else {
		snprintf(l[0], 16, "%s P:%04x", last_role == OT_DEVICE_ROLE_CHILD ?
			 (is_sleepy() ? "SED" : "KND") : "RTR", last_parent);
		snprintf(l[1], 16, "%d/%d dBm", rssi, rssi_avg);
		/* Grenzen des Urteils [Schätzung]: 19 bzw. 15 von HB_WIN Schlägen, -85 dBm */
		q = (ok >= 19 && rssi_avg > -85) ? "GUT" : (ok >= 15 ? "GRENZE" : "SCHLECHT");
	}
	snprintf(l[2], 16, "%2d/%d M%u", ok, HB_WIN, marker_cnt);
	snprintf(l[3], 16, "%s %ums", q, hb_rtt_ms > 9999 ? 9999 : hb_rtt_ms);
	cfb_framebuffer_clear(oled, false);
	for (int i = 0; i < 4; i++) {
		cfb_print(oled, l[i], 0, i * 16);
	}
	cfb_framebuffer_finalize(oled);
}

/**
 * @brief OLED und Marker-Taster einrichten und die Anzeige starten.
 *
 * Ohne OLED arbeitet der Taster trotzdem.
 */
static void oled_start(void)
{
	if (!device_is_ready(oled) || cfb_framebuffer_init(oled) != 0) {
		LOG_ERR("OLED nicht bereit");
	} else {
		for (int i = 0; i < cfb_get_numof_fonts(oled); i++) {
			uint8_t fw, fh;

			cfb_get_font_size(oled, i, &fw, &fh);
			/* 10 x 16 Pixel: vier Zeilen zu 16 Pixel, siehe oled_work_fn() */
			if (fw == 10 && fh == 16) {
				cfb_framebuffer_set_font(oled, i);
			}
		}
		display_blanking_off(oled);
		oled_ok = true;
	}
	if (gpio_is_ready_dt(&btn)) {
		gpio_pin_configure_dt(&btn, GPIO_INPUT);
		gpio_pin_interrupt_configure_dt(&btn, GPIO_INT_EDGE_TO_ACTIVE);
		gpio_init_callback(&btn_cb, btn_isr, BIT(btn.pin));
		gpio_add_callback(btn.port, &btn_cb);
	}
	k_work_reschedule(&oled_work, K_SECONDS(1));
}
#endif

static struct openthread_state_changed_callback ot_cb = { .otCallback = state_cb };

/* ---------- Einstellungen ---------- */

/**
 * @brief Rückruf der Settings: gespeicherte Einstellungen "mt/cfg" nach cfg laden.
 *
 * Passt die Länge nicht (anderer Aufbau von struct mt_cfg), bleiben die Startwerte.
 *
 * @param[in] name Schlüssel unterhalb von "mt"
 * @param[in] len Länge des gespeicherten Werts in Byte
 * @param[in] read_cb liest den Wert
 * @param[in] cb_arg Argument für read_cb
 * @return immer 0
 */
static int mt_set(const char *name, size_t len, settings_read_cb read_cb, void *cb_arg)
{
	if (strcmp(name, "cfg") == 0 && len == sizeof(cfg)) {
		read_cb(cb_arg, &cfg, sizeof(cfg));
	}
	return 0;
}
SETTINGS_STATIC_HANDLER_DEFINE(mt, "mt", NULL, mt_set, NULL, NULL);

/* ---------- Shell ---------- */

/**
 * @brief Kommando "mt server <ipv6>": Adresse des Pi setzen (dauerhaft erst mit "mt save").
 *
 * @param[in] sh Shell
 * @param[in] argc Zahl der Argumente
 * @param[in] argv argv[1] = IPv6-Adresse
 * @retval 0 übernommen
 * @retval -EINVAL Adresse ungültig
 */
static int cmd_server(const struct shell *sh, size_t argc, char **argv)
{
	otIp6Address a;

	if (otIp6AddressFromString(argv[1], &a) != OT_ERROR_NONE) {
		shell_error(sh, "Adresse ungueltig");
		return -EINVAL;
	}
	cfg.server = a;
	cfg.have_server = 1;
	return 0;
}

/**
 * @brief Kommando "mt set <name> <wert>": Einstellung ändern (dauerhaft erst mit "mt save").
 *
 * Namen: hb (ms), syncperiod (s), syncn (Anfragen), syncgap, syncpoll, fastpoll, ack (ms),
 * txpower (dBm), pin (0 aus, 1 Generator, 2 Eingang). hb, syncperiod, txpower und pin wirken
 * sofort, die übrigen beim nächsten Gebrauch. Der Wert wird nicht auf seinen Bereich geprüft.
 *
 * @param[in] sh Shell
 * @param[in] argc Zahl der Argumente
 * @param[in] argv argv[1] = Name, argv[2] = Zahl (dezimal, 0x.. oder oktal)
 * @retval 0 übernommen
 * @retval -EINVAL Name unbekannt
 */
static int cmd_set(const struct shell *sh, size_t argc, char **argv)
{
	long v = strtol(argv[2], NULL, 0);
	const char *k = argv[1];

	if (!strcmp(k, "hb")) {
		cfg.hb_ms = v;
		k_work_reschedule(&hb_work, K_MSEC(100));
	} else if (!strcmp(k, "syncperiod")) {
		cfg.sync_period_s = v;
		if (v && !sync_active) {
			k_work_reschedule(&sync_work, K_MSEC(100));
		}
	} else if (!strcmp(k, "syncn")) {
		cfg.sync_n = v;
	} else if (!strcmp(k, "syncgap")) {
		cfg.sync_gap_ms = v;
	} else if (!strcmp(k, "syncpoll")) {
		cfg.sync_poll_ms = v;
	} else if (!strcmp(k, "fastpoll")) {
		cfg.fast_poll_ms = v;
	} else if (!strcmp(k, "ack")) {
		cfg.ack_ms = v;
	} else if (!strcmp(k, "txpower")) {
		cfg.txpower = v;
		openthread_mutex_lock();
		radio_apply();
		openthread_mutex_unlock();
	} else if (!strcmp(k, "pin")) {
		cfg.pin_mode = v;
		pin_apply();
	} else {
		shell_error(sh, "hb|syncperiod|syncn|syncgap|syncpoll|fastpoll|ack|pin");
		return -EINVAL;
	}
	return 0;
}

/**
 * @brief Kommando "mt deny <eui64>|off": einen Nachbarn auf MAC-Ebene ignorieren.
 *
 * Damit lässt sich ein bestimmter Parent erzwingen. Wirkt sofort.
 *
 * @param[in] sh Shell
 * @param[in] argc Zahl der Argumente
 * @param[in] argv argv[1] = EUI-64 (16 Hex-Zeichen) oder "off"
 * @retval 0 übernommen
 * @retval -EINVAL Eingabe ungültig
 */
static int cmd_deny(const struct shell *sh, size_t argc, char **argv)
{
	if (!strcmp(argv[1], "off")) {
		cfg.have_deny = 0;
	} else if (strlen(argv[1]) == 16 && hex2bin(argv[1], 16, cfg.deny, 8) == 8) {
		cfg.have_deny = 1;
	} else {
		shell_error(sh, "<16 Hex-Zeichen EUI-64> oder off");
		return -EINVAL;
	}
	openthread_mutex_lock();
	radio_apply();
	openthread_mutex_unlock();
	return 0;
}

/**
 * @brief Kommando "mt gen <min_ms> <max_ms>": Abstand der Flanken des Generators setzen.
 *
 * Läuft nur, wenn der Pin Ausgang ist ("mt set pin 1"); "mt gen 0 0" schaltet ab.
 *
 * @param[in] sh Shell
 * @param[in] argc Zahl der Argumente
 * @param[in] argv argv[1] = kleinster, argv[2] = größter Abstand in ms; ein zu kleiner größter
 *     wird auf den kleinsten angehoben
 * @return 0
 */
static int cmd_gen(const struct shell *sh, size_t argc, char **argv)
{
	cfg.gen_min_ms = strtol(argv[1], NULL, 0);
	cfg.gen_max_ms = strtol(argv[2], NULL, 0);
	if (cfg.gen_max_ms < cfg.gen_min_ms) {
		cfg.gen_max_ms = cfg.gen_min_ms;
	}
	pin_apply();
	return 0;
}

/**
 * @brief Kommando "mt save": alle Einstellungen im Flash ablegen; gilt nach dem nächsten Start.
 *
 * @param[in] sh Shell
 * @param[in] argc Zahl der Argumente
 * @param[in] argv unbenutzt
 * @return 0 oder negativer Fehlercode der Settings
 */
static int cmd_save(const struct shell *sh, size_t argc, char **argv)
{
	int r = settings_save_one("mt/cfg", &cfg, sizeof(cfg));

	shell_print(sh, "save %d", r);
	return r;
}

/**
 * @brief Kommando "mt sync": Zeitabgleich-Serie sofort starten; ohne Wirkung, wenn eine läuft.
 *
 * @param[in] sh Shell
 * @param[in] argc Zahl der Argumente
 * @param[in] argv unbenutzt
 * @return 0
 */
static int cmd_sync(const struct shell *sh, size_t argc, char **argv)
{
	if (!sync_active) {
		k_work_reschedule(&sync_work, K_NO_WAIT);
	}
	return 0;
}

/**
 * @brief Kommando "mt ev": ein Ereignis (Quelle 3) mit der aktuellen Zeit auslösen.
 *
 * @param[in] sh Shell
 * @param[in] argc Zahl der Argumente
 * @param[in] argv unbenutzt
 * @return 0
 */
static int cmd_ev(const struct shell *sh, size_t argc, char **argv)
{
	ev_push(now_us(), 3, 0, ++trig_cnt);
	return 0;
}

/**
 * @brief Kommando "mt stat": Zustand, Einstellungen und Zähler ausgeben.
 *
 * @param[in] sh Shell
 * @param[in] argc Zahl der Argumente
 * @param[in] argv unbenutzt
 * @return 0
 */
static int cmd_stat(const struct shell *sh, size_t argc, char **argv)
{
	char s[OT_IP6_ADDRESS_STRING_SIZE] = "-";

	if (cfg.have_server) {
		otIp6AddressToString(&cfg.server, s, sizeof(s));
	}
	shell_print(sh, "unit %u boot %08x now %llu us role %u sleepy %d parent %04x",
		    unit_id, boot_id, now_us(), last_role, is_sleepy(), last_parent);
	shell_print(sh, "server %s hb %u syncperiod %u n %u gap %u syncpoll %u fastpoll %u "
		    "ack %u pin %u gen %u..%u",
		    s, cfg.hb_ms, cfg.sync_period_s, cfg.sync_n, cfg.sync_gap_ms,
		    cfg.sync_poll_ms, cfg.fast_poll_ms, cfg.ack_ms, cfg.pin_mode,
		    cfg.gen_min_ms, cfg.gen_max_ms);
	shell_print(sh, "txpower %d dBm deny %d %02x%02x%02x%02x%02x%02x%02x%02x", cfg.txpower,
		    cfg.have_deny, cfg.deny[0], cfg.deny[1], cfg.deny[2], cfg.deny[3], cfg.deny[4],
		    cfg.deny[5], cfg.deny[6], cfg.deny[7]);
	shell_print(sh, "ev seq %u tx %u retx %u acked %u failed %u dropped %u queue %u",
		    ev_seq, cnt.ev_tx, cnt.ev_retx, cnt.ev_acked, cnt.ev_failed,
		    cnt.ev_dropped, k_msgq_num_used_get(&evq));
	shell_print(sh, "sync tx %u rx %u hb tx %u txerr %u detach %u parentchg %u "
		    "last_outage %u ms",
		    cnt.sync_tx, cnt.sync_rx, cnt.hb_tx, cnt.tx_err, cnt.detach_cnt,
		    cnt.parent_changes, cnt.last_outage_ms);
	return 0;
}

/**
 * @brief Kommando "mt reboot": Kaltstart; kehrt nicht zurück.
 *
 * @param[in] sh Shell
 * @param[in] argc Zahl der Argumente
 * @param[in] argv unbenutzt
 * @return 0 (wird nicht erreicht)
 */
static int cmd_reboot(const struct shell *sh, size_t argc, char **argv)
{
	sys_reboot(SYS_REBOOT_COLD);
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(mt_cmds,
	SHELL_CMD_ARG(server, NULL, "<ipv6> Adresse des Pi", cmd_server, 2, 0),
	SHELL_CMD_ARG(set, NULL, "<name> <wert>", cmd_set, 3, 0),
	SHELL_CMD_ARG(gen, NULL, "<min_ms> <max_ms> Generator am Trigger-Pin (0 0 = aus)",
		      cmd_gen, 3, 0),
	SHELL_CMD_ARG(deny, NULL, "<eui64>|off Nachbarn ignorieren (Parent-Wahl erzwingen)",
		      cmd_deny, 2, 0),
	SHELL_CMD(save, NULL, "Einstellungen speichern", cmd_save),
	SHELL_CMD(sync, NULL, "Zeitabgleich-Serie jetzt", cmd_sync),
	SHELL_CMD(ev, NULL, "ein Ereignis jetzt", cmd_ev),
	SHELL_CMD(stat, NULL, "Zustand und Zaehler", cmd_stat),
	SHELL_CMD(reboot, NULL, "Neustart", cmd_reboot),
	SHELL_SUBCMD_SET_END);
SHELL_CMD_REGISTER(mt, &mt_cmds, "Mesh-Test", NULL);

/**
 * @brief Einstellungen laden, UDP öffnen, Thread starten, Trigger-Pin und Arbeitsaufträge anstoßen.
 *
 * Danach arbeitet alles in der System-Workqueue, im OT-Thread und in Interrupts.
 *
 * @return 0
 */
int main(void)
{
	otSockAddr sa;

	boot_id = sys_rand32_get();
	settings_subsys_init();
	settings_load_subtree("mt");

	ot = openthread_get_default_instance();
	openthread_mutex_lock();
	memset(&sa, 0, sizeof(sa));
	sa.mPort = 5700; /* eigener Quellport, für beide Dienste */
	otUdpOpen(ot, &sock, udp_rx, NULL);
	otUdpBind(ot, &sock, &sa, OT_NETIF_THREAD);
	/*
	 * Die OpenThread-Shell setzt CONFIG_OPENTHREAD_MANUAL_START=y. Ohne diesen
	 * Block bleibt Thread nach einem Neustart aus (am 16.11.2026 so gemessen).
	 */
	radio_apply();
	if (otDatasetIsCommissioned(ot)) {
		otIp6SetEnabled(ot, true);
		otThreadSetEnabled(ot, true);
	}
	last_role = otThreadGetDeviceRole(ot);
	openthread_mutex_unlock();
	openthread_state_changed_callback_register(&ot_cb);

	if (gpio_is_ready_dt(&trig)) {
		gpio_init_callback(&trig_cb, trig_isr, BIT(trig.pin));
		gpio_add_callback(trig.port, &trig_cb);
		pin_apply();
	}

#if defined(CONFIG_MT_OLED)
	oled_start();
#endif
	LOG_INF("meshtest unit %u boot %08x", unit_id, boot_id);
	k_work_reschedule(&hb_work, K_SECONDS(2));
	k_work_reschedule(&sync_work, K_SECONDS(3));
	return 0;
}
