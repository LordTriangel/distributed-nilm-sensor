/*
 * ztest für den Protokoll-Codec gegen proto/vectors/. Läuft auf native_sim
 * (native_sim/native/64, wenn keine 32-bit-Bibliotheken installiert sind):
 *   west build -b native_sim/native/64 distributed-nilm-sensor/firmware/sensor/tests/proto -t run
 *   west twister -T distributed-nilm-sensor/firmware/sensor/tests/proto -p native_sim/native/64
 *
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/ztest.h>

#include "vector_check.h"

ZTEST_SUITE(proto, NULL, NULL, NULL, NULL, NULL);

ZTEST(proto, test_vectors)
{
	zassert_true(vector_count() >= 40, "zu wenige Vektoren: %zu", vector_count());
	for (size_t i = 0; i < vector_count(); i++) {
		const struct vec *v = vector_get(i);
		const char *err = vector_check(v);

		zassert_is_null(err, "%s: %s", v->name, err);
	}
	TC_PRINT("%zu Vektoren geprüft\n", vector_count());
}

/* Fälle, die kein Vektor abdeckt, siehe extra_checks() */
ZTEST(proto, test_encode_limits)
{
	const char *err = extra_checks();

	zassert_is_null(err, "%s", err);
}
