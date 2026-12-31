/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Which 64 KiB units of a file are there: one bit for each unit, and how many
 * bits are set.  The structure takes no lock; its owner guards it.
 */

#ifndef REMOTEFILES_UNITS_H
#define REMOTEFILES_UNITS_H

#include <stdint.h>

/* The bytes of one unit; the last unit of a file may be shorter. */
#define RF_UNIT		65536U

/* What one request of a write never cuts: the pieces of a write end at multiples of this from its start. */
#define RF_PIECE	32768U

/* Which 64 KiB units of a file are there. */
struct rf_units {
	uint64_t count;
	uint64_t present;
	uint8_t *bits;
};

int rf_units_open(struct rf_units *units, uint64_t size);	/* none there; 0 or ENOMEM */
void rf_units_close(struct rf_units *units);
void rf_units_add(struct rf_units *units, uint64_t first, uint64_t last);	/* last not in it */
int rf_units_there(const struct rf_units *units, uint64_t first, uint64_t last);	/* 1: all */
int rf_units_absent(const struct rf_units *units, uint64_t first, uint64_t last, uint64_t *start, uint64_t *end);	/* the first run that is not there; 0: none */

#endif
