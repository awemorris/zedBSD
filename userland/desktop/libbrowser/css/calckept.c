/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The calculations the layout finishes: a min(), max() or clamp() with a percentage is measured against the containing
 * block, which the cascade does not know, so the cascade keeps its arguments here and the length it computes holds only the
 * number of the entry (CSS_UNIT_CALC).  The layout asks for the pixels against the whole it has.  A transition or an animation
 * between two lengths of which one is such a calculation holds the mix as an entry of its two ends and the share the mix is at
 * (CSS_UNIT_CALC_MIX), so that a moving share makes no entry; only a transition that is turned to a new end freezes the mix it
 * is at as a sum, and a calculation nests no deeper than CALC_KEPT_DEPTH.
 *
 * The table is the process's, shared by every engine and every lane, and an entry is never changed or removed once made:
 * the same calculation is always the same entry, so the styles that hold it stay equal byte for byte and share.  Entries are
 * added under a lock; they are read without one, after the count that says they are complete.
 */

#include "css/internal.h"
#include "base/thread.h"
#include "userland/desktop/portable.h"

#include <assert.h>
#include <errno.h>
#include <float.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How many entries one chunk holds, as a power of two. */
#define CALC_KEPT_CHUNK_SHIFT 10
#define CALC_KEPT_CHUNK_ENTRIES (1U << CALC_KEPT_CHUNK_SHIFT)

/* How many chunks the table has at most; its entries are numbered from 1, so the table keeps one fewer entry than the chunks hold. */
#define CALC_KEPT_CHUNKS 64U
#define CALC_KEPT_ENTRIES (CALC_KEPT_CHUNKS * CALC_KEPT_CHUNK_ENTRIES - 1U)

/* How many entries deep a calculation may nest (an entry that nests none is one deep). */
#define CALC_KEPT_DEPTH 16

/* How many slots the table of numbers starts with (a power of two). */
#define CALC_KEPT_FIRST_SLOTS 1024U

/*
 * The lock the additions to the table take.  It is made the first time it is taken and lives as long as the process; it is
 * held only inside css_calc_keep.  It is a leaf: nothing is locked under it, so it may be taken under another lock.
 */
static struct wb_static_mutex calc_kept_mutex = WB_STATIC_MUTEX_INIT;

/*
 * The chunks of entries: chunk n holds the entries numbered n * CALC_KEPT_CHUNK_ENTRIES and after.  A pointer is written under
 * the lock before the count that makes its entries visible is stored, and never changes, so a reader that has seen the count
 * may follow it without the lock.
 */
static struct css_calc_kept *calc_kept_chunks[CALC_KEPT_CHUNKS];

/*
 * How many entries are complete: the numbers 1 to this are readable.  It is stored with release order after an entry is
 * written and loaded with acquire order by the readers; it only ever increases.
 */
static unsigned int calc_kept_count;

/*
 * The table that finds the number of an entry from its bytes: open addressing, a slot holds a number or 0 for none.  It is
 * used and grown only under the lock.
 */
static uint32_t *calc_kept_slots;

/* How many slots calc_kept_slots has (a power of two), or 0 before the first entry; it is used under the lock only. */
static uint32_t calc_kept_slot_count;

/*
 * Whether the full table was reported on stderr: it is reported once, the first time an entry is refused for want of room,
 * since from then on every calculation with a percentage is measured against the viewport's width.  It is used under the lock.
 */
static int calc_kept_full_reported;

/* The forward declarations of the static functions. */
static const struct css_calc_kept *calc_kept_find(uint32_t entry);
static float calc_kept_term(float coefficient, float scale);
static float calc_kept_raw(const struct css_calc_kept *calc, float basis_px, float share);
static float calc_kept_top(const struct css_calc_kept *calc, float basis_px, float share);
static int calc_kept_argument(const struct css_length *length, struct css_calc_kept *calc, int index, int freeze);
static int calc_kept_depth(uint32_t entry, int limit);
static uint32_t calc_kept_hash(const struct css_calc_kept *calc);
static uint32_t calc_kept_lookup(const struct css_calc_kept *calc, uint32_t hash);
static int calc_kept_grow(void);

/*
 * Keeps a calculation and gives the number of its entry.
 *
 * The same calculation gives the same number again.  Gives 0 when the table is full, memory is lacking, or the calculation
 * is not one that can be kept, and the caller keeps its approximation then.
 */
uint32_t
css_calc_keep(
	const struct css_calc_kept *calc)
{
	struct css_calc_kept made;
	struct css_calc_kept *chunk;
	uint32_t number;
	uint32_t hash;
	uint32_t mask;
	unsigned int count;
	int depth;
	int inner;
	int index;
	int error;

	assert(calc != NULL);

	/* Refuses what no calculation is made of. */
	if (calc->count < 1 || calc->count > CSS_CALC_ARGUMENTS)
		return 0;
	if (calc->operation < CSS_CALC_KEPT_SUM || calc->operation > CSS_CALC_KEPT_MIX)
		return 0;
	if (calc->operation == CSS_CALC_KEPT_MIX && calc->count != 2)
		return 0;
	if (calc->operation == CSS_CALC_KEPT_CLAMP && calc->count != 3)
		return 0;

	/* The entry is made zeroed and only the arguments that are used are filled, so that equal calculations are equal bytes. */
	memset(&made, 0, sizeof(made));
	made.operation = calc->operation;
	made.count = calc->count;
	made.nonnegative = calc->nonnegative != 0;
	for (index = 0; index < calc->count; index++) {
		made.px[index] = calc->px[index];
		made.percent[index] = calc->percent[index];
		made.nested[index] = calc->nested[index];
		made.factor[index] = calc->factor[index];
	}

	/* The table's lock is made by its first take; one that cannot be made keeps nothing. */
	error = wb_static_mutex_lock(&calc_kept_mutex);
	if (error != 0)
		return 0;

	/* The entries kept so far: an argument may nest only an earlier one, so that an evaluation ends. */
	count = portable_atomic_load(&calc_kept_count, PORTABLE_ACQUIRE);
	for (index = 0; index < made.count; index++) {
		if (made.nested[index] > count) {
			wb_static_mutex_unlock(&calc_kept_mutex);
			return 0;
		}
		/* A mix has its share in the length that refers to it, so no calculation nests one. */
		if (made.nested[index] != 0 && calc_kept_find(made.nested[index])->operation == CSS_CALC_KEPT_MIX) {
			wb_static_mutex_unlock(&calc_kept_mutex);
			return 0;
		}
	}

	/* A calculation nests only so deep, so that an evaluation stays short however a transition is retargeted. */
	depth = 0;
	for (index = 0; index < made.count; index++) {
		if (made.nested[index] == 0)
			continue;
		inner = calc_kept_depth(made.nested[index], CALC_KEPT_DEPTH);
		if (inner > depth)
			depth = inner;
	}
	if (depth >= CALC_KEPT_DEPTH) {
		wb_static_mutex_unlock(&calc_kept_mutex);
		return 0;
	}

	/* Finds the entry when the calculation was kept before. */
	hash = 0;
	if (calc_kept_slot_count != 0) {
		hash = calc_kept_hash(&made);
		number = calc_kept_lookup(&made, hash);
		if (number != 0) {
			wb_static_mutex_unlock(&calc_kept_mutex);
			return number;
		}
	}

	/* A full table keeps nothing more. */
	if (count >= CALC_KEPT_ENTRIES) {
		if (!calc_kept_full_reported) {
			calc_kept_full_reported = 1;
			fprintf(stderr, "css: the table of kept calculations is full (%u entries): min(), max() and clamp() with a percentage are approximated\n",
			    (unsigned int)CALC_KEPT_ENTRIES);
		}
		wb_static_mutex_unlock(&calc_kept_mutex);
		return 0;
	}

	/* Makes room in the table of numbers: it is kept at most half full. */
	if (calc_kept_slot_count == 0 || (uint32_t)(count + 1U) * 2U > calc_kept_slot_count) {
		error = calc_kept_grow();
		if (error != 0) {
			wb_static_mutex_unlock(&calc_kept_mutex);
			return 0;
		}
		hash = calc_kept_hash(&made);
	}

	/* The chunk the new entry goes into is made when it is the first of it. */
	number = count + 1U;
	chunk = calc_kept_chunks[number >> CALC_KEPT_CHUNK_SHIFT];
	if (chunk == NULL) {
		chunk = calloc(CALC_KEPT_CHUNK_ENTRIES, sizeof(*chunk));
		if (chunk == NULL) {
			wb_static_mutex_unlock(&calc_kept_mutex);
			return 0;
		}
		calc_kept_chunks[number >> CALC_KEPT_CHUNK_SHIFT] = chunk;
	}

	/* Writes the entry and finds its place in the table of numbers. */
	chunk[number & (CALC_KEPT_CHUNK_ENTRIES - 1U)] = made;
	mask = calc_kept_slot_count - 1U;
	hash &= mask;
	while (calc_kept_slots[hash] != 0)
		hash = (hash + 1U) & mask;
	calc_kept_slots[hash] = number;

	/* Publishes the entry: a reader that sees the new count sees it complete. */
	portable_atomic_store(&calc_kept_count, (unsigned int)number, PORTABLE_RELEASE);

	wb_static_mutex_unlock(&calc_kept_mutex);

	/* Succeeded: the number of the entry just made. */
	return number;
}

/*
 * Copies a kept calculation out.
 *
 * Reports 0 for a number that is none of the table's (a value that was never kept), 1 when it copied.
 */
int
css_calc_kept_get(
	uint32_t entry,
	struct css_calc_kept *out)
{
	const struct css_calc_kept *found;

	assert(out != NULL);

	/* Refuses a number the table has no entry for. */
	found = calc_kept_find(entry);
	if (found == NULL)
		return 0;

	/* Succeeded: the entry as it was kept. */
	*out = *found;
	return 1;
}

/*
 * Gives a kept calculation in pixels against a whole of basis_px pixels.
 *
 * A NaN is zero and an infinity the greatest finite value of its sign, as a calculation's top level reads them, and a
 * calculation of a property that cannot be negative is not below zero.  An entry that does not exist gives 0.
 */
float
css_calc_kept_at(
	uint32_t entry,
	float basis_px)
{
	const struct css_calc_kept *found;

	/* Refuses a number the table has no entry for. */
	found = calc_kept_find(entry);
	if (found == NULL)
		return 0.0f;

	/* The calculation at the top level. */
	return calc_kept_top(found, basis_px, 0.0f);
}

/* Gives an entry of a mix at a share against a whole of basis_px pixels, settled as css_calc_kept_at settles. */
float
css_calc_kept_mix_at(
	uint32_t entry,
	float share,
	float basis_px)
{
	const struct css_calc_kept *found;

	found = calc_kept_find(entry);
	if (found == NULL || found->operation != CSS_CALC_KEPT_MIX)
		return 0.0f;
	return calc_kept_top(found, basis_px, share);
}

/* Writes the sum a mix is at a share: its first argument times one less the share, and its second times the share. */
int
css_calc_kept_mix_sum(
	uint32_t entry,
	float share,
	struct css_calc_kept *out)
{
	const struct css_calc_kept *found;
	float scale[2];
	int index;

	found = calc_kept_find(entry);
	if (found == NULL || found->operation != CSS_CALC_KEPT_MIX)
		return 0;
	scale[0] = 1.0f - share;
	scale[1] = share;
	memset(out, 0, sizeof(*out));
	out->operation = CSS_CALC_KEPT_SUM;
	out->count = 2;
	out->nonnegative = found->nonnegative;
	for (index = 0; index < 2; index++) {
		out->px[index] = found->px[index] * scale[index];
		out->percent[index] = found->percent[index] * scale[index];
		out->nested[index] = found->nested[index];
		out->factor[index] = found->factor[index] * scale[index];
	}
	return 1;
}

/* Gives how deep an entry nests, counting the entry, and stops counting past limit. */
static int
calc_kept_depth(
	uint32_t entry,
	int limit)
{
	const struct css_calc_kept *found;
	int deepest;
	int index;
	int depth;

	found = calc_kept_find(entry);
	if (found == NULL || limit <= 0)
		return 1;
	deepest = 0;
	for (index = 0; index < found->count; index++) {
		if (found->nested[index] == 0)
			continue;
		depth = calc_kept_depth(found->nested[index], limit - 1);
		if (depth > deepest)
			deepest = depth;
	}
	return deepest + 1;
}

/*
 * Puts a length as an argument of a calculation; 0 for one that is not pixels, a percentage or a calculation.  A mix is put only
 * when freeze is set: it is then frozen as the sum it is at its share, the share rounded to a 256th so that the frozen sums a
 * moving share makes are few.
 */
static int
calc_kept_argument(
	const struct css_length *length,
	struct css_calc_kept *calc,
	int index,
	int freeze)
{
	struct css_calc_kept sum;
	uint32_t entry;

	switch (length->unit) {
	case CSS_UNIT_PX:
		calc->px[index] = length->value;
		return 1;
	case CSS_UNIT_PERCENT:
		calc->percent[index] = length->value;
		calc->px[index] = length->offset;
		return 1;
	case CSS_UNIT_CALC:
		calc->nested[index] = (uint32_t)length->value;
		calc->factor[index] = 1.0f;
		return 1;
	case CSS_UNIT_CALC_MIX:
		if (!freeze)
			return 0;
		if (!css_calc_kept_mix_sum((uint32_t)length->value, roundf(length->offset * 256.0f) / 256.0f, &sum))
			return 0;
		sum.nonnegative = 0;
		entry = css_calc_keep(&sum);
		if (entry == 0)
			return 0;
		calc->nested[index] = entry;
		calc->factor[index] = 1.0f;
		return 1;
	default:
		return 0;
	}
}

/* Mixes two lengths, one at least a kept calculation, as the entry of their mix and the share; a mix among them only when freeze is set. */
int
css_length_mix_kept(
	const struct css_length *a,
	const struct css_length *b,
	float share,
	int nonnegative,
	int freeze,
	struct css_length *out)
{
	struct css_calc_kept mix;
	uint32_t entry;

	if (a->unit != CSS_UNIT_CALC && a->unit != CSS_UNIT_CALC_MIX && b->unit != CSS_UNIT_CALC && b->unit != CSS_UNIT_CALC_MIX)
		return 0;
	memset(&mix, 0, sizeof(mix));
	mix.operation = CSS_CALC_KEPT_MIX;
	mix.count = 2;
	mix.nonnegative = nonnegative != 0;
	if (!calc_kept_argument(a, &mix, 0, freeze) || !calc_kept_argument(b, &mix, 1, freeze))
		return 0;
	entry = css_calc_keep(&mix);
	if (entry == 0)
		return 0;
	out->value = (float)entry;
	out->unit = CSS_UNIT_CALC_MIX;
	out->offset = share;
	return 1;
}

/* Adds a length under another to it, one at least a kept calculation, as the entry of their sum; a mix among them only when freeze is set. */
int
css_length_add_kept(
	const struct css_length *below,
	struct css_length *length,
	int freeze)
{
	struct css_calc_kept sum;
	uint32_t entry;

	if (below->unit != CSS_UNIT_CALC && below->unit != CSS_UNIT_CALC_MIX && length->unit != CSS_UNIT_CALC && length->unit != CSS_UNIT_CALC_MIX)
		return 0;
	memset(&sum, 0, sizeof(sum));
	sum.operation = CSS_CALC_KEPT_SUM;
	sum.count = 2;
	if (!calc_kept_argument(below, &sum, 0, freeze) || !calc_kept_argument(length, &sum, 1, freeze))
		return 0;
	entry = css_calc_keep(&sum);
	if (entry == 0)
		return 0;
	length->value = (float)entry;
	length->unit = CSS_UNIT_CALC;
	length->offset = css_calc_kept_at(entry, 0.0f);
	return 1;
}

/* Settles a calculation at the top level. */
static float
calc_kept_top(
	const struct css_calc_kept *found,
	float basis_px,
	float share)
{
	float pixels;

	pixels = calc_kept_raw(found, basis_px, share);
	if (isnan(pixels))
		return 0.0f;
	if (isinf(pixels))
		pixels = pixels < 0 ? -FLT_MAX : FLT_MAX;
	if (found->nonnegative && pixels < 0.0f)
		pixels = 0.0f;

	/* The pixels it comes to. */
	return pixels;
}

/*
 * Tells whether a length is measured against a whole the layout knows.
 */
int
css_length_relative(
	const struct css_length *length)
{
	/* A percentage is. */
	if (length->unit == CSS_UNIT_PERCENT)
		return 1;

	/* So is a kept calculation. */
	if (length->unit == CSS_UNIT_CALC || length->unit == CSS_UNIT_CALC_MIX)
		return 1;

	/* Nothing else is. */
	return 0;
}

/*
 * Gives a length in pixels against a whole of basis_px pixels.
 *
 * A length in pixels is itself, a percentage is its share of the whole with the pixels added, and a kept calculation is what
 * it comes to; the other units are not lengths and give 0.
 */
float
css_length_at(
	const struct css_length *length,
	float basis_px)
{
	if (length->unit == CSS_UNIT_PX)
		return length->value;
	if (length->unit == CSS_UNIT_PERCENT)
		return length->value * basis_px / 100.0f + length->offset;
	if (length->unit == CSS_UNIT_CALC)
		return css_calc_kept_at((uint32_t)length->value, basis_px);
	if (length->unit == CSS_UNIT_CALC_MIX)
		return css_calc_kept_mix_at((uint32_t)length->value, length->offset, basis_px);

	/* Not a length. */
	return 0.0f;
}

/*
 * Finds an entry from its number without the lock: only an entry the count has published is read.
 */
static const struct css_calc_kept *
calc_kept_find(
	uint32_t entry)
{
	const struct css_calc_kept *chunk;
	unsigned int count;

	/* Number 0 is none, and a number past the count is not an entry (a value that was never kept). */
	count = portable_atomic_load(&calc_kept_count, PORTABLE_ACQUIRE);
	if (entry == 0 || entry > count)
		return NULL;

	/* The chunk was written before the count that covers it. */
	chunk = calc_kept_chunks[entry >> CALC_KEPT_CHUNK_SHIFT];
	if (chunk == NULL)
		return NULL;

	/* Succeeded: the entry. */
	return &chunk[entry & (CALC_KEPT_CHUNK_ENTRIES - 1U)];
}

/* One term of a kept calculation: its coefficient times its scale, or zero for a coefficient of zero (zero times infinity is not NaN here). */
static float
calc_kept_term(
	float coefficient,
	float scale)
{
	if (coefficient == 0)
		return 0.0f;
	return coefficient * scale;
}

/*
 * Evaluates a kept calculation as a nested one is read: a NaN stays NaN and an infinity stays, for the top level to settle.
 * The arguments are as cascade_calc compares them.
 */
static float
calc_kept_raw(
	const struct css_calc_kept *calc,
	float basis_px,
	float share)
{
	const struct css_calc_kept *inner;
	float values[CSS_CALC_ARGUMENTS];
	float least;
	int index;

	/* Each argument: its pixels, its percentage of the whole, and its nested calculation times its factor. */
	memset(values, 0, sizeof(values));
	for (index = 0; index < calc->count; index++) {
		values[index] = calc->px[index] + calc_kept_term(calc->percent[index], basis_px / 100.0f);
		if (calc->nested[index] != 0) {
			inner = calc_kept_find(calc->nested[index]);
			if (inner != NULL)
				values[index] += calc_kept_term(calc->factor[index], calc_kept_raw(inner, basis_px, 0.0f));
		}
	}

	/* A mix goes the share of the way from its first argument to its second. */
	if (calc->operation == CSS_CALC_KEPT_MIX)
		return values[0] + (values[1] - values[0]) * share;

	/* A sum adds its arguments. */
	if (calc->operation == CSS_CALC_KEPT_SUM) {
		for (index = 1; index < calc->count; index++)
			values[0] += values[index];

		/* The sum of the arguments. */
		return values[0];
	}

	/* min() takes the least, max() the greatest. */
	least = values[0];
	for (index = 1; index < calc->count; index++) {
		if (calc->operation == CSS_CALC_KEPT_MIN && values[index] < least)
			least = values[index];
		if (calc->operation != CSS_CALC_KEPT_MIN && values[index] > least)
			least = values[index];
	}

	/* clamp(low, preferred, high) is the preferred one held below the high bound, and the low bound wins over both. */
	if (calc->operation == CSS_CALC_KEPT_CLAMP) {
		least = values[1];
		if (least > values[2])
			least = values[2];
		if (least < values[0])
			least = values[0];
	}

	/* A NaN in any argument makes the result NaN. */
	for (index = 0; index < calc->count; index++) {
		if (isnan(values[index]))
			least = values[index];
	}

	/* The result of the comparison. */
	return least;
}

/* Hashes the bytes of an entry (FNV-1a); the entries are made zeroed, so equal calculations are equal bytes. */
static uint32_t
calc_kept_hash(
	const struct css_calc_kept *calc)
{
	const unsigned char *bytes;
	uint32_t hash;
	size_t index;

	/* Mixes every byte in. */
	bytes = (const unsigned char *)calc;
	hash = 2166136261U;
	for (index = 0; index < sizeof(*calc); index++) {
		hash ^= bytes[index];
		hash *= 16777619U;
	}

	/* The hash. */
	return hash;
}

/* Finds the number of an entry of the same bytes in the table of numbers, or 0; the lock is held. */
static uint32_t
calc_kept_lookup(
	const struct css_calc_kept *calc,
	uint32_t hash)
{
	const struct css_calc_kept *chunk;
	uint32_t mask;
	uint32_t number;

	/* Follows the probe until a slot of none ends it. */
	mask = calc_kept_slot_count - 1U;
	hash &= mask;
	while (calc_kept_slots[hash] != 0) {
		number = calc_kept_slots[hash];
		chunk = calc_kept_chunks[number >> CALC_KEPT_CHUNK_SHIFT];
		if (memcmp(&chunk[number & (CALC_KEPT_CHUNK_ENTRIES - 1U)], calc, sizeof(*calc)) == 0)
			return number;
		hash = (hash + 1U) & mask;
	}

	/* None of the entries is it. */
	return 0;
}

/* Doubles the table of numbers (makes it the first time) and puts the entries in it again; the lock is held.  Reports 0, or ENOMEM. */
static int
calc_kept_grow(void)
{
	const struct css_calc_kept *chunk;
	uint32_t *slots;
	uint32_t slot_count;
	uint32_t mask;
	uint32_t number;
	uint32_t hash;
	unsigned int count;

	/* The new table of numbers, twice as large. */
	slot_count = CALC_KEPT_FIRST_SLOTS;
	if (calc_kept_slot_count != 0)
		slot_count = calc_kept_slot_count * 2U;
	slots = calloc(slot_count, sizeof(*slots));
	if (slots == NULL)
		return ENOMEM;

	/* Puts every entry kept so far in it. */
	mask = slot_count - 1U;
	count = portable_atomic_load(&calc_kept_count, PORTABLE_ACQUIRE);
	for (number = 1; number <= count; number++) {
		chunk = calc_kept_chunks[number >> CALC_KEPT_CHUNK_SHIFT];
		hash = calc_kept_hash(&chunk[number & (CALC_KEPT_CHUNK_ENTRIES - 1U)]) & mask;
		while (slots[hash] != 0)
			hash = (hash + 1U) & mask;
		slots[hash] = number;
	}

	/* The new table replaces the old one. */
	free(calc_kept_slots);
	calc_kept_slots = slots;
	calc_kept_slot_count = slot_count;

	/* Succeeded: the table of numbers has room. */
	return 0;
}
