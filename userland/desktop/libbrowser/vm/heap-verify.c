/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The modes of the heap of vm/cell.h that look for errors: the filling of
 * what is not in use, and the check of the whole heap around a collection.
 *
 * The engine does not use this heap yet; its files are compiled and tested by
 * themselves (vm/cell.h).
 *
 * A check compares the heap with what vm/cell.h and vm/heap-space.h say of
 * it.  First it walks every place there is by the headers alone, and notes at
 * which addresses a cell begins.  From then on an address is looked up there
 * before anything is read at it, so that a check of a broken heap ends with a
 * report and not in the midst of what is no cell.  It writes nothing in the
 * heap.
 *
 * Four things it cannot tell are taken as they are: that a record the heap
 * itself links (of a chunk, a large cell or a block) is there at all; what such
 * a record says of its size, unless that leaves no place for a cell; that a type
 * is there when its address may be one: outside the heap, a multiple of an
 * address's size, and not too low or too high; and what the visit of a type
 * reads in a cell to find its slots, such as how many there are and where a list
 * outside the cell is.
 *
 * It looks at the slots of all the cells that are not young, reached or not:
 * the dead ones among them are whole until a collection of the old cells
 * frees all of them together, and what was stored in one is told of like any
 * store.  Of the young cells it visits those that a root or a slot leads to.
 * The others may have addresses of cells that are gone: where no copy could
 * begin, a dead young cell is still there after the old ones were freed.
 *
 * Its memory is not the heap's: it asks the C library itself, so that a test
 * that has a request of the heap fail counts the same ones with a check and
 * without.  Without memory there is no check, which is reported and counted.
 */

#if VM_HEAP_NEW

#include "vm/heap-space.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * Under the address sanitizer what is poisoned ends the program when it is
 * read or written, and else the bytes alone tell of it.
 */
#if defined(__SANITIZE_ADDRESS__)
#define VERIFY_SANITIZED	1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define VERIFY_SANITIZED	1
#endif
#endif
#ifndef VERIFY_SANITIZED
#define VERIFY_SANITIZED	0
#endif
#if VERIFY_SANITIZED
#include <sanitizer/asan_interface.h>
#endif

/* Every byte of what is not in use. */
#define VERIFY_FILL		0xA5

/* The most reports one check writes, in the mode that goes on after them. */
#define VERIFY_REPORTS		20U

/* The cells one after the other begin at multiples of this. */
#define VERIFY_STEP		((size_t)8U)

/* A power of two whose lists are the first with more than one size each: that of HEAP_PIECE_EXACT * 8. */
#define VERIFY_POWER_FIRST	9U

/* No type is at an address below this, nor at one with more bits than those of a value that is a cell. */
#define VERIFY_TYPE_LEAST	((uintptr_t)4096U)
#define VERIFY_ADDRESS_BITS	48U

/* What kind of cells a place has. */
enum verify_kind {
	VERIFY_YOUNG,
	VERIFY_CHUNK,
	VERIFY_LARGE,
	VERIFY_BLOCK,
	VERIFY_FIXED_LARGE,
	/* A chunk that is kept for a copy, which has none. */
	VERIFY_SPARE
};

/* The notes of a check: a bit in each for every place where a cell may begin. */
enum verify_map {
	/* A cell begins there. */
	VERIFY_CELL,
	/* A young cell there was reached, or a free piece or a freed cell that waits is there that no list has shown yet. */
	VERIFY_NOTED,
	/* The remember set has the cell. */
	VERIFY_REMEMBERED,
	/* The list of the owned bodies, or that of those every copy visits, has the cell. */
	VERIFY_BODY,
	VERIFY_MAPS
};

/*
 * One stretch of addresses with cells in it: they may begin at every step-th
 * byte from first on, which the notes number from unit on.
 */
struct verify_place {
	uintptr_t first;
	uintptr_t end;
	size_t step;
	size_t unit;
	enum verify_kind kind;
};

/*
 * A check of a heap.
 */
struct verify {
	struct heap_space *space;
	const char *when;
	/* The old cells were collected right before, which leaves no slot with a stale object. */
	int marked;
	struct vm_visitor visitor;

	/* The stretches in the order of their addresses, and the notes. */
	struct verify_place *places;
	size_t place_count;
	uint64_t *maps[VERIFY_MAPS];

	/* The cells and the free pieces the headers told of, and the freed cells that wait. */
	size_t cells;
	size_t pieces;
	size_t waiting;
	/* The young cells, of which each has a place on the stack of those reached and not visited yet. */
	size_t young;
	struct vm_cell **stack;
	size_t stack_count;

	/* The cell whose slots are visited, or NULL for a root. */
	struct vm_cell *cell;
	/* The next copy comes to the cell for a young one in a slot, and the part of a large one that is visited has no mark. */
	int told;
	int unmarked;
	/* It is an owned body without an object. */
	int alone;
	/* The body it has when it is an object, or NULL. */
	const struct vm_cell *body;
	/* The slots with a cell are only counted, or are looked at too, and how many there were. */
	int counting;
	size_t slots;

	/* What was not so. */
	size_t faults;
};

/* Every record of a place begins with the links of its list, which verify_chain reads without asking whose they are. */
_Static_assert(offsetof(struct heap_chunk, next) == 0U && offsetof(struct heap_chunk, previous) == sizeof(void *), "the links begin a chunk");
_Static_assert(offsetof(struct heap_large, next) == 0U && offsetof(struct heap_large, previous) == sizeof(void *), "the links begin the record of a large cell");
_Static_assert(offsetof(struct heap_block, next) == 0U && offsetof(struct heap_block, previous) == sizeof(void *), "the links begin a block");
_Static_assert(offsetof(struct heap_fixed_large, next) == 0U && offsetof(struct heap_fixed_large, previous) == sizeof(void *), "the links begin the record of a big fixed cell");

/* Forward declarations. */
static int verify_begin(struct verify *check);
static int verify_region(struct verify *check);
static int verify_chain(struct verify *check, const void *first, size_t *count);
static void verify_place_add(struct verify *check, const void *first, size_t bytes, size_t step, enum verify_kind kind);
static int verify_place_order(const void *left, const void *right);
static int verify_headers(struct verify *check);
static int verify_stretch(struct verify *check, const struct verify_place *place, size_t *used);
static int verify_block(struct verify *check, struct heap_block *block, size_t *used);
static int verify_large(struct verify *check, struct heap_large *large);
static int verify_header(struct verify *check, enum verify_kind kind, struct vm_cell *cell);
static int verify_is_type(const struct verify *check, uintptr_t address);
static void verify_type(struct verify *check, enum verify_kind kind, struct vm_cell *cell);
static int verify_apart(struct verify *check);
static void verify_waiting(struct verify *check);
static void verify_blocks(struct verify *check);
static int verify_is_block(const struct verify *check, const struct heap_block *block, size_t bytes);
static void verify_pieces(struct verify *check);
static size_t verify_piece_least(unsigned list);
static void verify_counts(struct verify *check);
static void verify_remembered(struct verify *check);
static void verify_bodies(struct verify *check, const struct heap_list *list, unsigned flag);
static void verify_weaks(struct verify *check);
static void verify_slots(struct verify *check);
static void verify_place_cells(struct verify *check, const struct verify_place *place);
static void verify_listed(struct verify *check, struct vm_cell *cell, size_t unit);
static void verify_visit(struct verify *check, struct vm_cell *cell);
static void verify_visit_parts(struct verify *check, struct vm_cell *cell);
static void verify_visit_native(struct verify *check, struct vm_native *native);
static void verify_shared_object(struct verify *check, struct vm_native *native);
static void verify_ephemerons(struct verify *check, struct vm_cell *cell);
static int verify_span(const struct vm_cell *cell, const struct vm_weak_span *span);
static void verify_stale(struct verify *check, struct vm_cell *cell);
static void verify_body_of(struct verify *check, struct vm_cell *cell);
static struct vm_cell *verify_object_of(struct verify *check, struct vm_native *native);
static void verify_given(struct vm_visitor *visitor, const vm_value *slot, const void *fixed);
static void verify_value(struct verify *check, const vm_value *slot);
static void verify_young(struct verify *check, const vm_value *slot, struct vm_cell *cell, size_t unit);
static void verify_fixed(struct verify *check, const void *fixed);
static struct vm_cell *verify_cell_at(const struct verify *check, vm_value value, size_t *unit);
static int verify_noted_at(const struct verify *check, enum verify_map map, uintptr_t address, size_t *unit);
static const struct verify_place *verify_find(const struct verify *check, uintptr_t address);
static int verify_has(const struct verify *check, enum verify_map map, size_t unit);
static void verify_set(struct verify *check, enum verify_map map, size_t unit);
static void verify_clear(struct verify *check, enum verify_map map, size_t unit);
static void verify_fault(struct verify *check, const char *rule, const struct vm_cell *cell, const void *slot, uint64_t value);
static void verify_end(struct verify *check);

/*
 * Fills memory that is not in use from here on, and has the address sanitizer
 * end a program that touches it, until heap_unpoison.
 */
void
heap_poison(
	void *memory,
	size_t bytes)
{
	/* Some of it may be poisoned already. */
	heap_unpoison(memory, bytes);
	memset(memory, VERIFY_FILL, bytes);

	/* The bytes are what an ordinary program finds there. */
#if VERIFY_SANITIZED
	ASAN_POISON_MEMORY_REGION(memory, bytes);
#endif
}

/*
 * Lets memory be used that heap_poison was called for, and that has the same
 * bytes until something is written there; other memory stays as it is.
 */
void
heap_unpoison(
	void *memory,
	size_t bytes)
{
	/* Nothing keeps an ordinary program from it. */
#if VERIFY_SANITIZED
	ASAN_UNPOISON_MEMORY_REGION(memory, bytes);
#else
	(void)memory;
	(void)bytes;
#endif
}

/*
 * Checks the whole heap, while nothing is collected: when says when, for the
 * reports, and marked whether a collection of the old cells has just ended.
 *
 * What is not so is reported in a line that names the rule, the cell and the
 * slot, and counted; with modes.verify 1 the first ends the program.  A check
 * for which there is no memory is reported and counted as none.
 */
void
heap_verify(
	struct heap_space *space,
	const char *when,
	int marked)
{
	struct vm_visitor *before;
	struct verify check;
	int error;

	/* Nothing was found yet. */
	memset(&check, 0, sizeof(check));
	check.space = space;
	check.when = when;
	check.marked = marked;
	check.visitor.heap = (struct vm_heap *)(void *)space;
	check.visitor.phase = HEAP_PHASE_CHECK;
	check.visitor.check = verify_given;
	check.visitor.context = &check;

	/* A walk that runs has its own again after this one. */
	before = space->visitor;
	space->visitor = &check.visitor;

	/* Where the cells may be; what is wrong with the region itself leaves nothing to walk. */
	error = verify_region(&check);
	if (error == 0)
		error = verify_begin(&check);

	/* Where they are; a header that does not lead to the next one hides what follows. */
	if (error == 0)
		error = verify_headers(&check);

	/* An address that is in two of the places could be looked up in one of them alone. */
	if (error == 0)
		error = verify_apart(&check);

	/* The lists and the counts, and then the slots. */
	if (error == 0) {
		verify_waiting(&check);
		verify_blocks(&check);
		verify_pieces(&check);
		verify_counts(&check);
		verify_remembered(&check);
		verify_bodies(&check, &space->owned, VM_NATIVE_OWNED);
		verify_bodies(&check, &space->always, VM_NATIVE_ALWAYS);
		verify_weaks(&check);
		verify_slots(&check);
	}

	/* The visits of this walk are done. */
	space->visitor = before;

	/* Nobody is to take a heap that was not looked at for a whole one. */
	if (error == ENOMEM) {
		space->counts.unchecked++;
		fprintf(stderr, "browser: gc: %s: the heap is not checked, for want of memory\n", when);
	}

	/* The notes go. */
	verify_end(&check);
}

/* Checks what says where the young cells are, and that no collection has left anything of its own: 0, or EINVAL when the region cannot be walked. */
static int
verify_region(
	struct verify *check)
{
	const struct heap_space *space;
	const unsigned char *half;

	/* What a copy uses alone. */
	space = check->space;
	if (space->to_next != NULL || space->promoted != NULL || space->remembered_before.count != 0U)
		verify_fault(check, "a copy has not ended", NULL, NULL, 0);

	/* What a marking does. */
	if (space->stack.count != 0U || space->stack_overflowed)
		verify_fault(check, "a marking has not ended", NULL, NULL, 0);

	/* What both do for the ephemerons. */
	if (space->weak_tables != NULL || space->index != NULL)
		verify_fault(check, "ephemerons are left that were not settled", NULL, NULL, 0);

	/* The next cell is made within the nursery, and no further than where that is open. */
	half = space->graduate[space->graduate_used];
	if (space->head.nursery_next < space->young ||
	    space->head.nursery_next > space->nursery_limit ||
	    space->graduate_end < half ||
	    space->graduate_end > half + space->config.graduate_bytes) {
		verify_fault(check, "the young cells end outside their region", NULL, NULL, (uint64_t)(uintptr_t)space->head.nursery_next);
		return EINVAL;
	}

	/* An allocation looks at nothing else. */
	if (space->head.nursery_end < space->young || space->head.nursery_end > space->nursery_limit)
		verify_fault(check, "the nursery is open past its end", NULL, NULL, (uint64_t)(uintptr_t)space->head.nursery_end);

	/* Nor where it was closed for the threads that must not make a cell. */
	if (space->closed != 0U && space->head.nursery_end > space->head.nursery_next)
		verify_fault(check, "the nursery is open though it was closed", NULL, NULL, space->closed);

	/* Succeeded: the young cells can be walked. */
	return 0;
}

/* Lists the stretches of the cells and makes the notes, all empty: 0, EINVAL when the places cannot be told, or ENOMEM. */
static int
verify_begin(
	struct verify *check)
{
	const struct heap_space *space;
	const struct heap_chunk *chunk;
	const struct heap_fixed_large *fixed_large;
	struct heap_large *large;
	const struct heap_block *block;
	const unsigned char *half;
	uint64_t *memory;
	size_t bytes;
	size_t count;
	size_t words;
	size_t index;
	int error;

	/* The two for the young cells, and one for each chunk. */
	space = check->space;
	count = 2U;
	error = verify_chain(check, space->chunks, &count);
	if (error != 0)
		return error;

	/* One for each large cell. */
	error = verify_chain(check, space->larges, &count);
	if (error != 0)
		return error;

	/* One for each block of fixed cells. */
	error = verify_chain(check, space->blocks, &count);
	if (error != 0)
		return error;

	/* One for each fixed cell by itself. */
	error = verify_chain(check, space->fixed_larges, &count);
	if (error != 0)
		return error;

	/* And one for each chunk that is kept for a copy: those have no link back, and are no more than their count. */
	chunk = space->spare;
	for (index = 0; index < space->spare_count && chunk != NULL; index++) {
		count++;
		chunk = chunk->next;
	}

	/* Their list. */
	check->places = calloc(count, sizeof(*check->places));
	if (check->places == NULL)
		return ENOMEM;

	/* The nursery and the half in use, as far as there are cells in them. */
	half = space->graduate[space->graduate_used];
	verify_place_add(check, space->young, (size_t)(space->head.nursery_next - space->young), VERIFY_STEP, VERIFY_YOUNG);
	verify_place_add(check, half, (size_t)(space->graduate_end - half), VERIFY_STEP, VERIFY_YOUNG);

	/* The chunks after their records. */
	for (chunk = space->chunks; chunk != NULL; chunk = chunk->next)
		verify_place_add(check, chunk + 1, chunk->bytes - sizeof(*chunk), VERIFY_STEP, VERIFY_CHUNK);

	/* The large cells, each a stretch with one place, up to the end its record says: that of the header is still to be looked at. */
	for (large = space->larges; large != NULL; large = large->next) {
		bytes = large->bytes - HEAP_LARGE_BEGIN;
		verify_place_add(check, heap_large_cell(large), bytes, bytes, VERIFY_LARGE);
	}

	/* The blocks of the fixed cells, after their records too. */
	for (block = space->blocks; block != NULL; block = block->next)
		verify_place_add(check, (const unsigned char *)block + block->first, (size_t)block->count * block->cell_bytes, block->cell_bytes, VERIFY_BLOCK);

	/* Those that are by themselves. */
	for (fixed_large = space->fixed_larges; fixed_large != NULL; fixed_large = fixed_large->next) {
		bytes = fixed_large->bytes - HEAP_FIXED_LARGE_BEGIN;
		verify_place_add(check, (const unsigned char *)fixed_large + HEAP_FIXED_LARGE_BEGIN, bytes, bytes, VERIFY_FIXED_LARGE);
	}

	/* The chunks a copy may take, as many as are counted: whether that is all of them is asked with the counts. */
	chunk = space->spare;
	for (index = 0; index < space->spare_count && chunk != NULL; index++) {
		verify_place_add(check, chunk + 1, chunk->bytes - sizeof(*chunk), VERIFY_STEP, VERIFY_SPARE);
		chunk = chunk->next;
	}

	/* An address is looked for among them by halves. */
	qsort(check->places, check->place_count, sizeof(*check->places), verify_place_order);

	/* The places are numbered in that order; a record with a size of nothing has none to number. */
	count = 0;
	for (index = 0; index < check->place_count; index++) {
		if (check->places[index].step == 0 || check->places[index].end < check->places[index].first) {
			verify_fault(check, "a record has no place for a cell", NULL, (const void *)check->places[index].first, check->places[index].step);
			return EINVAL;
		}

		/* As many as there are steps in it. */
		check->places[index].unit = count;
		count += (size_t)(check->places[index].end - check->places[index].first) / check->places[index].step;
	}

	/* The notes are one allocation, with a word more than there may be cells for. */
	words = count / 64U + 1U;
	memory = calloc(words, VERIFY_MAPS * sizeof(*memory));
	if (memory == NULL)
		return ENOMEM;

	/* Each has a part of it. */
	for (index = 0; index < VERIFY_MAPS; index++)
		check->maps[index] = memory + index * words;

	/* Succeeded: nothing is noted. */
	return 0;
}

/*
 * Adds to count the records of a list of places, each of which begins with its
 * links: 0, or EINVAL when one does not lead back to the one before it.
 *
 * A list that comes to a record again ends here too, for that one leads back to
 * where it was first come to from.
 */
static int
verify_chain(
	struct verify *check,
	const void *first,
	size_t *count)
{
	const void *links[2];
	const void *record;
	const void *before;

	/* The first has none before it. */
	before = NULL;
	record = first;
	while (record != NULL) {
		memcpy(links, record, sizeof(links));
		if (links[1] != before) {
			verify_fault(check, "a list of places does not lead back", NULL, record, (uint64_t)(uintptr_t)links[1]);
			return EINVAL;
		}

		/* The next one. */
		(*count)++;
		before = record;
		record = links[0];
	}

	/* Succeeded: the list ends, and has as many. */
	return 0;
}

/* Adds a stretch of bytes bytes to the list, for which there is room. */
static void
verify_place_add(
	struct verify *check,
	const void *first,
	size_t bytes,
	size_t step,
	enum verify_kind kind)
{
	struct verify_place *place;

	/* The next one of the list. */
	place = &check->places[check->place_count];
	place->first = (uintptr_t)first;
	place->end = (uintptr_t)first + bytes;
	place->step = step;
	place->kind = kind;
	check->place_count++;
}

/* Compares two stretches by their addresses, for qsort. */
static int
verify_place_order(
	const void *left,
	const void *right)
{
	const struct verify_place *first;
	const struct verify_place *second;

	/* The lower one comes first. */
	first = left;
	second = right;
	if (first->first < second->first)
		return -1;

	/* And the higher one last. */
	if (first->first > second->first)
		return 1;

	/* The same one, which the C library may compare with itself, or two at one address, which verify_apart tells of. */
	return 0;
}

/*
 * Walks every place by the headers alone, notes where a cell begins, and
 * compares the bytes in use with the heap's own count.
 *
 * Returns 0, EINVAL when a header hides what follows it, or ENOMEM.
 */
static int
verify_headers(
	struct verify *check)
{
	struct heap_space *space;
	struct heap_fixed_large *fixed_large;
	struct heap_large *large;
	struct heap_block *block;
	struct vm_cell *cell;
	const struct verify_place *place;
	size_t young;
	size_t tenured;
	size_t fixed;
	size_t bytes;
	size_t index;
	int error;

	/* The young and the tenured cells, one after the other. */
	space = check->space;
	young = 0;
	tenured = 0;
	for (index = 0; index < check->place_count; index++) {
		error = 0;
		place = &check->places[index];
		if (place->kind == VERIFY_YOUNG) {
			error = verify_stretch(check, place, &young);
		} else if (place->kind == VERIFY_CHUNK) {
			error = verify_stretch(check, place, &tenured);
		}

		/* Where the next cell begins is not known. */
		if (error != 0)
			return error;
	}

	/* The free places among the tenured ones are no part of the count. */
	if (tenured != space->tenure_used)
		verify_fault(check, "the bytes of the tenured cells are counted wrong", NULL, NULL, space->tenure_used);

	/* The large cells, with their records and marks. */
	bytes = 0;
	for (large = space->larges; large != NULL; large = large->next) {
		error = verify_large(check, large);
		if (error != 0)
			return error;

		/* The record says how much it takes. */
		bytes += large->bytes;
	}

	/* The count of the bytes says when to collect. */
	if (bytes != space->large_used)
		verify_fault(check, "the bytes of the large cells are counted wrong", NULL, NULL, space->large_used);

	/* The fixed cells in blocks. */
	fixed = 0;
	for (block = space->blocks; block != NULL; block = block->next) {
		error = verify_block(check, block, &fixed);
		if (error != 0)
			return error;
	}

	/* Those that are by themselves, but for the ones that were freed and wait. */
	for (fixed_large = space->fixed_larges; fixed_large != NULL; fixed_large = fixed_large->next) {
		cell = (struct vm_cell *)(void *)((unsigned char *)fixed_large + HEAP_FIXED_LARGE_BEGIN);
		place = verify_find(check, (uintptr_t)cell);
		if (cell->type == NULL) {
			check->waiting++;
			verify_set(check, VERIFY_NOTED, place->unit);
			continue;
		}

		/* The cell is where its record says. */
		verify_set(check, VERIFY_CELL, place->unit);
		error = verify_header(check, VERIFY_FIXED_LARGE, cell);
		if (error != 0)
			return error;

		/* So is its size. */
		if (fixed_large->bytes != HEAP_FIXED_LARGE_BEGIN + (size_t)cell->size * 8U)
			verify_fault(check, "a fixed cell has not the size of its place", cell, NULL, cell->size);

		/* The record says how much it takes. */
		fixed += fixed_large->bytes;
	}

	/* A freed one is counted no longer. */
	if (fixed != space->fixed_used)
		verify_fault(check, "the bytes of the fixed cells are counted wrong", NULL, NULL, space->fixed_used);

	/* Every freed cell that waits is one of the list, which is looked at later. */
	if (check->waiting != space->quarantine.count)
		verify_fault(check, "a freed cell waits and is not listed", NULL, NULL, space->quarantine.count);

	/* A young cell is on the stack once at most. */
	check->stack = calloc(check->young + 1U, sizeof(struct vm_cell *));
	if (check->stack == NULL)
		return ENOMEM;

	/* Succeeded: whether a cell begins at an address can be told. */
	return 0;
}

/* Walks a stretch of cells and free places, and adds the bytes of the cells to used: 0, or EINVAL when a header does not lead to the next or has no type. */
static int
verify_stretch(
	struct verify *check,
	const struct verify_place *place,
	size_t *used)
{
	struct vm_cell *cell;
	uintptr_t at;
	size_t bytes;
	size_t unit;
	int error;

	/* Each says where the next one begins. */
	at = place->first;
	while (at < place->end) {
		cell = (struct vm_cell *)at;
		bytes = (size_t)cell->size * 8U;
		if (bytes < HEAP_CELL_MIN || bytes > (size_t)(place->end - at)) {
			verify_fault(check, "a header does not lead to the next cell", NULL, cell, bytes);
			return EINVAL;
		}

		/* A free place among the tenured cells; the young ones have none. */
		unit = place->unit + (size_t)(at - place->first) / VERIFY_STEP;
		at += bytes;
		if (cell->type == NULL) {
			if (place->kind == VERIFY_YOUNG || cell->gc != 0U)
				verify_fault(check, "a cell has no type", NULL, cell, cell->gc);

			/* The smallest has no room for a link. */
			if (bytes < HEAP_PIECE_MIN)
				continue;

			/* Any other is on a list, which is still to be seen. */
			check->pieces++;
			verify_set(check, VERIFY_NOTED, unit);
			continue;
		}

		/* A cell. */
		*used += bytes;
		verify_set(check, VERIFY_CELL, unit);
		error = verify_header(check, place->kind, cell);
		if (error != 0)
			return error;
	}

	/* Succeeded: the last one ends where the stretch does. */
	return 0;
}

/* Looks at the places of a block of fixed cells, and adds the bytes of the cells to used: 0, or EINVAL when a cell has no type. */
static int
verify_block(
	struct verify *check,
	struct heap_block *block,
	size_t *used)
{
	const struct verify_place *place;
	struct vm_cell *cell;
	uint32_t index;
	uint32_t taken;
	uint32_t open;
	uint32_t next;
	int error;

	/* A place has a cell, or one that was freed and waits, or is free. */
	place = verify_find(check, (uintptr_t)block + block->first);
	taken = 0;
	for (index = 0; index < block->count; index++) {
		cell = (struct vm_cell *)(place->first + (size_t)index * place->step);
		if (cell->type == NULL && cell->gc == 0U)
			continue;

		/* The block counts both of the others. */
		taken++;
		if (cell->type == NULL) {
			check->waiting++;
			verify_set(check, VERIFY_NOTED, place->unit + index);
			continue;
		}

		/* A cell. */
		*used += place->step;
		verify_set(check, VERIFY_CELL, place->unit + index);
		error = verify_header(check, VERIFY_BLOCK, cell);
		if (error != 0)
			return error;

		/* Its size is that of its place. */
		if ((size_t)cell->size * 8U != place->step)
			verify_fault(check, "a fixed cell has not the size of its place", cell, NULL, cell->size);
	}

	/* The walks over the fixed cells end when they have seen as many as the block says. */
	if (taken != block->used)
		verify_fault(check, "a block counts its cells wrong", NULL, block, block->used);

	/* The next cells are made in the free places alone, each of which leads to another. */
	open = 0;
	next = block->free_head;
	while (next != 0U && next <= block->count && open <= block->count) {
		cell = (struct vm_cell *)(place->first + (size_t)(next - 1U) * place->step);
		if (cell->type != NULL || cell->gc != 0U)
			break;

		/* It is free. */
		open++;
		next = cell->size;
	}

	/* The last one leads to none, and all of them were seen. */
	if (next != 0U || open != block->count - taken)
		verify_fault(check, "the free places of a block are not all linked", NULL, block, open);

	/* Succeeded: every cell of it can be looked at. */
	return 0;
}

/* Looks at a large cell and its record: 0, or EINVAL when it has no type. */
static int
verify_large(
	struct verify *check,
	struct heap_large *large)
{
	const struct verify_place *place;
	struct vm_cell *cell;
	size_t bytes;
	int error;

	/* It is one after its maker wrote the type. */
	cell = heap_large_cell(large);
	if (cell->type == NULL) {
		verify_fault(check, "a cell has no type", NULL, cell, cell->gc);
		return 0;
	}

	/* The stretch has this one alone. */
	place = verify_find(check, (uintptr_t)cell);
	verify_set(check, VERIFY_CELL, place->unit);
	error = verify_header(check, VERIFY_LARGE, cell);
	if (error != 0)
		return error;

	/* The marks follow the cell, one for each part. */
	bytes = (size_t)cell->size * 8U;
	if (large->marks != (unsigned char *)cell + bytes ||
	    large->mark_count != (bytes + HEAP_CARD - 1U) / HEAP_CARD ||
	    large->bytes != HEAP_LARGE_BEGIN + bytes + large->mark_count)
		verify_fault(check, "the record of a large cell does not go with its size", cell, NULL, bytes);

	/* Succeeded: the cell can be looked at. */
	return 0;
}

/* Checks the gc word of a cell, and its type: 0, or EINVAL when that is none, without which nothing can be said of the cell. */
static int
verify_header(
	struct verify *check,
	enum verify_kind kind,
	struct vm_cell *cell)
{
	uint32_t bits;
	int there;

	/* A store past the end of a cell comes to the type of the next one; the report cannot have a name for it. */
	there = verify_is_type(check, (uintptr_t)cell->type);
	if (!there) {
		verify_fault(check, "a cell has a type that is none", NULL, cell, (uint64_t)(uintptr_t)cell->type);
		return EINVAL;
	}

	/* A cell with an allocation of its own has the bit by which its record is found. */
	check->cells++;
	bits = 0;
	if (kind == VERIFY_LARGE || kind == VERIFY_FIXED_LARGE)
		bits |= VM_GC_LARGE;

	/* One that never moves has the bit that says so. */
	if (kind == VERIFY_BLOCK || kind == VERIFY_FIXED_LARGE)
		bits |= VM_GC_FIXED;

	/* The others have neither. */
	if ((cell->gc & (VM_GC_LARGE | VM_GC_FIXED)) != bits)
		verify_fault(check, "a cell has not the bits of its place", cell, NULL, cell->gc);

	/* A young cell is in no set; whether it is marked matters only for one that is reached. */
	if (kind == VERIFY_YOUNG) {
		check->young++;
		if ((cell->gc & VM_GC_REMEMBERED) != 0U)
			verify_fault(check, "a young cell is remembered", cell, NULL, cell->gc);
	} else {
		/* Any other cell there is counts as reached and visited, whether it is or not. */
		bits = (cell->gc ^ check->space->head.color) & (VM_GC_COLOR | VM_GC_SCANNED);
		if (bits != 0U && (cell->gc & VM_GC_PERMANENT) == 0U)
			verify_fault(check, "a cell has the marks of a dead one", cell, NULL, cell->gc);
	}

	/* What the type says of it. */
	verify_type(check, kind, cell);
	return 0;
}

/*
 * Tells whether a type may be at an address, without a look there: no value
 * that is a number or a constant is one, nor any address in the heap, and least
 * of all what a copy or modes.poison leaves in the place of a type.
 */
static int
verify_is_type(
	const struct verify *check,
	uintptr_t address)
{
	const struct verify_place *place;
	int young;

	/* It begins with addresses, and the system has nothing in the first page. */
	if (address % sizeof(void *) != 0U || address < VERIFY_TYPE_LEAST)
		return 0;

	/* The higher bits are those of a number, where an address has 64 of them. */
	if (((uint64_t)address >> VERIFY_ADDRESS_BITS) != 0U)
		return 0;

	/* A cell, or a place without one. */
	place = verify_find(check, address);
	if (place != NULL)
		return 0;

	/* What the young region has besides. */
	young = vm_value_is_young(check->visitor.heap, (vm_value)address);
	if (young)
		return 0;

	/* It may be. */
	return 1;
}

/* Checks that a cell is where one of its type may be, and that the type says nothing that does not go together. */
static void
verify_type(
	struct verify *check,
	enum verify_kind kind,
	struct vm_cell *cell)
{
	const struct vm_cell_type *type;
	int owned;

	/* The collector comes to the ephemerons after a visit, and to a body in another way. */
	type = cell->type;
	if (type->weak != NULL && (type->flags & (VM_CELL_LEAF | VM_CELL_NATIVE)) != 0U)
		verify_fault(check, "a type with ephemerons is a leaf or a body", cell, NULL, type->flags);

	/* An object that was replaced has no body any more, and nothing else is replaced. */
	if ((cell->gc & VM_GC_STALE) != 0U &&
	    ((type->flags & VM_CELL_OBJECT) == 0U || (cell->gc & VM_GC_NATIVE) != 0U))
		verify_fault(check, "a stale cell is no object or has a body", cell, NULL, cell->gc);

	/* The rest is of the bodies. */
	if ((type->flags & VM_CELL_NATIVE) == 0U)
		return;

	/* C code keeps their addresses. */
	if (kind != VERIFY_BLOCK && kind != VERIFY_FIXED_LARGE)
		verify_fault(check, "a body is not a fixed cell", cell, NULL, cell->gc);

	/* An owned one goes with its object, and is freed without a look at the set. */
	owned = vm_cell_is_owned(cell);
	if (owned && (cell->gc & VM_GC_REMEMBERED) != 0U)
		verify_fault(check, "an owned body is remembered", cell, NULL, cell->gc);
}

/* Checks that no two places have the same memory, those of the chunks for a copy included: 0, or EINVAL. */
static int
verify_apart(
	struct verify *check)
{
	const struct verify_place *place;
	size_t index;

	/* They are in the order of their addresses. */
	for (index = 1U; index < check->place_count; index++) {
		place = &check->places[index];
		if (place->first < place[-1].end) {
			verify_fault(check, "two places have the same memory", NULL, (const void *)place->first, (uint64_t)place[-1].first);
			return EINVAL;
		}
	}

	/* Succeeded: an address is in one of them at most. */
	return 0;
}

/* Checks the list of the freed cells that wait: each is one, and is there once. */
static void
verify_waiting(
	struct verify *check)
{
	const struct heap_list *list;
	size_t index;
	size_t unit;
	int there;

	/* The next collection of the old cells lets their places be used again. */
	list = &check->space->quarantine;
	for (index = 0; index < list->count; index++) {
		there = verify_noted_at(check, VERIFY_NOTED, (uintptr_t)list->items[index], &unit);
		if (!there) {
			verify_fault(check, "the list of the freed cells has something else", NULL, list->items[index], index);
			continue;
		}

		/* The list has it, and is not to have it again. */
		verify_clear(check, VERIFY_NOTED, unit);
	}
}

/* Checks the lists of the blocks in which cells can be made: each has those of its size, and together they have all of them. */
static void
verify_blocks(
	struct verify *check)
{
	const struct heap_space *space;
	const struct heap_block *block;
	const struct heap_block *before;
	size_t bytes;
	size_t open;
	size_t empty;
	unsigned class;
	int there;

	/* How many blocks have a cell and a free place, and how many have no cell. */
	space = check->space;
	open = 0;
	empty = 0;
	for (block = space->blocks; block != NULL; block = block->next) {
		if (block->used == 0U) {
			empty++;
		} else if (block->used < block->count) {
			open++;
		}
	}

	/* Each block is looked up before it is read. */
	for (class = 0; class < HEAP_FIXED_CLASSES; class++) {
		bytes = heap_fixed_size(class);
		before = NULL;
		for (block = space->block_free[class]; block != NULL; block = block->free_next) {
			/* The next cell of the size is made in it; the link back ends a list that comes to a block again. */
			there = verify_is_block(check, block, bytes);
			if (!there || block->used == 0U || block->used >= block->count || block->free_previous != before) {
				verify_fault(check, "a list of blocks with free places has something else", NULL, block, class);
				break;
			}

			/* One of them, seen once. */
			open--;
			before = block;
		}

		/* The one that is kept for the next cell, if any. */
		block = space->block_empty[class];
		if (block == NULL)
			continue;

		/* It is given back to the C library as it is. */
		there = verify_is_block(check, block, bytes);
		if (!there || block->used != 0U) {
			verify_fault(check, "a block that is kept as an empty one is none", NULL, block, class);
			continue;
		}

		/* One of the others. */
		empty--;
	}

	/* The places of one that is on none are lost. */
	if (open != 0U || empty != 0U)
		verify_fault(check, "a block is on no list of its size", NULL, NULL, open + empty);
}

/* Tells whether there is a block of cells of bytes bytes at an address, at which nothing is read. */
static int
verify_is_block(
	const struct verify *check,
	const struct heap_block *block,
	size_t bytes)
{
	const struct verify_place *place;

	/* The middle of any block is among its cells. */
	place = verify_find(check, (uintptr_t)block + HEAP_FIXED_BLOCK / 2U);
	if (place == NULL || place->kind != VERIFY_BLOCK || place->step != bytes)
		return 0;

	/* It begins at a multiple of its size. */
	if ((place->first & ~(uintptr_t)(HEAP_FIXED_BLOCK - 1U)) != (uintptr_t)block)
		return 0;

	/* It is one of them. */
	return 1;
}

/* Checks the lists of free pieces: each has pieces of its sizes, and together they have every one there is. */
static void
verify_pieces(
	struct verify *check)
{
	const struct heap_space *space;
	const struct heap_piece *piece;
	size_t bytes;
	size_t least;
	size_t most;
	size_t unit;
	size_t seen;
	unsigned list;
	unsigned has;
	int there;

	/* A piece that was seen is noted no longer, so that a list that leads back ends here. */
	space = check->space;
	seen = 0;
	for (list = 0; list < HEAP_PIECE_LISTS; list++) {
		piece = space->pieces[list];
		has = 0;
		if (piece != NULL)
			has = 1U;

		/* A list is chosen by its bit. */
		if (((space->piece_bits[list / 64U] >> (list % 64U)) & 1U) != has)
			verify_fault(check, "the bit of a list of free places is wrong", NULL, piece, list);

		/* Each is looked up before it is read: it may be a cell, or nothing, or have been seen before. */
		while (piece != NULL) {
			there = verify_noted_at(check, VERIFY_NOTED, (uintptr_t)piece, &unit);
			if (!there) {
				verify_fault(check, "a list of free places has something else", NULL, piece, list);
				break;
			}

			/* What is taken from a list is as large as all of its pieces are said to be. */
			verify_clear(check, VERIFY_NOTED, unit);
			seen++;
			bytes = (size_t)piece->cell.size * 8U;
			least = verify_piece_least(list);
			most = SIZE_MAX;
			if (list + 1U < HEAP_PIECE_LISTS)
				most = verify_piece_least(list + 1U) - 1U;

			/* The last list has no upper end. */
			if (bytes < least || bytes > most)
				verify_fault(check, "a free place is on the list of another size", NULL, piece, bytes);

			/* The next one. */
			piece = piece->next;
		}
	}

	/* One that is on none is lost until the next sweep. */
	if (seen != check->pieces)
		verify_fault(check, "a free place is on no list", NULL, NULL, check->pieces);
}

/* Reports the least size of the pieces of a list, as vm/heap-space.h describes the lists. */
static size_t
verify_piece_least(
	unsigned list)
{
	unsigned past;
	size_t power;

	/* One for each size. */
	if (list < HEAP_PIECE_EXACT)
		return (size_t)list * 8U;

	/* Four for each power of two, a quarter of it apart. */
	past = list - HEAP_PIECE_EXACT;
	power = (size_t)1U << (VERIFY_POWER_FIRST + past / 4U);
	return power + past % 4U * (power / 4U);
}

/* Checks what the copies reckoned with. */
static void
verify_counts(
	struct verify *check)
{
	const struct heap_space *space;
	const struct heap_chunk *chunk;
	size_t spare;

	/* A copy that had to ask for a chunk could have ended the program. */
	space = check->space;
	if (space->counts.spare_late != 0U)
		verify_fault(check, "a copy had too few spare chunks", NULL, NULL, space->counts.spare_late);

	/* The chunks were reckoned for the bytes that might be moved. */
	if (space->counts.copied_bytes + space->counts.promoted_bytes > space->copy_most)
		verify_fault(check, "a copy moved more than was reckoned", NULL, NULL, space->copy_most);

	/* The next one relies on those there are; a list that comes to one again has more than are counted. */
	spare = 0;
	for (chunk = space->spare; chunk != NULL && spare <= space->spare_count; chunk = chunk->next)
		spare++;

	/* A copy takes the first of them without a look. */
	if (spare != space->spare_count)
		verify_fault(check, "the spare chunks are counted wrong", NULL, NULL, space->spare_count);
}

/* Checks that the remember set has cells with the bit alone, each once; whether it has all of them is asked at the cells. */
static void
verify_remembered(
	struct verify *check)
{
	const struct heap_list *list;
	struct vm_cell *cell;
	size_t index;
	size_t unit;
	int before;

	/* The next copy reads each, unless it walks the heap; and no address in the list is ever that of a freed cell. */
	list = &check->space->remembered;
	for (index = 0; index < list->count; index++) {
		cell = verify_cell_at(check, vm_value_cell(list->items[index]), &unit);
		if (cell == NULL) {
			verify_fault(check, "the remember set has something else than a cell", NULL, list->items[index], index);
			continue;
		}

		/* The barrier looks at the bit alone, which a copy takes off. */
		if ((cell->gc & VM_GC_REMEMBERED) == 0U)
			verify_fault(check, "a cell in the remember set has not the bit", cell, NULL, cell->gc);

		/* It would be visited twice. */
		before = verify_has(check, VERIFY_REMEMBERED, unit);
		if (before)
			verify_fault(check, "a cell is in the remember set twice", cell, NULL, index);

		/* The set has it. */
		verify_set(check, VERIFY_REMEMBERED, unit);
	}
}

/* Checks that one of the two lists of bodies has living bodies whose class has a flag alone, each once; whether it has all of them is asked at the bodies. */
static void
verify_bodies(
	struct verify *check,
	const struct heap_list *list,
	unsigned flag)
{
	const struct vm_native_class *class;
	struct vm_cell *cell;
	size_t index;
	size_t unit;
	int before;

	/* The copies look at each of them, and free those of the one list. */
	for (index = 0; index < list->count; index++) {
		cell = verify_cell_at(check, vm_value_cell(list->items[index]), &unit);
		class = NULL;
		if (cell != NULL && (cell->type->flags & VM_CELL_NATIVE) != 0U)
			class = (const struct vm_native_class *)(const void *)cell->type;

		/* A body that is freed is taken off first. */
		if (class == NULL || (class->flags & flag) == 0U) {
			verify_fault(check, "a list of bodies has something else", cell, list->items[index], index);
			continue;
		}

		/* It would be freed twice. */
		before = verify_has(check, VERIFY_BODY, unit);
		if (before)
			verify_fault(check, "a body is listed twice", cell, NULL, index);

		/* The list has it. */
		verify_set(check, VERIFY_BODY, unit);
	}

	/* A tie cannot fail, for its place was made before. */
	if (flag == VM_NATIVE_OWNED && list->capacity - list->count < check->space->owned_room)
		verify_fault(check, "a place that was promised to an owned body is not there", NULL, NULL, check->space->owned_room);
}

/* Checks the weak slots: where each is listed, and what it refers to. */
static void
verify_weaks(
	struct verify *check)
{
	const struct heap_space *space;
	const struct vm_weak *weak;
	const struct vm_cell *cell;
	size_t index;
	size_t unit;
	int is_cell;
	int young;
	int first;
	int owned;

	/* The first part of the list is no longer than the list. */
	space = check->space;
	if (space->weak_young > space->weaks.count)
		verify_fault(check, "the weak slots are counted wrong", NULL, NULL, space->weak_young);

	/* Each says its own place, by which it is taken off. */
	for (index = 0; index < space->weaks.count; index++) {
		weak = space->weaks.items[index];
		if (weak->place != index + 1U)
			verify_fault(check, "a weak slot is not where it says", NULL, weak, weak->place);

		/* A copy looks for the young ones in the first part alone. */
		is_cell = vm_value_is_cell(weak->value);
		young = 0;
		if (is_cell)
			young = vm_value_is_young(check->visitor.heap, weak->value);

		/* The two parts are told by the place. */
		first = 0;
		if (index < space->weak_young)
			first = 1;

		/* A tenured one in the first part would be looked at in vain, and a young one in the other never. */
		if (young != first)
			verify_fault(check, "a weak slot is in the wrong part of the list", NULL, weak, weak->value);

		/* One without a cell is empty, or never had one. */
		if (!is_cell)
			continue;

		/* It has a cell as long as that lives, and is emptied when it dies. */
		cell = verify_cell_at(check, weak->value, &unit);
		if (cell == NULL) {
			verify_fault(check, "a weak slot leads to no cell", NULL, weak, weak->value);
			continue;
		}

		/* A copy frees an owned body, and would not empty the slot. */
		owned = vm_cell_is_owned(cell);
		if (owned)
			verify_fault(check, "a weak slot has an owned body", NULL, weak, weak->value);

		/* A marking gives it the object in use. */
		if (check->marked && (cell->gc & VM_GC_STALE) != 0U)
			verify_fault(check, "a stale object is left in a weak slot", NULL, weak, weak->value);
	}
}

/* Visits the slots of the roots, those of every cell that is not young, and those of the young cells all of these lead to. */
static void
verify_slots(
	struct verify *check)
{
	size_t index;

	/* The roots, which are no cell's: nothing is noted of one yet, and every copy visits them. */
	check->told = 1;
	heap_roots_visit(&check->visitor);

	/* The cells that are not young, among which are the fixed ones. */
	for (index = 0; index < check->place_count; index++) {
		if (check->places[index].kind != VERIFY_YOUNG)
			verify_place_cells(check, &check->places[index]);
	}

	/* The young cells, each once, in whatever order. */
	while (check->stack_count != 0U) {
		check->stack_count--;
		verify_visit(check, check->stack[check->stack_count]);
	}
}

/* Checks the cells of a stretch, and visits their slots. */
static void
verify_place_cells(
	struct verify *check,
	const struct verify_place *place)
{
	struct vm_cell *cell;
	size_t count;
	size_t index;
	int there;

	/* The notes say where a cell begins. */
	count = (size_t)(place->end - place->first) / place->step;
	for (index = 0; index < count; index++) {
		there = verify_has(check, VERIFY_CELL, place->unit + index);
		if (!there)
			continue;

		/* The lists that have to have it, and its slots. */
		cell = (struct vm_cell *)(place->first + index * place->step);
		verify_listed(check, cell, place->unit + index);
		verify_visit(check, cell);
	}
}

/* Checks that a cell that is not young is in the lists its bits and its class say. */
static void
verify_listed(
	struct verify *check,
	struct vm_cell *cell,
	size_t unit)
{
	const struct vm_native_class *class;
	const struct vm_native *native;
	uint32_t bit;
	unsigned flags;
	int listed;
	int young;

	/* The barrier does not list it again; a copy that walks the heap finds it by the bit. */
	listed = verify_has(check, VERIFY_REMEMBERED, unit);
	if (!listed && (cell->gc & VM_GC_REMEMBERED) != 0U && !check->space->remember_all)
		verify_fault(check, "a cell with the bit is not in the remember set", cell, NULL, cell->gc);

	/* The class of a body, whose object is looked at with it. */
	flags = 0;
	if ((cell->type->flags & VM_CELL_NATIVE) != 0U) {
		class = (const struct vm_native_class *)(const void *)cell->type;
		flags = class->flags;
	}

	/* No bit says so of one that every copy visits. */
	listed = verify_has(check, VERIFY_BODY, unit);
	if ((flags & VM_NATIVE_ALWAYS) != 0U) {
		if (!listed)
			verify_fault(check, "a body that every copy visits is not listed", cell, NULL, cell->gc);

		/* What follows is of the other list. */
		listed = 0;
	}

	/* What the bit is when it goes with that. */
	bit = 0;
	if (listed)
		bit = VM_GC_OWNED_LISTED;

	/* A tie looks at the bit alone. */
	if ((cell->gc & VM_GC_OWNED_LISTED) != bit)
		verify_fault(check, "the list of the owned bodies and the bit do not agree", cell, NULL, cell->gc);

	/* Only the list tells a copy that the object was left behind. */
	if ((flags & VM_NATIVE_OWNED) != 0U && !listed) {
		native = (const struct vm_native *)(const void *)cell;
		young = vm_value_is_young(check->visitor.heap, native->object);
		if (young)
			verify_fault(check, "an owned body of a young object is not listed", cell, &native->object, native->object);
	}
}

/* Visits the slots of a cell as a copy does, each of which is given to verify_given. */
static void
verify_visit(
	struct verify *check,
	struct vm_cell *cell)
{
	const struct vm_cell_type *type;
	struct vm_object_head *object;
	int young;
	int marks;

	/* The reports name it, and its body is looked at with it. */
	check->cell = cell;
	check->visitor.owner = cell;
	verify_body_of(check, cell);

	/* A copy finds the slots of a young cell when it moves it, and those of another by the set. */
	young = vm_cell_is_young(check->visitor.heap, cell);
	check->told = 0;
	if (young || (cell->gc & VM_GC_REMEMBERED) != 0U)
		check->told = 1;

	/* A body. */
	type = cell->type;
	if ((type->flags & VM_CELL_NATIVE) != 0U) {
		verify_visit_native(check, (struct vm_native *)(void *)cell);
		return;
	}

	/* It refers to nothing. */
	if ((type->flags & VM_CELL_LEAF) != 0U)
		return;

	/* A stale object has nothing but what replaced it, and what it still answers for. */
	if ((cell->gc & VM_GC_STALE) != 0U) {
		/* The header of one that is no object was reported. */
		if ((type->flags & VM_CELL_OBJECT) == 0U)
			return;

		/* The chain up to the object in use, and the slot that begins it. */
		verify_stale(check, cell);
		object = (struct vm_object_head *)(void *)cell;
		vm_visit_value(&check->visitor, &object->link.newer);

		/* Many types have nothing else. */
		if (type->visit_stale != NULL)
			type->visit_stale(&check->visitor, cell);

		/* What it had before is nobody's. */
		return;
	}

	/* The cell's own slots, those of a large one by its parts. */
	marks = heap_has_marks(cell);
	if (marks && type->visit_range != NULL)
		verify_visit_parts(check, cell);
	else
		type->visit(&check->visitor, cell);

	/* No mark tells of the ephemerons. */
	if (type->weak != NULL)
		verify_ephemerons(check, cell);
}

/* Visits the slots of a large cell part by part, each with its mark, and checks that the parts have all there are. */
static void
verify_visit_parts(
	struct verify *check,
	struct vm_cell *cell)
{
	const struct heap_large *large;
	size_t bytes;
	size_t index;
	size_t from;
	size_t to;
	size_t parts;

	/* A copy passes over the parts without a mark. */
	large = heap_large_of(cell);
	bytes = (size_t)cell->size * 8U;
	check->slots = 0;
	for (index = 0; index < large->mark_count; index++) {
		check->unmarked = 0;
		if (large->marks[index] == 0U)
			check->unmarked = 1;

		/* The last part may be a shorter one. */
		from = index * HEAP_CARD;
		to = from + HEAP_CARD;
		if (to > bytes)
			to = bytes;

		/* The slots that begin in it. */
		cell->type->visit_range(&check->visitor, cell, from, to);
	}

	/* A slot that no part has is one no copy comes to. */
	check->unmarked = 0;
	parts = check->slots;
	check->slots = 0;
	check->counting = 1;
	cell->type->visit(&check->visitor, cell);
	check->counting = 0;

	/* The two visits have the same slots. */
	if (check->slots != parts)
		verify_fault(check, "the parts of a large cell have not the slots of the whole", cell, NULL, parts);
}

/* Visits the slots of a body, for whose stores the object is remembered when it is an owned one. */
static void
verify_visit_native(
	struct verify *check,
	struct vm_native *native)
{
	const struct vm_native_class *class;
	struct vm_cell *object;
	int young;

	/* Every copy visits some, whether they are told of or not. */
	class = (const struct vm_native_class *)(const void *)native->cell.type;
	if ((class->flags & VM_NATIVE_ALWAYS) != 0U)
		check->told = 1;

	/* The object of a shared one, and the slots of its class. */
	if ((class->flags & VM_NATIVE_OWNED) == 0U) {
		heap_native_visit(&check->visitor, native);
		verify_shared_object(check, native);
		return;
	}

	/* An owned one goes with its object, or has none yet, and is to refer to no cell then. */
	if (native->object == VM_VALUE_EMPTY) {
		check->alone = 1;
		check->visitor.owner = NULL;
	} else {
		object = verify_object_of(check, native);
		if (object == NULL)
			return;

		/* The copies visit the two together. */
		check->visitor.owner = object;
		young = vm_cell_is_young(check->visitor.heap, object);
		if (young || (object->gc & VM_GC_REMEMBERED) != 0U)
			check->told = 1;
	}

	/* The slots of its class; the next cell is another matter. */
	heap_native_visit(&check->visitor, native);
	check->alone = 0;
}

/* Checks that the object of a shared body has it, whose slot was visited. */
static void
verify_shared_object(
	struct verify *check,
	struct vm_native *native)
{
	const struct vm_object_head *object;
	const struct vm_cell *cell;
	size_t unit;
	int is_cell;

	/* There is none yet. */
	if (native->object == VM_VALUE_EMPTY)
		return;

	/* A slot that leads to no cell was reported; one with a number was passed over. */
	cell = NULL;
	is_cell = vm_value_is_cell(native->object);
	if (is_cell) {
		cell = verify_cell_at(check, native->object, &unit);
		if (cell == NULL)
			return;
	}

	/* Who asks the object for its body gets this one: a tie sets both, and only a larger object takes the place of the first. */
	object = (const struct vm_object_head *)(const void *)cell;
	if (cell == NULL ||
	    (cell->type->flags & VM_CELL_OBJECT) == 0U ||
	    (cell->gc & VM_GC_NATIVE) == 0U ||
	    object->body.native != native)
		verify_fault(check, "the object of a shared body has not this body", &native->cell, &native->object, native->object);
}

/* Checks the keys and the values of a table's ephemerons. */
static void
verify_ephemerons(
	struct verify *check,
	struct vm_cell *cell)
{
	struct vm_weak_span span;
	const vm_value *entry;
	size_t index;
	size_t part;
	int inside;
	int is_cell;
	int is_lazy;

	/* The collector reads as many as the table says. */
	cell->type->weak->span(cell, &span);
	inside = verify_span(cell, &span);
	if (!inside) {
		verify_fault(check, "the ephemerons of a table are not all in its cell", cell, span.first, span.count);
		return;
	}

	/* What a place without a key has for a value is not looked at by anybody. */
	for (index = 0; index < span.count; index++) {
		entry = &span.first[index * span.stride];
		if (entry[0] == VM_VALUE_EMPTY)
			continue;

		/* Both are slots like any other, but for a value that is made later. */
		for (part = 0; part < 2U; part++) {
			is_lazy = vm_value_is_lazy(entry[part]);
			if (is_lazy)
				verify_fault(check, "an ephemeron has a value that is made later", cell, &entry[part], entry[part]);

			/* A number is no matter of the heap's. */
			is_cell = vm_value_is_cell(entry[part]);
			if (is_cell)
				verify_value(check, &entry[part]);
		}
	}
}

/* Tells whether the ephemerons a table says it has are in its cell, all of them, or may be elsewhere. */
static int
verify_span(
	const struct vm_cell *cell,
	const struct vm_weak_span *span)
{
	uintptr_t first;
	size_t bytes;
	size_t offset;
	size_t room;

	/* A table without any may say anything of where they are. */
	if (span->count == 0U)
		return 1;

	/* One that is never moved may have them elsewhere, in memory the heap knows nothing of. */
	first = (uintptr_t)span->first;
	bytes = (size_t)cell->size * 8U;
	if ((cell->gc & VM_GC_FIXED) != 0U && first - (uintptr_t)cell >= bytes)
		return first != 0U && first % sizeof(vm_value) == 0U && span->stride >= 2U;

	/* The first is past the header; one before the cell has an offset larger than any cell. */
	offset = (size_t)(first - (uintptr_t)cell);
	if (offset < sizeof(*cell) || offset > bytes || span->stride < 2U)
		return 0;

	/* It has a key and a value, and so has the last. */
	room = (bytes - offset) / sizeof(vm_value);
	if (room < 2U || span->count - 1U > (room - 2U) / span->stride)
		return 0;

	/* Those between them are too. */
	return 1;
}

/* Checks that a stale object leads to one that is in use. */
static void
verify_stale(
	struct verify *check,
	struct vm_cell *cell)
{
	const struct vm_object_head *object;
	const struct vm_cell *next;
	size_t steps;
	size_t unit;
	int is_cell;

	/* The heap has not as many cells as a chain that leads back has steps. */
	next = cell;
	for (steps = 0; steps < check->cells; steps++) {
		object = (const struct vm_object_head *)(const void *)next;
		next = NULL;
		is_cell = vm_value_is_cell(object->link.newer);
		if (is_cell)
			next = verify_cell_at(check, object->link.newer, &unit);

		/* Only an object replaces one. */
		if (next == NULL || (next->type->flags & VM_CELL_OBJECT) == 0U) {
			verify_fault(check, "a stale object leads to no object", cell, &object->link.newer, object->link.newer);
			return;
		}

		/* The one in use. */
		if ((next->gc & VM_GC_STALE) == 0U)
			return;
	}

	/* Whoever follows it does not come back. */
	verify_fault(check, "a stale object leads back to itself", cell, NULL, 0);
}

/* Notes and checks the body an object says it has, or that a cell has none. */
static void
verify_body_of(
	struct verify *check,
	struct vm_cell *cell)
{
	const struct vm_object_head *object;
	const struct vm_cell *body;
	vm_value self;
	size_t unit;
	int owned;

	/* The bit is the type's own in a cell that is no object. */
	check->body = NULL;
	if ((cell->type->flags & VM_CELL_OBJECT) == 0U || (cell->gc & VM_GC_NATIVE) == 0U)
		return;

	/* The collector reads its class. */
	object = (const struct vm_object_head *)(const void *)cell;
	body = verify_cell_at(check, vm_value_cell(object->body.native), &unit);
	if (body == NULL || (body->type->flags & VM_CELL_NATIVE) == 0U) {
		verify_fault(check, "the body of an object is none", cell, &object->body, vm_value_cell(object->body.native));
		return;
	}

	/* The object may give the address of this one. */
	check->body = body;

	/* An owned one has one object; a copy that moves another writes the address of that in the body. */
	owned = vm_cell_is_owned(body);
	self = vm_value_cell(cell);
	if (owned && object->body.native->object != self)
		verify_fault(check, "an object has the owned body of another", cell, &object->body, object->body.native->object);
}

/* Reports the object of an owned body, or NULL after a report when it is none, or has another body. */
static struct vm_cell *
verify_object_of(
	struct verify *check,
	struct vm_native *native)
{
	const struct vm_object_head *object;
	struct vm_cell *cell;
	size_t unit;
	int is_cell;

	/* The copies and the markings go by this address. */
	cell = NULL;
	is_cell = vm_value_is_cell(native->object);
	if (is_cell)
		cell = verify_cell_at(check, native->object, &unit);

	/* Only an object has a body. */
	if (cell == NULL || (cell->type->flags & VM_CELL_OBJECT) == 0U) {
		verify_fault(check, "the object of an owned body is none", &native->cell, &native->object, native->object);
		return NULL;
	}

	/* The object leads back to the body, which a stale one does not. */
	object = (const struct vm_object_head *)(const void *)cell;
	if ((cell->gc & VM_GC_NATIVE) == 0U || object->body.native != native) {
		verify_fault(check, "the object of an owned body has not this body", &native->cell, &native->object, native->object);
		return NULL;
	}

	/* Succeeded: the two belong together. */
	return cell;
}

/* Is given a slot that has a cell, or the address of a fixed cell, by the visits. */
static void
verify_given(
	struct vm_visitor *visitor,
	const vm_value *slot,
	const void *fixed)
{
	struct verify *check;

	/* The parts of a cell need not give what never moves (struct vm_cell_type), so that the slots alone are counted. */
	check = visitor->context;
	if (slot != NULL)
		check->slots++;

	/* The whole of a large cell is visited for the count alone, for its parts were looked at. */
	if (check->counting)
		return;

	/* One of the two is there. */
	if (slot != NULL)
		verify_value(check, slot);
	else
		verify_fixed(check, fixed);
}

/* Checks a slot that has a cell. */
static void
verify_value(
	struct verify *check,
	const vm_value *slot)
{
	struct vm_cell *cell;
	size_t unit;
	int owned;
	int young;

	/* The slots of an owned body that has no object are visited by no copy. */
	if (check->alone) {
		verify_fault(check, "an owned body without an object refers to a cell", check->cell, slot, *slot);
		return;
	}

	/* A slot that was not corrected leads to where a cell was. */
	cell = verify_cell_at(check, *slot, &unit);
	if (cell == NULL) {
		verify_fault(check, "a slot leads to no cell", check->cell, slot, *slot);
		return;
	}

	/* It would be freed with its object all the same. */
	owned = vm_cell_is_owned(cell);
	if (owned)
		verify_fault(check, "a slot has an owned body", check->cell, slot, *slot);

	/* No marking comes to what a permanent cell refers to. */
	if (check->cell != NULL && (check->cell->gc & VM_GC_PERMANENT) != 0U && (cell->gc & VM_GC_PERMANENT) == 0U)
		verify_fault(check, "a permanent cell refers to one that is not", check->cell, slot, *slot);

	/* A marking gives every slot the object in use, for the stale one is freed. */
	if (check->marked && (cell->gc & VM_GC_STALE) != 0U)
		verify_fault(check, "a stale object is left in a slot", check->cell, slot, *slot);

	/* A copy has to come to the slot, and the cell is visited later. */
	young = vm_cell_is_young(check->visitor.heap, cell);
	if (young)
		verify_young(check, slot, cell, unit);
}

/* Checks that a copy comes to a slot that has a young cell, and has the cell visited once. */
static void
verify_young(
	struct verify *check,
	const vm_value *slot,
	struct vm_cell *cell,
	size_t unit)
{
	int before;

	/* A copy leaves this function out; the flags are those of the roots, and none for a cell. */
	if ((check->visitor.root_flags & VM_ROOT_FIXED_ONLY) != 0U)
		verify_fault(check, "a root for fixed cells alone has a young cell", NULL, slot, *slot);

	/* Nothing else leads a copy to a cell that is not young, or to a part of a large one. */
	if (!check->told) {
		verify_fault(check, "a cell that is not remembered refers to a young cell", check->cell, slot, *slot);
	} else if (check->unmarked) {
		verify_fault(check, "a part without a mark refers to a young cell", check->cell, slot, *slot);
	}

	/* It was reached before. */
	before = verify_has(check, VERIFY_NOTED, unit);
	if (before)
		return;

	/* One that is reached counts as reached and visited until the next marking. */
	if (((cell->gc ^ check->space->head.color) & (VM_GC_COLOR | VM_GC_SCANNED)) != 0U && (cell->gc & VM_GC_PERMANENT) == 0U)
		verify_fault(check, "a slot leads to a young cell with the marks of a dead one", check->cell, slot, *slot);

	/* There is a place on the stack for each. */
	verify_set(check, VERIFY_NOTED, unit);
	check->stack[check->stack_count] = cell;
	check->stack_count++;
}

/* Checks an address of a fixed cell that a visit gave as such. */
static void
verify_fixed(
	struct verify *check,
	const void *fixed)
{
	const struct vm_cell *cell;
	size_t unit;
	int owned;

	/* It may be that of a cell that was freed. */
	cell = verify_cell_at(check, vm_value_cell(fixed), &unit);
	if (cell == NULL || (cell->gc & VM_GC_FIXED) == 0U) {
		verify_fault(check, "a visit gives an address that is no fixed cell's", check->cell, NULL, vm_value_cell(fixed));
		return;
	}

	/* The same as for a slot. */
	if (check->cell != NULL && (check->cell->gc & VM_GC_PERMANENT) != 0U && (cell->gc & VM_GC_PERMANENT) == 0U)
		verify_fault(check, "a permanent cell refers to one that is not", check->cell, NULL, vm_value_cell(fixed));

	/* An owned body is named by its own object, and lives no longer whoever else has its address. */
	owned = vm_cell_is_owned(cell);
	if (owned && cell != check->body)
		verify_fault(check, "an owned body is referred to by its address", check->cell, NULL, vm_value_cell(fixed));
}

/* Reports the cell a value refers to and its number in the notes, or NULL when no cell begins there; nothing is read at the address. */
static struct vm_cell *
verify_cell_at(
	const struct verify *check,
	vm_value value,
	size_t *unit)
{
	uintptr_t address;
	int there;

	/* A value may be larger than any address. */
	address = (uintptr_t)value;
	if ((vm_value)address != value)
		return NULL;

	/* A cell may begin only at some addresses, and does at fewer. */
	there = verify_noted_at(check, VERIFY_CELL, address, unit);
	if (!there)
		return NULL;

	/* Succeeded: the headers led there. */
	return (struct vm_cell *)address;
}

/* Tells whether something is noted of an address, any at all, and reports its number in the notes when it is. */
static int
verify_noted_at(
	const struct verify *check,
	enum verify_map map,
	uintptr_t address,
	size_t *unit)
{
	const struct verify_place *place;
	size_t offset;

	/* The stretch it is in, if any. */
	place = verify_find(check, address);
	if (place == NULL)
		return 0;

	/* The others have no number. */
	offset = (size_t)(address - place->first);
	if (offset % place->step != 0U)
		return 0;

	/* It has one, whatever is noted of it. */
	*unit = place->unit + offset / place->step;
	return verify_has(check, map, *unit);
}

/* Reports the stretch an address is in, or NULL. */
static const struct verify_place *
verify_find(
	const struct verify *check,
	uintptr_t address)
{
	size_t low;
	size_t high;
	size_t middle;

	/* Those before low begin at the address or below it, and those from high on above it. */
	low = 0;
	high = check->place_count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (check->places[middle].first <= address)
			low = middle + 1U;
		else
			high = middle;
	}

	/* The last one of the former has the address, or none. */
	if (low == 0U || address >= check->places[low - 1U].end)
		return NULL;

	/* Succeeded: the address is in it. */
	return &check->places[low - 1U];
}

/* Tells whether something is noted. */
static int
verify_has(
	const struct verify *check,
	enum verify_map map,
	size_t unit)
{
	/* A bit of a word. */
	if (((check->maps[map][unit / 64U] >> (unit % 64U)) & 1U) != 0U)
		return 1;

	/* It is not. */
	return 0;
}

/* Notes something. */
static void
verify_set(
	struct verify *check,
	enum verify_map map,
	size_t unit)
{
	/* The others of the word stay. */
	check->maps[map][unit / 64U] |= (uint64_t)1U << (unit % 64U);
}

/* Takes back what was noted. */
static void
verify_clear(
	struct verify *check,
	enum verify_map map,
	size_t unit)
{
	/* The others of the word stay. */
	check->maps[map][unit / 64U] &= ~((uint64_t)1U << (unit % 64U));
}

/*
 * Reports that a rule does not hold, for a cell (NULL for a root, or for the
 * heap itself) and a slot (NULL for none); value is what is there instead, or
 * a number that belongs to the rule.
 */
static void
verify_fault(
	struct verify *check,
	const char *rule,
	const struct vm_cell *cell,
	const void *slot,
	uint64_t value)
{
	const char *name;

	/* The mode that goes on is not to write as many lines as a broken heap has cells. */
	check->faults++;
	check->space->counts.faults++;
	if (check->faults > VERIFY_REPORTS)
		return;

	/* A cell that is reported was looked up, and has its type; a root is told by its kind. */
	name = "";
	if (cell != NULL) {
		name = cell->type->name;
	} else if (check->visitor.root != NULL) {
		name = check->visitor.root;
	}

	/* One line, whatever is missing being 0. */
	fprintf(stderr,
		"browser: gc: %s: %s: cell 0x%llx (%s), slot 0x%llx, value 0x%llx\n",
		check->when,
		rule,
		(unsigned long long)(uintptr_t)cell,
		name,
		(unsigned long long)(uintptr_t)slot,
		(unsigned long long)value);

	/* What is broken is not used any more. */
	if (check->space->modes.verify == 1U)
		abort();
}

/* Ends a check: says how many faults were not written, and frees its memory. */
static void
verify_end(
	struct verify *check)
{
	/* The lines tell of the first ones. */
	if (check->faults > VERIFY_REPORTS)
		fprintf(stderr, "browser: gc: %s: %lu faults in all\n", check->when, (unsigned long)check->faults);

	/* The notes are one allocation, which the first of them begins. */
	free(check->stack);
	free(check->maps[0]);
	free(check->places);
}

#endif
