/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the table of the locked ranges of an address space
 * (src/kern/vm/vm-lock-table.c): insertion, the search, removal from the
 * ends and the middle, what a removal reports as booked, the settling and
 * merging of pending ranges, and the growth of the array.
 *
 * The named checks give the expected values by hand.  The random check
 * keeps one entry per page beside the table and compares the two after
 * every step.
 *
 * Build and run: sh tests/vm-lock-table-host-test.sh
 */

#include <kern/vmspace.h>
#include <uapi/errno.h>
#include <stdio.h>
#include <stdlib.h>
#include "kern/page.h"
#include "kern/vm/vm-lock-table.h"

/* The address of page number n of the checks. */
#define AT(n)		((uintptr_t)0x10000000U + (uintptr_t)(n) * KERN_PAGE_SIZE)

#define MODEL_PAGES	64U
#define RANDOM_STEPS	40000U

/* What the model keeps for one page. */
struct model_page {
	int locked;
	unsigned flags;
	unsigned charge;
	unsigned anon;
};

static unsigned checks;
static unsigned failures;
static unsigned live;			/* allocations not freed */
static unsigned refuse;			/* allocations still to refuse */
static int fatal_expected;
static void *fatal_jump[5];
static struct model_page model[MODEL_PAGES];
static uint64_t random_state = 0x123456789abcdef1ULL;

/* Reports one failed check with the line it is at. */
#define CHECK(condition) \
	do { \
		checks++; \
		if (!(condition)) { \
			printf("FAIL line %d: %s\n", __LINE__, #condition); \
			failures++; \
		} \
	} while (0)

/* Checks that a statement stops the kernel. */
#define CHECK_FATAL(statement) \
	do { \
		checks++; \
		fatal_expected = 1; \
		if (__builtin_setjmp(fatal_jump) == 0) { \
			statement; \
			printf("FAIL line %d: no fatal stop\n", __LINE__); \
			failures++; \
		} \
		fatal_expected = 0; \
	} while (0)

/* The kernel's fatal stop: the checks that expect one come back from it. */
void
hal_fatal(
	const char *file,
	int line,
	const char *message)
{
	if (fatal_expected)
		__builtin_longjmp(fatal_jump, 1);
	printf("FAIL: HAL_FATAL %s:%d %s\n", file, line, message);
	exit(3);
}

void *
kern_calloc(
	size_t count,
	size_t size)
{
	void *pointer;

	if (refuse != 0) {
		refuse--;
		return NULL;
	}
	pointer = calloc(count, size);
	if (pointer != NULL)
		live++;
	return pointer;
}

void
kern_free(
	void *pointer)
{
	if (pointer == NULL)
		return;
	live--;
	free(pointer);
}

/* A new record for pages [first, past). */
static struct vm_lock_range *
record(
	unsigned first,
	unsigned past,
	unsigned flags,
	unsigned charge,
	unsigned anon)
{
	struct vm_lock_range *range;

	range = kern_calloc(1, sizeof(*range));
	if (range == NULL)
		exit(4);
	range->start = AT(first);
	range->size = AT(past) - AT(first);
	range->flags = flags;
	range->charge = charge;
	range->anon = anon;
	return range;
}

/* Puts a range of pages into a table. */
static void
add(
	struct vm_lock_table *table,
	unsigned first,
	unsigned past,
	unsigned flags,
	unsigned charge,
	unsigned anon)
{
	CHECK(vm_lock_table_room(table, 1) == 0);
	vm_lock_table_insert(table, record(first, past, flags, charge, anon));
}

/* Takes pages [first, past) out with a spare record ready; returns what was booked. */
static struct vm_lock_charge
take(
	struct vm_lock_table *table,
	unsigned first,
	unsigned past,
	int pending)
{
	struct vm_lock_charge freed = { 0, 0 };
	struct vm_lock_range *spare;

	spare = kern_calloc(1, sizeof(*spare));
	CHECK(vm_lock_table_room(table, 1) == 0);
	vm_lock_table_remove(table, AT(first), AT(past), pending, &spare, &freed);
	kern_free(spare);
	return freed;
}

/* Checks that record n holds pages [first, past). */
static void
expect(
	const struct vm_lock_table *table,
	size_t n,
	unsigned first,
	unsigned past,
	int line)
{
	checks++;
	if (n >= table->count || table->ranges[n]->start != AT(first) ||
	    table->ranges[n]->size != AT(past) - AT(first)) {
		printf("FAIL line %d: record %zu is not pages [%u, %u)\n",
		    line, n, first, past);
		failures++;
	}
}

#define EXPECT(table, n, first, past)	expect(table, n, first, past, __LINE__)

/* Frees every record and checks that nothing is left allocated. */
static void
empty(
	struct vm_lock_table *table)
{
	(void)take(table, 0, 100000U, 0);
	CHECK(table->count == 0);
	CHECK(table->ranges == NULL);
	CHECK(table->capacity == 0);
	CHECK(table->bytes == 0);
	CHECK(live == 0);
}

static void
check_insert_and_search(void)
{
	struct vm_lock_table table = { 0 };
	struct vm_lock_range *range;

	/* An empty table. */
	CHECK(vm_lock_table_from(&table, AT(0)) == NULL);
	CHECK(vm_lock_table_covers(&table, AT(0)) == 0);
	CHECK(vm_lock_table_splits(&table, AT(1), AT(2)) == 0);

	/* Out of order, kept sorted. */
	add(&table, 4, 6, 0, 1, 0);
	add(&table, 0, 1, 0, 1, 0);
	add(&table, 8, 11, 0, 1, 0);
	CHECK(table.count == 3);
	CHECK(table.bytes == 6U * KERN_PAGE_SIZE);
	EXPECT(&table, 0, 0, 1);
	EXPECT(&table, 1, 4, 6);
	EXPECT(&table, 2, 8, 11);
	CHECK(vm_lock_table_covers(&table, AT(0)) == 1);
	CHECK(vm_lock_table_covers(&table, AT(1) - 1U) == 1);
	CHECK(vm_lock_table_covers(&table, AT(1)) == 0);
	CHECK(vm_lock_table_covers(&table, AT(3)) == 0);
	CHECK(vm_lock_table_covers(&table, AT(5)) == 1);
	CHECK(vm_lock_table_covers(&table, AT(6)) == 0);
	range = vm_lock_table_from(&table, AT(1));
	CHECK(range != NULL && range->start == AT(4));
	range = vm_lock_table_from(&table, AT(11) - 1U);
	CHECK(range != NULL && range->start == AT(8));
	CHECK(vm_lock_table_from(&table, AT(11)) == NULL);

	/* A record that reaches into another stops the kernel; one that touches does not. */
	CHECK(vm_lock_table_room(&table, 1) == 0);
	range = record(5, 7, 0, 1, 0);
	CHECK_FATAL(vm_lock_table_insert(&table, range));
	kern_free(range);
	range = record(2, 5, 0, 1, 0);
	CHECK_FATAL(vm_lock_table_insert(&table, range));
	kern_free(range);
	add(&table, 1, 4, 0, 1, 0);
	add(&table, 6, 8, 0, 1, 0);
	CHECK(table.count == 5);
	empty(&table);
}

/* Several records go in together, each between the ones already there. */
static void
check_insert_list(void)
{
	struct vm_lock_table table = { 0 };
	struct vm_lock_range *list;
	struct vm_lock_range *range;
	struct vm_lock_range *other;
	size_t n;

	add(&table, 4, 6, 0, 1, 0);
	add(&table, 10, 12, 0, 1, 0);

	/* In falling order: above, between, just above a record and below all. */
	list = record(0, 1, 0, 1, 0);
	range = record(6, 7, 0, 1, 0);
	range->next = list;
	list = range;
	range = record(8, 9, 0, 1, 0);
	range->next = list;
	list = range;
	range = record(14, 15, 0, 1, 0);
	range->next = list;
	list = range;
	CHECK(vm_lock_table_room(&table, 4) == 0);
	vm_lock_table_insert(&table, list);
	CHECK(table.count == 6);
	CHECK(table.bytes == 8U * KERN_PAGE_SIZE);
	EXPECT(&table, 0, 0, 1);
	EXPECT(&table, 1, 4, 6);
	EXPECT(&table, 2, 6, 7);
	EXPECT(&table, 3, 8, 9);
	EXPECT(&table, 4, 10, 12);
	EXPECT(&table, 5, 14, 15);
	for (n = 0; n < table.count; n++)
		CHECK(table.ranges[n]->next == NULL);

	/* A list that overlaps itself, or rises, stops the kernel before anything moves. */
	CHECK(vm_lock_table_room(&table, 2) == 0);
	range = record(2, 4, 0, 1, 0);
	other = record(1, 3, 0, 1, 0);
	range->next = other;
	CHECK_FATAL(vm_lock_table_insert(&table, range));
	kern_free(range);
	kern_free(other);
	range = record(1, 2, 0, 1, 0);
	other = record(2, 3, 0, 1, 0);
	range->next = other;
	CHECK_FATAL(vm_lock_table_insert(&table, range));
	kern_free(range);
	kern_free(other);

	/* So does a later record of the list that reaches into one of the table. */
	range = record(16, 17, 0, 1, 0);
	other = record(11, 13, 0, 1, 0);
	range->next = other;
	CHECK_FATAL(vm_lock_table_insert(&table, range));
	kern_free(range);
	kern_free(other);
	CHECK(table.count == 6);
	CHECK(table.bytes == 8U * KERN_PAGE_SIZE);
	EXPECT(&table, 4, 10, 12);
	empty(&table);
}

static void
check_settle(void)
{
	struct vm_lock_table table = { 0 };

	/* Two pending ranges and the settled neighbour after them become one. */
	add(&table, 4, 6, 0, 1, 0);
	add(&table, 0, 2, VM_LOCK_RANGE_PENDING, 1, 0);
	add(&table, 2, 4, VM_LOCK_RANGE_PENDING, 1, 0);
	vm_lock_table_settle(&table, AT(0), AT(4));
	CHECK(table.count == 1);
	EXPECT(&table, 0, 0, 6);
	CHECK(table.count == 1 && table.ranges[0]->flags == 0);
	CHECK(table.bytes == 6U * KERN_PAGE_SIZE);
	empty(&table);

	/* The settled neighbour before joins too. */
	add(&table, 0, 2, 0, 1, 1);
	add(&table, 2, 4, VM_LOCK_RANGE_PENDING, 1, 1);
	add(&table, 4, 5, 0, 1, 1);
	vm_lock_table_settle(&table, AT(2), AT(4));
	CHECK(table.count == 1);
	EXPECT(&table, 0, 0, 5);
	empty(&table);

	/* A different charge, anon or a gap keeps records apart. */
	add(&table, 0, 1, VM_LOCK_RANGE_PENDING, 1, 0);
	add(&table, 1, 2, VM_LOCK_RANGE_PENDING, 2, 0);
	add(&table, 2, 3, VM_LOCK_RANGE_PENDING, 2, 1);
	add(&table, 4, 5, VM_LOCK_RANGE_PENDING, 2, 1);
	vm_lock_table_settle(&table, AT(0), AT(5));
	CHECK(table.count == 4);
	empty(&table);

	/* Only the range asked for loses the mark, and a marked neighbour stays apart. */
	add(&table, 0, 1, VM_LOCK_RANGE_PENDING, 1, 0);
	add(&table, 1, 2, VM_LOCK_RANGE_PENDING, 1, 0);
	add(&table, 2, 3, VM_LOCK_RANGE_PENDING, 1, 0);
	vm_lock_table_settle(&table, AT(1), AT(2));
	CHECK(table.count == 3);
	CHECK(table.count == 3 &&
	    table.ranges[0]->flags == VM_LOCK_RANGE_PENDING &&
	    table.ranges[1]->flags == 0 &&
	    table.ranges[2]->flags == VM_LOCK_RANGE_PENDING);
	empty(&table);
}

static void
check_remove(void)
{
	struct vm_lock_table table = { 0 };
	struct vm_lock_charge freed;
	struct vm_lock_range *spare;

	/* The middle: two parts, three pages booked twice, three of them anonymous. */
	add(&table, 0, 8, 0, 2, 1);
	spare = kern_calloc(1, sizeof(*spare));
	freed.pages = 0;
	freed.anon = 0;
	CHECK(vm_lock_table_room(&table, 1) == 0);
	vm_lock_table_remove(&table, AT(2), AT(5), 0, &spare, &freed);
	CHECK(spare == NULL);
	CHECK(freed.pages == 6 && freed.anon == 3);
	CHECK(table.count == 2);
	EXPECT(&table, 0, 0, 2);
	EXPECT(&table, 1, 5, 8);
	CHECK(table.count == 2 && table.ranges[1]->charge == 2 &&
	    table.ranges[1]->anon == 1);
	CHECK(table.bytes == 5U * KERN_PAGE_SIZE);
	empty(&table);

	/* A cut in the middle with no record for the second part stops the kernel. */
	add(&table, 0, 3, 0, 1, 0);
	spare = NULL;
	freed.pages = 0;
	freed.anon = 0;
	CHECK_FATAL(vm_lock_table_remove(&table, AT(1), AT(2), 0, &spare,
	    &freed));
	/* The stop left the books half made; put them right and empty the table. */
	table.bytes = table.ranges[0]->size;
	empty(&table);

	/* The left end, then the right end; the spare record is not used. */
	add(&table, 2, 6, 0, 1, 1);
	spare = kern_calloc(1, sizeof(*spare));
	freed.pages = 0;
	freed.anon = 0;
	vm_lock_table_remove(&table, AT(0), AT(3), 0, &spare, &freed);
	CHECK(spare != NULL);
	CHECK(freed.pages == 1 && freed.anon == 1);
	EXPECT(&table, 0, 3, 6);
	vm_lock_table_remove(&table, AT(5), AT(10), 0, &spare, &freed);
	CHECK(spare != NULL);
	CHECK(freed.pages == 2 && freed.anon == 2);
	EXPECT(&table, 0, 3, 5);
	CHECK(table.count == 1 && table.bytes == 2U * KERN_PAGE_SIZE);
	kern_free(spare);
	empty(&table);

	/* Over several ranges: 1 + 2 + 2 + 1 pages. */
	add(&table, 0, 2, 0, 1, 0);
	add(&table, 4, 6, 0, 1, 0);
	add(&table, 8, 10, 0, 1, 0);
	add(&table, 12, 14, 0, 1, 0);
	freed = take(&table, 1, 13, 0);
	CHECK(freed.pages == 6 && freed.anon == 0);
	CHECK(table.count == 2);
	EXPECT(&table, 0, 0, 1);
	EXPECT(&table, 1, 13, 14);
	empty(&table);

	/* The pending ranges only. */
	add(&table, 0, 2, 0, 2, 0);
	add(&table, 2, 4, VM_LOCK_RANGE_PENDING, 2, 0);
	add(&table, 6, 8, VM_LOCK_RANGE_PENDING, 2, 0);
	freed = take(&table, 0, 8, 1);
	CHECK(freed.pages == 8 && freed.anon == 0);
	CHECK(table.count == 1);
	EXPECT(&table, 0, 0, 2);
	CHECK(table.bytes == 2U * KERN_PAGE_SIZE);
	empty(&table);
}

static void
check_splits(void)
{
	struct vm_lock_table table = { 0 };

	add(&table, 4, 8, 0, 1, 0);
	CHECK(vm_lock_table_splits(&table, AT(5), AT(7)) == 1);
	CHECK(vm_lock_table_splits(&table, AT(4), AT(7)) == 0);
	CHECK(vm_lock_table_splits(&table, AT(5), AT(8)) == 0);
	CHECK(vm_lock_table_splits(&table, AT(4), AT(8)) == 0);
	CHECK(vm_lock_table_splits(&table, AT(3), AT(9)) == 0);
	CHECK(vm_lock_table_splits(&table, AT(8), AT(9)) == 0);
	CHECK(vm_lock_table_splits(&table, AT(0), AT(2)) == 0);
	CHECK(vm_lock_table_splits(&table, AT(7), AT(9)) == 0);
	empty(&table);

	/* Two ranges that touch are not one. */
	add(&table, 0, 2, 0, 1, 0);
	add(&table, 2, 4, 0, 1, 0);
	CHECK(vm_lock_table_splits(&table, AT(1), AT(3)) == 0);
	empty(&table);
}

static void
check_room(void)
{
	struct vm_lock_table table = { 0 };
	struct vm_lock_range **ranges;
	unsigned n;

	/* The first array holds eight records. */
	refuse = 1;
	CHECK(vm_lock_table_room(&table, 1) == ENOMEM);
	CHECK(table.ranges == NULL && table.capacity == 0 && table.count == 0);
	for (n = 0; n < 8; n++)
		add(&table, n * 2U, n * 2U + 1U, 0, 1, 0);
	CHECK(table.capacity == 8);

	/* Room that is there asks for no memory. */
	refuse = 1;
	CHECK(vm_lock_table_room(&table, 0) == 0);
	CHECK(refuse == 1);

	/* A refused growth changes nothing. */
	ranges = table.ranges;
	CHECK(vm_lock_table_room(&table, 1) == ENOMEM);
	CHECK(table.ranges == ranges && table.capacity == 8 && table.count == 8);
	EXPECT(&table, 7, 14, 15);

	/* It doubles until the records asked for fit. */
	CHECK(vm_lock_table_room(&table, 1) == 0);
	CHECK(table.capacity == 16);
	CHECK(vm_lock_table_room(&table, 60) == 0);
	CHECK(table.capacity == 128);
	EXPECT(&table, 0, 0, 1);
	EXPECT(&table, 7, 14, 15);
	empty(&table);
}

/* The next number of a fixed sequence. */
static unsigned
next_random(
	unsigned below)
{
	random_state ^= random_state << 13;
	random_state ^= random_state >> 7;
	random_state ^= random_state << 17;
	return (unsigned)((random_state >> 11) % below);
}

/* Compares the table with the model. */
static int
matches(
	const struct vm_lock_table *table)
{
	const struct vm_lock_range *range;
	uint64_t bytes;
	uintptr_t previous;
	unsigned page;
	unsigned held;
	size_t n;

	/* Sorted, never overlapping, every page as the model has it. */
	bytes = 0;
	previous = 0;
	held = 0;
	for (n = 0; n < table->count; n++) {
		range = table->ranges[n];
		if (range->size == 0 || range->start < previous)
			return 0;
		previous = range->start + range->size;
		bytes += range->size;
		for (page = 0; page < MODEL_PAGES; page++) {
			if (AT(page) < range->start || AT(page) >= previous)
				continue;
			held++;
			if (!model[page].locked ||
			    model[page].flags != range->flags ||
			    model[page].charge != range->charge ||
			    model[page].anon != range->anon)
				return 0;
		}
	}
	if (bytes != table->bytes || bytes != (uint64_t)held * KERN_PAGE_SIZE)
		return 0;

	/* Every locked page is found. */
	for (page = 0; page < MODEL_PAGES; page++)
		if (vm_lock_table_covers(table, AT(page)) != model[page].locked)
			return 0;
	return 1;
}

/* Tells whether two records that touch at a page of [first, past] could have been one. */
static int
unmerged(
	const struct vm_lock_table *table,
	unsigned first,
	unsigned past)
{
	const struct vm_lock_range *left;
	const struct vm_lock_range *right;
	size_t n;

	for (n = 0; n + 1U < table->count; n++) {
		left = table->ranges[n];
		right = table->ranges[n + 1U];
		if (left->start + left->size != right->start ||
		    left->flags != right->flags ||
		    left->charge != right->charge || left->anon != right->anon)
			continue;
		if (right->start >= AT(first) && right->start <= AT(past))
			return 1;
	}
	return 0;
}

/* Tells whether one record reaches past [first, past) on both sides. */
static int
cut_in_two(
	const struct vm_lock_table *table,
	unsigned first,
	unsigned past,
	int pending)
{
	const struct vm_lock_range *range;
	size_t n;

	for (n = 0; n < table->count; n++) {
		range = table->ranges[n];
		if (range->start < AT(first) &&
		    range->start + range->size > AT(past))
			return !pending ||
			    (range->flags & VM_LOCK_RANGE_PENDING) != 0;
	}
	return 0;
}

static void
check_random(void)
{
	struct vm_lock_table table = { 0 };
	struct vm_lock_charge freed;
	struct vm_lock_range *spare;
	uint64_t pages;
	uint64_t anon;
	unsigned step;
	unsigned first;
	unsigned past;
	unsigned page;
	unsigned flags;
	unsigned charge;
	unsigned anonymous;
	int pending;
	int split;

	for (step = 0; step < RANDOM_STEPS; step++) {
		first = next_random(MODEL_PAGES);
		past = first + 1U + next_random(MODEL_PAGES - first < 12U ?
		    MODEL_PAGES - first : 12U);
		switch (next_random(3)) {
		case 0:
			/* Adds a range over the first run of free pages from there. */
			if (model[first].locked)
				break;
			for (page = first + 1U; page < past; page++)
				if (model[page].locked)
					break;
			past = page;
			flags = next_random(2) ? VM_LOCK_RANGE_PENDING : 0U;
			charge = 1U + next_random(2);
			anonymous = next_random(2);
			add(&table, first, past, flags, charge, anonymous);
			for (page = first; page < past; page++) {
				model[page].locked = 1;
				model[page].flags = flags;
				model[page].charge = charge;
				model[page].anon = anonymous;
			}
			break;
		case 1:
			/* Removes. */
			pending = next_random(2) != 0;
			split = cut_in_two(&table, first, past, pending);
			CHECK(vm_lock_table_splits(&table, AT(first), AT(past)) ==
			    cut_in_two(&table, first, past, 0));
			pages = 0;
			anon = 0;
			for (page = first; page < past; page++) {
				if (!model[page].locked || (pending &&
				    (model[page].flags & VM_LOCK_RANGE_PENDING) == 0))
					continue;
				pages += model[page].charge;
				anon += model[page].anon;
				model[page].locked = 0;
			}
			spare = kern_calloc(1, sizeof(*spare));
			freed.pages = 0;
			freed.anon = 0;
			CHECK(vm_lock_table_room(&table, 1) == 0);
			vm_lock_table_remove(&table, AT(first), AT(past), pending,
			    &spare, &freed);
			CHECK(freed.pages == pages);
			CHECK(freed.anon == anon);
			CHECK((spare == NULL) == split);
			kern_free(spare);
			break;
		default:
			/* Settles. */
			for (page = first; page < past; page++)
				model[page].flags = 0;
			/* A record that reaches out of the range loses the mark as a whole. */
			for (page = first; page > 0 && model[first].locked &&
			    vm_lock_table_covers(&table, AT(page - 1U)); page--) {
				const struct vm_lock_range *range;

				range = vm_lock_table_from(&table, AT(first));
				if (AT(page - 1U) < range->start)
					break;
				model[page - 1U].flags = 0;
			}
			for (page = past; page < MODEL_PAGES &&
			    model[past - 1U].locked; page++) {
				const struct vm_lock_range *range;

				range = vm_lock_table_from(&table, AT(past - 1U));
				if (AT(page) >= range->start + range->size)
					break;
				model[page].flags = 0;
			}
			vm_lock_table_settle(&table, AT(first), AT(past));
			CHECK(!unmerged(&table, first, past));
			break;
		}
		if (!matches(&table)) {
			printf("FAIL: the table and the model differ at step %u\n",
			    step);
			failures++;
			break;
		}
		checks++;
	}
	empty(&table);
}

int
main(void)
{
	check_insert_and_search();
	check_insert_list();
	check_settle();
	check_remove();
	check_splits();
	check_room();
	check_random();
	printf("vm-lock-table-host-test: %u checks, %u failed\n", checks,
	    failures);
	return failures != 0;
}
