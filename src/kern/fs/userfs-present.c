/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Presence bitmap for userfs backing files.
 *
 * Each bit represents one USERFS_UNIT (64 KiB) block of the backing file.
 * Bitmap storage is split into 4096-byte chunks covering 2 GiB each so that
 * sparse files allocate memory only for ranges that are touched, up to 1 TiB.
 * Files marked fully present at open time are not capped at 1 TiB.
 */

#include <stddef.h>
#include <stdint.h>
#include <uapi/errno.h>
#include <uapi/userfs.h>

#include "kern/fs/userfs-present.h"

/* Geometry of one bitmap chunk and the maximum byte size tracked by chunks. */
#define USERFS_PRESENT_WORD_BITS	32U
#define USERFS_PRESENT_WORD_ALL		0xffffffffU
#define USERFS_PRESENT_CHUNK_UNITS	(USERFS_PRESENT_CHUNK_BYTES * 8U)
#define USERFS_PRESENT_MAX_BYTES	((uint64_t)USERFS_PRESENT_CHUNKS * (uint64_t)USERFS_PRESENT_CHUNK_UNITS * (uint64_t)USERFS_UNIT)

static uint64_t userfs_present_total_units(uint64_t size);
static unsigned userfs_present_popcount32(uint32_t word);

/*
 * Initializes a presence bitmap for a file of size bytes.
 *
 * Empty files and files opened with all nonzero immediately start with every
 * byte marked present.  Partial files larger than 1 TiB fail with EFBIG.
 */
int
userfs_present_init(
	struct userfs_present *present,
	uint64_t size,
	int all)
{
	unsigned index;

	/* Refuses a missing state pointer. */
	if (present == NULL)
		return EINVAL;

	/* Clears the header and all chunk slots so teardown is always safe. */
	present->size = 0U;
	present->units = 0U;
	present->all = 0U;
	for (index = 0U; index < USERFS_PRESENT_CHUNKS; index++)
		present->chunks[index] = NULL;

	/* Rejects partially populated files beyond the 1 TiB chunk table limit. */
	if (all == 0 && size > USERFS_PRESENT_MAX_BYTES)
		return EFBIG;

	/* Records the file size and marks empty or complete files fully present. */
	present->size = size;
	if (size == 0U || all != 0) {
		present->all = 1U;
		present->units = userfs_present_total_units(size);
	}

	/* Succeeded: the presence bitmap is initialized. */
	return 0;
}

/*
 * Finds the first unallocated chunk index at or after from needed by [offset, end).
 *
 * Returns USERFS_PRESENT_CHUNKS when every byte in range is already covered
 * or when all bytes of the file are present.
 */
unsigned
userfs_present_missing_chunk(
	const struct userfs_present *present,
	uint64_t offset,
	uint64_t end,
	unsigned from)
{
	uint64_t first_unit;
	uint64_t last_unit;
	unsigned first_chunk;
	unsigned last_chunk;
	unsigned index;

	/* Needs no chunks when the state is absent or already completely present. */
	if (present == NULL || present->all != 0U)
		return USERFS_PRESENT_CHUNKS;

	/* Stops immediately when the search start is past the chunk table. */
	if (from >= USERFS_PRESENT_CHUNKS)
		return USERFS_PRESENT_CHUNKS;

	/* Ignores ranges that begin at or past EOF. */
	if (offset >= present->size)
		return USERFS_PRESENT_CHUNKS;

	/* Clamps the exclusive end to the file size. */
	if (end > present->size)
		end = present->size;

	/* Ignores empty or reversed byte ranges. */
	if (end <= offset)
		return USERFS_PRESENT_CHUNKS;

	/* Converts the byte span into the inclusive range of chunk indices it touches. */
	first_unit = offset / USERFS_UNIT;
	last_unit = (end - 1U) / USERFS_UNIT;
	first_chunk = (unsigned)(first_unit / USERFS_PRESENT_CHUNK_UNITS);
	last_chunk = (unsigned)(last_unit / USERFS_PRESENT_CHUNK_UNITS);

	/* Bounds last_chunk defensively to the fixed chunk array. */
	if (last_chunk >= USERFS_PRESENT_CHUNKS)
		last_chunk = USERFS_PRESENT_CHUNKS - 1U;

	/* Starts scanning at the later of from and the range's first chunk. */
	index = first_chunk;
	if (from > index)
		index = from;

	/* Returns the first missing chunk slot covering the requested span. */
	for (; index <= last_chunk; index++) {
		if (present->chunks[index] == NULL)
			return index;
	}

	/* Succeeded: every chunk required by the range is already attached. */
	return USERFS_PRESENT_CHUNKS;
}

/*
 * Installs a caller-allocated zeroed chunk at index if the slot is still empty.
 *
 * Returns 0 when the chunk was accepted and 1 when it was refused so the
 * caller frees the unneeded allocation.
 */
int
userfs_present_give_chunk(
	struct userfs_present *present,
	unsigned index,
	uint32_t *zeroed)
{
	/* Refuses invalid arguments or out-of-range chunk indices. */
	if (present == NULL ||
	    zeroed == NULL ||
	    index >= USERFS_PRESENT_CHUNKS)
		return 1;

	/* Refuses new chunks once every byte of the file is already marked present. */
	if (present->all != 0U)
		return 1;

	/* Refuses the chunk when another caller already filled this slot. */
	if (present->chunks[index] != NULL)
		return 1;

	/* Installs the zeroed chunk so later marks can record units in this 2 GiB span. */
	present->chunks[index] = zeroed;

	/* Succeeded: ownership of the chunk transferred to the presence table. */
	return 0;
}

/*
 * Detaches and returns one installed chunk pointer for teardown cleanup.
 *
 * Returns NULL once no chunks remain attached.
 */
uint32_t *
userfs_present_take_chunk(
	struct userfs_present *present)
{
	unsigned index;
	uint32_t *chunk;

	/* Reports no chunk when no presence table was provided. */
	if (present == NULL)
		return NULL;

	/* Scans the chunk slots and detaches the first populated entry. */
	for (index = 0U; index < USERFS_PRESENT_CHUNKS; index++) {
		if (present->chunks[index] != NULL) {
			chunk = present->chunks[index];
			present->chunks[index] = NULL;

			return chunk;
		}
	}

	/* Succeeded: no chunks remain attached. */
	return NULL;
}

/*
 * Returns how many contiguous bytes starting at offset are ready for transfer.
 *
 * Bytes at or beyond the file size are treated as present so reads at EOF
 * proceed to the backing file immediately.
 */
size_t
userfs_present_ready(
	const struct userfs_present *present,
	uint64_t offset,
	size_t length)
{
	uint64_t remaining;
	uint64_t limit;
	uint64_t end_in_file;
	uint64_t first_unit;
	uint64_t last_unit;
	uint64_t unit;
	uint64_t available;
	unsigned chunk_index;
	unsigned in_chunk;
	unsigned word_index;
	unsigned bit_index;
	const uint32_t *chunk;

	/* Reports zero bytes for an empty transfer or missing state. */
	if (length == 0U || present == NULL)
		return 0U;

	/* Allows the entire transfer when every byte of the file is present. */
	if (present->all != 0U)
		return length;

	/* Treats bytes at or beyond EOF as ready. */
	if (offset >= present->size)
		return length;

	/* Bounds the unit scan to the portion of the transfer below EOF. */
	remaining = present->size - offset;
	if ((uint64_t)length <= remaining) {
		limit = (uint64_t)length;
	} else {
		limit = remaining;
	}

	/* Scans units in order until an absent unit or the end of the range is reached. */
	end_in_file = offset + limit;
	first_unit = offset / USERFS_UNIT;
	last_unit = (end_in_file - 1U) / USERFS_UNIT;
	unit = first_unit;
	while (unit <= last_unit) {
		/* An unallocated chunk means none of its units have been populated yet. */
		chunk_index = (unsigned)(unit / USERFS_PRESENT_CHUNK_UNITS);
		chunk = present->chunks[chunk_index];
		if (chunk == NULL)
			break;

		/* Skips a full 32-unit word in one step when aligned on a word boundary. */
		in_chunk = (unsigned)(unit % USERFS_PRESENT_CHUNK_UNITS);
		word_index = in_chunk / USERFS_PRESENT_WORD_BITS;
		bit_index = in_chunk % USERFS_PRESENT_WORD_BITS;
		if (bit_index == 0U && chunk[word_index] == USERFS_PRESENT_WORD_ALL) {
			unit += USERFS_PRESENT_WORD_BITS;
			continue;
		}

		/* Stops at the first unit whose presence bit is clear. */
		if ((chunk[word_index] & (1U << bit_index)) == 0U)
			break;

		/* Advances to the next unit within the requested transfer. */
		unit++;
	}

	/* Permits the full requested length when every unit below EOF is present. */
	if (unit > last_unit)
		return length;

	/* Reports zero when the very first unit covering offset is absent. */
	if (unit == first_unit)
		return 0U;

	/* Computes the contiguous byte span ending at the first absent unit boundary. */
	available = (unit * (uint64_t)USERFS_UNIT) - offset;

	/* Succeeded: reports the ready prefix of the requested transfer. */
	return (size_t)available;
}

/*
 * Finds the first contiguous run of absent units overlapping [offset, end).
 *
 * The returned range begins on a unit boundary, ends on a unit boundary or at
 * the file size, and has length at most maximum except that at least one absent
 * unit is always returned when any absent unit exists (even when maximum is
 * smaller than one unit).  Returns 1 if found, 0 if none.
 */
int
userfs_present_next_absent(
	const struct userfs_present *present,
	uint64_t offset,
	uint64_t end,
	uint64_t maximum,
	uint64_t *start,
	uint64_t *length)
{
	uint64_t first_unit;
	uint64_t last_unit;
	uint64_t unit;
	uint64_t run_start;
	uint64_t run_start_byte;
	uint64_t tail_bytes;
	uint64_t max_end_byte;
	uint64_t max_end_unit;
	uint64_t cap_last_unit;
	uint64_t next_chunk_unit;
	uint64_t run_end_byte;
	unsigned chunk_index;
	unsigned in_chunk;
	unsigned word_index;
	unsigned bit_index;
	const uint32_t *chunk;

	/* Reports nothing absent when state is missing or the file is already complete. */
	if (present == NULL || present->all != 0U)
		return 0;

	/* Reports nothing absent when the requested range starts at or beyond EOF. */
	if (offset >= present->size)
		return 0;

	/* Clamps the exclusive end to the file size. */
	if (end > present->size)
		end = present->size;

	/* Reports nothing absent for an empty or reversed byte range. */
	if (end <= offset)
		return 0;

	/* Finds the first unit overlapping [offset, end) whose presence bit is clear. */
	first_unit = offset / USERFS_UNIT;
	last_unit = (end - 1U) / USERFS_UNIT;
	unit = first_unit;
	while (unit <= last_unit) {
		/* An unallocated chunk guarantees unit is absent. */
		chunk_index = (unsigned)(unit / USERFS_PRESENT_CHUNK_UNITS);
		chunk = present->chunks[chunk_index];
		if (chunk == NULL)
			break;

		/* Skips a completely populated 32-unit word at once. */
		in_chunk = (unsigned)(unit % USERFS_PRESENT_CHUNK_UNITS);
		word_index = in_chunk / USERFS_PRESENT_WORD_BITS;
		bit_index = in_chunk % USERFS_PRESENT_WORD_BITS;
		if (bit_index == 0U && chunk[word_index] == USERFS_PRESENT_WORD_ALL) {
			unit += USERFS_PRESENT_WORD_BITS;
			continue;
		}

		/* Stops on the first absent unit. */
		if ((chunk[word_index] & (1U << bit_index)) == 0U)
			break;

		/* Advances to the next candidate unit. */
		unit++;
	}

	/* Reports nothing absent when every overlapping unit is already present. */
	if (unit > last_unit)
		return 0;

	/* Caps the run length at maximum while guaranteeing at least one absent unit. */
	run_start = unit;
	run_start_byte = run_start * (uint64_t)USERFS_UNIT;
	tail_bytes = present->size - run_start_byte;
	if (maximum >= tail_bytes) {
		cap_last_unit = last_unit;
	} else {
		/* Computes the last whole unit within maximum, keeping at least run_start. */
		max_end_byte = run_start_byte + maximum;
		max_end_unit = max_end_byte / USERFS_UNIT;
		if (max_end_unit <= run_start) {
			cap_last_unit = run_start;
		} else {
			cap_last_unit = max_end_unit - 1U;
		}

		/* Restricts the run end to both the requested span and the byte cap. */
		if (cap_last_unit > last_unit)
			cap_last_unit = last_unit;
	}

	/* Extends the run across consecutive absent units up to cap_last_unit. */
	while (unit <= cap_last_unit) {
		/* An unallocated chunk is entirely absent, so jump straight to its end. */
		chunk_index = (unsigned)(unit / USERFS_PRESENT_CHUNK_UNITS);
		chunk = present->chunks[chunk_index];
		if (chunk == NULL) {
			next_chunk_unit = ((uint64_t)chunk_index + 1U) * (uint64_t)USERFS_PRESENT_CHUNK_UNITS;
			if (next_chunk_unit > cap_last_unit + 1U) {
				unit = cap_last_unit + 1U;
			} else {
				unit = next_chunk_unit;
			}

			continue;
		}

		/* Skips a completely absent 32-unit word in one step. */
		in_chunk = (unsigned)(unit % USERFS_PRESENT_CHUNK_UNITS);
		word_index = in_chunk / USERFS_PRESENT_WORD_BITS;
		bit_index = in_chunk % USERFS_PRESENT_WORD_BITS;
		if (bit_index == 0U && chunk[word_index] == 0U) {
			unit += USERFS_PRESENT_WORD_BITS;
			if (unit > cap_last_unit + 1U)
				unit = cap_last_unit + 1U;

			continue;
		}

		/* Stops before the next already-present unit. */
		if ((chunk[word_index] & (1U << bit_index)) != 0U)
			break;

		/* Includes this absent unit in the run. */
		unit++;
	}

	/* Clamps the run end to EOF when the final unit is a partial tail unit. */
	run_end_byte = unit * (uint64_t)USERFS_UNIT;
	if (run_end_byte > present->size)
		run_end_byte = present->size;

	/* Publishes the aligned start offset when requested by the caller. */
	if (start != NULL)
		*start = run_start_byte;

	/* Publishes the byte length of the absent run when requested by the caller. */
	if (length != NULL)
		*length = run_end_byte - run_start_byte;

	/* Succeeded: located the first absent span overlapping the range. */
	return 1;
}

/*
 * Reports whether the unit containing offset is already present.
 *
 * Returns 1 when present (including at or beyond EOF) and 0 when absent.
 */
int
userfs_present_unit(
	const struct userfs_present *present,
	uint64_t offset)
{
	uint64_t unit;
	unsigned chunk_index;
	unsigned in_chunk;
	unsigned word_index;
	unsigned bit_index;
	const uint32_t *chunk;

	/* Reports absent when no presence table was provided. */
	if (present == NULL)
		return 0;

	/* Reports present when the file is complete or offset lies at or beyond EOF. */
	if (present->all != 0U || offset >= present->size)
		return 1;

	/* Looks up the chunk owning the unit containing offset. */
	unit = offset / USERFS_UNIT;
	chunk_index = (unsigned)(unit / USERFS_PRESENT_CHUNK_UNITS);
	chunk = present->chunks[chunk_index];
	if (chunk == NULL)
		return 0;

	/* Tests the unit's bit inside its chunk word. */
	in_chunk = (unsigned)(unit % USERFS_PRESENT_CHUNK_UNITS);
	word_index = in_chunk / USERFS_PRESENT_WORD_BITS;
	bit_index = in_chunk % USERFS_PRESENT_WORD_BITS;
	if ((chunk[word_index] & (1U << bit_index)) != 0U)
		return 1;

	/* Reports that the unit is not yet present. */
	return 0;
}

/*
 * Marks all units overlapping [start, end) as present.
 *
 * Assumes the caller has already installed every chunk covering [start, end).
 * Aligned 32-unit words fully inside the range are skipped when already full
 * or filled in one step when empty; partially set words and unaligned edges
 * fall back to per-unit bit updates so present->units counts only clear-to-set
 * transitions.  Once every unit of the file is present, present->all is raised
 * so future checks bypass the bitmap.
 */
void
userfs_present_mark(
	struct userfs_present *present,
	uint64_t start,
	uint64_t end)
{
	uint64_t first_unit;
	uint64_t last_unit;
	uint64_t unit;
	uint64_t next_chunk_unit;
	uint64_t total_units;
	unsigned chunk_index;
	unsigned in_chunk;
	unsigned word_index;
	unsigned bit_index;
	uint32_t bit_mask;
	uint32_t *chunk;

	/* Does nothing when state is absent or every byte is already present. */
	if (present == NULL || present->all != 0U)
		return;

	/* Ignores ranges starting at or past EOF. */
	if (start >= present->size)
		return;

	/* Clamps the exclusive end to the file size. */
	if (end > present->size)
		end = present->size;

	/* Ignores empty or reversed byte ranges. */
	if (end <= start)
		return;

	/* Sets each unit bit in [first_unit, last_unit], using 32-unit words where aligned. */
	first_unit = start / USERFS_UNIT;
	last_unit = (end - 1U) / USERFS_UNIT;
	unit = first_unit;
	while (unit <= last_unit) {
		/* Guards against a missing chunk pointer if called outside the precondition. */
		chunk_index = (unsigned)(unit / USERFS_PRESENT_CHUNK_UNITS);
		chunk = present->chunks[chunk_index];
		if (chunk == NULL) {
			next_chunk_unit = ((uint64_t)chunk_index + 1U) * (uint64_t)USERFS_PRESENT_CHUNK_UNITS;
			if (next_chunk_unit > last_unit + 1U) {
				unit = last_unit + 1U;
			} else {
				unit = next_chunk_unit;
			}

			continue;
		}

		/* Locates the unit's word and bit position within its chunk. */
		in_chunk = (unsigned)(unit % USERFS_PRESENT_CHUNK_UNITS);
		word_index = in_chunk / USERFS_PRESENT_WORD_BITS;
		bit_index = in_chunk % USERFS_PRESENT_WORD_BITS;

		/* Handles any full aligned 32-unit word in one step. */
		if (bit_index == 0U &&
		    last_unit - unit >= USERFS_PRESENT_WORD_BITS - 1U) {
			/* Skips words whose 32 units are already marked present. */
			if (chunk[word_index] == USERFS_PRESENT_WORD_ALL) {
				unit += USERFS_PRESENT_WORD_BITS;
				continue;
			}

			/* Fills any absent or partially set word and credits its clear bits. */
			present->units += USERFS_PRESENT_WORD_BITS -
					  userfs_present_popcount32(chunk[word_index]);
			chunk[word_index] = USERFS_PRESENT_WORD_ALL;
			unit += USERFS_PRESENT_WORD_BITS;
			continue;
		}

		/* Computes the single-unit mask for partially set words and unaligned edges. */
		bit_mask = 1U << bit_index;

		/* Advances present->units only when the bit transitions from absent to present. */
		if ((chunk[word_index] & bit_mask) == 0U) {
			chunk[word_index] |= bit_mask;
			present->units++;
		}

		/* Advances to the next unit within the range. */
		unit++;
	}

	/* Switches to the all-present fast path once every unit in the file has been marked. */
	total_units = userfs_present_total_units(present->size);
	if (present->units >= total_units)
		present->all = 1U;
}

/*
 * Marks the entire file as present without freeing attached chunks.
 */
void
userfs_present_all(
	struct userfs_present *present)
{
	/* Does nothing when no presence table was provided. */
	if (present == NULL)
		return;

	/* Records that every unit up to size is present so future lookups skip chunks. */
	present->all = 1U;
	present->units = userfs_present_total_units(present->size);
}

/* Computes the number of USERFS_UNIT blocks needed to cover size bytes without overflow. */
static uint64_t
userfs_present_total_units(
	uint64_t size)
{
	uint64_t units;

	/* An empty file occupies zero units. */
	if (size == 0U)
		return 0U;

	/* Divides (size - 1) before adding one so values near UINT64_MAX cannot overflow. */
	units = ((size - 1U) / USERFS_UNIT) + 1U;

	/* Succeeded: reports the total unit count for the file. */
	return units;
}

/* Counts the set bits in a 32-bit bitmap word without compiler extensions. */
static unsigned
userfs_present_popcount32(
	uint32_t word)
{
	/* Sums 2-bit, 4-bit, 8-bit and 32-bit lanes in parallel. */
	word = word - ((word >> 1U) & 0x55555555U);
	word = (word & 0x33333333U) + ((word >> 2U) & 0x33333333U);
	word = (word + (word >> 4U)) & 0x0f0f0f0fU;

	/* Multiplies the four byte counts into the top byte and shifts down. */
	return (unsigned)((word * 0x01010101U) >> 24U);
}
