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

/** Nachrichtenart eines Vektors, Index in die Tabelle codecs; Namen erzeugt gen_vectors_h.py. */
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

/** Ein Testvektor aus proto/vectors/. */
struct vec {
	const char *name;    /* Feld name im JSON */
	enum msg msg;
	const uint8_t *data; /* Bytes des Pakets */
	size_t len;          /* Länge in Byte */
	int error;	     /* NILM_PROTO_OK oder erwarteter Fehler beim Dekodieren */
	bool roundtrip;	     /* Kodieren muss genau data ergeben */
	const void *expected; /* Struktur passend zu msg, NULL bei Fehlervektoren */
};

/**
 * @brief Zahl der Vektoren.
 *
 * @return Anzahl
 */
size_t vector_count(void);

/**
 * @brief Einen Vektor holen.
 *
 * @param[in] i Index, kleiner als vector_count()
 * @return Vektor
 */
const struct vec *vector_get(size_t i);

/**
 * @brief Einen Vektor gegen den Codec prüfen.
 *
 * @param[in] v Vektor
 * @return NULL = bestanden, sonst eine kurze Beschreibung des Fehlers
 */
const char *vector_check(const struct vec *v);

/**
 * @brief Prüfungen, die nicht aus einem Vektor folgen: Puffer zu klein, Wertebereiche beim
 *     Kodieren.
 *
 * @return wie vector_check()
 */
const char *extra_checks(void);

#endif /* VECTOR_CHECK_H_ */
