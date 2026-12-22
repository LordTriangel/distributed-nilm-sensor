/*
 * Kodierung und Dekodierung der Pakete nach proto/FORMAT.md.
 * Ohne Zephyr-Abhängigkeit, läuft auch auf dem PC (siehe tests/proto).
 *
 * SPDX-License-Identifier: MIT
 */

#include <string.h>

#include "proto/nilm_proto.h"

/* ------------------------------------------------------------ Byte-Hilfen */

/**
 * @brief 16-bit-Wert Little-Endian schreiben.
 *
 * @param[out] p Ziel im Puffer
 * @param[in] v Wert
 */
static void put_u16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

/**
 * @brief 32-bit-Wert Little-Endian schreiben.
 *
 * @param[out] p Ziel im Puffer
 * @param[in] v Wert
 */
static void put_u32(uint8_t *p, uint32_t v)
{
	put_u16(p, (uint16_t)v);
	put_u16(p + 2, (uint16_t)(v >> 16));
}

/**
 * @brief 64-bit-Wert Little-Endian schreiben.
 *
 * @param[out] p Ziel im Puffer
 * @param[in] v Wert
 */
static void put_u64(uint8_t *p, uint64_t v)
{
	put_u32(p, (uint32_t)v);
	put_u32(p + 4, (uint32_t)(v >> 32));
}

/**
 * @brief Gleitkommazahl (IEEE 754, 32 bit) Little-Endian schreiben.
 *
 * @param[out] p Ziel im Puffer
 * @param[in] f Wert
 */
static void put_f32(uint8_t *p, float f)
{
	uint32_t v;

	memcpy(&v, &f, sizeof(v));
	put_u32(p, v);
}

/**
 * @brief 16-bit-Wert Little-Endian lesen.
 *
 * @param[in] p Quelle im Puffer
 * @return gelesener Wert
 */
static uint16_t get_u16(const uint8_t *p)
{
	return (uint16_t)(p[0] | (uint16_t)p[1] << 8);
}

/**
 * @brief 32-bit-Wert Little-Endian lesen.
 *
 * @param[in] p Quelle im Puffer
 * @return gelesener Wert
 */
static uint32_t get_u32(const uint8_t *p)
{
	return get_u16(p) | (uint32_t)get_u16(p + 2) << 16;
}

/**
 * @brief 64-bit-Wert Little-Endian lesen.
 *
 * @param[in] p Quelle im Puffer
 * @return gelesener Wert
 */
static uint64_t get_u64(const uint8_t *p)
{
	return get_u32(p) | (uint64_t)get_u32(p + 4) << 32;
}

/**
 * @brief Gleitkommazahl (IEEE 754, 32 bit) Little-Endian lesen.
 *
 * @param[in] p Quelle im Puffer
 * @return gelesener Wert
 */
static float get_f32(const uint8_t *p)
{
	uint32_t v = get_u32(p);
	float f;

	memcpy(&f, &v, sizeof(f));
	return f;
}

/**
 * @brief Gesetzte Bits zählen.
 *
 * @param[in] v Bitmaske
 * @return Anzahl, 0 bis 8
 */
static unsigned int popcount8(uint8_t v)
{
	unsigned int n = 0;

	for (; v != 0u; v &= (uint8_t)(v - 1u)) {
		n++;
	}
	return n;
}

/* ------------------------------------------------------------ Kopf und Längen */

/**
 * @brief Gemeinsamen Paketkopf (NILM_HDR_LEN Byte) schreiben.
 *
 * @param[out] p Anfang des Pakets
 * @param[in] type Nachrichtenart, NILM_T_*
 * @param[in] unit_id Kennung der Einheit
 * @param[in] boot_id Kennung des Starts
 */
static void put_hdr(uint8_t *p, uint8_t type, uint16_t unit_id, uint32_t boot_id)
{
	p[0] = NILM_PROTO_VER;
	p[1] = type;
	put_u16(p + 2, unit_id);
	put_u32(p + 4, boot_id);
}

/**
 * @brief Paketkopf prüfen und lesen (FORMAT.md 1.3, Schritte 1 bis 5).
 *
 * @param[in] buf empfangene Bytes
 * @param[in] len Anzahl der Bytes
 * @param[in] type erwartete Nachrichtenart, NILM_T_*
 * @param[in] fixed Länge des festen Teils in Byte
 * @param[out] unit_id Kennung der Einheit
 * @param[out] boot_id Kennung des Starts
 * @return NILM_PROTO_OK oder ein negativer Fehler
 */
static int check_hdr(const uint8_t *buf, size_t len, uint8_t type, size_t fixed,
		     uint16_t *unit_id, uint32_t *boot_id)
{
	if (len > NILM_MAX_PAYLOAD) {
		return NILM_PROTO_E_TOO_LONG;
	}
	if (len < NILM_HDR_LEN) {
		return NILM_PROTO_E_SHORT;
	}
	if (buf[0] != NILM_PROTO_VER) {
		return NILM_PROTO_E_VERSION;
	}
	if (buf[1] != type) {
		return NILM_PROTO_E_TYPE;
	}
	if (len < fixed) {
		return NILM_PROTO_E_SHORT;
	}
	*unit_id = get_u16(buf + 2);
	*boot_id = get_u32(buf + 4);
	return NILM_PROTO_OK;
}

/**
 * @brief Gesamtlänge prüfen (FORMAT.md 1.3, Schritt 7): genau die verlangte.
 *
 * @param[in] len Anzahl der empfangenen Bytes
 * @param[in] total verlangte Länge
 * @return NILM_PROTO_OK, NILM_PROTO_E_SHORT oder NILM_PROTO_E_LENGTH
 */
static int check_total(size_t len, size_t total)
{
	if (len < total) {
		return NILM_PROTO_E_SHORT;
	}
	return len == total ? NILM_PROTO_OK : NILM_PROTO_E_LENGTH;
}

/* ------------------------------------------------------------ POST e */

/**
 * @brief Wertebereich eines Events prüfen (Kanal und Art).
 *
 * @param[in] e Event
 * @return true, wenn zulässig
 */
static bool event_ok(const struct nilm_event *e)
{
	return e->ch < NILM_N_CH && (e->kind == NILM_EV_RISING || e->kind == NILM_EV_FALLING);
}

int nilm_events_encode(const struct nilm_events *m, uint8_t *buf, size_t cap)
{
	size_t len = NILM_EV_FIXED_LEN + (size_t)m->count * NILM_EV_REC_SIZE;

	if (m->count == 0u || m->count > NILM_EV_MAX) {
		return NILM_PROTO_E_RANGE;
	}
	for (unsigned int i = 0; i < m->count; i++) {
		if (!event_ok(&m->events[i])) {
			return NILM_PROTO_E_RANGE;
		}
	}
	if (cap < len) {
		return NILM_PROTO_E_NOSPC;
	}
	put_hdr(buf, NILM_T_EVENTS, m->unit_id, m->boot_id);
	put_u32(buf + 8, m->first_seq);
	buf[12] = m->count;
	buf[13] = NILM_EV_REC_SIZE;
	put_u16(buf + 14, 0);
	for (unsigned int i = 0; i < m->count; i++) {
		const struct nilm_event *e = &m->events[i];
		uint8_t *p = buf + NILM_EV_FIXED_LEN + i * NILM_EV_REC_SIZE;

		put_u64(p, e->t_start_us);
		put_u16(p + 8, e->dur_ms);
		p[10] = e->ch;
		p[11] = e->kind;
		p[12] = e->flags;
		p[13] = e->det;
		put_u16(p + 14, e->i_pre_ma);
		put_u16(p + 16, e->i_post_ma);
		put_u16(p + 18, e->i_os_ma);
		put_u32(p + 20, e->i_peak_ma);
		put_u32(p + 24, e->raw_id);
		put_u32(p + 28, 0);
	}
	return (int)len;
}

int nilm_events_decode(const uint8_t *buf, size_t len, struct nilm_events *m)
{
	int rc = check_hdr(buf, len, NILM_T_EVENTS, NILM_EV_FIXED_LEN, &m->unit_id, &m->boot_id);

	if (rc != NILM_PROTO_OK) {
		return rc;
	}
	m->first_seq = get_u32(buf + 8);
	m->count = buf[12];
	if (m->count == 0u || buf[13] != NILM_EV_REC_SIZE) {
		return NILM_PROTO_E_RANGE;
	}
	/* count > NILM_EV_MAX ergäbe mehr als 512 Byte, das hat check_hdr schon abgewiesen
	 * oder check_total weist es jetzt ab.
	 */
	rc = check_total(len, NILM_EV_FIXED_LEN + (size_t)m->count * NILM_EV_REC_SIZE);
	if (rc != NILM_PROTO_OK) {
		return rc;
	}
	for (unsigned int i = 0; i < m->count; i++) {
		struct nilm_event *e = &m->events[i];
		const uint8_t *p = buf + NILM_EV_FIXED_LEN + i * NILM_EV_REC_SIZE;

		e->t_start_us = get_u64(p);
		e->dur_ms = get_u16(p + 8);
		e->ch = p[10];
		e->kind = p[11];
		e->flags = p[12];
		e->det = p[13];
		e->i_pre_ma = get_u16(p + 14);
		e->i_post_ma = get_u16(p + 16);
		e->i_os_ma = get_u16(p + 18);
		e->i_peak_ma = get_u32(p + 20);
		e->raw_id = get_u32(p + 24);
		if (!event_ok(e)) {
			return NILM_PROTO_E_RANGE;
		}
	}
	return NILM_PROTO_OK;
}

/* ------------------------------------------------------------ POST r */

/**
 * @brief Festen Teil einer RMS-Nachricht prüfen.
 *
 * @param[in] n Anzahl der Zeitpunkte
 * @param[in] ch_mask Kanalmaske
 * @param[in] interval_ms Abstand der Zeitpunkte in ms
 * @return true, wenn alle drei Werte ungleich 0 sind
 */
static bool rms_fixed_ok(uint8_t n, uint8_t ch_mask, uint16_t interval_ms)
{
	return n != 0u && ch_mask != 0u && interval_ms != 0u;
}

int nilm_rms_encode(const struct nilm_rms *m, uint8_t *buf, size_t cap)
{
	size_t nval = (size_t)m->n * popcount8(m->ch_mask);
	size_t len = NILM_RMS_FIXED_LEN + 2u * nval;

	if (!rms_fixed_ok(m->n, m->ch_mask, m->interval_ms) || nval > NILM_RMS_MAX_VALUES) {
		return NILM_PROTO_E_RANGE;
	}
	if (cap < len) {
		return NILM_PROTO_E_NOSPC;
	}
	put_hdr(buf, NILM_T_RMS, m->unit_id, m->boot_id);
	put_u32(buf + 8, m->seq);
	put_u64(buf + 12, m->t_last_us);
	put_u16(buf + 20, m->interval_ms);
	buf[22] = m->n;
	buf[23] = m->ch_mask;
	for (size_t i = 0; i < nval; i++) {
		put_u16(buf + NILM_RMS_FIXED_LEN + 2u * i, m->values[i]);
	}
	return (int)len;
}

int nilm_rms_decode(const uint8_t *buf, size_t len, struct nilm_rms *m)
{
	int rc = check_hdr(buf, len, NILM_T_RMS, NILM_RMS_FIXED_LEN, &m->unit_id, &m->boot_id);
	size_t nval;

	if (rc != NILM_PROTO_OK) {
		return rc;
	}
	m->seq = get_u32(buf + 8);
	m->t_last_us = get_u64(buf + 12);
	m->interval_ms = get_u16(buf + 20);
	m->n = buf[22];
	m->ch_mask = buf[23];
	if (!rms_fixed_ok(m->n, m->ch_mask, m->interval_ms)) {
		return NILM_PROTO_E_RANGE;
	}
	nval = (size_t)m->n * popcount8(m->ch_mask);
	rc = check_total(len, NILM_RMS_FIXED_LEN + 2u * nval);
	if (rc != NILM_PROTO_OK) {
		return rc;
	}
	for (size_t i = 0; i < nval; i++) {
		m->values[i] = get_u16(buf + NILM_RMS_FIXED_LEN + 2u * i);
	}
	return NILM_PROTO_OK;
}

/* ------------------------------------------------------------ POST w */
#define INT24_MIN (-(1L << 23))
#define INT24_MAX ((1L << 23) - 1)

/**
 * @brief Festen Teil einer Rohdaten-Nachricht prüfen.
 *
 * @param[in] raw_id Nummer des Fensters
 * @param[in] ch Kanal
 * @param[in] fmt Zahlenformat, NILM_RAW_FMT_*
 * @param[in] n_samples Länge des ganzen Fensters in Werten
 * @param[in] offset erster Wert dieses Stücks
 * @param[in] count Anzahl der Werte in diesem Stück
 * @return true, wenn alles zulässig ist und das Stück im Fenster liegt
 */
static bool raw_fixed_ok(uint32_t raw_id, uint8_t ch, uint8_t fmt, uint16_t n_samples,
			 uint16_t offset, uint16_t count)
{
	return raw_id != 0u && ch < NILM_N_CH && fmt == NILM_RAW_FMT_INT24 && count != 0u &&
	       (uint32_t)offset + count <= n_samples;
}

int nilm_raw_encode(const struct nilm_raw *m, uint8_t *buf, size_t cap)
{
	size_t len = NILM_RAW_FIXED_LEN + 3u * (size_t)m->count;

	if (!raw_fixed_ok(m->raw_id, m->ch, m->fmt, m->n_samples, m->offset, m->count) ||
	    m->count > NILM_RAW_MAX_COUNT) {
		return NILM_PROTO_E_RANGE;
	}
	for (unsigned int i = 0; i < m->count; i++) {
		if (m->samples[i] < INT24_MIN || m->samples[i] > INT24_MAX) {
			return NILM_PROTO_E_RANGE;
		}
	}
	if (cap < len) {
		return NILM_PROTO_E_NOSPC;
	}
	put_hdr(buf, NILM_T_RAW, m->unit_id, m->boot_id);
	put_u32(buf + 8, m->raw_id);
	buf[12] = m->ch;
	buf[13] = m->fmt;
	put_u16(buf + 14, m->n_samples);
	put_u64(buf + 16, m->t_first_us);
	put_f32(buf + 24, m->lsb_na);
	put_u16(buf + 28, m->offset);
	put_u16(buf + 30, m->count);
	for (unsigned int i = 0; i < m->count; i++) {
		uint32_t v = (uint32_t)m->samples[i];
		uint8_t *p = buf + NILM_RAW_FIXED_LEN + 3u * i;

		p[0] = (uint8_t)v;
		p[1] = (uint8_t)(v >> 8);
		p[2] = (uint8_t)(v >> 16);
	}
	return (int)len;
}

int nilm_raw_decode(const uint8_t *buf, size_t len, struct nilm_raw *m)
{
	int rc = check_hdr(buf, len, NILM_T_RAW, NILM_RAW_FIXED_LEN, &m->unit_id, &m->boot_id);

	if (rc != NILM_PROTO_OK) {
		return rc;
	}
	m->raw_id = get_u32(buf + 8);
	m->ch = buf[12];
	m->fmt = buf[13];
	m->n_samples = get_u16(buf + 14);
	m->t_first_us = get_u64(buf + 16);
	m->lsb_na = get_f32(buf + 24);
	m->offset = get_u16(buf + 28);
	m->count = get_u16(buf + 30);
	if (!raw_fixed_ok(m->raw_id, m->ch, m->fmt, m->n_samples, m->offset, m->count)) {
		return NILM_PROTO_E_RANGE;
	}
	rc = check_total(len, NILM_RAW_FIXED_LEN + 3u * (size_t)m->count);
	if (rc != NILM_PROTO_OK) {
		return rc;
	}
	for (unsigned int i = 0; i < m->count; i++) {
		const uint8_t *p = buf + NILM_RAW_FIXED_LEN + 3u * i;
		uint32_t v = p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16;

		/* Vorzeichen von Bit 23 erweitern, ohne implementierungsabhängige Schiebung */
		m->samples[i] = (int32_t)(v ^ 0x800000u) - 0x800000;
	}
	return NILM_PROTO_OK;
}

/* ------------------------------------------------------------ POST s */

/**
 * @brief Wertebereich der Felder kind und adc_mode prüfen.
 *
 * @param[in] kind Art der Meldung, NILM_ST_*
 * @param[in] adc_mode Leistungsmodus des ADC, 0 bis 2
 * @return true, wenn beide zulässig sind
 */
static bool status_fixed_ok(uint8_t kind, uint8_t adc_mode)
{
	return kind <= NILM_ST_CHANGE && adc_mode <= 2u;
}

int nilm_status_encode(const struct nilm_status *m, uint8_t *buf, size_t cap)
{
	size_t len = m->kind == NILM_ST_HELLO ? NILM_HELLO_LEN : NILM_STATUS_LEN;
	const uint16_t cnt[] = {m->cnt_crc,	m->cnt_lost_blocks, m->cnt_chain_restart,
				m->cnt_overflow, m->cnt_tx_fail,    m->cnt_mac_retry,
				m->cnt_cca_fail};

	if (!status_fixed_ok(m->kind, m->adc_mode)) {
		return NILM_PROTO_E_RANGE;
	}
	if (cap < len) {
		return NILM_PROTO_E_NOSPC;
	}
	put_hdr(buf, NILM_T_STATUS, m->unit_id, m->boot_id);
	put_u32(buf + 8, m->seq);
	buf[12] = m->kind;
	buf[13] = m->state;
	buf[14] = m->reset_reason;
	buf[15] = m->soc_pct;
	put_u32(buf + 16, m->uptime_s);
	put_u64(buf + 20, m->t_now_us);
	put_u16(buf + 28, m->vbat_mv);
	put_u16(buf + 30, m->cfg_ver);
	put_u32(buf + 32, m->fw_ver);
	buf[36] = m->eh_on_pct;
	buf[37] = (uint8_t)m->rssi_dbm;
	put_u16(buf + 38, m->parent_rloc16);
	for (unsigned int i = 0; i < 7u; i++) {
		put_u16(buf + 40 + 2u * i, cnt[i]);
	}
	buf[54] = m->fill_ev_pct;
	buf[55] = m->fill_rms_pct;
	buf[56] = m->fill_raw_pct;
	buf[57] = (uint8_t)m->temp_c;
	put_u16(buf + 58, m->filter_delay_us);
	buf[60] = m->adc_mode;
	buf[61] = m->pwr_flags;
	put_u32(buf + 62, m->fdata_mhz);
	if (m->kind == NILM_ST_HELLO) {
		for (unsigned int i = 0; i < NILM_N_CH; i++) {
			uint8_t *p = buf + NILM_STATUS_LEN + 10u * i;

			p[0] = m->channels[i].pga;
			put_f32(p + 1, m->channels[i].cal_gain);
			p[5] = m->channels[i].enabled;
			put_u32(p + 6, (uint32_t)m->channels[i].cal_offset);
		}
	}
	return (int)len;
}

int nilm_status_decode(const uint8_t *buf, size_t len, struct nilm_status *m)
{
	int rc = check_hdr(buf, len, NILM_T_STATUS, NILM_STATUS_LEN, &m->unit_id, &m->boot_id);
	uint16_t *const cnt[] = {&m->cnt_crc,	    &m->cnt_lost_blocks, &m->cnt_chain_restart,
				 &m->cnt_overflow, &m->cnt_tx_fail,	&m->cnt_mac_retry,
				 &m->cnt_cca_fail};

	if (rc != NILM_PROTO_OK) {
		return rc;
	}
	m->seq = get_u32(buf + 8);
	m->kind = buf[12];
	m->state = buf[13];
	m->reset_reason = buf[14];
	m->soc_pct = buf[15];
	m->uptime_s = get_u32(buf + 16);
	m->t_now_us = get_u64(buf + 20);
	m->vbat_mv = get_u16(buf + 28);
	m->cfg_ver = get_u16(buf + 30);
	m->fw_ver = get_u32(buf + 32);
	m->eh_on_pct = buf[36];
	m->rssi_dbm = (int8_t)buf[37];
	m->parent_rloc16 = get_u16(buf + 38);
	for (unsigned int i = 0; i < 7u; i++) {
		*cnt[i] = get_u16(buf + 40 + 2u * i);
	}
	m->fill_ev_pct = buf[54];
	m->fill_rms_pct = buf[55];
	m->fill_raw_pct = buf[56];
	m->temp_c = (int8_t)buf[57];
	m->filter_delay_us = get_u16(buf + 58);
	m->adc_mode = buf[60];
	m->pwr_flags = buf[61];
	m->fdata_mhz = get_u32(buf + 62);
	if (!status_fixed_ok(m->kind, m->adc_mode)) {
		return NILM_PROTO_E_RANGE;
	}
	rc = check_total(len, m->kind == NILM_ST_HELLO ? NILM_HELLO_LEN : NILM_STATUS_LEN);
	if (rc != NILM_PROTO_OK || m->kind != NILM_ST_HELLO) {
		return rc;
	}
	for (unsigned int i = 0; i < NILM_N_CH; i++) {
		const uint8_t *p = buf + NILM_STATUS_LEN + 10u * i;

		m->channels[i].pga = p[0];
		m->channels[i].cal_gain = get_f32(p + 1);
		m->channels[i].enabled = p[5];
		m->channels[i].cal_offset = (int32_t)get_u32(p + 6);
	}
	return NILM_PROTO_OK;
}

/* ------------------------------------------------------------ Antwort auf POST */
int nilm_ack_encode(const struct nilm_ack *m, uint8_t *buf, size_t cap)
{
	size_t len = m->has_next_offset ? 10u : 8u;

	if (cap < len) {
		return NILM_PROTO_E_NOSPC;
	}
	put_u32(buf, m->ack_seq);
	put_u16(buf + 4, m->cfg_ver);
	put_u16(buf + 6, m->flags);
	if (m->has_next_offset) {
		put_u16(buf + 8, m->next_offset);
	}
	return (int)len;
}

int nilm_ack_decode(const uint8_t *buf, size_t len, struct nilm_ack *m)
{
	if (len < 8u) {
		return NILM_PROTO_E_SHORT;
	}
	if (len != 8u && len != 10u) {
		return NILM_PROTO_E_LENGTH;
	}
	m->ack_seq = get_u32(buf);
	m->cfg_ver = get_u16(buf + 4);
	m->flags = get_u16(buf + 6);
	m->has_next_offset = len == 10u;
	m->next_offset = m->has_next_offset ? get_u16(buf + 8) : 0u;
	return NILM_PROTO_OK;
}

/* ------------------------------------------------------------ Zeitabgleich */

/**
 * @brief Kopf und Länge eines Zeitabgleich-Pakets prüfen.
 *
 * @param[in] buf empfangene Bytes
 * @param[in] len Anzahl der Bytes
 * @param[in] response true: Antwort erwartet, false: Anfrage oder Nachtrag
 * @param[in] size verlangte Länge
 * @return NILM_PROTO_OK oder ein negativer Fehler
 */
static int check_sync(const uint8_t *buf, size_t len, bool response, size_t size)
{
	if (len < 2u) {
		return NILM_PROTO_E_SHORT;
	}
	if (buf[0] != NILM_SYNC_VER) {
		return NILM_PROTO_E_VERSION;
	}
	if (response ? buf[1] != NILM_SYNC_RESP
		     : (buf[1] != NILM_SYNC_REQ && buf[1] != NILM_SYNC_FOLLOWUP)) {
		return NILM_PROTO_E_TYPE;
	}
	return check_total(len, size);
}

int nilm_sync_req_encode(const struct nilm_sync_req *m, uint8_t *buf, size_t cap)
{
	if (m->type != NILM_SYNC_REQ && m->type != NILM_SYNC_FOLLOWUP) {
		return NILM_PROTO_E_RANGE;
	}
	if (cap < NILM_SYNC_REQ_LEN) {
		return NILM_PROTO_E_NOSPC;
	}
	buf[0] = NILM_SYNC_VER;
	buf[1] = m->type;
	put_u16(buf + 2, m->unit_id);
	put_u32(buf + 4, m->boot_id);
	put_u32(buf + 8, m->seq);
	put_u32(buf + 12, m->prev_seq);
	put_u64(buf + 16, m->t1_us);
	put_u64(buf + 24, m->prev_t4_us);
	return (int)NILM_SYNC_REQ_LEN;
}

int nilm_sync_req_decode(const uint8_t *buf, size_t len, struct nilm_sync_req *m)
{
	int rc = check_sync(buf, len, false, NILM_SYNC_REQ_LEN);

	if (rc != NILM_PROTO_OK) {
		return rc;
	}
	m->type = buf[1];
	m->unit_id = get_u16(buf + 2);
	m->boot_id = get_u32(buf + 4);
	m->seq = get_u32(buf + 8);
	m->prev_seq = get_u32(buf + 12);
	m->t1_us = get_u64(buf + 16);
	m->prev_t4_us = get_u64(buf + 24);
	return NILM_PROTO_OK;
}

int nilm_sync_resp_encode(const struct nilm_sync_resp *m, uint8_t *buf, size_t cap)
{
	if (cap < NILM_SYNC_RESP_LEN) {
		return NILM_PROTO_E_NOSPC;
	}
	buf[0] = NILM_SYNC_VER;
	buf[1] = NILM_SYNC_RESP;
	put_u16(buf + 2, m->unit_id);
	put_u32(buf + 4, m->boot_id);
	put_u32(buf + 8, m->seq);
	put_u64(buf + 12, m->t1_us);
	put_u64(buf + 20, m->t2_utc_ns);
	put_u64(buf + 28, m->t3_utc_ns);
	return (int)NILM_SYNC_RESP_LEN;
}

int nilm_sync_resp_decode(const uint8_t *buf, size_t len, struct nilm_sync_resp *m)
{
	int rc = check_sync(buf, len, true, NILM_SYNC_RESP_LEN);

	if (rc != NILM_PROTO_OK) {
		return rc;
	}
	m->unit_id = get_u16(buf + 2);
	m->boot_id = get_u32(buf + 4);
	m->seq = get_u32(buf + 8);
	m->t1_us = get_u64(buf + 12);
	m->t2_utc_ns = get_u64(buf + 20);
	m->t3_utc_ns = get_u64(buf + 28);
	return NILM_PROTO_OK;
}
