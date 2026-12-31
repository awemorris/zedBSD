/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The table of the palettes the styles choose (palette.h).  It is one for the
 * process, so that a number means the same palette in every text system (a
 * drawing thread has its own), and a palette once entered is kept for the
 * life of the program.  Entering takes a lock; reading a number's palette
 * takes none: each place is written once, after its palette is complete.
 */

#include "text/palette.h"
#include "base/thread.h"
#include "userland/desktop/portable.h"

#include <stdlib.h>
#include <string.h>

/* The places of the table's search by contents, a power of two twice the most numbers. */
#define PALETTE_SLOTS		(TEXT_PALETTES_MAX * 2U)

/* The FNV-1a hash of 32 bits. */
#define PALETTE_HASH_BASIS	2166136261U
#define PALETTE_HASH_PRIME	16777619U

/* An entered palette, whose colours follow it in the same allocation. */
struct palette_record {
	struct text_palette palette;
	uint32_t hash;
	struct text_palette_color colors[];
};

/* The palettes that need no rule, constant for the life of the program. */
static const struct text_palette palette_fixed[TEXT_PALETTE_INDEX] = {
	{ TEXT_PALETTE_NORMAL, 0U, NULL, 0U },
	{ TEXT_PALETTE_LIGHT, 0U, NULL, 0U },
	{ TEXT_PALETTE_DARK, 0U, NULL, 0U }
};

/*
 * The entered palettes by their number (from TEXT_PALETTE_INDEX up), each
 * stored once; the numbers found by contents (0: an empty place); and the
 * next number.  palette_lock guards the last two and the storing.
 */
static struct wb_static_mutex palette_lock = WB_STATIC_MUTEX_INIT;
static struct palette_record *palette_records[TEXT_PALETTES_MAX];
static unsigned palette_slots[PALETTE_SLOTS];
static unsigned palette_next = TEXT_PALETTE_INDEX;

static int palette_compare(const void *left, const void *right);
static uint32_t palette_hash(const struct text_palette *palette);
static uint32_t palette_mix(uint32_t hash, uint32_t word);

/*
 * The number of a palette, the same for equal ones in the whole process;
 * TEXT_PALETTE_NORMAL when there is no room.
 */
unsigned
text_palette_number(
	const struct text_palette *palette)
{
	struct text_palette wanted;
	struct text_palette_color *sorted;
	struct palette_record *record;
	const struct palette_record *held;
	size_t index;
	size_t kept;
	size_t slot;
	uint32_t hash;
	unsigned number;
	int locked;
	int same;

	/* The colours in the order of their entries, the later of two for one entry alone. */
	wanted = *palette;
	sorted = NULL;
	if (palette->count != 0U) {
		sorted = malloc(palette->count * sizeof(*sorted));
		if (sorted == NULL)
			return TEXT_PALETTE_NORMAL;

		/* The position in the written order stands in the index until the sort, so that it keeps that order. */
		for (index = 0; index < palette->count; index++) {
			sorted[index].entry = palette->colors[index].entry;
			sorted[index].color = (uint32_t)index;
		}
		qsort(sorted, palette->count, sizeof(*sorted), palette_compare);
		kept = 0;
		for (index = 0; index < palette->count; index++) {
			if (kept != 0U && sorted[kept - 1U].entry == sorted[index].entry)
				kept--;
			sorted[kept].entry = sorted[index].entry;
			sorted[kept].color = sorted[index].color;
			kept++;
		}
		for (index = 0; index < kept; index++)
			sorted[index].color = palette->colors[sorted[index].color].color;
		wanted.colors = sorted;
		wanted.count = kept;
	}

	/* A kind with no colours changed needs no place; the normal kind with them is the font's first. */
	if (wanted.count == 0U) {
		free(sorted);
		if (wanted.kind == TEXT_PALETTE_LIGHT || wanted.kind == TEXT_PALETTE_DARK)
			return wanted.kind;
		if (wanted.kind != TEXT_PALETTE_INDEX || wanted.index == 0U)
			return TEXT_PALETTE_NORMAL;
		wanted.colors = NULL;
		sorted = NULL;
	}
	if (wanted.kind == TEXT_PALETTE_NORMAL) {
		wanted.kind = TEXT_PALETTE_INDEX;
		wanted.index = 0U;
	}
	if (wanted.kind != TEXT_PALETTE_INDEX)
		wanted.index = 0U;
	hash = palette_hash(&wanted);

	/* The number of an equal palette entered before, else the next one (a program that gave no threads needs no lock). */
	locked = 0;
	if (wb_static_mutex_lock(&palette_lock) == 0)
		locked = 1;
	number = TEXT_PALETTE_NORMAL;
	for (slot = hash & (PALETTE_SLOTS - 1U); palette_slots[slot] != 0U; slot = (slot + 1U) & (PALETTE_SLOTS - 1U)) {
		held = palette_records[palette_slots[slot]];
		if (held->hash != hash || held->palette.kind != wanted.kind || held->palette.index != wanted.index ||
		    held->palette.count != wanted.count)
			continue;
		same = 1;
		if (wanted.count != 0U)
			same = memcmp(held->colors, wanted.colors, wanted.count * sizeof(*wanted.colors)) == 0;
		if (same) {
			number = palette_slots[slot];
			break;
		}
	}
	record = NULL;
	if (number == TEXT_PALETTE_NORMAL && palette_next < TEXT_PALETTES_MAX)
		record = malloc(sizeof(*record) + wanted.count * sizeof(record->colors[0]));
	if (record != NULL) {
		record->palette = wanted;
		record->hash = hash;
		if (wanted.count != 0U)
			memcpy(record->colors, wanted.colors, wanted.count * sizeof(record->colors[0]));
		record->palette.colors = record->colors;
		number = palette_next++;
		portable_atomic_store(&palette_records[number], record, PORTABLE_RELEASE);
		palette_slots[slot] = number;
	}
	if (locked)
		wb_static_mutex_unlock(&palette_lock);
	free(sorted);

	/* Succeeded: the number (normal when there was no room for a new one). */
	return number;
}

/*
 * The palette of a number; valid for the life of the program.
 */
const struct text_palette *
text_palette_get(
	unsigned number)
{
	const struct palette_record *record;

	/* The ones that need no rule, and any number never given. */
	if (number < TEXT_PALETTE_INDEX)
		return &palette_fixed[number];
	if (number >= TEXT_PALETTES_MAX)
		return &palette_fixed[TEXT_PALETTE_NORMAL];
	record = portable_atomic_load(&palette_records[number], PORTABLE_ACQUIRE);
	if (record == NULL)
		return &palette_fixed[TEXT_PALETTE_NORMAL];

	/* Succeeded: the entered palette. */
	return &record->palette;
}

/* Orders two colours by their entry, then by their written place, which color holds until the sort is done. */
static int
palette_compare(
	const void *left,
	const void *right)
{
	const struct text_palette_color *first;
	const struct text_palette_color *second;

	first = left;
	second = right;
	if (first->entry != second->entry)
		return first->entry < second->entry ? -1 : 1;
	if (first->color != second->color)
		return first->color < second->color ? -1 : 1;

	/* The same place. */
	return 0;
}

/* The hash of a palette's contents. */
static uint32_t
palette_hash(
	const struct text_palette *palette)
{
	uint32_t hash;
	size_t index;

	hash = PALETTE_HASH_BASIS;
	hash = palette_mix(hash, palette->kind);
	hash = palette_mix(hash, palette->index);
	hash = palette_mix(hash, (uint32_t)palette->count);
	for (index = 0; index < palette->count; index++) {
		hash = palette_mix(hash, palette->colors[index].entry);
		hash = palette_mix(hash, palette->colors[index].color);
	}

	/* Succeeded: the hash. */
	return hash;
}

/* Mixes one word into an FNV-1a hash, a byte at a time. */
static uint32_t
palette_mix(
	uint32_t hash,
	uint32_t word)
{
	unsigned shift;

	for (shift = 0U; shift < 32U; shift += 8U) {
		hash ^= (word >> shift) & 0xffU;
		hash *= PALETTE_HASH_PRIME;
	}

	/* Succeeded: the mixed hash. */
	return hash;
}
