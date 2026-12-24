/*
 * Ablauf in net.c mit nachgebildeten Nachbarn: Anmeldung, Wiederholungen, Ablehnungen, geteilte
 * Pakete, Abschalten des Funks. Nachgebildet sind OpenThread, der Pi dahinter, store, cfg und
 * status. Jede Anfrage der Einheit und jede Quittung an store landet in einem Protokoll, das die
 * Tests auswerten.
 *
 * Was der Test nicht zeigt: Zeitverhalten und Verluste im echten Funk.
 *
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <openthread.h>
#include <openthread/coap.h>
#include <openthread/dataset.h>
#include <openthread/link.h>
#include <openthread/platform/radio.h>
#include <openthread/thread.h>
#include <openthread/udp.h>

#include "cfg.h"
#include "diag.h"
#include "net.h"
#include "status.h"
#include "store.h"
#include "tsync.h"

#define UNIT       7u
#define BOOT       0x1234u
#define ANSWER_MS  20   /* Laufzeit bis zur Antwort */
#define GIVE_UP_MS 4000 /* so lange versucht es OpenThread mit den Parametern aus net.c */

/* ------------------------------------------------------------ Protokoll */

/** Art eines Eintrags; die Kleinbuchstaben sind die Pfade auf dem Pi. */
enum { L_STATUS = 's', L_EVENTS = 'e', L_RMS = 'r', L_RAW = 'w', L_CONFIG = 'c',
       L_SYNC = 'y', L_FOLLOWUP = 'z', L_ACK = 'a' };

/** Eine Anfrage der Einheit oder ein Aufruf von store_ack(). */
struct entry {
	char what;       /**< L_* */
	int64_t t;       /**< Zeit in ms */
	uint32_t seq;    /**< Nummer bzw. letzte Nummer des Pakets */
	uint8_t kind;    /**< Status: NILM_ST_*; L_ACK: enum store_kind */
	uint8_t state;   /**< Status: Betriebszustand */
	uint16_t first;  /**< Rohdaten: offset */
	uint16_t n;      /**< Zahl der Werte, Events oder Zeitpunkte */
	uint64_t t_last; /**< RMS: t_last_us */
	uint16_t value;  /**< RMS: erster Wert; Status: cfg_ver */
	bool answered;   /**< Pi antwortet mit 2.xx */
};

static struct entry trace[256];
static uint32_t n_trace;

/** Eintrag anhängen; bei vollem Protokoll zählt nur n_trace weiter, after() meldet das. */
static struct entry *trace_add(char what, uint32_t seq)
{
	static struct entry spare;
	struct entry *e = n_trace < ARRAY_SIZE(trace) ? &trace[n_trace] : &spare;

	n_trace++;
	*e = (struct entry){ .what = what, .t = k_uptime_get(), .seq = seq };
	return e;
}

/** Zahl der Einträge einer Art. */
static uint32_t count(char what)
{
	uint32_t n = 0;

	for (uint32_t i = 0; i < n_trace; i++) {
		n += trace[i].what == what;
	}
	return n;
}

/** Eintrag Nummer k (ab 0) einer Art; der Test bricht ab, wenn es ihn nicht gibt. */
static const struct entry *nth(char what, uint32_t k)
{
	for (uint32_t i = 0; i < n_trace; i++) {
		if (trace[i].what == what && k-- == 0u) {
			return &trace[i];
		}
	}
	ztest_test_fail();
	return NULL;
}

/** Bis zu ms Millisekunden auf eine Bedingung warten, sonst schlägt der Test fehl. */
#define WAIT(cond, ms)                                                                             \
	do {                                                                                       \
		int64_t end_ = k_uptime_get() + (ms);                                              \
                                                                                                   \
		while (!(cond) && k_uptime_get() < end_) {                                         \
			k_msleep(10);                                                              \
		}                                                                                  \
		zassert_true(cond, "nach %d ms nicht erfüllt: " #cond, (int)(ms));                 \
	} while (false)

/* ------------------------------------------------------------ store, cfg, status, diag */

static struct { uint32_t last, ack; } ev, rms;
static struct nilm_rms rms_entry;
static struct store_raw_info raw;
static bool raw_waiting;
static struct cfg cur;
static uint32_t cur_gen;
static int apply_err;       /* Ergebnis von cfg_apply_remote() */
static uint8_t unit_state;  /* Betriebszustand, den status_fill() einträgt */
static uint32_t status_seq;

int store_events_peek(struct nilm_events *m, uint8_t max)
{
	if (ev.last == ev.ack) {
		return -ENOENT;
	}
	*m = (struct nilm_events){ .boot_id = BOOT, .first_seq = ev.ack + 1u,
				   .count = (uint8_t)MIN(max, ev.last - ev.ack) };
	for (uint32_t i = 0; i < m->count; i++) {
		m->events[i] = (struct nilm_event){ .t_start_us = 1000u, .kind = NILM_EV_RISING };
	}
	return 0;
}

int store_rms_peek(struct nilm_rms *m)
{
	if (rms.last == rms.ack) {
		return -ENOENT;
	}
	*m = rms_entry;
	return 0;
}

int store_raw_peek(struct store_raw_info *info)
{
	*info = raw;
	return raw_waiting ? 0 : -ENOENT;
}

int store_raw_read(uint32_t raw_id, uint16_t offset, uint16_t n, int32_t *samples)
{
	if (!raw_waiting || raw_id != raw.raw_id || offset + n > raw.n_samples) {
		return -ENOENT;
	}
	for (uint32_t i = 0; i < n; i++) {
		samples[i] = (int32_t)(offset + i);
	}
	return 0;
}

uint32_t store_pending(enum store_kind kind)
{
	return kind == STORE_EV ? ev.last - ev.ack
	       : kind == STORE_RMS ? rms.last - rms.ack : (uint32_t)raw_waiting;
}

void store_ack(enum store_kind kind, uint32_t seq)
{
	trace_add(L_ACK, seq)->kind = (uint8_t)kind;
	if (kind == STORE_EV) {
		ev.ack = seq;
	} else if (kind == STORE_RMS) {
		rms.ack = seq;
	} else {
		raw_waiting = false;
	}
}

uint32_t store_boot_id(void)
{
	return BOOT;
}

void cfg_get(struct cfg *c)
{
	*c = cur;
}

uint32_t cfg_gen(void)
{
	return cur_gen;
}

int cfg_apply_remote(const struct nilm_cfg *m, const char **why)
{
	if (apply_err) {
		*why = "Test";
		return apply_err;
	}
	cur.cfg_ver = m->cfg_ver;
	cur_gen++;
	return 0;
}

void status_fill(struct nilm_status *m, uint8_t kind)
{
	*m = (struct nilm_status){ .unit_id = UNIT, .boot_id = BOOT, .seq = ++status_seq,
				   .kind = kind, .state = unit_state, .cfg_ver = cur.cfg_ver };
	for (uint32_t i = 0; i < NILM_N_CH; i++) {
		m->channels[i] = (struct nilm_status_ch){ .pga = 1, .cal_gain = 1.0f };
	}
}

void diag_alive(enum diag_wdt ch)
{
	ARG_UNUSED(ch);
}

/** n Events in den nachgebildeten Speicher legen und net wecken, wie es rec tut. */
static void put_events(uint32_t n)
{
	ev.last += n;
	net_kick();
}

/** Reihe mit n Zeitpunkten zu acht Kanälen ablegen; der Wert ist der Index des Zeitpunkts. */
static void put_rms(uint8_t n)
{
	rms_entry = (struct nilm_rms){ .boot_id = BOOT, .seq = ++rms.last, .t_last_us = 100000000u,
				       .interval_ms = 1000, .n = n, .ch_mask = 0xFF };
	for (uint32_t i = 0; i < n * 8u; i++) {
		rms_entry.values[i] = (uint16_t)(i / 8u);
	}
	net_kick();
}

/* ------------------------------------------------------------ Pi */

/** Was mit einer Anfrage geschieht. */
enum mode {
	ANSWER,  /**< Antwort nach ANSWER_MS */
	SILENT,  /**< keine Antwort, OpenThread meldet das nach GIVE_UP_MS */
	HOLD,    /**< OpenThread meldet nichts, bis der Test release() aufruft */
	NO_SEND, /**< OpenThread nimmt die Nachricht nicht an */
};

static enum mode mode;
static char refuse_path;       /* diese Ressource antwortet mit refuse_code ... */
static otCoapCode refuse_code;
static uint32_t refuse_left;   /* ... noch so oft */
static uint8_t lose_state;     /* erste Meldung mit diesem Zustand geht verloren, 0 = keine */
static uint32_t ack_less;      /* Quittung um so viel zu niedrig */
static uint16_t pi_cfg_ver;    /* in jeder Quittung gemeldeter Stand */
static uint8_t pi_cfg[16];     /* Antwort auf GET c */
static uint16_t pi_cfg_len;
static uint16_t raw_have;      /* so viele Abtastwerte des Fensters hat der Pi schon */
static bool sync_on;           /* Zeitdienst läuft */

/* ------------------------------------------------------------ OpenThread */

struct otMessage {
	bool used;
	otCoapCode code;
	char path[8], query[24];
	bool octets, marker;
	uint16_t len;
	uint8_t buf[NILM_MAX_PAYLOAD];
};

/** Laufender CoAP-Austausch. */
struct exch {
	struct k_work_delayable work;
	otCoapResponseHandler cb;
	void *ctx;
	otError err;
	struct otMessage msg; /* Antwort */
};

static uint8_t instance;
static K_MUTEX_DEFINE(ot_lock);
static uint32_t unlocked;    /* Aufrufe ohne Sperre; OpenThread ist nicht threadsicher */
static uint32_t bad_request; /* Anfragen, die so nicht im FORMAT stehen */
static struct otMessage pool[4];
static struct exch exchs[4];
static uint32_t n_exch;
static struct openthread_state_changed_callback *state_cb;
static otDeviceRole role;
static uint16_t parent_rloc;
static int64_t child_try[8];
static uint32_t n_child_try, n_disable;
static uint32_t poll_ms;
static otUdpReceive udp_cb;
static struct k_work_delayable udp_work;
static struct otMessage udp_answer;

/** Zählt den Aufruf, wenn der Thread die Sperre nicht hält. */
static void need_lock(void)
{
	unlocked += ot_lock.owner != k_current_get();
}

void openthread_mutex_lock(void)
{
	(void)k_mutex_lock(&ot_lock, K_FOREVER);
}

void openthread_mutex_unlock(void)
{
	(void)k_mutex_unlock(&ot_lock);
}

struct otInstance *openthread_get_default_instance(void)
{
	return (struct otInstance *)&instance;
}

int openthread_state_changed_callback_register(struct openthread_state_changed_callback *cb)
{
	state_cb = cb;
	return 0;
}

/** Rolle setzen und die Änderung wie OpenThread melden. Nur mit Sperre. */
static void set_role(otDeviceRole r)
{
	role = r;
	if (state_cb != NULL) {
		state_cb->otCallback(OT_CHANGED_THREAD_ROLE, NULL);
	}
}

/** Verbindung zum Netz herstellen oder abreißen lassen, bis net den Abriss bemerkt hat. */
static void attach(bool on)
{
	openthread_mutex_lock();
	set_role(on ? OT_DEVICE_ROLE_CHILD : OT_DEVICE_ROLE_DETACHED);
	openthread_mutex_unlock();
	if (!on) {
		k_msleep(100);
	}
}

int openthread_run(void)
{
	openthread_mutex_lock();
	set_role(OT_DEVICE_ROLE_DETACHED);
	openthread_mutex_unlock();
	return 0;
}

otError otThreadSetEnabled(otInstance *i, bool on)
{
	ARG_UNUSED(i);
	need_lock();
	if (!on) {
		n_disable++;
		set_role(OT_DEVICE_ROLE_DISABLED);
	}
	return OT_ERROR_NONE;
}

otError otThreadBecomeChild(otInstance *i)
{
	ARG_UNUSED(i);
	need_lock();
	if (n_child_try < ARRAY_SIZE(child_try)) {
		child_try[n_child_try] = k_uptime_get();
	}
	n_child_try++;
	return OT_ERROR_NONE;
}

otDeviceRole otThreadGetDeviceRole(otInstance *i)
{
	ARG_UNUSED(i);
	need_lock();
	return role;
}

otError otThreadGetParentInfo(otInstance *i, otRouterInfo *p)
{
	ARG_UNUSED(i);
	need_lock();
	*p = (otRouterInfo){ .mRloc16 = parent_rloc };
	return OT_ERROR_NONE;
}

otError otThreadGetParentAverageRssi(otInstance *i, int8_t *rssi)
{
	ARG_UNUSED(i);
	need_lock();
	*rssi = -60;
	return OT_ERROR_NONE;
}

uint16_t otThreadGetRloc16(otInstance *i)
{
	ARG_UNUSED(i);
	need_lock();
	return parent_rloc + 1u;
}

bool otDatasetIsCommissioned(otInstance *i)
{
	ARG_UNUSED(i);
	need_lock();
	return true;
}

otError otIp6AddressFromString(const char *s, otIp6Address *a)
{
	ARG_UNUSED(s);
	ARG_UNUSED(a);
	return OT_ERROR_PARSE; /* die Adresse kommt im Test immer aus cfg */
}

const otMacCounters *otLinkGetCounters(otInstance *i)
{
	static const otMacCounters c;

	ARG_UNUSED(i);
	need_lock();
	return &c;
}

otError otLinkSetPollPeriod(otInstance *i, uint32_t ms)
{
	ARG_UNUSED(i);
	need_lock();
	poll_ms = ms;
	return OT_ERROR_NONE;
}

otError otPlatRadioSetTransmitPower(otInstance *i, int8_t dbm)
{
	ARG_UNUSED(i);
	ARG_UNUSED(dbm);
	need_lock();
	return OT_ERROR_NONE;
}

/** Freie Nachricht aus pool, NULL wenn keine da ist. */
static otMessage *message_new(void)
{
	need_lock();
	for (uint32_t i = 0; i < ARRAY_SIZE(pool); i++) {
		if (!pool[i].used) {
			pool[i] = (struct otMessage){ .used = true };
			return &pool[i];
		}
	}
	return NULL;
}

void otMessageFree(otMessage *m)
{
	need_lock();
	m->used = false;
}

otError otMessageAppend(otMessage *m, const void *b, uint16_t n)
{
	need_lock();
	if (m->len + n > sizeof(m->buf)) {
		return OT_ERROR_NO_BUFS;
	}
	memcpy(&m->buf[m->len], b, n);
	m->len += n;
	return OT_ERROR_NONE;
}

uint16_t otMessageGetOffset(const otMessage *m)
{
	ARG_UNUSED(m);
	return 0;
}

uint16_t otMessageRead(const otMessage *m, uint16_t ofs, void *b, uint16_t n)
{
	need_lock();
	n = MIN(n, m->len - ofs);
	memcpy(b, &m->buf[ofs], n);
	return n;
}

otMessage *otCoapNewMessage(otInstance *i, const otMessageSettings *s)
{
	ARG_UNUSED(i);
	ARG_UNUSED(s);
	return message_new();
}

void otCoapMessageInit(otMessage *m, otCoapType type, otCoapCode code)
{
	bad_request += type != OT_COAP_TYPE_CONFIRMABLE;
	m->code = code;
}

void otCoapMessageGenerateToken(otMessage *m, uint8_t n)
{
	ARG_UNUSED(m);
	bad_request += n == 0u; /* ohne Token ist die Antwort nicht zuzuordnen */
}

otError otCoapMessageAppendUriPathOptions(otMessage *m, const char *path)
{
	strncpy(m->path, path, sizeof(m->path) - 1u);
	return OT_ERROR_NONE;
}

otError otCoapMessageAppendContentFormatOption(otMessage *m, otCoapOptionContentFormat f)
{
	m->octets = f == OT_COAP_OPTION_CONTENT_FORMAT_OCTET_STREAM;
	return OT_ERROR_NONE;
}

otError otCoapMessageAppendUriQueryOptions(otMessage *m, const char *q)
{
	strncpy(m->query, q, sizeof(m->query) - 1u);
	return OT_ERROR_NONE;
}

otError otCoapMessageSetPayloadMarker(otMessage *m)
{
	m->marker = true;
	return OT_ERROR_NONE;
}

otCoapCode otCoapMessageGetCode(const otMessage *m)
{
	return m->code;
}

otError otCoapStart(otInstance *i, uint16_t port)
{
	ARG_UNUSED(i);
	need_lock();
	return port == 5683u ? OT_ERROR_NONE : OT_ERROR_INVALID_ARGS;
}

/** Rohdatenstück annehmen und die Quittung dazu bauen (FORMAT.md 5). */
static void pi_raw(const struct nilm_raw *m, struct nilm_ack *ack)
{
	if (m->offset <= raw_have) {
		raw_have = MAX(raw_have, m->offset + m->count);
	}
	ack->ack_seq = raw_have == m->n_samples ? m->raw_id : m->raw_id - 1u;
	ack->has_next_offset = true;
	ack->next_offset = raw_have;
}

/** Anfrage lesen und protokollieren. false, wenn sie nicht dem FORMAT entspricht. */
static bool pi_read(const otMessage *q, struct entry **out, struct nilm_ack *ack)
{
	static struct nilm_status s;
	static struct nilm_events e;
	static struct nilm_rms r;
	static struct nilm_raw w;
	struct entry *l = trace_add(q->path[0], 0);

	*out = l;
	if (q->path[1] != '\0' || (q->len > 0u && (!q->octets || !q->marker))) {
		return false;
	}
	switch (q->path[0]) {
	case L_STATUS:
		if (nilm_status_decode(q->buf, q->len, &s) != NILM_PROTO_OK) {
			return false;
		}
		l->seq = s.seq;
		l->kind = s.kind;
		l->state = s.state;
		l->value = s.cfg_ver;
		break;
	case L_EVENTS:
		if (nilm_events_decode(q->buf, q->len, &e) != NILM_PROTO_OK || e.unit_id != UNIT) {
			return false;
		}
		l->seq = e.first_seq + e.count - 1u;
		l->n = e.count;
		break;
	case L_RMS:
		if (nilm_rms_decode(q->buf, q->len, &r) != NILM_PROTO_OK || r.unit_id != UNIT) {
			return false;
		}
		l->seq = r.seq;
		l->n = r.n;
		l->t_last = r.t_last_us;
		l->value = r.values[0];
		break;
	case L_RAW:
		if (nilm_raw_decode(q->buf, q->len, &w) != NILM_PROTO_OK || w.unit_id != UNIT ||
		    w.samples[0] != w.offset) {
			return false;
		}
		l->seq = w.raw_id;
		l->first = w.offset;
		l->n = w.count;
		pi_raw(&w, ack);
		return true;
	case L_CONFIG:
		return q->code == OT_COAP_CODE_GET && strncmp(q->query, "u=7&v=", 6) == 0;
	default:
		return false;
	}
	ack->ack_seq = l->seq - ack_less;
	return q->code == OT_COAP_CODE_POST;
}

/** Ausgang des Austauschs an net melden, wie OpenThread mit Sperre. */
static void exch_finish(struct exch *x)
{
	openthread_mutex_lock();
	x->cb(x->ctx, x->err == OT_ERROR_NONE ? &x->msg : NULL, NULL, x->err);
	openthread_mutex_unlock();
}

static void exch_work(struct k_work *w)
{
	exch_finish(CONTAINER_OF(k_work_delayable_from_work(w), struct exch, work));
}

otError otCoapSendRequestWithParameters(otInstance *i, otMessage *q, const otMessageInfo *mi,
					otCoapResponseHandler cb, void *ctx,
					const otCoapTxParameters *tx)
{
	struct exch *x = &exchs[n_exch % ARRAY_SIZE(exchs)];
	struct nilm_ack ack = { .cfg_ver = pi_cfg_ver };
	enum mode fate = mode;
	struct entry *l;
	int n;

	ARG_UNUSED(i);
	need_lock();
	if (mode == NO_SEND) {
		return OT_ERROR_NO_BUFS; /* die Nachricht gehört weiter dem Aufrufer */
	}
	n_exch++;
	bad_request += mi->mPeerPort != 5683u || mi->mPeerAddr.mFields.m8[0] != 0xFD ||
		       tx->mAckTimeout * (tx->mMaxRetransmit + 1u) != GIVE_UP_MS ||
		       poll_ms != cur.op.poll_active_ms;
	x->cb = cb;
	x->ctx = ctx;
	x->err = OT_ERROR_NONE;
	x->msg = (struct otMessage){ .code = OT_COAP_CODE_CHANGED };
	bad_request += !pi_read(q, &l, &ack);
	otMessageFree(q);
	if (l->what == L_STATUS && l->state == lose_state && mode == ANSWER) {
		lose_state = 0;
		fate = SILENT;
	}
	if (l->what == refuse_path && refuse_left > 0u) {
		refuse_left--;
		x->msg.code = refuse_code;
	} else if (l->what == L_CONFIG) {
		x->msg.code = OT_COAP_CODE_CONTENT;
		x->msg.len = pi_cfg_len;
		memcpy(x->msg.buf, pi_cfg, pi_cfg_len);
	} else {
		n = nilm_ack_encode(&ack, x->msg.buf, sizeof(x->msg.buf));
		bad_request += n <= 0;
		x->msg.len = (uint16_t)MAX(n, 0);
	}
	l->answered = fate == ANSWER && x->msg.code < OT_COAP_CODE_BAD_REQUEST;
	if (fate == SILENT) {
		x->err = OT_ERROR_RESPONSE_TIMEOUT;
	}
	if (fate != HOLD) {
		(void)k_work_schedule(&x->work, K_MSEC(fate == SILENT ? GIVE_UP_MS : ANSWER_MS));
	}
	return OT_ERROR_NONE;
}

/** Mit HOLD zurückgehaltene Antwort Nummer k (Stand von n_exch vor der Anfrage) zustellen. */
static void release(uint32_t k)
{
	exch_finish(&exchs[k % ARRAY_SIZE(exchs)]);
}

otError otUdpOpen(otInstance *i, otUdpSocket *s, otUdpReceive cb, void *ctx)
{
	ARG_UNUSED(i);
	ARG_UNUSED(s);
	ARG_UNUSED(ctx);
	need_lock();
	udp_cb = cb;
	return OT_ERROR_NONE;
}

otError otUdpBind(otInstance *i, otUdpSocket *s, const otSockAddr *a, otNetifIdentifier n)
{
	ARG_UNUSED(i);
	ARG_UNUSED(s);
	ARG_UNUSED(a);
	ARG_UNUSED(n);
	need_lock();
	return OT_ERROR_NONE;
}

otMessage *otUdpNewMessage(otInstance *i, const otMessageSettings *s)
{
	ARG_UNUSED(i);
	ARG_UNUSED(s);
	return message_new();
}

static void udp_work_fn(struct k_work *w)
{
	ARG_UNUSED(w);
	openthread_mutex_lock();
	udp_cb(NULL, &udp_answer, NULL);
	openthread_mutex_unlock();
}

otError otUdpSend(otInstance *i, otUdpSocket *s, otMessage *m, const otMessageInfo *mi)
{
	struct nilm_sync_req q;
	struct nilm_sync_resp a;

	ARG_UNUSED(i);
	ARG_UNUSED(s);
	need_lock();
	bad_request += mi->mPeerPort != TSYNC_PORT ||
		       nilm_sync_req_decode(m->buf, m->len, &q) != NILM_PROTO_OK;
	otMessageFree(m);
	trace_add(q.type == NILM_SYNC_REQ ? L_SYNC : L_FOLLOWUP, q.seq);
	if (sync_on && q.type == NILM_SYNC_REQ) {
		a = (struct nilm_sync_resp){ .unit_id = q.unit_id, .boot_id = q.boot_id,
					     .seq = q.seq, .t1_us = q.t1_us, .t2_utc_ns = 1000,
					     .t3_utc_ns = 2000 };
		udp_answer.len = (uint16_t)nilm_sync_resp_encode(&a, udp_answer.buf,
								 sizeof(udp_answer.buf));
		(void)k_work_schedule(&udp_work, K_MSEC(ANSWER_MS));
	}
	return OT_ERROR_NONE;
}

/* ------------------------------------------------------------ Rahmen */

static struct net_info base; /* Zähler zu Beginn des Tests */

/** Aktueller Zustand samt Zählern. */
static struct net_info info(void)
{
	struct net_info i;

	net_info_get(&i);
	return i;
}

static void *setup(void)
{
	for (uint32_t i = 0; i < ARRAY_SIZE(exchs); i++) {
		k_work_init_delayable(&exchs[i].work, exch_work);
	}
	k_work_init_delayable(&udp_work, udp_work_fn);
	cur.unit = (struct cfg_unit){ .unit_id = UNIT, .server = { 0xFD, [15] = 1 } };
	role = OT_DEVICE_ROLE_DISABLED;
	parent_rloc = 0x4400;
	zassert_ok(net_start());
	return NULL;
}

/** Jeder Test beginnt angemeldet im BETRIEB, ohne wartende Daten und mit antwortendem Pi. */
static void before(void *f)
{
	ARG_UNUSED(f);
	mode = ANSWER;
	refuse_left = 0;
	lose_state = 0;
	ack_less = 0;
	pi_cfg_ver = 0;
	sync_on = true;
	apply_err = 0;
	unit_state = 1;
	ev.ack = ev.last;
	rms.ack = rms.last;
	raw_waiting = false;
	raw_have = 0;
	/* lange Abstände: Was ein Test sieht, hat er selbst ausgelöst */
	cur.cfg_ver = 0;
	cur.op = (struct cfg_op){ .poll_idle_ms = 3000, .poll_active_ms = 50, .bundle_ms = 2000,
				  .rms_interval_ms = 1000, .sync_interval_s = 36000,
				  .status_interval_s = 36000, .max_payload = 512 };
	cur_gen++; /* erzwingt ein neues Hello */
	n_trace = 0;
	net_radio(true, 0);
	k_msleep(100); /* net schaltet Thread ein */
	attach(true);
	/* reicht für die längste Pause der Sendeplanung (30 s) und einen offenen Austausch */
	k_msleep(45000);
	zassert_equal(info().state, NET_ST_RUN);
	zassert_true(count(L_STATUS) >= 1u);
	n_trace = 0;
	n_child_try = 0;
	unlocked = 0;
	bad_request = 0;
	base = info();
}

static void after(void *f)
{
	ARG_UNUSED(f);
	zassert_equal(unlocked, 0, "OpenThread %u-mal ohne Sperre benutzt", unlocked);
	zassert_equal(bad_request, 0, "%u Anfragen entsprechen nicht FORMAT.md", bad_request);
	zassert_true(n_trace <= ARRAY_SIZE(trace), "Protokoll zu klein");
	for (uint32_t i = 0; i < ARRAY_SIZE(pool); i++) {
		zassert_false(pool[i].used, "Nachricht nicht freigegeben");
	}
}

ZTEST_SUITE(net, NULL, setup, before, after, NULL);

/* ------------------------------------------------------------ Anmeldung */

ZTEST(net, test_attach_hello_sync_then_data)
{
	attach(false);
	put_events(3);
	put_rms(5);
	k_msleep(5000);
	zassert_equal(n_trace, 0, "ohne Netz gesendet");
	attach(true);
	WAIT(count(L_ACK) == 2u, 30000);

	zassert_equal(trace[0].what, L_STATUS);
	zassert_equal(trace[0].kind, NILM_ST_HELLO);
	for (uint32_t i = 1; i <= TSYNC_N; i++) {
		zassert_equal(trace[i].what, L_SYNC, "Eintrag %u", i);
	}
	zassert_equal(trace[TSYNC_N + 1u].what, L_FOLLOWUP);
	zassert_equal(count(L_STATUS), 1);
	zassert_equal(count(L_SYNC), TSYNC_N, "zweite Serie ohne Anlass");
	zassert_equal(nth(L_EVENTS, 0)->n, 3);
	zassert_equal(nth(L_RMS, 0)->n, 5);
	k_msleep(100);
	zassert_equal(poll_ms, cur.op.poll_idle_ms, "Abfrageabstand nicht zurückgestellt");
}

ZTEST(net, test_no_time_service_does_not_block_data)
{
	attach(false);
	sync_on = false;
	put_rms(5);
	attach(true);
	WAIT(count(L_ACK) == 1u, 30000);
	zassert_equal(count(L_SYNC), TSYNC_N);
	zassert_equal(count(L_FOLLOWUP), 0, "Nachtrag ohne eine Antwort");
	zassert_equal(info().sync_answered, base.sync_answered);
}

ZTEST(net, test_hello_refused_three_times_does_not_block_data)
{
	attach(false);
	put_rms(5);
	refuse_path = L_STATUS;
	refuse_code = OT_COAP_CODE_BAD_REQUEST;
	refuse_left = UINT32_MAX;
	attach(true);
	WAIT(count(L_ACK) == 1u, 30000);
	zassert_equal(count(L_STATUS), 3);
	zassert_equal(info().tx_dropped, base.tx_dropped + 1u);
	zassert_equal(info().state, NET_ST_RUN);
}

ZTEST(net, test_kick_does_not_shorten_backoff)
{
	int64_t t0 = k_uptime_get();

	attach(false);
	for (int i = 0; i < 75; i++) {
		net_kick();
		k_msleep(1000);
	}
	zassert_equal(info().state, NET_ST_DETACHED);
	zassert_equal(info().detaches, base.detaches + 1u);
	/* Abstände 10, 20, 40 s */
	zassert_equal(n_child_try, 3);
	zassert_within(child_try[0] - t0, 10000, 200);
	zassert_within(child_try[1] - t0, 30000, 200);
	zassert_within(child_try[2] - t0, 70000, 200);
}

ZTEST(net, test_new_parent_triggers_sync)
{
	openthread_mutex_lock();
	state_cb->otCallback(OT_CHANGED_THREAD_RLOC_ADDED, NULL);
	openthread_mutex_unlock();
	k_msleep(5000);
	zassert_equal(n_trace, 0, "Abgleich trotz gleichem Parent");

	parent_rloc += 0x400;
	openthread_mutex_lock();
	state_cb->otCallback(OT_CHANGED_THREAD_RLOC_ADDED, NULL);
	openthread_mutex_unlock();
	k_msleep(5000);
	zassert_equal(count(L_SYNC), TSYNC_N);
	zassert_equal(count(L_STATUS), 0, "Hello ohne Abriss");
}

/* ------------------------------------------------------------ Status */

ZTEST(net, test_status_repeats_unchanged_then_reports_change)
{
	uint32_t seq, n;

	mode = SILENT;
	net_send_now(false);
	WAIT(count(L_STATUS) == 1u, 1000);
	/* neuer Zustand, während die alte Meldung noch unterwegs ist */
	unit_state = 4;
	net_send_now(false);
	WAIT(count(L_STATUS) == 3u, 20000);
	mode = ANSWER;
	k_msleep(20000);

	seq = nth(L_STATUS, 0)->seq;
	n = count(L_STATUS);
	for (uint32_t i = 0; i < n - 1u; i++) {
		zassert_equal(nth(L_STATUS, i)->seq, seq, "Wiederholung mit neuer Nummer");
		zassert_equal(nth(L_STATUS, i)->state, 1, "Wiederholung mit neuem Inhalt");
		zassert_equal(nth(L_STATUS, i)->kind, NILM_ST_REGULAR);
	}
	zassert_true(nth(L_STATUS, n - 2u)->answered);
	zassert_equal(nth(L_STATUS, n - 1u)->seq, seq + 1u);
	zassert_equal(nth(L_STATUS, n - 1u)->state, 4);
	zassert_equal(nth(L_STATUS, n - 1u)->kind, NILM_ST_CHANGE);
}

/** Der Pi ist wieder da. */
static void answer_again(struct k_work *w)
{
	ARG_UNUSED(w);
	mode = ANSWER;
}

ZTEST(net, test_radio_off_waits_for_its_own_status)
{
	static K_WORK_DELAYABLE_DEFINE(again, answer_again);
	uint32_t off = n_disable;
	const struct entry *last;
	int64_t t0;
	uint32_t n;

	mode = SILENT;
	net_send_now(false); /* älterer Status, dessen Quittung nicht genügt */
	WAIT(count(L_STATUS) == 1u, 1000);
	unit_state = 5;
	lose_state = 5; /* der verlangte braucht einen zweiten Versuch */
	(void)k_work_schedule(&again, K_SECONDS(6));
	t0 = k_uptime_get();
	net_radio(false, 30000);

	zassert_true(k_uptime_get() - t0 < 20000, "nach der Quittung weiter gewartet");
	last = nth(L_STATUS, count(L_STATUS) - 1u);
	zassert_equal(last->state, 5, "letzter Zustand nicht gemeldet");
	zassert_true(last->answered);
	zassert_equal(n_disable, off + 1u);
	zassert_equal(info().state, NET_ST_OFF);
	n = n_trace;
	put_events(1);
	net_send_now(false);
	k_msleep(30000);
	zassert_equal(n_trace, n, "bei abgeschaltetem Funk gesendet");
}

ZTEST(net, test_radio_off_gives_up_and_old_status_precedes_hello)
{
	int64_t t0 = k_uptime_get();
	uint32_t seq, n;

	mode = SILENT;
	net_radio(false, 5000);
	/* Frist, dann höchstens noch der laufende Austausch */
	zassert_between_inclusive(k_uptime_get() - t0, 5000, 5000 + GIVE_UP_MS + 500);
	zassert_equal(info().state, NET_ST_OFF);

	seq = nth(L_STATUS, 0)->seq;
	n = count(L_STATUS);
	mode = ANSWER;
	net_radio(true, 0);
	k_msleep(100);
	attach(true);
	WAIT(count(L_STATUS) == n + 2u, 5000);
	zassert_equal(nth(L_STATUS, n)->seq, seq, "offene Meldung hinterlässt eine Lücke");
	zassert_equal(nth(L_STATUS, n + 1u)->seq, seq + 1u);
	zassert_equal(nth(L_STATUS, n + 1u)->kind, NILM_ST_HELLO);
}

/* ------------------------------------------------------------ Messdaten */

ZTEST(net, test_rms_in_parts_acked_after_last)
{
	cur.op.max_payload = 146; /* (146 - 24) / 16 = 7 Zeitpunkte */
	cur_gen++;
	put_rms(10);
	WAIT(count(L_ACK) == 1u, 30000);

	zassert_equal(count(L_RMS), 2);
	zassert_equal(nth(L_RMS, 0)->n, 7);
	zassert_equal(nth(L_RMS, 0)->value, 0);
	zassert_equal(nth(L_RMS, 0)->t_last, 100000000u - 3u * 1000000u);
	zassert_equal(nth(L_RMS, 1)->n, 3);
	zassert_equal(nth(L_RMS, 1)->value, 7);
	zassert_equal(nth(L_RMS, 1)->t_last, 100000000u);
	zassert_equal(nth(L_RMS, 0)->seq, nth(L_RMS, 1)->seq);
	zassert_true(nth(L_ACK, 0) > nth(L_RMS, 1), "vor dem letzten Teil quittiert");
	zassert_equal(nth(L_ACK, 0)->kind, STORE_RMS);
}

ZTEST(net, test_raw_resumes_where_pi_says)
{
	raw = (struct store_raw_info){ .raw_id = raw.raw_id + 1u, .boot_id = BOOT, .lsb_na = 1.0f,
				       .n_samples = 400 };
	raw_have = 240; /* vor einem Neustart schon übertragen */
	raw_waiting = true;
	net_kick();
	WAIT(count(L_ACK) == 1u, 30000);

	zassert_equal(count(L_RAW), 2);
	zassert_equal(nth(L_RAW, 0)->first, 0);
	zassert_equal(nth(L_RAW, 0)->n, 160);
	zassert_equal(nth(L_RAW, 1)->first, 240);
	zassert_equal(nth(L_RAW, 1)->n, 160);
	zassert_equal(nth(L_ACK, 0)->kind, STORE_RAW);
}

ZTEST(net, test_refused_events_are_dropped_after_three)
{
	refuse_path = L_EVENTS;
	refuse_code = OT_COAP_CODE_BAD_REQUEST;
	refuse_left = UINT32_MAX;
	put_events(2);
	put_rms(5);
	WAIT(count(L_ACK) == 2u, 30000);
	zassert_equal(count(L_EVENTS), 3);
	zassert_equal(store_pending(STORE_EV), 0);
	zassert_equal(info().tx_dropped, base.tx_dropped + 1u);
	zassert_equal(info().tx_rejected, base.tx_rejected + 3u);
}

ZTEST(net, test_silence_never_drops_events)
{
	mode = SILENT;
	put_events(2);
	k_msleep(300000);
	zassert_equal(count(L_ACK), 0);
	/* 10 Versuche zu je 4 s, danach alle 34 s einer */
	zassert_between_inclusive(count(L_EVENTS), 15, 20);
	mode = ANSWER;
	WAIT(count(L_ACK) == 1u, 40000);
	zassert_equal(info().tx_dropped, base.tx_dropped);
}

ZTEST(net, test_short_ack_keeps_events)
{
	ack_less = 1;
	put_events(2);
	WAIT(count(L_EVENTS) == 2u, 30000);
	zassert_equal(count(L_ACK), 0, "nicht gespeicherte Events quittiert");
	zassert_true(nth(L_EVENTS, 1)->t - nth(L_EVENTS, 0)->t >= 10000);
	ack_less = 0;
	WAIT(count(L_ACK) == 1u, 30000);
}

ZTEST(net, test_late_answer_belongs_to_old_exchange)
{
	uint32_t k = n_exch;

	mode = HOLD;
	put_events(1);
	WAIT(count(L_EVENTS) == 2u, 20000); /* der erste Austausch ist abgelaufen */
	release(k);
	k_msleep(100);
	zassert_equal(count(L_ACK), 0, "verspätete Antwort gezählt");
	release(k + 1u);
	k_msleep(100);
	zassert_equal(count(L_ACK), 1);
	zassert_equal(info().tx_ok, base.tx_ok + 1u);
}

ZTEST(net, test_send_error_frees_message_and_retries)
{
	mode = NO_SEND;
	put_events(1);
	k_msleep(60000);
	/* alle 10 s einer; after() prüft, dass keine Nachricht liegen bleibt */
	zassert_between_inclusive(info().tx_errors - base.tx_errors, 5, 7);
	mode = ANSWER;
	WAIT(count(L_ACK) == 1u, 20000);
}

/* ------------------------------------------------------------ Konfiguration */

/** Stand ver mit leerem Inhalt auf dem Pi hinterlegen: CBOR {0: ver}, ver 24 bis 255. */
static void pi_store_cfg(uint8_t ver)
{
	const uint8_t cbor[] = { 0xA1, 0x00, 0x18, ver };

	memcpy(pi_cfg, cbor, sizeof(cbor));
	pi_cfg_len = sizeof(cbor);
	pi_cfg_ver = ver;
}

/** Drei Austausche, deren Quittungen den Stand auf dem Pi melden. */
static void three_exchanges(void)
{
	for (int i = 0; i < 3; i++) {
		put_events(1);
		k_msleep(5000);
	}
}

ZTEST(net, test_config_is_applied_and_followed_by_hello)
{
	pi_store_cfg(100);
	three_exchanges();
	zassert_equal(count(L_CONFIG), 1);
	zassert_equal(cur.cfg_ver, 100);
	zassert_equal(count(L_STATUS), 1);
	zassert_equal(nth(L_STATUS, 0)->kind, NILM_ST_HELLO);
	zassert_equal(nth(L_STATUS, 0)->value, 100, "Hello mit altem Stand");
	zassert_true(nth(L_STATUS, 0) > nth(L_CONFIG, 0));
}

ZTEST(net, test_unusable_config_is_fetched_once)
{
	pi_store_cfg(101);
	pi_cfg_len = 2; /* abgeschnitten */
	three_exchanges();
	zassert_equal(count(L_CONFIG), 1, "unlesbar: %u-mal geholt", count(L_CONFIG));

	pi_store_cfg(102);
	apply_err = -EINVAL;
	three_exchanges();
	zassert_equal(count(L_CONFIG), 2, "abgelehnt: %u-mal geholt", count(L_CONFIG) - 1u);
	zassert_equal(count(L_STATUS), 0);

	apply_err = 0;
	pi_store_cfg(103);
	three_exchanges();
	zassert_equal(count(L_CONFIG), 3, "neuer Stand nicht geholt");
	zassert_equal(cur.cfg_ver, 103);
}
