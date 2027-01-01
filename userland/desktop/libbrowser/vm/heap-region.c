/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Where the cells of the heap of vm/cell.h that are not fixed are: the young
 * region, the chunks of the tenured cells and the large cells.
 *
 * The engine does not use this heap yet; its files are compiled and tested by
 * themselves (vm/cell.h).
 *
 * Nothing here collects, and nothing here knows a type: a cell is bytes with
 * a header, and a free place is one without a type.  A chunk is therefore
 * walked from its first cell to its end by the sizes alone, whatever is in
 * it.
 *
 * The free places are kept in lists by their size.  A cell is taken from the
 * first list whose every piece is large enough for it, from the front of a
 * piece, and the rest goes back to the list of its size.
 *
 * A collection that copies cannot stop half way for want of memory, so the
 * chunks it may need are there before it begins: the spare ones.  Each copy
 * takes those it lacks as it begins (heap_spare_fill), and one that gets too
 * few does not begin.  Their number follows from what is young: a copy opens
 * a chunk only when no piece is large enough, which every piece of
 * large_bytes is, so of each chunk it opened before the last one less than
 * large_bytes is left.  All it may tenure is what is in the nursery and in
 * the half in use then, and less when a marking has just told how much of
 * that is reached.
 *
 * Where the system has no more chunks a copy may still begin, for the cells
 * may stay young once more: it fills the other half first and tenures only
 * what does not fit.  By then less than large_bytes of the half is left, so
 * that all but large_bytes of it takes the place of chunks.
 *
 * Should a copy come to the end of its spare chunks all the same, it asks the
 * system for another before it ends the program (counts.spare_late): an error
 * in the reckoning costs nobody anything then while there is memory.
 *
 * Spare chunks are memory all the same: where there is no other, a cell is
 * made in one, or some go back to the system for a cell that is not made in a
 * chunk (vm/heap-space.c, vm/heap-fixed.c).
 */

#if VM_HEAP_NEW

#include "vm/heap-space.h"
#include "base/os-system.h"
#include "base/stats.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The power of two at which the lists of four sizes for each begin. */
#define REGION_POWER_FIRST	9U

/* No list has a piece that is surely large enough. */
#define REGION_LIST_NONE	HEAP_PIECE_LISTS

/* Forward declarations. */
static unsigned region_list_down(size_t bytes);
static unsigned region_list_up(size_t bytes);
static size_t region_list_least(unsigned list);
static unsigned region_lowest_bit(uint64_t bits);
static unsigned region_list_find(const struct heap_space *space, unsigned first);
static size_t region_round_up(size_t bytes, size_t unit);
static int region_config_check(struct heap_config *config);
static int region_map(struct heap_space *space, size_t bytes, void **memory);
static struct heap_chunk *region_chunk_new(struct heap_space *space);
static struct heap_chunk *region_chunk_spare(struct heap_space *space, size_t bytes);
static void region_chunk_open(struct heap_space *space, struct heap_chunk *chunk);
static void region_chunk_close(struct heap_space *space, struct heap_chunk *chunk);
static void region_chunk_release(struct heap_space *space, struct heap_chunk *chunk);
static void region_chunks_release(struct heap_space *space, struct heap_chunk *chunk);

/*
 * Tells whether this request for memory is the one that a test has fail.
 *
 * Every request of the heap to the C library or to the system asks it first,
 * so that each of them can be made to fail once; allocations counts them.
 * The one exception is vm_pin_grow, which has no caller that could go on.
 */
int
heap_fail_now(
	struct heap_space *space)
{
	/* The number of this request, from 1. */
	space->allocations++;
	if (space->modes.fail == space->allocations)
		return 1;

	/* It is not the one, or there is none. */
	return 0;
}

/*
 * Takes memory of the C library for the heap's own use, or for a large cell.
 *
 * Returns NULL without memory; the caller frees it with free.
 */
void *
heap_memory_take(
	struct heap_space *space,
	size_t bytes)
{
	void *memory;
	int fail;

	/* A request a test has fail does not reach the library. */
	fail = heap_fail_now(space);
	if (fail)
		return NULL;

	/* The library's answer, NULL included, is the caller's. */
	memory = malloc(bytes);
	return memory;
}

/*
 * Makes the young region, for the sizes in config.  There is no chunk yet.
 *
 * The sizes are rounded up to what the heap can use, and are left so.  The
 * nursery is closed: head.nursery_end is its beginning, and the caller opens
 * it.  Returns 0, EINVAL for sizes that do not fit one another, or ENOMEM;
 * heap_region_destroy may be called in any case.  The rest of space is all
 * zero before.
 */
int
heap_region_create(
	struct heap_space *space)
{
	struct heap_config *config;
	void *memory;
	size_t bytes;
	int error;

	/* Settles the sizes. */
	config = &space->config;
	error = region_config_check(config);
	if (error != 0)
		return error;

	/* Takes the region in one piece, so that one comparison tells a young cell. */
	bytes = config->nursery_bytes + 2U * config->graduate_bytes;
	error = region_map(space, bytes, &memory);
	if (error != 0)
		return error;

	/* Divides it, with nothing in any part. */
	space->young = memory;
	space->young_bytes = bytes;
	space->nursery_limit = space->young + config->nursery_bytes;
	space->graduate[0] = space->nursery_limit;
	space->graduate[1] = space->graduate[0] + config->graduate_bytes;
	space->graduate_used = 0;
	space->graduate_end = space->graduate[0];

	/* Lets the inline functions find it. */
	space->head.young_base = (uint64_t)(uintptr_t)space->young;
	space->head.young_size = (uint64_t)bytes;
	space->head.nursery_next = space->young;
	space->head.nursery_end = space->young;

	/* Succeeded: the region is empty. */
	return 0;
}

/*
 * Gives back the young region, every chunk and every large cell, of a heap
 * whose creation failed too, and of one that is all zero.  No cell in them is
 * looked at.
 */
void
heap_region_destroy(
	struct heap_space *space)
{
	/* The large cells, each by itself. */
	while (space->larges != NULL)
		heap_large_give(space, space->larges);

	/* The chunks, in use and spare, and with them the pieces in them. */
	region_chunks_release(space, space->chunks);
	region_chunks_release(space, space->spare);
	space->chunks = NULL;
	space->spare = NULL;
	space->spare_count = 0;
	space->tenure_used = 0;
	heap_pieces_reset(space);

	/* The young region; no address is in it from here on, and the next to have its addresses may be anybody. */
	if (space->modes.poison != 0U && space->young != NULL)
		heap_unpoison(space->young, space->young_bytes);

	/* The system has it. */
	wb_os_release(space->young, space->young_bytes);
	wb_stats_add(WB_STAT_JS_HEAP_MAPPED_BYTES, -(int64_t)space->young_bytes);
	space->young = NULL;
	space->young_bytes = 0;
	space->nursery_limit = NULL;
	space->graduate[0] = NULL;
	space->graduate[1] = NULL;
	space->graduate_end = NULL;
	space->head.young_base = 0;
	space->head.young_size = 0;
	space->head.nursery_next = NULL;
	space->head.nursery_end = NULL;
}

/*
 * Takes a place for a tenured cell of bytes bytes, a multiple of 8 below
 * large_bytes.
 *
 * The header has its size, which may be 8 bytes more than was asked for, and
 * the caller writes the type and the gc word; until it has, a walk takes the
 * place for a free one.  tenure_used counts it.  Returns NULL without memory,
 * but never with HEAP_TAKE_SPARE.
 */
void *
heap_tenure_take(
	struct heap_space *space,
	size_t bytes,
	unsigned flags)
{
	struct heap_chunk *chunk;
	struct heap_piece *piece;
	unsigned wanted;
	unsigned list;
	size_t rest;

	assert(bytes >= HEAP_CELL_MIN);
	assert(bytes % 8U == 0U);
	assert(bytes < space->config.large_bytes);

	/* Finds the smallest list that has a piece and only large enough ones. */
	wanted = region_list_up(bytes);
	list = region_list_find(space, wanted);

	/* Without one the cell begins a new chunk. */
	if (list == REGION_LIST_NONE) {
		if ((flags & HEAP_TAKE_SPARE) != 0U) {
			/* There is one, for the copy has made sure of it. */
			chunk = region_chunk_spare(space, bytes);
		} else {
			/* The spare chunks are left to the copies as long as the caller has another place to look for. */
			chunk = region_chunk_new(space);
			if (chunk == NULL)
				return NULL;
		}

		/* The whole of it is one piece, larger than any cell that is not large. */
		region_chunk_open(space, chunk);
		list = region_list_find(space, wanted);
		assert(list != REGION_LIST_NONE);
	}

	/* Takes the first piece off its list. */
	piece = space->pieces[list];
	space->pieces[list] = piece->next;
	if (piece->next == NULL)
		space->piece_bits[list / 64U] &= ~((uint64_t)1U << (list % 64U));

	/* The rest is a piece again; 8 bytes have no room for a header, and go with the cell. */
	rest = (size_t)piece->cell.size * 8U - bytes;
	if (rest >= HEAP_CELL_MIN) {
		heap_piece_give(space, (unsigned char *)piece + bytes, rest);
	} else {
		bytes += rest;
	}

	/* The place is the caller's from here on. */
	piece->cell.size = (uint32_t)(bytes / 8U);
	space->tenure_used += bytes;

	/* Succeeded: the place has its size. */
	return piece;
}

/*
 * Makes bytes bytes from first on, 16 or more, a free place among the tenured
 * cells.
 *
 * tenure_used is the caller's to correct.  A place of 16 bytes is not used
 * again until a sweep joins it with a neighbor.
 */
void
heap_piece_give(
	struct heap_space *space,
	unsigned char *first,
	size_t bytes)
{
	struct heap_piece *piece;
	size_t head;
	unsigned list;

	assert(bytes >= HEAP_CELL_MIN);
	assert(bytes % 8U == 0U);

	/* The place may begin within what is poisoned; the smallest has no room for more than the header. */
	if (space->modes.poison != 0U) {
		head = sizeof(*piece);
		if (head > bytes)
			head = bytes;

		/* The rest of it is nobody's to write. */
		heap_unpoison(first, head);
	}

	/* The header, by which a walk passes over the place. */
	piece = (struct heap_piece *)(void *)first;
	piece->cell.type = NULL;
	piece->cell.size = (uint32_t)(bytes / 8U);
	piece->cell.gc = 0;

	/* The smallest place has no room for the link of a list. */
	if (bytes < HEAP_PIECE_MIN)
		return;

	/* Puts it at the head of the list of its size. */
	list = region_list_down(bytes);
	piece->next = space->pieces[list];
	space->pieces[list] = piece;
	space->piece_bits[list / 64U] |= (uint64_t)1U << (list % 64U);
}

/*
 * Forgets every free piece, before a sweep gives them anew.
 */
void
heap_pieces_reset(
	struct heap_space *space)
{
	/* The pieces keep their headers, so that the chunks can still be walked. */
	memset(space->pieces, 0, sizeof(space->pieces));
	memset(space->piece_bits, 0, sizeof(space->piece_bits));
}

/*
 * Takes the spare chunks that a copy which begins now may need and lacks.
 *
 * The number follows from the bytes of the young cells: all of them, or those
 * a marking has just found reached (young_live), which is used once and then
 * forgotten.  Returns 0, or ENOMEM: then the copy must not begin, and what was
 * taken stays for the next try.  *stay says that a chunk was refused, and that
 * the other half and the chunks there are will do: the copy puts every cell in
 * the half, whatever its age, and tenures only those that do not fit.
 */
int
heap_spare_fill(
	struct heap_space *space,
	int *stay)
{
	struct heap_chunk *chunk;
	size_t young;
	size_t room;
	size_t most;

	/* What may be young and reached: the cells in the nursery and in the half in use. */
	*stay = 0;
	young = (size_t)(space->head.nursery_next - space->young);
	young += (size_t)(space->graduate_end - space->graduate[space->graduate_used]);

	/* A marking that no code of the program ran after knows it better. */
	if (space->young_counted) {
		assert(space->young_live <= young);
		young = space->young_live;
		space->young_counted = 0;
	}

	/* What the copy moves is compared with that. */
	space->copy_most = space->counts.copied_bytes + space->counts.promoted_bytes + young;

	/* The chunks for them, by what is surely used of each (see the top of the file). */
	room = space->config.chunk_bytes - sizeof(struct heap_chunk) - space->config.large_bytes;
	space->spare_wanted = (young + room - 1U) / room;

	/* One chunk after the other, until the copy cannot run out of them. */
	while (space->spare_count < space->spare_wanted) {
		chunk = region_chunk_new(space);
		if (chunk == NULL) {
			/* What surely has a place in the half and in the chunks there are: a cell that does not fit the half leaves less than large_bytes of it. */
			most = space->config.graduate_bytes - space->config.large_bytes + space->spare_count * room;
			if (most < space->config.graduate_bytes)
				most = space->config.graduate_bytes;

			/* There may be more. */
			if (young > most)
				return ENOMEM;

			/* The copy begins, and fills the half first. */
			*stay = 1;
			return 0;
		}

		/* The spare ones are linked by next alone. */
		chunk->next = space->spare;
		space->spare = chunk;
		space->spare_count++;
	}

	/* Succeeded: the copy may begin. */
	return 0;
}

/*
 * Gives one spare chunk back to the system, for memory that is needed more;
 * the next copy asks for one again.
 *
 * Returns 1, or 0 when there is none.
 */
int
heap_spare_give(
	struct heap_space *space)
{
	struct heap_chunk *chunk;

	/* The heap keeps none. */
	chunk = space->spare;
	if (chunk == NULL)
		return 0;

	/* It leaves the list, and no cell is in it. */
	space->spare = chunk->next;
	space->spare_count--;
	region_chunk_release(space, chunk);

	/* The system has it. */
	return 1;
}

/*
 * Takes the chunks without a cell out of use, right after a sweep.
 *
 * The sweep has set the live bytes of every chunk, and gave no piece of one
 * that has none.  Such chunks become spare ones as long as those are missing,
 * one stays in use for the next cells, and the others go back to the system.
 */
void
heap_chunks_trim(
	struct heap_space *space)
{
	struct heap_chunk *chunk;
	struct heap_chunk *next;
	int kept;

	/* Looks at each chunk; one that stays counts as full until a sweep has looked at it again. */
	kept = 0;
	for (chunk = space->chunks; chunk != NULL; chunk = next) {
		next = chunk->next;

		/* A chunk with a cell stays. */
		if (chunk->live != 0U) {
			chunk->live = chunk->bytes;
			continue;
		}

		/* An empty one leaves the list; it is free as a whole, whatever is written in it. */
		region_chunk_close(space, chunk);

		/* Finds it another use, or none. */
		if (space->spare_count < space->spare_wanted) {
			/* The next copy can begin without asking the system. */
			chunk->next = space->spare;
			space->spare = chunk;
			space->spare_count++;
		} else if (!kept) {
			/* The next cells would only ask for a chunk again. */
			region_chunk_open(space, chunk);
			kept = 1;
		} else {
			/* Nobody needs it. */
			region_chunk_release(space, chunk);
		}
	}
}

/*
 * Takes a large cell of bytes bytes, a multiple of 8, with all its marks set:
 * the caller fills it without telling of each slot.
 *
 * The header has the size and VM_GC_LARGE; the type is NULL until the caller
 * writes it.  large_used counts the record and the marks as well.  Returns
 * NULL without memory, or for a size no header can hold.
 */
void *
heap_large_take(
	struct heap_space *space,
	size_t bytes)
{
	struct heap_large *large;
	struct vm_cell *cell;
	size_t marks;
	size_t whole;

	assert(bytes >= HEAP_CELL_MIN);
	assert(bytes % 8U == 0U);

	/* Refuses a size the header cannot hold. */
	if (bytes / 8U > UINT32_MAX)
		return NULL;

	/* A mark for each part, the last one of which may be short. */
	marks = bytes / HEAP_CARD;
	if (bytes % HEAP_CARD != 0U)
		marks++;

	/* Refuses a size whose sum with the record and the marks would wrap. */
	if (bytes > SIZE_MAX - HEAP_LARGE_BEGIN - marks)
		return NULL;

	/* The record, the cell and the marks are one allocation. */
	whole = HEAP_LARGE_BEGIN + bytes + marks;
	large = heap_memory_take(space, whole);
	if (large == NULL)
		return NULL;

	/* The record; the marks follow the cell. */
	large->next = space->larges;
	large->previous = NULL;
	large->marks = (unsigned char *)large + HEAP_LARGE_BEGIN + bytes;
	large->mark_count = marks;
	large->bytes = whole;
	large->reserved = 0;
	memset(large->marks, 1, marks);

	/* The one that was the first follows it. */
	if (space->larges != NULL)
		space->larges->previous = large;

	/* The heap has it from here on. */
	space->larges = large;
	space->large_used += whole;

	/* The header, without a type yet. */
	cell = heap_large_cell(large);
	cell->type = NULL;
	cell->size = (uint32_t)(bytes / 8U);
	cell->gc = VM_GC_LARGE;

	/* Succeeded: the cell is the caller's to fill. */
	return cell;
}

/*
 * Frees a large cell, which nothing refers to any more.
 */
void
heap_large_give(
	struct heap_space *space,
	struct heap_large *large)
{
	/* The one after it follows the one before it. */
	if (large->next != NULL)
		large->next->previous = large->previous;

	/* And that one, or the list's head, leads past it. */
	if (large->previous != NULL) {
		large->previous->next = large->next;
	} else {
		space->larges = large->next;
	}

	/* The cell and the marks go with the record. */
	space->large_used -= large->bytes;
	free(large);
}

/*
 * Reports the record of a large cell.
 */
struct heap_large *
heap_large_of(
	struct vm_cell *cell)
{
	assert((cell->gc & VM_GC_LARGE) != 0U);
	assert((cell->gc & VM_GC_FIXED) == 0U);

	/* The record is right before the cell. */
	return (struct heap_large *)(void *)((unsigned char *)cell - HEAP_LARGE_BEGIN);
}

/* Reports the list a piece of bytes bytes, 24 or more, is on: the last one whose least size it has. */
static unsigned
region_list_down(
	size_t bytes)
{
	unsigned power;
	unsigned quarter;

	/* A list for each size. */
	if (bytes < HEAP_PIECE_EXACT * 8U)
		return (unsigned)(bytes / 8U);

	/* The last list has no upper end. */
	if (bytes >= HEAP_LARGE_MOST)
		return HEAP_PIECE_LISTS - 1U;

	/* The power of two at or below the size. */
	power = REGION_POWER_FIRST;
	while ((bytes >> (power + 1U)) != 0U)
		power++;

	/* Which quarter of the way to the next power it is in. */
	quarter = (unsigned)(bytes >> (power - 2U)) & 3U;
	return HEAP_PIECE_EXACT + (power - REGION_POWER_FIRST) * 4U + quarter;
}

/* Reports the first list on which every piece has at least bytes bytes, or REGION_LIST_NONE. */
static unsigned
region_list_up(
	size_t bytes)
{
	unsigned list;
	size_t least;

	/* The list the size itself would be on does when no smaller piece is on it; else the next one does. */
	list = region_list_down(bytes);
	least = region_list_least(list);
	if (least < bytes)
		return list + 1U;

	/* The size is the least of its list. */
	return list;
}

/* Reports the size of the smallest piece that a list may have. */
static size_t
region_list_least(
	unsigned list)
{
	unsigned power;
	unsigned quarter;

	/* A list for each size. */
	if (list < HEAP_PIECE_EXACT)
		return (size_t)list * 8U;

	/* A power of two and some quarters of it; the last list begins at a power. */
	power = REGION_POWER_FIRST + (list - HEAP_PIECE_EXACT) / 4U;
	quarter = (list - HEAP_PIECE_EXACT) % 4U;
	return (size_t)(4U + quarter) << (power - 2U);
}

/* Reports the place of the lowest bit that is set in bits, which is not 0. */
static unsigned
region_lowest_bit(
	uint64_t bits)
{
	unsigned place;
	unsigned step;

	/* Halves the part of the word the bit is in: while the lower half has none, passes over it. */
	place = 0;
	for (step = 32U; step != 0U; step /= 2U) {
		if ((bits & (((uint64_t)1U << step) - 1U)) == 0U) {
			bits >>= step;
			place += step;
		}
	}

	/* The bit is the lowest of what is left. */
	return place;
}

/* Reports the first list from first on that has a piece, or REGION_LIST_NONE. */
static unsigned
region_list_find(
	const struct heap_space *space,
	unsigned first)
{
	uint64_t bits;
	unsigned word;
	unsigned place;

	/* No list may have a piece that is large enough. */
	if (first >= HEAP_PIECE_LISTS)
		return REGION_LIST_NONE;

	/* The lists of first's word, without those before it, and then the word after it. */
	word = first / 64U;
	bits = space->piece_bits[word] & (~(uint64_t)0U << (first % 64U));
	if (bits == 0U && word == 0U) {
		word = 1U;
		bits = space->piece_bits[word];
	}

	/* Every list from first on is empty. */
	if (bits == 0U)
		return REGION_LIST_NONE;

	/* The bit's place is the list's number within its word. */
	place = region_lowest_bit(bits);
	return word * 64U + place;
}

/* Rounds bytes up to a multiple of unit; the caller has made sure that it does not wrap. */
static size_t
region_round_up(
	size_t bytes,
	size_t unit)
{
	size_t over;

	/* What the size is past the last multiple. */
	over = bytes % unit;
	if (over == 0U)
		return bytes;

	/* The next multiple. */
	return bytes + (unit - over);
}

/* Rounds the sizes of a heap up to what it can use: 0, or EINVAL for sizes that do not fit one another. */
static int
region_config_check(
	struct heap_config *config)
{
	unsigned list;
	size_t most;
	size_t page;

	/* Refuses sizes whose sums could wrap, or that have no meaning. */
	most = SIZE_MAX / 8U;
	if (config->nursery_bytes > most ||
	    config->graduate_bytes > most ||
	    config->chunk_bytes > most)
		return EINVAL;

	/* Refuses a size of large cells that no list of pieces begins at or after. */
	if (config->large_bytes < HEAP_PIECE_MIN || config->large_bytes > HEAP_LARGE_MOST)
		return EINVAL;

	/* The system gives whole pages. */
	page = wb_os_code_page_size();
	config->nursery_bytes = region_round_up(config->nursery_bytes, page);
	config->graduate_bytes = region_round_up(config->graduate_bytes, page);
	config->chunk_bytes = region_round_up(config->chunk_bytes, page);

	/* Every piece of large_bytes has to be found for every smaller cell, which it is when a list begins there. */
	config->large_bytes = region_round_up(config->large_bytes, 8U);
	list = region_list_up(config->large_bytes);
	config->large_bytes = region_list_least(list);

	/* A cell that is not large is small beside every part it may be in, so that no part is wasted for one cell. */
	if (config->large_bytes > config->nursery_bytes / 2U ||
	    config->large_bytes > config->graduate_bytes / 2U ||
	    config->large_bytes > config->chunk_bytes / 4U)
		return EINVAL;

	/* A free chunk is one piece, whose size its header must hold. */
	if ((uint64_t)config->chunk_bytes / 8U > (uint64_t)UINT32_MAX)
		return EINVAL;

	/* Succeeded: the parts can be made. */
	return 0;
}

/* Takes bytes bytes of whole pages from the system, ready to be written: 0, or ENOMEM. */
static int
region_map(
	struct heap_space *space,
	size_t bytes,
	void **memory)
{
	void *block;
	int fail;
	int error;

	/* Asks for the addresses. */
	*memory = NULL;
	fail = heap_fail_now(space);
	if (fail)
		return ENOMEM;

	/* The system may have none. */
	error = wb_os_reserve(bytes, &block);
	if (error != 0)
		return ENOMEM;

	/* Asks for the memory behind them, which is a request of its own. */
	fail = heap_fail_now(space);
	if (!fail)
		error = wb_os_commit(block, 0, bytes);

	/* The addresses go back when there is none. */
	if (fail || error != 0) {
		wb_os_release(block, bytes);
		return ENOMEM;
	}

	/* Succeeded: the caller has the block, and gives it back with wb_os_release. */
	*memory = block;
	wb_stats_add(WB_STAT_JS_HEAP_MAPPED_BYTES, (int64_t)bytes);
	return 0;
}

/* Takes a chunk from the system, which is on no list yet, or reports NULL. */
static struct heap_chunk *
region_chunk_new(
	struct heap_space *space)
{
	struct heap_chunk *chunk;
	void *memory;
	int error;

	/* A chunk is a block of its own, for the system takes back only whole ones. */
	error = region_map(space, space->config.chunk_bytes, &memory);
	if (error != 0)
		return NULL;

	/* Its record, with no list. */
	chunk = memory;
	memset(chunk, 0, sizeof(*chunk));
	chunk->bytes = space->config.chunk_bytes;

	/* Succeeded: the rest is not written yet. */
	return chunk;
}

/*
 * Takes a spare chunk for a copy, which needs it for a cell of bytes bytes.
 *
 * The heap is half copied, and that cannot be undone: where more chunks are
 * needed than were reckoned the system may have one, and without that the
 * program ends.
 */
static struct heap_chunk *
region_chunk_spare(
	struct heap_space *space,
	size_t bytes)
{
	struct heap_chunk *chunk;

	/* The first of them is a spare one no longer. */
	chunk = space->spare;
	if (chunk != NULL) {
		space->spare = chunk->next;
		space->spare_count--;
		return chunk;
	}

	/* The reckoning was wrong, which the count tells of. */
	space->counts.spare_late++;
	chunk = region_chunk_new(space);
	if (chunk == NULL) {
		fprintf(stderr,
			"browser: gc: a copy has no room for a cell of %lu bytes after %lu spare chunks\n",
			(unsigned long)bytes,
			(unsigned long)space->spare_wanted);
		abort();
	}

	/* Succeeded: the copy goes on. */
	return chunk;
}

/* Puts a chunk without cells in use: all of it is one free piece. */
static void
region_chunk_open(
	struct heap_space *space,
	struct heap_chunk *chunk)
{
	unsigned char *first;

	/* It leads the chunks in use. */
	chunk->previous = NULL;
	chunk->next = space->chunks;
	if (space->chunks != NULL)
		space->chunks->previous = chunk;

	/* It counts as full until a sweep has counted what is in it. */
	space->chunks = chunk;
	chunk->live = chunk->bytes;

	/* The place after the record is free. */
	first = (unsigned char *)heap_chunk_first(chunk);
	heap_piece_give(space, first, chunk->bytes - sizeof(*chunk));

	/* What cells there were in it is not read any more. */
	if (space->modes.poison != 0U)
		heap_poison(first + sizeof(struct heap_piece), chunk->bytes - sizeof(*chunk) - sizeof(struct heap_piece));
}

/* Takes a chunk off the list of those in use. */
static void
region_chunk_close(
	struct heap_space *space,
	struct heap_chunk *chunk)
{
	/* The one after it follows the one before it. */
	if (chunk->next != NULL)
		chunk->next->previous = chunk->previous;

	/* And that one, or the list's head, leads past it. */
	if (chunk->previous != NULL) {
		chunk->previous->next = chunk->next;
	} else {
		space->chunks = chunk->next;
	}

	/* It is on no list. */
	chunk->next = NULL;
	chunk->previous = NULL;
}

/* Gives a chunk that is on no list back to the system. */
static void
region_chunk_release(
	struct heap_space *space,
	struct heap_chunk *chunk)
{
	size_t bytes;

	/* The next to have its addresses may be anybody. */
	bytes = chunk->bytes;
	if (space->modes.poison != 0U)
		heap_unpoison(chunk, bytes);

	/* The system has it. */
	wb_os_release(chunk, bytes);
	wb_stats_add(WB_STAT_JS_HEAP_MAPPED_BYTES, -(int64_t)bytes);
}

/* Gives back a chunk and every one after it. */
static void
region_chunks_release(
	struct heap_space *space,
	struct heap_chunk *chunk)
{
	struct heap_chunk *next;

	/* The link is in the memory that goes. */
	while (chunk != NULL) {
		next = chunk->next;
		region_chunk_release(space, chunk);
		chunk = next;
	}
}

#endif
