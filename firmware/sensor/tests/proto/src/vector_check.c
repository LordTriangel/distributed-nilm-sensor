/*
 * Prüflogik für die Protokoll-Testvektoren.
 *
 * Gutfälle: (1) Kodieren der erwarteten Struktur ergibt genau die Bytes des
 * Vektors, (2) Dekodieren der Bytes und erneutes Kodieren ergibt dieselben
 * Bytes. Weil der Kodierer jedes Feld schreibt, folgt aus (1) und (2), dass
 * der Dekoder die erwarteten Werte liefert. Die Konfiguration hat auf der
 * Einheit keinen Kodierer, dort wird Feld für Feld verglichen.
 * Fehlerfälle: Dekodieren liefert genau den erwarteten Fehlercode.
 *
 * SPDX-License-Identifier: MIT
 */

#include <string.h>

#include "vector_check.h"
#include "vectors_gen.h"

/* Gemeinsame Signaturen, damit alle Nachrichten über eine Tabelle laufen */
typedef int (*enc_fn)(const void *m, uint8_t *buf, size_t cap);
typedef int (*dec_fn)(const uint8_t *buf, size_t len, void *m);

/*
 * enc_<n>() und dec_<n>(): Codec einer Nachricht mit void-Zeiger statt Strukturtyp. Der Aufruf
 * über einen nur umgewandelten Funktionszeiger wäre in C undefiniert.
 */
#define CODEC(n, T)                                                                                \
	static int enc_##n(const void *m, uint8_t *buf, size_t cap)                                \
	{                                                                                          \
		return nilm_##n##_encode((const T *)m, buf, cap);                                  \
	}                                                                                          \
	static int dec_##n(const uint8_t *buf, size_t len, void *m)                                \
	{                                                                                          \
		return nilm_##n##_decode(buf, len, (T *)m);                                        \
	}

CODEC(events, struct nilm_events)
CODEC(rms, struct nilm_rms)
CODEC(raw, struct nilm_raw)
CODEC(status, struct nilm_status)
CODEC(ack, struct nilm_ack)
CODEC(sync_req, struct nilm_sync_req)
CODEC(sync_resp, struct nilm_sync_resp)

/**
 * @brief nilm_cfg_decode() mit der Signatur dec_fn; einen Kodierer gibt es nicht.
 *
 * @param[in] buf empfangene Bytes
 * @param[in] len Anzahl der Bytes
 * @param[out] m struct nilm_cfg
 * @return wie nilm_cfg_decode()
 */
static int dec_cfg(const uint8_t *buf, size_t len, void *m)
{
	return nilm_cfg_decode(buf, len, (struct nilm_cfg *)m);
}

static const struct {
	enc_fn enc;
	dec_fn dec;
} codecs[] = {
	[MSG_EVENTS] = {enc_events, dec_events},
	[MSG_RMS] = {enc_rms, dec_rms},
	[MSG_RAW] = {enc_raw, dec_raw},
	[MSG_STATUS] = {enc_status, dec_status},
	[MSG_ACK] = {enc_ack, dec_ack},
	[MSG_SYNC_REQ] = {enc_sync_req, dec_sync_req},
	[MSG_SYNC_RESP] = {enc_sync_resp, dec_sync_resp},
	[MSG_CONFIG] = {NULL, dec_cfg},
};

static union {
	struct nilm_events events;
	struct nilm_rms rms;
	struct nilm_raw raw;
	struct nilm_status status;
	struct nilm_ack ack;
	struct nilm_sync_req sync_req;
	struct nilm_sync_resp sync_resp;
	struct nilm_cfg cfg;
} dec;

static uint8_t buf[NILM_MAX_PAYLOAD + 64];

size_t vector_count(void)
{
	return N_VECTORS;
}

const struct vec *vector_get(size_t i)
{
	return &vectors[i];
}

/**
 * @brief Zwei Kanaleinträge vergleichen, Feld für Feld (Füllbytes dürfen abweichen).
 *
 * @param[in] a erster Eintrag
 * @param[in] b zweiter Eintrag
 * @return true, wenn gleich
 */
static bool cfg_ch_equal(const struct nilm_cfg_ch *a, const struct nilm_cfg_ch *b)
{
	return a->present == b->present && a->ch == b->ch && a->enabled == b->enabled &&
	       a->pga == b->pga && a->cal_gain == b->cal_gain && a->cal_offset == b->cal_offset &&
	       a->thr_abs_ma == b->thr_abs_ma && a->thr_rel_permille == b->thr_rel_permille &&
	       a->raw_enabled == b->raw_enabled;
}

/**
 * @brief Zwei Konfigurationen vergleichen, Feld für Feld.
 *
 * @param[in] a erste Konfiguration
 * @param[in] b zweite Konfiguration
 * @return true, wenn gleich
 */
static bool cfg_equal(const struct nilm_cfg *a, const struct nilm_cfg *b)
{
	if (a->cfg_ver != b->cfg_ver || a->n_channels != b->n_channels) {
		return false;
	}
	for (unsigned int i = 0; i < a->n_channels; i++) {
		if (!cfg_ch_equal(&a->channels[i], &b->channels[i])) {
			return false;
		}
	}
	return a->det.present == b->det.present && a->det.w_half == b->det.w_half &&
	       a->det.gap_half == b->det.gap_half && a->det.rest_ma == b->det.rest_ma &&
	       a->det.rest_permille == b->det.rest_permille &&
	       a->det.max_trans_ms == b->det.max_trans_ms && a->raw.present == b->raw.present &&
	       a->raw.pre_samples == b->raw.pre_samples &&
	       a->raw.post_samples == b->raw.post_samples &&
	       a->raw.max_per_hour == b->raw.max_per_hour && a->op.present == b->op.present &&
	       a->op.rms_interval_ms == b->op.rms_interval_ms &&
	       a->op.sync_interval_s == b->op.sync_interval_s &&
	       a->op.poll_idle_ms == b->op.poll_idle_ms &&
	       a->op.poll_active_ms == b->op.poll_active_ms && a->op.bundle_ms == b->op.bundle_ms &&
	       a->op.status_interval_s == b->op.status_interval_s &&
	       a->op.max_payload == b->op.max_payload;
}

/**
 * @brief Prüfen, ob buf genau die Bytes des Vektors enthält.
 *
 * @param[in] n Länge aus dem Kodierer; negativ = Kodierfehler
 * @param[in] v Vektor
 * @return true, wenn gleich
 */
static bool same_bytes(int n, const struct vec *v)
{
	return n == (int)v->len && memcmp(buf, v->data, v->len) == 0;
}

const char *vector_check(const struct vec *v)
{
	int rc;

	memset(&dec, 0xA5, sizeof(dec)); /* Reste aus dem vorigen Vektor sollen auffallen */
	rc = codecs[v->msg].dec(v->data, v->len, &dec);
	if (v->error != NILM_PROTO_OK) {
		return rc == v->error ? NULL : "falscher Fehlercode beim Dekodieren";
	}
	if (rc != NILM_PROTO_OK) {
		return "Dekodieren schlug fehl";
	}
	if (v->msg == MSG_CONFIG) {
		return cfg_equal(&dec.cfg, v->expected) ? NULL : "Konfiguration weicht ab";
	}
	if (!same_bytes(codecs[v->msg].enc(&dec, buf, sizeof(buf)), v)) {
		return "Dekodieren + Kodieren ergibt andere Bytes";
	}
	if (v->roundtrip && !same_bytes(codecs[v->msg].enc(v->expected, buf, sizeof(buf)), v)) {
		return "Kodieren der erwarteten Felder ergibt andere Bytes";
	}
	return NULL;
}

const char *extra_checks(void)
{
	static struct nilm_raw raw;
	static struct nilm_events ev;
	static struct nilm_cfg cfg;
	uint8_t small[] = {0xA2, 0x00, 0x01, 0x04, 0xA1, 0x06, 0x18, NILM_HELLO_LEN - 1};
	const struct nilm_ack ack = {.ack_seq = 1, .has_next_offset = true, .next_offset = 3};

	if (nilm_ack_encode(&ack, buf, 9) != NILM_PROTO_E_NOSPC) {
		return "Ack: zu kleiner Puffer nicht erkannt";
	}
	raw = (struct nilm_raw){.raw_id = 1, .n_samples = 2, .count = 2, .samples = {0, 1L << 23}};
	if (nilm_raw_encode(&raw, buf, sizeof(buf)) != NILM_PROTO_E_RANGE) {
		return "Raw: Abtastwert außerhalb int24 nicht erkannt";
	}
	raw.samples[1] = -(1L << 23);
	if (nilm_raw_encode(&raw, buf, sizeof(buf)) != 32 + 6 ||
	    nilm_raw_decode(buf, 38, &raw) != NILM_PROTO_OK || raw.samples[1] != -(1L << 23)) {
		return "Raw: kleinster int24-Wert nicht verlustfrei";
	}
	ev = (struct nilm_events){.count = NILM_EV_MAX + 1};
	for (unsigned int i = 0; i < NILM_EV_MAX; i++) {
		ev.events[i] = (struct nilm_event){.ch = 0, .kind = NILM_EV_RISING};
	}
	if (nilm_events_encode(&ev, buf, sizeof(buf)) != NILM_PROTO_E_RANGE) {
		return "Events: mehr als NILM_EV_MAX nicht abgewiesen";
	}
	ev.count = NILM_EV_MAX;
	if (nilm_events_encode(&ev, buf, NILM_MAX_PAYLOAD) != 16 + 32 * NILM_EV_MAX) {
		return "Events: volles Paket nicht kodiert";
	}
	/* {0: 1, 4: {6: max_payload}}: das Hello mit 146 Byte muss immer hineinpassen */
	if (nilm_cfg_decode(small, sizeof(small), &cfg) != NILM_PROTO_E_RANGE) {
		return "Konfiguration: max_payload 145 nicht abgewiesen";
	}
	small[sizeof(small) - 1] = NILM_HELLO_LEN;
	if (nilm_cfg_decode(small, sizeof(small), &cfg) != NILM_PROTO_OK ||
	    cfg.op.max_payload != NILM_HELLO_LEN) {
		return "Konfiguration: max_payload 146 nicht angenommen";
	}
	return NULL;
}
