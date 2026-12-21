/*
 * Statusmeldung aus den Ständen aller Module zusammenstellen (FORMAT.md 6).
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef NILM_STATUS_H
#define NILM_STATUS_H

#include "proto/nilm_proto.h"

/* kind: NILM_ST_*; vergibt die nächste seq */
void status_fill(struct nilm_status *m, uint8_t kind);

#endif /* NILM_STATUS_H */
