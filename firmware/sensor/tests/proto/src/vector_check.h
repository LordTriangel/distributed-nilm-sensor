/*
 * Gemeinsame Prüflogik für die Protokoll-Testvektoren, genutzt vom ztest
 * (main.c) und vom PC-Testlauf ohne Zephyr (host_main.c).
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef VECTOR_CHECK_H_
#define VECTOR_CHECK_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "proto/nilm_proto.h"

enum msg {
	MSG_EVENTS,
	MSG_RMS,
	MSG_RAW,
	MSG_STATUS,
	MSG_ACK,
	MSG_SYNC_REQ,
	MSG_SYNC_RESP,
	MSG_CONFIG,
};

struct vec {
	const char *name;
	enum msg msg;
	const uint8_t *data;
	size_t len;
	int error;	     /* NILM_PROTO_OK oder erwarteter Fehler beim Dekodieren */
	bool roundtrip;	     /* Kodieren muss genau data ergeben */
	const void *expected; /* Struktur passend zu msg, NULL bei Fehlervektoren */
};

size_t vector_count(void);
const struct vec *vector_get(size_t i);

/* NULL = bestanden, sonst eine kurze Beschreibung des Fehlers */
const char *vector_check(const struct vec *v);

/* Prüfungen, die nicht aus einem Vektor folgen (Puffer zu klein, Wertebereiche beim Kodieren) */
const char *extra_checks(void);

#endif /* VECTOR_CHECK_H_ */
