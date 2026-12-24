/*
 * Testlauf des Codecs auf dem PC ohne Zephyr, siehe ../Makefile.host.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>

#include "vector_check.h"

/**
 * @brief Alle Vektoren und Zusatzprüfungen ausführen, Fehler ausgeben.
 *
 * @return 0, wenn alles bestanden ist, sonst 1
 */
int main(void)
{
	unsigned int failed = 0;
	const char *err;

	for (size_t i = 0; i < vector_count(); i++) {
		const struct vec *v = vector_get(i);

		err = vector_check(v);
		if (err != NULL) {
			printf("FAIL %s: %s\n", v->name, err);
			failed++;
		}
	}
	err = extra_checks();
	if (err != NULL) {
		printf("FAIL extra: %s\n", err);
		failed++;
	}
	printf("%zu Vektoren + Zusatzprüfungen, %u Fehler\n", vector_count(), failed);
	return failed == 0 ? 0 : 1;
}
