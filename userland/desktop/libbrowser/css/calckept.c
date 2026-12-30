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
 * The table is the process's, shared by every engine and every lane.  Its entries lie in chunks, and what keeps styles with
 * them (an engine, the table of transitions) holds the chunks of the entries it was given until it goes; an entry is never
 * changed while its chunk lives, and the same calculation is the same entry then, so the styles that hold it stay equal byte
 * for byte and share.  When the chunk in use is full, the next chunk nothing holds is taken again for new entries: its tag
 * moves on, so the numbers of its old entries are none of the table's.  Entries are added under a lock; they are read without
 * one, after the tag and the count that say they are complete.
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

/* How many chunks the table has; a holder's chunks are the bits of a uint64_t. */
#define CALC_KEPT_CHUNKS 64U

/*
 * A number is the chunk's tag above its chunk and its place in the chunk: tag << 16 | chunk << 10 | place.  A chunk taken
 * again for new entries gets the next tag, so a number of its old entries is none of the table's.  The tags are 1 to 255
 * (0 is a chunk not in use), and the greatest number is below 2^24, exact in a float.
 */
#define CALC_KEPT_TAG_SHIFT 16
#define CALC_KEPT_TAG_MAX 255U

/* How few chunks may be free (in use by none) before the table is crowded. */
#define CALC_KEPT_RESERVE 16U

/* How many entries a holder made before a crowded table asks it to be made again. */
#define CALC_KEPT_RENEW_MADE 4096U

/* How many entries deep a calculation may nest (an entry that nests none is one deep). */
#define CALC_KEPT_DEPTH 16

/* How many slots the table of numbers starts with (a power of two). */
#define CALC_KEPT_FIRST_SLOTS 1024U

/*
 * The lock the additions to the table take.  It is made the first time it is taken and lives as long as the process; it is
 * held only inside the functions of this file.  It is a leaf: nothing is locked under it, so it may be taken under another lock.
 */
static struct wb_static_mutex calc_kept_mutex = WB_STATIC_MUTEX_INIT;

/*
 * The chunks of entries.  A pointer is written under the lock before the tag that makes its entries readable is stored, and
 * never changes (a chunk taken again keeps its memory), so a reader that has seen the tag may follow it without the lock.
 */
static struct css_calc_kept *calc_kept_chunks[CALC_KEPT_CHUNKS];

/* The tag of each chunk (0: not in use).  Stored with release order under the lock, loaded with acquire order by the readers. */
static unsigned int calc_kept_tags[CALC_KEPT_CHUNKS];

/* The last tag each chunk was given (0: never), so that the tags go round from 1 whatever became of the chunk in between. */
static unsigned int calc_kept_last_tags[CALC_KEPT_CHUNKS];

/* How many entries of each chunk are complete.  Stored with release order after an entry is written, loaded with acquire order. */
static unsigned int calc_kept_filled[CALC_KEPT_CHUNKS];

/* How many holders hold each chunk (css_calc_holder); used under the lock only. */
static unsigned int calc_kept_pins[CALC_KEPT_CHUNKS];

/* The chunks of all the entries of each chunk nest, at every depth (bit n: chunk n), which live while it does; used under the lock only. */
static uint64_t calc_kept_needs[CALC_KEPT_CHUNKS];

/*
 * The chunk new entries go into, and the one before it, or -1 before they are; used under the lock only.  Neither is taken
 * again: an entry just made may not be held yet.
 */
static int calc_kept_current = -1;
static int calc_kept_previous = -1;

/* How many entries the chunks in use hold in all; used under the lock only. */
static unsigned int calc_kept_live;

/*
 * The table that finds the number of an entry from its bytes: open addressing, a slot holds a number or 0 for none.  It is
 * used and made again only under the lock.
 */
static uint32_t *calc_kept_slots;

/* How many slots calc_kept_slots has (a power of two), or 0 before the first entry; it is used under the lock only. */
static uint32_t calc_kept_slot_count;

/*
 * Whether the full table was reported on stderr: it is reported once, the first time an entry is refused for want of room,
 * since from then on such a calculation is measured against the viewport's width.  It is used under the lock.
 */
static int calc_kept_full_reported;

/* The forward declarations of the static functions. */
static const struct css_calc_kept *calc_kept_find(uint32_t entry);
static float calc_kept_term(float coefficient, float scale);
static float calc_kept_raw(const struct css_calc_kept *calc, float basis_px, float share);
static float calc_kept_top(const struct css_calc_kept *calc, float basis_px, float share);
static int calc_kept_argument(const struct css_length *length, struct css_calc_kept *calc, int index, int freeze, struct css_calc_holder *holder);
static uint64_t calc_kept_reach(uint32_t entry, int limit);
static int calc_kept_depth(uint32_t entry, int limit);
static uint32_t calc_kept_hash(const struct css_calc_kept *calc);
static uint32_t calc_kept_lookup(const struct css_calc_kept *calc, uint32_t hash);
static int calc_kept_rehash(uint32_t slot_count, int skip);
static uint64_t calc_kept_alive(uint64_t extra);
static unsigned int calc_kept_free(void);
static int calc_kept_advance(uint64_t protect);
static void calc_kept_pin(struct css_calc_holder *holder, uint32_t number);

/*
 * Keeps a calculation and gives the number of its entry; the holder holds the entry's chunk from then on.
 *
 * The same calculation gives the same number again while its chunk lives.  Gives 0 when the table is full, memory is lacking,
 * or the calculation is not one that can be kept, and the caller keeps its approximation then.
 */
uint32_t
css_calc_keep(
	const struct css_calc_kept *calc,
	struct css_calc_holder *holder)
{
	struct css_calc_kept made;
	const struct css_calc_kept *inner;
	uint64_t protect;
	uint32_t number;
	uint32_t hash;
	uint32_t place;
	uint32_t mask;
	int depth;
	int inner_depth;
	int index;
	int error;

	assert(calc != NULL);
	assert(holder != NULL);

	/* Refuses what no calculation is made of. */
	if (calc->count < 1 || calc->count > CSS_CALC_ARGUMENTS)
		return 0;
	if (calc->operation < CSS_CALC_KEPT_SUM || calc->operation > CSS_CALC_KEPT_HYPOT)
		return 0;
	if (calc->operation == CSS_CALC_KEPT_MIX && calc->count != 2)
		return 0;
	if ((calc->operation == CSS_CALC_KEPT_ROUND || calc->operation == CSS_CALC_KEPT_MOD ||
	    calc->operation == CSS_CALC_KEPT_REM) && calc->count != 2)
		return 0;
	if (calc->operation == CSS_CALC_KEPT_ROUND && (calc->round_strategy < 0 || calc->round_strategy > 3))
		return 0;
	if (calc->operation == CSS_CALC_KEPT_CLAMP && calc->count != 3)
		return 0;

	/* The entry is made zeroed and only the arguments that are used are filled, so that equal calculations are equal bytes. */
	memset(&made, 0, sizeof(made));
	made.operation = calc->operation;
	made.count = calc->count;
	made.nonnegative = calc->nonnegative != 0;
	if (calc->operation == CSS_CALC_KEPT_ROUND)
		made.round_strategy = calc->round_strategy;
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

	/* An argument may nest only an entry the table has now, so that an evaluation ends. */
	protect = 0;
	for (index = 0; index < made.count; index++) {
		if (made.nested[index] == 0)
			continue;
		inner = calc_kept_find(made.nested[index]);
		if (inner == NULL) {
			wb_static_mutex_unlock(&calc_kept_mutex);
			return 0;
		}

		/* A mix has its share in the length that refers to it, so no calculation nests one. */
		if (inner->operation == CSS_CALC_KEPT_MIX) {
			wb_static_mutex_unlock(&calc_kept_mutex);
			return 0;
		}
		protect |= (uint64_t)1 << ((made.nested[index] >> CALC_KEPT_CHUNK_SHIFT) & (CALC_KEPT_CHUNKS - 1U));
	}

	/* A calculation nests only so deep, so that an evaluation stays short however a transition is retargeted. */
	depth = 0;
	for (index = 0; index < made.count; index++) {
		if (made.nested[index] == 0)
			continue;
		inner_depth = calc_kept_depth(made.nested[index], CALC_KEPT_DEPTH);
		if (inner_depth > depth)
			depth = inner_depth;
	}
	if (depth >= CALC_KEPT_DEPTH) {
		wb_static_mutex_unlock(&calc_kept_mutex);
		return 0;
	}

	/* Finds the entry when the calculation was kept before. */
	if (calc_kept_slot_count != 0) {
		number = calc_kept_lookup(&made, calc_kept_hash(&made));
		if (number != 0) {
			calc_kept_pin(holder, number);
			wb_static_mutex_unlock(&calc_kept_mutex);
			return number;
		}
	}

	/* A chunk with room: the one in use, or another one (a full table keeps nothing more). */
	if (calc_kept_current < 0 || calc_kept_filled[calc_kept_current] >= CALC_KEPT_CHUNK_ENTRIES) {
		error = calc_kept_advance(protect);
		if (error != 0) {
			if (error == ENOSPC && !calc_kept_full_reported) {
				calc_kept_full_reported = 1;
				fprintf(stderr, "css: the table of kept calculations is full: min(), max() and clamp() with a percentage are approximated\n");
			}
			wb_static_mutex_unlock(&calc_kept_mutex);
			return 0;
		}
	}

	/* Makes room in the table of numbers: it is kept at most half full. */
	if (calc_kept_slot_count == 0 || (calc_kept_live + 1U) * 2U > calc_kept_slot_count) {
		error = calc_kept_rehash(calc_kept_slot_count == 0 ? CALC_KEPT_FIRST_SLOTS : calc_kept_slot_count * 2U, -1);
		if (error != 0) {
			wb_static_mutex_unlock(&calc_kept_mutex);
			return 0;
		}
	}

	/* Writes the entry; the chunks of all it nests, at every depth, live while its chunk does. */
	place = calc_kept_filled[calc_kept_current];
	calc_kept_chunks[calc_kept_current][place] = made;
	number = (calc_kept_tags[calc_kept_current] << CALC_KEPT_TAG_SHIFT) | ((uint32_t)calc_kept_current << CALC_KEPT_CHUNK_SHIFT) | place;
	for (index = 0; index < made.count; index++) {
		if (made.nested[index] == 0)
			continue;
		calc_kept_needs[calc_kept_current] |= calc_kept_reach(made.nested[index], CALC_KEPT_DEPTH);
	}

	/* Its place in the table of numbers. */
	mask = calc_kept_slot_count - 1U;
	hash = calc_kept_hash(&made) & mask;
	while (calc_kept_slots[hash] != 0)
		hash = (hash + 1U) & mask;
	calc_kept_slots[hash] = number;
	calc_kept_live++;

	/* Publishes the entry: a reader that sees the new count sees it complete. */
	portable_atomic_store(&calc_kept_filled[calc_kept_current], place + 1U, PORTABLE_RELEASE);
	holder->made++;
	calc_kept_pin(holder, number);

	wb_static_mutex_unlock(&calc_kept_mutex);

	/* Succeeded: the number of the entry just made. */
	return number;
}

/*
 * Makes a holder hold the chunk of an entry it was given by another (a copy of a length kept elsewhere).  An entry that is
 * none of the table's is passed over.
 */
void
css_calc_kept_hold(
	uint32_t entry,
	struct css_calc_holder *holder)
{
	int error;

	assert(holder != NULL);

	error = wb_static_mutex_lock(&calc_kept_mutex);
	if (error != 0)
		return;
	if (calc_kept_find(entry) != NULL)
		calc_kept_pin(holder, entry);
	wb_static_mutex_unlock(&calc_kept_mutex);
}

/* Lets go of the chunks a holder holds (an engine or a table of transitions that goes); the holder holds none after. */
void
css_calc_kept_release(
	struct css_calc_holder *holder)
{
	unsigned int chunk;
	int error;

	assert(holder != NULL);

	if (holder->pins != 0) {
		error = wb_static_mutex_lock(&calc_kept_mutex);
		if (error != 0)
			return;
		for (chunk = 0; chunk < CALC_KEPT_CHUNKS; chunk++) {
			if ((holder->pins & ((uint64_t)1 << chunk)) != 0 && calc_kept_pins[chunk] != 0)
				calc_kept_pins[chunk]--;
		}
		wb_static_mutex_unlock(&calc_kept_mutex);
	}
	holder->pins = 0;
	holder->made = 0;
}

/*
 * Tells whether a holder should be made again: the table has few free chunks, and the holder made many entries (what only
 * its old values hold goes when it does).
 */
int
css_calc_kept_crowded(
	const struct css_calc_holder *holder)
{
	unsigned int free_chunks;
	unsigned int made;
	int error;

	assert(holder != NULL);

	error = wb_static_mutex_lock(&calc_kept_mutex);
	if (error != 0)
		return 0;
	made = holder->made;
	free_chunks = made >= CALC_KEPT_RENEW_MADE ? calc_kept_free() : CALC_KEPT_CHUNKS;
	wb_static_mutex_unlock(&calc_kept_mutex);
	return made >= CALC_KEPT_RENEW_MADE && free_chunks < CALC_KEPT_RESERVE;
}

/*
 * Tells whether the table has few free chunks while the holder holds one: what
 * holds chunks of a nearly full table and is made again gives them back.
 */
int
css_calc_kept_short(
	const struct css_calc_holder *holder)
{
	unsigned int free_chunks;
	int error;

	assert(holder != NULL);

	/* A holder of no chunk has nothing to give back. */
	if (holder->pins == 0)
		return 0;

	/* The free chunks as they are now. */
	error = wb_static_mutex_lock(&calc_kept_mutex);
	if (error != 0)
		return 0;
	free_chunks = calc_kept_free();
	wb_static_mutex_unlock(&calc_kept_mutex);

	/* A table with room is not short. */
	if (free_chunks >= CALC_KEPT_RESERVE)
		return 0;

	/* Succeeded: the table is short and the holder holds some of it. */
	return 1;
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

/* Gives the chunks (bit n: chunk n) an entry and all it nests lie in, down to limit entries deep. */
static uint64_t
calc_kept_reach(
	uint32_t entry,
	int limit)
{
	const struct css_calc_kept *found;
	uint64_t chunks;
	int index;

	found = calc_kept_find(entry);
	if (found == NULL || limit <= 0)
		return 0;
	chunks = (uint64_t)1 << ((entry >> CALC_KEPT_CHUNK_SHIFT) & (CALC_KEPT_CHUNKS - 1U));
	for (index = 0; index < found->count; index++) {
		if (found->nested[index] != 0)
			chunks |= calc_kept_reach(found->nested[index], limit - 1);
	}

	/* The chunks. */
	return chunks;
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
	int freeze,
	struct css_calc_holder *holder)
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
		entry = css_calc_keep(&sum, holder);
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
	struct css_calc_holder *holder,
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
	if (!calc_kept_argument(a, &mix, 0, freeze, holder) || !calc_kept_argument(b, &mix, 1, freeze, holder))
		return 0;
	entry = css_calc_keep(&mix, holder);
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
	int freeze,
	struct css_calc_holder *holder)
{
	struct css_calc_kept sum;
	uint32_t entry;

	if (below->unit != CSS_UNIT_CALC && below->unit != CSS_UNIT_CALC_MIX && length->unit != CSS_UNIT_CALC && length->unit != CSS_UNIT_CALC_MIX)
		return 0;
	memset(&sum, 0, sizeof(sum));
	sum.operation = CSS_CALC_KEPT_SUM;
	sum.count = 2;
	if (!calc_kept_argument(below, &sum, 0, freeze, holder) || !calc_kept_argument(length, &sum, 1, freeze, holder))
		return 0;
	entry = css_calc_keep(&sum, holder);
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
 * Finds an entry from its number without the lock: only an entry of the chunk's tag now, that its count has published, is read.
 */
static const struct css_calc_kept *
calc_kept_find(
	uint32_t entry)
{
	uint32_t tag;
	uint32_t chunk;
	uint32_t place;

	/* A number of no tag is none. */
	tag = entry >> CALC_KEPT_TAG_SHIFT;
	if (tag == 0 || tag > CALC_KEPT_TAG_MAX)
		return NULL;
	chunk = (entry >> CALC_KEPT_CHUNK_SHIFT) & (CALC_KEPT_CHUNKS - 1U);
	place = entry & (CALC_KEPT_CHUNK_ENTRIES - 1U);

	/* An entry of a chunk taken again since, or past what the chunk has published, is not an entry (a value that was never kept). */
	if (portable_atomic_load(&calc_kept_tags[chunk], PORTABLE_ACQUIRE) != tag)
		return NULL;
	if (place >= portable_atomic_load(&calc_kept_filled[chunk], PORTABLE_ACQUIRE))
		return NULL;

	/* Succeeded: the entry. */
	return &calc_kept_chunks[chunk][place];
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

	/* Evaluates nonlinear operations according to the kept operation kind. */
	if (calc->operation == CSS_CALC_KEPT_ROUND) {
		least = (float)css_math_round(calc->round_strategy, values[0], values[1]);
	} else if (calc->operation == CSS_CALC_KEPT_MOD || calc->operation == CSS_CALC_KEPT_REM) {
		least = (float)css_math_modulo(calc->operation == CSS_CALC_KEPT_MOD, values[0], values[1]);
	} else if (calc->operation == CSS_CALC_KEPT_CLAMP) {
		least = values[1];
		if (least > values[2])
			least = values[2];
		if (least < values[0])
			least = values[0];
	} else if (calc->operation == CSS_CALC_KEPT_HYPOT) {
		least = fabsf(values[0]);
		for (index = 1; index < calc->count; index++)
			least = hypotf(least, values[index]);
	} else {
		least = values[0];
		for (index = 1; index < calc->count; index++) {
			if (calc->operation == CSS_CALC_KEPT_MIN && values[index] < least)
				least = values[index];
			if (calc->operation == CSS_CALC_KEPT_MAX && values[index] > least)
				least = values[index];
		}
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
	const struct css_calc_kept *found;
	uint32_t mask;

	/* Follows the probe until a slot of none ends it. */
	mask = calc_kept_slot_count - 1U;
	hash &= mask;
	while (calc_kept_slots[hash] != 0) {
		found = calc_kept_find(calc_kept_slots[hash]);
		if (found != NULL && memcmp(found, calc, sizeof(*calc)) == 0)
			return calc_kept_slots[hash];
		hash = (hash + 1U) & mask;
	}

	/* None of the entries is it. */
	return 0;
}

/*
 * Makes the table of numbers again with slot_count slots, of the entries the chunks in use hold (not those of chunk skip, or
 * of none for -1); the lock is held.  Reports 0, or ENOMEM, leaving the table as it was.
 */
static int
calc_kept_rehash(
	uint32_t slot_count,
	int skip)
{
	uint32_t *slots;
	uint32_t mask;
	uint32_t number;
	uint32_t hash;
	uint32_t chunk;
	uint32_t place;
	uint32_t filled;

	/* The new table of numbers. */
	slots = calloc(slot_count, sizeof(*slots));
	if (slots == NULL)
		return ENOMEM;

	/* Puts every entry of the chunks in use in it. */
	mask = slot_count - 1U;
	for (chunk = 0; chunk < CALC_KEPT_CHUNKS; chunk++) {
		if (calc_kept_tags[chunk] == 0 || (int)chunk == skip)
			continue;
		filled = calc_kept_filled[chunk];
		for (place = 0; place < filled; place++) {
			number = (calc_kept_tags[chunk] << CALC_KEPT_TAG_SHIFT) | (chunk << CALC_KEPT_CHUNK_SHIFT) | place;
			hash = calc_kept_hash(&calc_kept_chunks[chunk][place]) & mask;
			while (slots[hash] != 0)
				hash = (hash + 1U) & mask;
			slots[hash] = number;
		}
	}

	/* The new table replaces the old one. */
	free(calc_kept_slots);
	calc_kept_slots = slots;
	calc_kept_slot_count = slot_count;

	/* Succeeded: the table of numbers has room. */
	return 0;
}

/*
 * Gives the chunks that live (bit n: chunk n): the one in use and the one before it, those a holder holds, those of extra,
 * and those their entries nest; the lock is held.
 */
static uint64_t
calc_kept_alive(
	uint64_t extra)
{
	uint64_t alive;
	uint64_t held;
	uint32_t chunk;

	alive = extra;
	if (calc_kept_current >= 0)
		alive |= (uint64_t)1 << calc_kept_current;
	if (calc_kept_previous >= 0)
		alive |= (uint64_t)1 << calc_kept_previous;
	for (chunk = 0; chunk < CALC_KEPT_CHUNKS; chunk++) {
		if (calc_kept_pins[chunk] != 0)
			alive |= (uint64_t)1 << chunk;
	}

	/*
	 * What their entries nest lives too.  Their needs name it at every depth, so the needs of a chunk that lives only for
	 * this are not followed: they are of its other entries, which nothing may hold, and following them would keep every
	 * chunk of a table whose chunks each nest the one before.
	 */
	held = alive;
	for (chunk = 0; chunk < CALC_KEPT_CHUNKS; chunk++) {
		if ((held & ((uint64_t)1 << chunk)) != 0)
			alive |= calc_kept_needs[chunk];
	}

	/* The living chunks. */
	return alive;
}

/* Counts the chunks that new entries may go into: never used, or used and living no more; the lock is held. */
static unsigned int
calc_kept_free(void)
{
	uint64_t alive;
	unsigned int count;
	uint32_t chunk;

	alive = calc_kept_alive(0);
	count = 0;
	for (chunk = 0; chunk < CALC_KEPT_CHUNKS; chunk++) {
		if ((alive & ((uint64_t)1 << chunk)) == 0)
			count++;
	}

	/* How many are free. */
	return count;
}

/*
 * Takes another chunk for the new entries: one never used, or the next after the one in use that lives no more (its old
 * entries go, and its tag moves on); the chunks of protect are not taken.  The lock is held.  Reports 0, ENOSPC when every
 * chunk lives, or ENOMEM.
 */
static int
calc_kept_advance(
	uint64_t protect)
{
	struct css_calc_kept *memory;
	uint64_t alive;
	uint32_t chunk;
	uint32_t step;
	unsigned int tag;
	int error;

	/* The next chunk after the one in use that lives no more (the oldest are taken first). */
	alive = calc_kept_alive(protect);
	chunk = 0;
	for (step = 1; step <= CALC_KEPT_CHUNKS; step++) {
		chunk = ((uint32_t)(calc_kept_current + (int)step)) & (CALC_KEPT_CHUNKS - 1U);
		if ((alive & ((uint64_t)1 << chunk)) == 0)
			break;
	}
	if (step > CALC_KEPT_CHUNKS)
		return ENOSPC;

	/* Its memory is made the first time. */
	memory = calc_kept_chunks[chunk];
	if (memory == NULL) {
		memory = calloc(CALC_KEPT_CHUNK_ENTRIES, sizeof(*memory));
		if (memory == NULL)
			return ENOMEM;
		calc_kept_chunks[chunk] = memory;
	}

	/* Its old entries go: the table of numbers forgets them, and none is readable from then on. */
	if (calc_kept_tags[chunk] != 0) {
		error = calc_kept_rehash(calc_kept_slot_count, (int)chunk);
		if (error != 0)
			return error;
		calc_kept_live -= calc_kept_filled[chunk];
		portable_atomic_store(&calc_kept_tags[chunk], 0U, PORTABLE_RELEASE);
		portable_atomic_store(&calc_kept_filled[chunk], 0U, PORTABLE_RELEASE);
		calc_kept_needs[chunk] = 0;
	}

	/* The next tag (they go round from 1), and the chunk is the one in use. */
	tag = calc_kept_last_tags[chunk] >= CALC_KEPT_TAG_MAX ? 1U : calc_kept_last_tags[chunk] + 1U;
	calc_kept_last_tags[chunk] = tag;
	portable_atomic_store(&calc_kept_tags[chunk], tag, PORTABLE_RELEASE);
	calc_kept_previous = calc_kept_current;
	calc_kept_current = (int)chunk;

	/* Succeeded: the chunk has room. */
	return 0;
}

/* Makes a holder hold the chunk of a number; the lock is held. */
static void
calc_kept_pin(
	struct css_calc_holder *holder,
	uint32_t number)
{
	uint32_t chunk;
	uint64_t bit;

	chunk = (number >> CALC_KEPT_CHUNK_SHIFT) & (CALC_KEPT_CHUNKS - 1U);
	bit = (uint64_t)1 << chunk;
	if ((holder->pins & bit) != 0)
		return;
	holder->pins |= bit;
	calc_kept_pins[chunk]++;
}
