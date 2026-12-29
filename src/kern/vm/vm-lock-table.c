/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The table of the locked ranges of an address space: a growing array of
 * pointers to records, sorted by address, searched by halves.  The records
 * never overlap, so their ends rise with their starts.  A record that keeps
 * pages of an object gives them up, and takes over those of a neighbour,
 * through the object (object-page.c).
 */

#include "vm-lock-table.h"
#include "object-internal.h"
#include "kern/kmem.h"
#include "kern/page.h"
#include <hal/hal.h>
#include <uapi/errno.h>
#include <kern/kcrt.h>

/* The first size of a table's array. */
#define VM_LOCK_TABLE_FIRST	8U

static size_t lock_table_index(const struct vm_lock_table *table, uintptr_t address);
static void lock_table_place(struct vm_lock_table *table, size_t index, struct vm_lock_range *range);
static void lock_table_charge(const struct vm_lock_range *range, size_t size, struct vm_lock_charge *freed);
static int lock_table_pages_join(const struct vm_lock_range *left, const struct vm_lock_range *right);

/*
 * Finds the first range that ends past an address.
 */
struct vm_lock_range *
vm_lock_table_from(
	const struct vm_lock_table *table,
	uintptr_t address)
{
	size_t index;

	/* An empty table is the common case. */
	if (table->count == 0)
		return NULL;

	/* Searches by halves. */
	index = lock_table_index(table, address);
	if (index == table->count)
		return NULL;

	/* Succeeded: the range that holds the address or the next one. */
	return table->ranges[index];
}

/*
 * Tells whether a range holds an address.
 */
int
vm_lock_table_covers(
	const struct vm_lock_table *table,
	uintptr_t address)
{
	struct vm_lock_range *range;

	/* The first range that ends past it holds it when it starts at or before it. */
	range = vm_lock_table_from(table, address);
	if (range == NULL || range->start > address)
		return 0;

	/* Succeeded: the address is locked. */
	return 1;
}

/*
 * Grows the array until it holds more records than it has now.
 */
int
vm_lock_table_room(
	struct vm_lock_table *table,
	size_t more)
{
	struct vm_lock_range **ranges;
	size_t needed;
	size_t capacity;

	/* Nothing to do when the array has the room already. */
	needed = table->count + more;
	if (needed <= table->capacity)
		return 0;

	/* Doubles the array until it is large enough. */
	capacity = table->capacity;
	if (capacity == 0)
		capacity = VM_LOCK_TABLE_FIRST;
	while (capacity < needed)
		capacity *= 2U;

	/* Moves the records into the new array. */
	ranges = kern_calloc(capacity, sizeof(*ranges));
	if (ranges == NULL)
		return ENOMEM;
	if (table->count != 0)
		kern_memcpy(ranges, table->ranges, table->count * sizeof(*ranges));
	kern_free(table->ranges);
	table->ranges = ranges;
	table->capacity = capacity;

	/* Succeeded: the array has room. */
	return 0;
}

/*
 * Puts records into their places by address, in one pass over the array.
 *
 * The list is in falling address order, so the records are merged from the
 * top down and each record of the table moves at most once.
 */
void
vm_lock_table_insert(
	struct vm_lock_table *table,
	struct vm_lock_range *records)
{
	struct vm_lock_range *record;
	struct vm_lock_range *above;
	struct vm_lock_range *next;
	size_t total;
	size_t index;
	size_t read;
	size_t write;

	/*
	 * Before anything moves, checks that no record reaches into one of
	 * the table or into the record before it in the list.
	 */
	total = 0;
	above = NULL;
	for (record = records; record != NULL; record = record->next) {
		index = lock_table_index(table, record->start);
		if (index < table->count &&
		    table->ranges[index]->start < record->start + record->size)
			HAL_FATAL("overlapping VM lock ranges");
		if (above != NULL && above->start < record->start + record->size)
			HAL_FATAL("overlapping or unordered VM lock ranges");
		above = record;
		total++;
	}
	if (table->count + total > table->capacity)
		HAL_FATAL("VM lock table has no room");

	/* The records below read have not moved; the slots from write up are filled. */
	read = table->count;
	write = table->count + total;
	for (record = records; record != NULL; record = next) {
		next = record->next;
		record->next = NULL;

		/* Moves up the records that start above this one, then puts it below them. */
		while (read > 0 && table->ranges[read - 1U]->start > record->start)
			table->ranges[--write] = table->ranges[--read];
		table->ranges[--write] = record;
		table->bytes += record->size;
	}
	table->count += total;
}

/*
 * Tells whether one range holds [start, end) with pages left on both sides.
 */
int
vm_lock_table_splits(
	const struct vm_lock_table *table,
	uintptr_t start,
	uintptr_t end)
{
	struct vm_lock_range *range;

	/* Only the range that holds the start can hold the whole of it. */
	range = vm_lock_table_from(table, start);
	if (range == NULL || range->start >= start)
		return 0;
	if (end >= range->start + range->size)
		return 0;

	/* Succeeded: removing it would leave two parts. */
	return 1;
}

/*
 * Takes a range of addresses out of the table.
 */
void
vm_lock_table_remove(
	struct vm_lock_table *table,
	uintptr_t start,
	uintptr_t end,
	int pending,
	struct vm_lock_range **spare,
	struct vm_lock_charge *freed)
{
	struct vm_lock_range *range;
	struct vm_lock_range *right;
	uintptr_t range_end;
	uintptr_t low;
	uintptr_t high;
	size_t index;
	size_t kept;

	/* An empty table has nothing to take. */
	if (table->count == 0)
		return;

	/*
	 * Walks the records that reach into the range, moving those that stay
	 * down to a second index, so that a removal of many moves each once.
	 */
	index = lock_table_index(table, start);
	kept = index;
	while (index < table->count) {
		range = table->ranges[index];
		if (range->start >= end)
			break;
		index++;

		/* A removal of the pending ranges leaves the settled ones. */
		if (pending && (range->flags & VM_LOCK_RANGE_PENDING) == 0) {
			table->ranges[kept++] = range;
			continue;
		}

		/* Takes the part inside the range off the books. */
		range_end = range->start + range->size;
		low = range->start;
		if (low < start)
			low = start;
		high = range_end;
		if (high > end)
			high = end;
		lock_table_charge(range, high - low, freed);
		table->bytes -= high - low;

		/* A part cut out of the middle leaves the right side to the spare record. */
		if (range->start < low && high < range_end) {
			right = *spare;
			if (right == NULL)
				HAL_FATAL("VM lock split with no record for it");
			*spare = NULL;
			*right = *range;
			right->start = high;
			right->size = range_end - high;
			right->next = NULL;

			/* Splits the pages of the object as the range is split. */
			if (range->object != NULL)
				vm_object_lock_cut(range, low, high, right);

			range->size = low - range->start;
			lock_table_place(table, index, right);
			return;
		}

		/* Gives up the pages of the object while the record still says where they are. */
		if (range->object != NULL)
			vm_object_lock_cut(range, low, high, NULL);

		/* A part cut off one end leaves the record with the rest; the whole record goes. */
		if (range->start < low) {
			range->size = low - range->start;
		} else if (high < range_end) {
			range->start = high;
			range->size = range_end - high;
		} else {
			kern_free(range);
			continue;
		}
		table->ranges[kept++] = range;
	}

	/* Moves the records past the range down over the gap. */
	kern_memmove(&table->ranges[kept], &table->ranges[index],
	    (table->count - index) * sizeof(table->ranges[0]));
	table->count -= index - kept;

	/* An emptied table gives its array back. */
	if (table->count == 0) {
		kern_free(table->ranges);
		table->ranges = NULL;
		table->capacity = 0;
	}
}

/*
 * Settles the pending ranges of [start, end) and joins what touches.
 */
void
vm_lock_table_settle(
	struct vm_lock_table *table,
	uintptr_t start,
	uintptr_t end)
{
	struct vm_lock_range *left;
	struct vm_lock_range *right;
	size_t first;
	size_t index;
	size_t kept;
	int pages_join;

	/* An empty table has nothing to settle. */
	if (table->count == 0)
		return;

	/* Takes the pending mark off the records of the range. */
	first = lock_table_index(table, start);
	for (index = first;
	     index < table->count && table->ranges[index]->start < end;
	     index++)
		table->ranges[index]->flags &= ~VM_LOCK_RANGE_PENDING;

	/* Joins the records that touch, from the neighbour before the range to the one after. */
	kept = first;
	if (kept > 0)
		kept--;
	for (index = kept + 1U;
	     index < table->count && table->ranges[index]->start <= end;
	     index++) {
		left = table->ranges[kept];
		right = table->ranges[index];

		/* Asks whether one record can keep the object pages of both. */
		pages_join = lock_table_pages_join(left, right);
		if (left->start + left->size == right->start &&
		    left->flags == right->flags &&
		    pages_join &&
		    left->charge == right->charge &&
		    left->anon == right->anon) {
			/* The left record takes the object pages of the right one. */
			if (left->object != NULL)
				vm_object_lock_join(left, right);
			left->size += right->size;
			kern_free(right);
			continue;
		}
		table->ranges[++kept] = right;
	}

	/* Moves the records past the range down over the gap. */
	kern_memmove(&table->ranges[kept + 1U], &table->ranges[index],
	    (table->count - index) * sizeof(table->ranges[0]));
	table->count -= index - kept - 1U;
}

/* Finds the index of the first range that ends past an address, or the count. */
static size_t
lock_table_index(
	const struct vm_lock_table *table,
	uintptr_t address)
{
	size_t low;
	size_t high;
	size_t middle;

	/* The ends rise with the index, so a search by halves finds it. */
	low = 0;
	high = table->count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (table->ranges[middle]->start + table->ranges[middle]->size > address)
			high = middle;
		else
			low = middle + 1U;
	}

	/* Succeeded: the index, the count when no range ends past the address. */
	return low;
}

/* Puts a record at an index of an array that has room for it. */
static void
lock_table_place(
	struct vm_lock_table *table,
	size_t index,
	struct vm_lock_range *range)
{
	if (table->count >= table->capacity)
		HAL_FATAL("VM lock table has no room");

	/* Moves the records from the index up and puts it in the gap. */
	kern_memmove(&table->ranges[index + 1U], &table->ranges[index],
	    (table->count - index) * sizeof(table->ranges[0]));
	table->ranges[index] = range;
	table->count++;
}

/* Adds what some bytes of a range are booked as. */
static void
lock_table_charge(
	const struct vm_lock_range *range,
	size_t size,
	struct vm_lock_charge *freed)
{
	uint64_t pages;

	/* Counts the pages with what each one is booked as. */
	pages = size / KERN_PAGE_SIZE;
	freed->pages += pages * range->charge;
	freed->anon += pages * range->anon;
}

/* Tells whether the pages two touching records keep in an object make one run. */
static int
lock_table_pages_join(
	const struct vm_lock_range *left,
	const struct vm_lock_range *right)
{
	/* Records of different objects stay apart. */
	if (left->object != right->object)
		return 0;

	/* Records that keep no object have no pages to run on. */
	if (left->object == NULL)
		return 1;

	/* The right one must start in the object where the left one ends. */
	if (left->offset + left->size != right->offset)
		return 0;

	/* A record still being counted stays apart. */
	if (left->counted != left->size)
		return 0;
	if (right->counted != right->size)
		return 0;

	/* Succeeded: one record can keep both. */
	return 1;
}
