/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The record of which units of a file are there (units.h).  A unit's bit is
 * bit (unit % 8) of byte (unit / 8); the bits past the last unit stay 0, so
 * that the bytes can be written to a file and compared as they are.
 */

#include "userland/desktop/remotefiles/units.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

static int units_has(const struct rf_units *units, uint64_t unit);

/*
 * Makes the record of a file of size bytes, with no unit there.
 */
int
rf_units_open(
	struct rf_units *units,
	uint64_t size)
{
	uint64_t count;
	uint64_t bytes;
	uint8_t *bits;

	/* Counts the units, the last one perhaps short, without an addition that could overflow. */
	count = size / RF_UNIT;
	if (size % RF_UNIT != 0)
		count++;

	/* An empty file still gets one byte, as calloc of nothing may answer NULL. */
	bytes = count / 8U + 1U;
	if (bytes > SIZE_MAX)
		return ENOMEM;
	bits = calloc(1, (size_t)bytes);
	if (bits == NULL)
		return ENOMEM;

	/* Fills the record. */
	units->count = count;
	units->present = 0;
	units->bits = bits;

	/* Succeeded: nothing is there yet. */
	return 0;
}

/*
 * Releases the bits of a record.
 */
void
rf_units_close(
	struct rf_units *units)
{
	/* Frees the bits and leaves a record of an empty file behind. */
	free(units->bits);
	units->bits = NULL;
	units->count = 0;
	units->present = 0;
}

/*
 * Marks the units from first up to, not including, last as there.
 */
void
rf_units_add(
	struct rf_units *units,
	uint64_t first,
	uint64_t last)
{
	uint64_t unit;
	int there;

	/* A range past the file ends at its last unit. */
	if (last > units->count)
		last = units->count;

	/* Sets each bit that is not set, so that the count of set bits stays true. */
	for (unit = first; unit < last; unit++) {
		there = units_has(units, unit);
		if (there != 0)
			continue;
		units->bits[unit / 8U] |= (uint8_t)(1U << (unit % 8U));
		units->present++;
	}
}

/*
 * Tells whether every unit from first up to, not including, last is there.
 */
int
rf_units_there(
	const struct rf_units *units,
	uint64_t first,
	uint64_t last)
{
	uint64_t start;
	uint64_t end;
	int absent;

	/* All are there when no run of the range is missing. */
	absent = rf_units_absent(units, first, last, &start, &end);
	if (absent != 0)
		return 0;

	/* Succeeded: the whole range is there. */
	return 1;
}

/*
 * Finds the first run of units from first up to, not including, last that is
 * not there.
 */
int
rf_units_absent(
	const struct rf_units *units,
	uint64_t first,
	uint64_t last,
	uint64_t *start,
	uint64_t *end)
{
	uint64_t unit;
	uint64_t stop;
	int there;

	/* A range past the file ends at its last unit. */
	if (last > units->count)
		last = units->count;

	/* Skips the units that are there. */
	for (unit = first; unit < last; unit++) {
		there = units_has(units, unit);
		if (there == 0)
			break;
	}

	/* Nothing of the range is missing. */
	if (unit >= last)
		return 0;

	/* Follows the run of missing units to its end. */
	for (stop = unit + 1U; stop < last; stop++) {
		there = units_has(units, stop);
		if (there != 0)
			break;
	}

	/* Succeeded: the run is from unit up to stop. */
	*start = unit;
	*end = stop;
	return 1;
}

/* Tells whether the bit of one unit of the file is set. */
static int
units_has(
	const struct rf_units *units,
	uint64_t unit)
{
	unsigned bit;

	/* Picks the unit's bit out of its byte. */
	bit = (units->bits[unit / 8U] >> (unit % 8U)) & 1U;

	/* Reports whether the unit is there. */
	return (int)bit;
}
