/*
 * Paketformate Sensoreinheit <-> Pi (C-Seite von proto/FORMAT.md).
 *
 * Reines C99 ohne Zephyr-Abhängigkeit, damit der Codec auch auf dem PC
 * gegen die Testvektoren unter proto/vectors/ läuft. Alle Felder werden
 * byteweise Little-Endian geschrieben, unabhängig von der Byteordnung des
 * Rechners.
 *
 * Der Codec hat keinen Zustand und keine Sperre; er läuft im Thread des
 * Aufrufers. In der Firmware sind das net (Nachrichten) und tsync. Die
 * Strukturen nilm_event, nilm_rms und nilm_cfg benutzen auch det, store und
 * cfg.
 *
 * Bedeutung, Einheit und Wertebereich jedes Felds stehen verbindlich in
 * FORMAT.md, der Abschnitt ist je Struktur genannt. unit_id, boot_id und seq
 * bedeuten überall dasselbe: Kennung der Einheit, Start (Zeitepoche) und
 * fortlaufende Nummer ab 1.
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

#define NILM_PROTO_VER	   1u          /**< Version der Messdaten (CoAP) */
#define NILM_SYNC_VER	   2u          /**< Version des Zeitabgleichs (UDP) */
#define NILM_MAX_PAYLOAD   512u        /**< größte Nutzlast in Byte, beide Richtungen */
#define NILM_HDR_LEN	   8u          /**< Kopf in Byte */
#define NILM_N_CH	   8u          /**< Kanäle der Einheit */
#define NILM_SEQ_NONE	   0xFFFFFFFFu /**< prev_seq: kein voriger Austausch */

/** Feld type im Kopf (FORMAT.md 1.2). */
enum nilm_msg_type {
	NILM_T_EVENTS = 1, /**< POST e */
	NILM_T_RMS = 2,    /**< POST r */
	NILM_T_RAW = 3,    /**< POST w */
	NILM_T_STATUS = 4, /**< POST s */
};

/** Fehlercodes, in Python ProtoError.code (FORMAT.md 1.3). */
enum nilm_proto_err {
	NILM_PROTO_OK = 0,
	NILM_PROTO_E_SHORT = -1,    /**< kürzer als verlangt (abgeschnitten) */
	NILM_PROTO_E_LENGTH = -2,   /**< Bytes über die verlangte Länge hinaus */
	NILM_PROTO_E_TOO_LONG = -3, /**< über NILM_MAX_PAYLOAD */
	NILM_PROTO_E_VERSION = -4,  /**< unbekannte Protokollversion */
	NILM_PROTO_E_TYPE = -5,     /**< type passt nicht zur Ressource */
	NILM_PROTO_E_RANGE = -6,    /**< Feldwert oder CBOR-Typ unzulässig */
	NILM_PROTO_E_NOSPC = -7,    /**< nur Kodieren: Puffer zu klein */
};

/* ------------------------------------------------------------ POST e */
#define NILM_EV_FIXED_LEN 16u /**< fester Teil in Byte */
#define NILM_EV_REC_SIZE  32u /**< Byte je Event */
#define NILM_EV_MAX	  ((NILM_MAX_PAYLOAD - NILM_EV_FIXED_LEN) / NILM_EV_REC_SIZE) /**< 15 */

/** Richtung des Stromsprungs. */
enum nilm_ev_kind { NILM_EV_RISING = 1, NILM_EV_FALLING = 2 };

/* Flags eines Events (FORMAT.md 3) */
#define NILM_EVF_OVERRANGE  (1u << 0)  /**< Übersteuerung */
#define NILM_EVF_CRC	    (1u << 1)  /**< CRC-Fehler im Fenster */
#define NILM_EVF_MERGED	    (1u << 2)  /**< mehrere Sprünge zusammengefasst */
#define NILM_EVF_RAW	    (1u << 3)  /**< Rohdaten vorhanden, siehe raw_id */
#define NILM_EVF_TIME_COARSE (1u << 4) /**< Beginn nur auf 10 ms genau */
#define NILM_EVF_GAP	    (1u << 5)  /**< Lücke im Block */
#define NILM_EVF_TIMEOUT    (1u << 6)  /**< kein Ruhezustand innerhalb von max_trans_ms */

/** Ein Schaltereignis (FORMAT.md 3). Ströme sind Effektivwerte in mA primär. */
struct nilm_event {
	uint64_t t_start_us; /**< Beginn des Übergangs, us seit Start */
	uint16_t dur_ms;     /**< Dauer des Übergangs, 0xFFFF = Zeitüberschreitung */
	uint8_t ch;          /**< Kanal 0 bis 7 */
	uint8_t kind;        /**< NILM_EV_RISING oder NILM_EV_FALLING */
	uint8_t flags;       /**< NILM_EVF_* */
	uint8_t det;         /**< Parametersatz (cfg_ver modulo 255); 255 = Prüfeingang */
	uint16_t i_pre_ma;   /**< vorher */
	uint16_t i_post_ma;  /**< nachher */
	uint16_t i_os_ma;    /**< größter Effektivwert im Übergang */
	uint32_t i_peak_ma;  /**< betragsgrößter Abtastwert (Spitze, nicht effektiv) */
	uint32_t raw_id;     /**< Rohdatenfenster, 0 = keines */
};

/** POST e: Bündel von Events mit lückenlosen Nummern aus einem Start (FORMAT.md 3). */
struct nilm_events {
	uint16_t unit_id;
	uint32_t boot_id;
	uint32_t first_seq; /**< Nummer von events[0] */
	uint8_t count;      /**< Zahl der Events, 1 bis NILM_EV_MAX */
	struct nilm_event events[NILM_EV_MAX];
};

/* ------------------------------------------------------------ POST r */
#define NILM_RMS_FIXED_LEN  24u /**< fester Teil in Byte */
#define NILM_RMS_MAX_VALUES ((NILM_MAX_PAYLOAD - NILM_RMS_FIXED_LEN) / 2u) /**< 244 */

/** POST r: Reihe von Effektivwerten (FORMAT.md 4). */
struct nilm_rms {
	uint16_t unit_id;
	uint32_t boot_id;
	uint32_t seq;
	uint64_t t_last_us;   /**< Ende des letzten Intervalls, us seit Start */
	uint16_t interval_ms; /**< Abstand der Zeitpunkte */
	uint8_t n;            /**< Zahl der Zeitpunkte */
	uint8_t ch_mask;      /**< enthaltene Kanäle, Bit k = Kanal k */
	/** mA, zeitlich geordnet, je Zeitpunkt die gesetzten Kanäle aufsteigend */
	uint16_t values[NILM_RMS_MAX_VALUES];
};

/* ------------------------------------------------------------ POST w */
#define NILM_RAW_FIXED_LEN  32u /**< fester Teil in Byte */
#define NILM_RAW_FMT_INT24  0u  /**< einziges Format: int24 Little-Endian */
#define NILM_RAW_MAX_COUNT  ((NILM_MAX_PAYLOAD - NILM_RAW_FIXED_LEN) / 3u) /**< 160 */

/** POST w: Stück eines Rohdatenfensters (FORMAT.md 5). */
struct nilm_raw {
	uint16_t unit_id;
	uint32_t boot_id;
	uint32_t raw_id;                     /**< Nummer des Fensters, nicht 0 */
	uint8_t ch;                          /**< Kanal 0 bis 7 */
	uint8_t fmt;                         /**< NILM_RAW_FMT_INT24 */
	uint16_t n_samples;                  /**< Länge des ganzen Fensters */
	uint64_t t_first_us;                 /**< erster Abtastwert des Fensters, us seit Start */
	float lsb_na;                        /**< nA primär je LSB einschließlich Kalibrierung */
	uint16_t offset;                     /**< Index des ersten Werts in diesem Stück */
	uint16_t count;                      /**< Werte in diesem Stück */
	int32_t samples[NILM_RAW_MAX_COUNT]; /**< int24 vorzeichenrichtig */
};

/* ------------------------------------------------------------ POST s */
#define NILM_STATUS_LEN 66u                                 /**< Länge ohne Kanalblöcke in Byte */
#define NILM_HELLO_LEN	(NILM_STATUS_LEN + NILM_N_CH * 10u) /**< 146 */

/** Anlass einer Statusmeldung: regelmäßig, Anmeldung nach dem Start, Zustandswechsel. */
enum nilm_status_kind { NILM_ST_REGULAR = 0, NILM_ST_HELLO = 1, NILM_ST_CHANGE = 2 };

/* Feld pwr_flags (FORMAT.md 6) */
#define NILM_PWR_USB	       (1u << 0) /**< USB steckt */
#define NILM_PWR_ANALOG_NEVER  (1u << 1) /**< Analogteil seit dem Start nie angelaufen */
#define NILM_PWR_ANALOG_LOST   (1u << 2) /**< Analogteil ausgefallen */
#define NILM_PWR_UVLO_SUSPECT  (1u << 3) /**< Trennung bei Unterspannung vermutet */

/** Einstellung eines Kanals im Hello (FORMAT.md 6). */
struct nilm_status_ch {
	uint8_t pga;        /**< Verstärkung 1 bis 128 */
	float cal_gain;     /**< Kalibrierfaktor */
	uint8_t enabled;    /**< 1 = Kanal misst */
	int32_t cal_offset; /**< LSB */
};

/** POST s: Statusmeldung (FORMAT.md 6). Zähler cnt_* seit dem Start, laufen bei 65535 über. */
struct nilm_status {
	uint16_t unit_id;
	uint32_t boot_id;
	uint32_t seq;
	uint8_t kind;         /**< NILM_ST_* */
	uint8_t state;        /**< Betriebszustand, Tabelle in FORMAT.md 6 */
	uint8_t reset_reason; /**< Neustartgrund, Tabelle in FORMAT.md 6 */
	uint8_t soc_pct;      /**< Ladestand in %, 255 = unbekannt */
	uint32_t uptime_s;
	uint64_t t_now_us; /**< Einheitenzeit beim Erzeugen */
	uint16_t vbat_mv;
	uint16_t cfg_ver;
	uint32_t fw_ver;   /**< Haupt-, Neben-, Patch-Version, Build; je ein Byte von oben */
	uint8_t eh_on_pct; /**< Zeitanteil mit Ernte seit dem letzten Status */
	int8_t rssi_dbm;   /**< Pegel vom Parent, 127 = unbekannt */
	uint16_t parent_rloc16;
	uint16_t cnt_crc;                          /**< CRC-Fehler der ADC-Rahmen */
	uint16_t cnt_lost_blocks;                  /**< verlorene Blöcke */
	uint16_t cnt_chain_restart;                /**< Neuaufbauten der Erfassung */
	uint16_t cnt_overflow;                     /**< Ringüberläufe */
	uint16_t cnt_tx_fail;                      /**< Sendefehler */
	uint16_t cnt_mac_retry;                    /**< Wiederholungen auf Funkebene */
	uint16_t cnt_cca_fail;                     /**< "Kanal belegt" */
	uint8_t fill_ev_pct;                       /**< unquittierter Anteil von ev_log */
	uint8_t fill_rms_pct;                      /**< unquittierter Anteil von rms_log */
	uint8_t fill_raw_pct;                      /**< unquittierter Anteil von raw_log */
	int8_t temp_c;                             /**< Chiptemperatur des nRF */
	uint16_t filter_delay_us;                  /**< abgezogene Filterlaufzeit */
	uint8_t adc_mode;                          /**< 0 VLP, 1 LP, 2 HR */
	uint8_t pwr_flags;                         /**< NILM_PWR_* */
	uint32_t fdata_mhz;                        /**< Datenrate des ADC in mHz (nicht MHz) */
	struct nilm_status_ch channels[NILM_N_CH]; /**< nur bei kind = NILM_ST_HELLO */
};

/* ------------------------------------------------------------ Antwort auf POST */
/* Feld flags der Quittung (FORMAT.md 2) */
#define NILM_ACK_STATUS_REQUEST (1u << 0) /**< bitte Status senden */
#define NILM_ACK_SYNC_NOW	(1u << 1) /**< bitte jetzt Zeitabgleich */

/** Quittung des Pi auf jedes POST (FORMAT.md 2). */
struct nilm_ack {
	uint32_t ack_seq;     /**< letzte gespeicherte Nummer */
	uint16_t cfg_ver;     /**< Sollstand der Konfiguration, 0 = keine hinterlegt */
	uint16_t flags;       /**< NILM_ACK_* */
	bool has_next_offset; /**< nur in der Antwort auf w, dann 10 Byte */
	uint16_t next_offset; /**< erster noch fehlender Abtastwert */
};

/* ------------------------------------------------------------ Zeitabgleich, UDP 5690 */
#define NILM_SYNC_REQ_LEN  32u /**< Anfrage und Nachtrag in Byte */
#define NILM_SYNC_RESP_LEN 36u /**< Antwort in Byte */

/** Pakettyp im Zeitabgleich (FORMAT.md 8). */
enum nilm_sync_type { NILM_SYNC_REQ = 1, NILM_SYNC_RESP = 2, NILM_SYNC_FOLLOWUP = 3 };

/** Anfrage oder Nachtrag der Einheit (FORMAT.md 8). */
struct nilm_sync_req {
	uint8_t type; /**< NILM_SYNC_REQ oder NILM_SYNC_FOLLOWUP */
	uint16_t unit_id;
	uint32_t boot_id;
	uint32_t seq;        /**< Nummer des Austauschs, je Start ab 0 */
	uint32_t prev_seq;   /**< voriger beantworteter Austausch oder NILM_SEQ_NONE */
	uint64_t t1_us;      /**< Sendezeit, Einheitenzeit */
	uint64_t prev_t4_us; /**< Empfang der Antwort auf prev_seq, Einheitenzeit */
};

/** Antwort des Pi, unit_id, boot_id, seq und t1_us gespiegelt (FORMAT.md 8). */
struct nilm_sync_resp {
	uint16_t unit_id;
	uint32_t boot_id;
	uint32_t seq;
	uint64_t t1_us;
	uint64_t t2_utc_ns; /**< Empfang der Anfrage, Uhr des Pi */
	uint64_t t3_utc_ns; /**< Absenden der Antwort, Uhr des Pi */
};

/* ------------------------------------------------------------ Konfiguration (CBOR, FORMAT.md 7) */
/* present: Bit k gesetzt = Schlüssel k war in der Nachricht (Reihenfolge der Felder unten). */

/** Kanaleintrag der Konfiguration; Einheiten und Grenzen wie struct cfg_ch in cfg.h. */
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

/** Parameter der Erkennung, wie struct cfg_det in cfg.h. */
struct nilm_cfg_det {
	uint8_t present;
	uint8_t w_half;
	uint8_t gap_half;
	uint16_t rest_ma;
	uint16_t rest_permille;
	uint16_t max_trans_ms;
};

/** Rohdatenfenster, wie struct cfg_raw in cfg.h. */
struct nilm_cfg_raw {
	uint8_t present;
	uint16_t pre_samples;
	uint16_t post_samples;
	uint16_t max_per_hour;
};

/** Betriebsparameter, wie struct cfg_op in cfg.h. */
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

/** Teil-Konfiguration vom Pi; gültig sind nur die in present markierten Felder. */
struct nilm_cfg {
	uint16_t cfg_ver;   /**< Stand, muss immer dabei sein */
	uint8_t n_channels; /**< belegte Einträge in channels */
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
