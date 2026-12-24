/*
 * Dekodierung der Konfiguration (Antwort auf GET c): CBOR-Teilmenge nach
 * proto/FORMAT.md Abschnitt 7. Unbekannte Schlüssel werden übersprungen,
 * damit der Pi neue Parameter einführen kann, ohne ältere Einheiten zu
 * stören. Ohne Zephyr-Abhängigkeit (zcbor wäre möglich, die Teilmenge ist
 * aber klein genug für einen eigenen Leser, der auch auf dem PC läuft).
 *
 * SPDX-License-Identifier: MIT
 */

#include <stddef.h>
#include <string.h>

#include "proto/nilm_proto.h"

#define CBOR_MAX_DEPTH 4

/* Lesezustand über dem empfangenen Puffer */
struct rd {
	const uint8_t *p; /* Anfang */
	size_t len;       /* Länge in Byte */
	size_t i;         /* nächstes Byte */
};

/* Kopf eines CBOR-Elements */
struct head {
	uint8_t major; /* Haupttyp 0 bis 7 */
	uint8_t add;   /* Zusatz, untere 5 bit des ersten Bytes */
	uint64_t val; /* bei Gleitkomma das Bitmuster */
};

/**
 * @brief Kopf eines CBOR-Elements lesen (Typ und Wert oder Länge).
 *
 * @param[in,out] r Lesezustand; wird hinter das Gelesene gestellt
 * @param[out] h Typ, Zusatz und Wert
 * @return NILM_PROTO_OK oder ein negativer Fehler
 */
static int rd_head(struct rd *r, struct head *h)
{
	unsigned int n;

	if (r->i >= r->len) {
		return NILM_PROTO_E_SHORT;
	}
	h->major = r->p[r->i] >> 5;
	h->add = r->p[r->i] & 0x1Fu;
	r->i++;
	if (h->add < 24u) {
		h->val = h->add;
		return NILM_PROTO_OK;
	}
	if (h->add > 27u) {
		return NILM_PROTO_E_RANGE; /* unbestimmte Länge, reserviert */
	}
	n = 1u << (h->add - 24u);
	if (r->len - r->i < n) {
		return NILM_PROTO_E_SHORT;
	}
	h->val = 0;
	for (unsigned int k = 0; k < n; k++) {
		h->val = h->val << 8 | r->p[r->i++];
	}
	return NILM_PROTO_OK;
}

/**
 * @brief Ein CBOR-Element beliebiger Art überspringen, auch verschachtelt.
 *
 * @param[in,out] r Lesezustand; wird hinter das Gelesene gestellt
 * @param[in] depth aktuelle Verschachtelungstiefe, höchstens CBOR_MAX_DEPTH - 1
 * @return NILM_PROTO_OK oder ein negativer Fehler
 */
static int rd_skip(struct rd *r, int depth)
{
	struct head h;
	int rc;

	if (depth >= CBOR_MAX_DEPTH) {
		return NILM_PROTO_E_RANGE;
	}
	rc = rd_head(r, &h);
	if (rc != NILM_PROTO_OK) {
		return rc;
	}
	switch (h.major) {
	case 0:
	case 1:
	case 7:
		return NILM_PROTO_OK;
	case 2:
	case 3:
		if (r->len - r->i < h.val) {
			return NILM_PROTO_E_SHORT;
		}
		r->i += (size_t)h.val;
		return NILM_PROTO_OK;
	case 4:
	case 5:
		for (uint64_t k = 0; k < (h.major == 5u ? 2u : 1u) * h.val; k++) {
			rc = rd_skip(r, depth + 1);
			if (rc != NILM_PROTO_OK) {
				return rc;
			}
		}
		return NILM_PROTO_OK;
	default:
		return NILM_PROTO_E_RANGE; /* Tags nicht vorgesehen */
	}
}

/**
 * @brief CBOR-Kopf lesen, der von einem bestimmten Typ sein muss.
 *
 * @param[in,out] r Lesezustand; wird hinter das Gelesene gestellt
 * @param[in] major erwarteter Haupttyp: 0 Zahl, 4 Feld, 5 Abbildung
 * @param[out] val Wert oder Anzahl der Elemente
 * @return NILM_PROTO_OK oder ein negativer Fehler
 */
static int rd_expect(struct rd *r, uint8_t major, uint64_t *val)
{
	struct head h;
	int rc = rd_head(r, &h);

	if (rc != NILM_PROTO_OK) {
		return rc;
	}
	if (h.major != major) {
		return NILM_PROTO_E_RANGE;
	}
	*val = h.val;
	return NILM_PROTO_OK;
}

/* ------------------------------------------------------------ Feldtabellen */
enum ftype { F_U8, F_U16, F_U32, F_I32, F_F32 };

struct fdesc {
	size_t off;
	enum ftype type;
	int64_t min;
	int64_t max;
};

#define U8(s, f)	 {offsetof(s, f), F_U8, 0, 0xFF}
#define U16(s, f)	 {offsetof(s, f), F_U16, 0, 0xFFFF}
#define U32(s, f)	 {offsetof(s, f), F_U32, 0, 0xFFFFFFFF}
#define RNG(s, f, t, lo, hi) {offsetof(s, f), t, lo, hi}

/* Index = CBOR-Schlüssel, Reihenfolge wie in FORMAT.md 7.2 */
static const struct fdesc ch_fields[] = {
	RNG(struct nilm_cfg_ch, ch, F_U8, 0, NILM_N_CH - 1),
	RNG(struct nilm_cfg_ch, enabled, F_U8, 0, 1),
	RNG(struct nilm_cfg_ch, pga, F_U8, 1, 128),
	RNG(struct nilm_cfg_ch, cal_gain, F_F32, 0, 0),
	RNG(struct nilm_cfg_ch, cal_offset, F_I32, INT32_MIN, INT32_MAX),
	U16(struct nilm_cfg_ch, thr_abs_ma),
	U16(struct nilm_cfg_ch, thr_rel_permille),
	RNG(struct nilm_cfg_ch, raw_enabled, F_U8, 0, 1),
};

static const struct fdesc det_fields[] = {
	U8(struct nilm_cfg_det, w_half),	 U8(struct nilm_cfg_det, gap_half),
	U16(struct nilm_cfg_det, rest_ma),	 U16(struct nilm_cfg_det, rest_permille),
	U16(struct nilm_cfg_det, max_trans_ms),
};

static const struct fdesc raw_fields[] = {
	U16(struct nilm_cfg_raw, pre_samples),
	U16(struct nilm_cfg_raw, post_samples),
	U16(struct nilm_cfg_raw, max_per_hour),
};

static const struct fdesc op_fields[] = {
	U16(struct nilm_cfg_op, rms_interval_ms),
	U16(struct nilm_cfg_op, sync_interval_s),
	U32(struct nilm_cfg_op, poll_idle_ms),
	U16(struct nilm_cfg_op, poll_active_ms),
	U16(struct nilm_cfg_op, bundle_ms),
	U16(struct nilm_cfg_op, status_interval_s),
	RNG(struct nilm_cfg_op, max_payload, F_U16, NILM_HELLO_LEN, NILM_MAX_PAYLOAD),
};

#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))

/**
 * @brief Einen Zahlenwert lesen, prüfen und in eine Struktur schreiben.
 *
 * @param[in,out] r Lesezustand; wird hinter das Gelesene gestellt
 * @param[in] d Beschreibung des Felds: Lage, Typ, zulässiger Bereich
 * @param[out] base Anfang der Struktur
 * @return NILM_PROTO_OK oder ein negativer Fehler
 */
static int rd_field(struct rd *r, const struct fdesc *d, uint8_t *base)
{
	struct head h;
	int64_t v;
	int rc = rd_head(r, &h);

	if (rc != NILM_PROTO_OK) {
		return rc;
	}
	if (d->type == F_F32) {
		uint32_t bits = (uint32_t)h.val;
		float f;

		if (h.major != 7u || h.add != 26u) {
			return NILM_PROTO_E_RANGE;
		}
		memcpy(&f, &bits, sizeof(f));
		memcpy(base + d->off, &f, sizeof(f));
		return NILM_PROTO_OK;
	}
	if ((h.major != 0u && h.major != 1u) || h.val > (uint64_t)INT64_MAX) {
		return NILM_PROTO_E_RANGE;
	}
	v = h.major == 0u ? (int64_t)h.val : -1 - (int64_t)h.val;
	if (v < d->min || v > d->max) {
		return NILM_PROTO_E_RANGE;
	}
	switch (d->type) {
	case F_U8:
		base[d->off] = (uint8_t)v;
		break;
	case F_U16: {
		uint16_t x = (uint16_t)v;

		memcpy(base + d->off, &x, sizeof(x));
		break;
	}
	case F_U32: {
		uint32_t x = (uint32_t)v;

		memcpy(base + d->off, &x, sizeof(x));
		break;
	}
	default: {
		int32_t x = (int32_t)v;

		memcpy(base + d->off, &x, sizeof(x));
		break;
	}
	}
	return NILM_PROTO_OK;
}

/**
 * @brief Eine Abbildung {Schlüssel: Wert} in eine Gruppe lesen.
 *
 * Das erste Byte der Gruppe ist immer die Maske present; für jeden gelesenen Schlüssel wird dort
 * das Bit gesetzt. Unbekannte Schlüssel werden übersprungen.
 *
 * @param[in,out] r Lesezustand; wird hinter das Gelesene gestellt
 * @param[in] fd Feldtabelle, Index = CBOR-Schlüssel
 * @param[in] nf Anzahl der Einträge in fd
 * @param[in,out] base Anfang der Gruppe
 * @return NILM_PROTO_OK oder ein negativer Fehler
 */
static int rd_group(struct rd *r, const struct fdesc *fd, size_t nf, uint8_t *base)
{
	uint64_t n, key;
	int rc = rd_expect(r, 5, &n);

	if (rc != NILM_PROTO_OK) {
		return rc;
	}
	for (uint64_t k = 0; k < n; k++) {
		rc = rd_expect(r, 0, &key);
		if (rc != NILM_PROTO_OK) {
			return rc;
		}
		if (key < nf) {
			rc = rd_field(r, &fd[key], base);
			base[0] |= (uint8_t)(1u << key);
		} else {
			rc = rd_skip(r, 1);
		}
		if (rc != NILM_PROTO_OK) {
			return rc;
		}
	}
	return NILM_PROTO_OK;
}

_Static_assert(offsetof(struct nilm_cfg_ch, present) == 0 &&
		       offsetof(struct nilm_cfg_det, present) == 0 &&
		       offsetof(struct nilm_cfg_raw, present) == 0 &&
		       offsetof(struct nilm_cfg_op, present) == 0,
	       "rd_group setzt die Maske present im ersten Byte der Gruppe");

static const struct fdesc ver_field = U16(struct nilm_cfg, cfg_ver);

/**
 * @brief Liste der Kanaleinträge lesen.
 *
 * @param[in,out] r Lesezustand; wird hinter das Gelesene gestellt
 * @param[in,out] m Konfiguration; gefüllt werden n_channels und channels
 * @return NILM_PROTO_OK oder ein negativer Fehler
 */
static int rd_channels(struct rd *r, struct nilm_cfg *m)
{
	uint64_t n;
	int rc = rd_expect(r, 4, &n);

	if (rc != NILM_PROTO_OK) {
		return rc;
	}
	if (n > NILM_N_CH) {
		return NILM_PROTO_E_RANGE;
	}
	m->n_channels = (uint8_t)n;
	for (unsigned int c = 0; c < n; c++) {
		rc = rd_group(r, ch_fields, ARRAY_LEN(ch_fields), (uint8_t *)&m->channels[c]);
		if (rc != NILM_PROTO_OK) {
			return rc;
		}
		if ((m->channels[c].present & 1u) == 0u) {
			return NILM_PROTO_E_RANGE; /* Kanaleintrag ohne ch */
		}
	}
	return NILM_PROTO_OK;
}

int nilm_cfg_decode(const uint8_t *buf, size_t len, struct nilm_cfg *m)
{
	struct rd r = {.p = buf, .len = len, .i = 0};
	uint64_t n, key;
	bool have_ver = false;
	int rc;

	if (len > NILM_MAX_PAYLOAD) {
		return NILM_PROTO_E_TOO_LONG;
	}
	memset(m, 0, sizeof(*m));
	rc = rd_expect(&r, 5, &n);
	for (uint64_t k = 0; rc == NILM_PROTO_OK && k < n; k++) {
		rc = rd_expect(&r, 0, &key);
		if (rc != NILM_PROTO_OK) {
			break;
		}
		switch (key) {
		case 0:
			rc = rd_field(&r, &ver_field, (uint8_t *)m);
			have_ver = true;
			break;
		case 1:
			rc = rd_channels(&r, m);
			break;
		case 2:
			rc = rd_group(&r, det_fields, ARRAY_LEN(det_fields), (uint8_t *)&m->det);
			break;
		case 3:
			rc = rd_group(&r, raw_fields, ARRAY_LEN(raw_fields), (uint8_t *)&m->raw);
			break;
		case 4:
			rc = rd_group(&r, op_fields, ARRAY_LEN(op_fields), (uint8_t *)&m->op);
			break;
		default:
			rc = rd_skip(&r, 1);
			break;
		}
	}
	if (rc != NILM_PROTO_OK) {
		return rc;
	}
	if (!have_ver) {
		return NILM_PROTO_E_RANGE;
	}
	return r.i == len ? NILM_PROTO_OK : NILM_PROTO_E_LENGTH;
}
