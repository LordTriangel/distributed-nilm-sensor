/*
 * Paketformate Sensoreinheit <-> Pi (C-Seite von proto/FORMAT.md).
 *
 * Reines C99 ohne Zephyr-Abhängigkeit, damit der Codec auch auf dem PC
 * gegen die Testvektoren unter proto/vectors/ läuft. Alle Felder werden
 * byteweise Little-Endian geschrieben, unabhängig von der Byteordnung des
 * Rechners.
 *
 * Rückgabewerte: *_encode() liefert die Länge in Byte oder einen negativen
 * Fehler, *_decode() liefert 0 oder einen negativen Fehler. Die Prüfregeln
 * und ihre Reihenfolge stehen in FORMAT.md Abschnitt 1.3.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_PROTO_H_
#define NILM_PROTO_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NILM_PROTO_VER	   1u
#define NILM_SYNC_VER	   2u
#define NILM_MAX_PAYLOAD   512u
#define NILM_HDR_LEN	   8u
#define NILM_N_CH	   8u
#define NILM_SEQ_NONE	   0xFFFFFFFFu

enum nilm_msg_type {
	NILM_T_EVENTS = 1,
	NILM_T_RMS = 2,
	NILM_T_RAW = 3,
	NILM_T_STATUS = 4,
};

enum nilm_proto_err {
	NILM_PROTO_OK = 0,
	NILM_PROTO_E_SHORT = -1,    /* kürzer als verlangt (abgeschnitten) */
	NILM_PROTO_E_LENGTH = -2,   /* Bytes über die verlangte Länge hinaus */
	NILM_PROTO_E_TOO_LONG = -3, /* über NILM_MAX_PAYLOAD */
	NILM_PROTO_E_VERSION = -4,
	NILM_PROTO_E_TYPE = -5,
	NILM_PROTO_E_RANGE = -6,    /* Feldwert oder CBOR-Typ unzulässig */
	NILM_PROTO_E_NOSPC = -7,    /* nur Kodieren: Puffer zu klein */
};

/* ------------------------------------------------------------ POST e */
#define NILM_EV_FIXED_LEN 16u
#define NILM_EV_REC_SIZE  32u
#define NILM_EV_MAX	  ((NILM_MAX_PAYLOAD - NILM_EV_FIXED_LEN) / NILM_EV_REC_SIZE) /* 15 */

enum nilm_ev_kind { NILM_EV_RISING = 1, NILM_EV_FALLING = 2 };

#define NILM_EVF_OVERRANGE  (1u << 0)
#define NILM_EVF_CRC	    (1u << 1)
#define NILM_EVF_MERGED	    (1u << 2)
#define NILM_EVF_RAW	    (1u << 3)
#define NILM_EVF_TIME_COARSE (1u << 4)
#define NILM_EVF_GAP	    (1u << 5)
#define NILM_EVF_TIMEOUT    (1u << 6)

struct nilm_event {
	uint64_t t_start_us;
	uint16_t dur_ms;
	uint8_t ch;
	uint8_t kind;
	uint8_t flags;
	uint8_t det;
	uint16_t i_pre_ma;
	uint16_t i_post_ma;
	uint16_t i_os_ma;
	uint32_t i_peak_ma;
	uint32_t raw_id;
};

struct nilm_events {
	uint16_t unit_id;
	uint32_t boot_id;
	uint32_t first_seq;
	uint8_t count;
	struct nilm_event events[NILM_EV_MAX];
};

/* ------------------------------------------------------------ POST r */
#define NILM_RMS_FIXED_LEN  24u
#define NILM_RMS_MAX_VALUES ((NILM_MAX_PAYLOAD - NILM_RMS_FIXED_LEN) / 2u) /* 244 */

struct nilm_rms {
	uint16_t unit_id;
	uint32_t boot_id;
	uint32_t seq;
	uint64_t t_last_us;
	uint16_t interval_ms;
	uint8_t n;
	uint8_t ch_mask;
	/* zeitlich geordnet, je Zeitpunkt die gesetzten Kanäle aufsteigend */
	uint16_t values[NILM_RMS_MAX_VALUES];
};

/* ------------------------------------------------------------ POST w */
#define NILM_RAW_FIXED_LEN  32u
#define NILM_RAW_FMT_INT24  0u
#define NILM_RAW_MAX_COUNT  ((NILM_MAX_PAYLOAD - NILM_RAW_FIXED_LEN) / 3u) /* 160 */

struct nilm_raw {
	uint16_t unit_id;
	uint32_t boot_id;
	uint32_t raw_id;
	uint8_t ch;
	uint8_t fmt;
	uint16_t n_samples;
	uint64_t t_first_us;
	float lsb_na;
	uint16_t offset;
	uint16_t count;
	int32_t samples[NILM_RAW_MAX_COUNT]; /* int24 vorzeichenrichtig */
};

/* ------------------------------------------------------------ POST s */
#define NILM_STATUS_LEN 66u
#define NILM_HELLO_LEN	(NILM_STATUS_LEN + NILM_N_CH * 10u) /* 146 */

enum nilm_status_kind { NILM_ST_REGULAR = 0, NILM_ST_HELLO = 1, NILM_ST_CHANGE = 2 };

#define NILM_PWR_USB	       (1u << 0)
#define NILM_PWR_ANALOG_NEVER  (1u << 1)
#define NILM_PWR_ANALOG_LOST   (1u << 2)
#define NILM_PWR_UVLO_SUSPECT  (1u << 3)

struct nilm_status_ch {
	uint8_t pga;
	float cal_gain;
	uint8_t enabled;
	int32_t cal_offset; /* LSB */
};

struct nilm_status {
	uint16_t unit_id;
	uint32_t boot_id;
	uint32_t seq;
	uint8_t kind;
	uint8_t state;
	uint8_t reset_reason;
	uint8_t soc_pct;
	uint32_t uptime_s;
	uint64_t t_now_us;
	uint16_t vbat_mv;
	uint16_t cfg_ver;
	uint32_t fw_ver;
	uint8_t eh_on_pct;
	int8_t rssi_dbm;
	uint16_t parent_rloc16;
	uint16_t cnt_crc;
	uint16_t cnt_lost_blocks;
	uint16_t cnt_chain_restart;
	uint16_t cnt_overflow;
	uint16_t cnt_tx_fail;
	uint16_t cnt_mac_retry;
	uint16_t cnt_cca_fail;
	uint8_t fill_ev_pct;
	uint8_t fill_rms_pct;
	uint8_t fill_raw_pct;
	int8_t temp_c;
	uint16_t filter_delay_us;
	uint8_t adc_mode;
	uint8_t pwr_flags;
	uint32_t fdata_mhz;
	struct nilm_status_ch channels[NILM_N_CH]; /* nur bei kind = NILM_ST_HELLO */
};

/* ------------------------------------------------------------ Antwort auf POST */
#define NILM_ACK_STATUS_REQUEST (1u << 0)
#define NILM_ACK_SYNC_NOW	(1u << 1)

struct nilm_ack {
	uint32_t ack_seq;
	uint16_t cfg_ver;
	uint16_t flags;
	bool has_next_offset; /* nur in der Antwort auf w, dann 10 Byte */
	uint16_t next_offset;
};

/* ------------------------------------------------------------ Zeitabgleich, UDP 5690 */
#define NILM_SYNC_REQ_LEN  32u
#define NILM_SYNC_RESP_LEN 36u

enum nilm_sync_type { NILM_SYNC_REQ = 1, NILM_SYNC_RESP = 2, NILM_SYNC_FOLLOWUP = 3 };

struct nilm_sync_req {
	uint8_t type; /* NILM_SYNC_REQ oder NILM_SYNC_FOLLOWUP */
	uint16_t unit_id;
	uint32_t boot_id;
	uint32_t seq;
	uint32_t prev_seq;
	uint64_t t1_us;
	uint64_t prev_t4_us;
};

struct nilm_sync_resp {
	uint16_t unit_id;
	uint32_t boot_id;
	uint32_t seq;
	uint64_t t1_us;
	uint64_t t2_utc_ns;
	uint64_t t3_utc_ns;
};

/* ------------------------------------------------------------ Konfiguration (CBOR, FORMAT.md 7) */
/* present: Bit k gesetzt = Schlüssel k war in der Nachricht (Reihenfolge der Felder unten). */
struct nilm_cfg_ch {
	uint8_t present;
	uint8_t ch;
	uint8_t enabled;
	uint8_t pga;
	float cal_gain;
	int32_t cal_offset;
	uint16_t thr_abs_ma;
	uint16_t thr_rel_permille;
	uint8_t raw_enabled;
};

struct nilm_cfg_det {
	uint8_t present;
	uint8_t w_half;
	uint8_t gap_half;
	uint16_t rest_ma;
	uint16_t rest_permille;
	uint16_t max_trans_ms;
};

struct nilm_cfg_raw {
	uint8_t present;
	uint16_t pre_samples;
	uint16_t post_samples;
	uint16_t max_per_hour;
};

struct nilm_cfg_op {
	uint8_t present;
	uint16_t rms_interval_ms;
	uint16_t sync_interval_s;
	uint32_t poll_idle_ms;
	uint16_t poll_active_ms;
	uint16_t bundle_ms;
	uint16_t status_interval_s;
	uint16_t max_payload;
};

struct nilm_cfg {
	uint16_t cfg_ver;
	uint8_t n_channels;
	struct nilm_cfg_ch channels[NILM_N_CH];
	struct nilm_cfg_det det;
	struct nilm_cfg_raw raw;
	struct nilm_cfg_op op;
};

/* ------------------------------------------------------------ Funktionen */

/**
 * @brief Paket mit Schaltereignissen (POST e) bauen.
 *
 * @param[in] m Inhalt des Pakets
 * @param[out] buf Zielpuffer
 * @param[in] cap Größe des Zielpuffers in Byte
 * @return Länge des Pakets in Byte oder ein negativer Fehler NILM_PROTO_E_*
 */
int nilm_events_encode(const struct nilm_events *m, uint8_t *buf, size_t cap);

/**
 * @brief Paket mit Schaltereignissen (POST e) lesen und prüfen.
 *
 * @param[in] buf empfangene Bytes
 * @param[in] len Anzahl der empfangenen Bytes
 * @param[out] m gelesener Inhalt; bei einem Fehler unvollständig
 * @return NILM_PROTO_OK oder ein negativer Fehler NILM_PROTO_E_*
 */
int nilm_events_decode(const uint8_t *buf, size_t len, struct nilm_events *m);

/**
 * @brief Paket mit Effektivwerten (POST r) bauen.
 *
 * @param[in] m Inhalt des Pakets
 * @param[out] buf Zielpuffer
 * @param[in] cap Größe des Zielpuffers in Byte
 * @return Länge des Pakets in Byte oder ein negativer Fehler NILM_PROTO_E_*
 */
int nilm_rms_encode(const struct nilm_rms *m, uint8_t *buf, size_t cap);

/**
 * @brief Paket mit Effektivwerten (POST r) lesen und prüfen.
 *
 * @param[in] buf empfangene Bytes
 * @param[in] len Anzahl der empfangenen Bytes
 * @param[out] m gelesener Inhalt; bei einem Fehler unvollständig
 * @return NILM_PROTO_OK oder ein negativer Fehler NILM_PROTO_E_*
 */
int nilm_rms_decode(const uint8_t *buf, size_t len, struct nilm_rms *m);

/**
 * @brief Paket mit einem Stück eines Rohdatenfensters (POST w) bauen.
 *
 * @param[in] m Inhalt des Pakets
 * @param[out] buf Zielpuffer
 * @param[in] cap Größe des Zielpuffers in Byte
 * @return Länge des Pakets in Byte oder ein negativer Fehler NILM_PROTO_E_*
 */
int nilm_raw_encode(const struct nilm_raw *m, uint8_t *buf, size_t cap);

/**
 * @brief Paket mit einem Stück eines Rohdatenfensters (POST w) lesen und prüfen.
 *
 * @param[in] buf empfangene Bytes
 * @param[in] len Anzahl der empfangenen Bytes
 * @param[out] m gelesener Inhalt; bei einem Fehler unvollständig
 * @return NILM_PROTO_OK oder ein negativer Fehler NILM_PROTO_E_*
 */
int nilm_raw_decode(const uint8_t *buf, size_t len, struct nilm_raw *m);

/**
 * @brief Statusmeldung (POST s) bauen.
 *
 * Die Kanaldaten kommen nur bei kind = NILM_ST_HELLO mit in das Paket.
 *
 * @param[in] m Inhalt des Pakets
 * @param[out] buf Zielpuffer
 * @param[in] cap Größe des Zielpuffers in Byte
 * @return Länge des Pakets in Byte oder ein negativer Fehler NILM_PROTO_E_*
 */
int nilm_status_encode(const struct nilm_status *m, uint8_t *buf, size_t cap);

/**
 * @brief Statusmeldung (POST s) lesen und prüfen.
 *
 * @param[in] buf empfangene Bytes
 * @param[in] len Anzahl der empfangenen Bytes
 * @param[out] m gelesener Inhalt; bei einem Fehler unvollständig
 * @return NILM_PROTO_OK oder ein negativer Fehler NILM_PROTO_E_*
 */
int nilm_status_decode(const uint8_t *buf, size_t len, struct nilm_status *m);

/**
 * @brief Quittung des Pi (Antwort auf POST) bauen.
 *
 * @param[in] m Inhalt des Pakets
 * @param[out] buf Zielpuffer
 * @param[in] cap Größe des Zielpuffers in Byte
 * @return Länge des Pakets in Byte oder ein negativer Fehler NILM_PROTO_E_*
 */
int nilm_ack_encode(const struct nilm_ack *m, uint8_t *buf, size_t cap);

/**
 * @brief Quittung des Pi (Antwort auf POST) lesen.
 *
 * @param[in] buf empfangene Bytes
 * @param[in] len Anzahl der empfangenen Bytes
 * @param[out] m gelesener Inhalt; bei einem Fehler unvollständig
 * @return NILM_PROTO_OK oder ein negativer Fehler NILM_PROTO_E_*
 */
int nilm_ack_decode(const uint8_t *buf, size_t len, struct nilm_ack *m);

/**
 * @brief Anfrage oder Nachtrag des Zeitabgleichs bauen.
 *
 * @param[in] m Inhalt des Pakets
 * @param[out] buf Zielpuffer
 * @param[in] cap Größe des Zielpuffers in Byte
 * @return Länge des Pakets in Byte oder ein negativer Fehler NILM_PROTO_E_*
 */
int nilm_sync_req_encode(const struct nilm_sync_req *m, uint8_t *buf, size_t cap);

/**
 * @brief Anfrage oder Nachtrag des Zeitabgleichs lesen.
 *
 * @param[in] buf empfangene Bytes
 * @param[in] len Anzahl der empfangenen Bytes
 * @param[out] m gelesener Inhalt; bei einem Fehler unvollständig
 * @return NILM_PROTO_OK oder ein negativer Fehler NILM_PROTO_E_*
 */
int nilm_sync_req_decode(const uint8_t *buf, size_t len, struct nilm_sync_req *m);

/**
 * @brief Antwort des Zeitabgleichs bauen.
 *
 * @param[in] m Inhalt des Pakets
 * @param[out] buf Zielpuffer
 * @param[in] cap Größe des Zielpuffers in Byte
 * @return Länge des Pakets in Byte oder ein negativer Fehler NILM_PROTO_E_*
 */
int nilm_sync_resp_encode(const struct nilm_sync_resp *m, uint8_t *buf, size_t cap);

/**
 * @brief Antwort des Zeitabgleichs lesen.
 *
 * @param[in] buf empfangene Bytes
 * @param[in] len Anzahl der empfangenen Bytes
 * @param[out] m gelesener Inhalt; bei einem Fehler unvollständig
 * @return NILM_PROTO_OK oder ein negativer Fehler NILM_PROTO_E_*
 */
int nilm_sync_resp_decode(const uint8_t *buf, size_t len, struct nilm_sync_resp *m);

/**
 * @brief Konfiguration vom Pi (CBOR, Antwort auf GET c) lesen.
 *
 * Unbekannte Schlüssel werden übersprungen. Welche Felder in der Nachricht standen, sagt present je
 * Gruppe. Ein Gegenstück zum Kodieren fehlt absichtlich: die Einheit empfängt die Konfiguration
 * nur.
 *
 * @param[in] buf empfangene Bytes
 * @param[in] len Anzahl der empfangenen Bytes
 * @param[out] m gelesener Inhalt; bei einem Fehler unvollständig
 * @return NILM_PROTO_OK oder ein negativer Fehler NILM_PROTO_E_*
 */
int nilm_cfg_decode(const uint8_t *buf, size_t len, struct nilm_cfg *m);

#ifdef __cplusplus
}
#endif

#endif /* NILM_PROTO_H_ */
