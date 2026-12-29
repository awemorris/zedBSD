/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks how the locked ranges of address spaces keep the pages of an object:
 * counting a range in batches, cutting it, joining two, the marks of pages
 * that enter and leave the object's index, and the removal and merging of the
 * table of locked ranges.
 *
 * The kernel source src/kern/vm/object-page.c is included into this file, and
 * vm-lock-table.c and vm-lock-tree.c are linked with it.  The object lock is
 * a stub that calls a hook whenever it is released, so a check can add and
 * remove pages between the batches of one operation and recount the marks.
 *
 * The named checks give the expected marks by hand.  The random check keeps
 * one entry per locked address page beside the table and works out from it
 * which pages of the objects must be marked.
 *
 * Build and run: sh tests/vm-object-lock-host-test.sh
 */

#include "object-page.c"

#include <stdio.h>
#include <stdlib.h>
#include "kern/vm/vm-lock-table.h"
#include "kern/vm/vm-lock-tree.h"

/* The byte offset of page number n of an object. */
#define AT(n)		((uint64_t)(n) * KERN_PAGE_SIZE)

/* The address of page number n of the address space. */
#define VA(n)		((uintptr_t)0x10000000U + (uintptr_t)(n) * KERN_PAGE_SIZE)

#define OBJECTS		2U
#define OBJECT_PAGES	6000U
#define MODEL_VPAGES	4000U
#define TREE_NODES	20000U
#define RANDOM_STEPS	3000U

/* What the model keeps for one locked address page. */
struct model_page {
	int locked;
	int object;		/* index of the object, or -1 for none */
	unsigned offset;	/* page of the object the address page holds */
	int counted;
	int pending;
};

static unsigned checks;
static unsigned failures;
static unsigned unlocks;		/* releases of an object lock */

/* Called after an object lock is released; NULL when no check wants it. */
static void (*unlock_hook)(void);
static int in_hook;

static struct vm_object objects[OBJECTS];
static struct vm_object_page *pages[OBJECTS];	/* OBJECT_PAGES descriptors each */
static unsigned char resident[OBJECTS][OBJECT_PAGES];

static struct vm_lock_table table;
static struct model_page model[MODEL_VPAGES];

static struct vm_lock_range *nodes[TREE_NODES];
static unsigned node_count;

static uint64_t random_state = 0x123456789abcdef1ULL;

/* Reports one failed check with the line it is at. */
#define CHECK(condition) \
	do { \
		checks++; \
		if (!(condition)) { \
			printf("FAIL line %d: %s\n", __LINE__, #condition); \
			failures++; \
			if (failures > 20U) \
				exit(1); \
		} \
	} while (0)

/* The kernel's fatal stop. */
void
hal_fatal(
	const char *file,
	int line,
	const char *message)
{
	printf("FAIL: HAL_FATAL %s:%d %s\n", file, line, message);
	exit(3);
}

void *
kern_calloc(
	size_t count,
	size_t size)
{
	return calloc(count, size);
}

void
kern_free(
	void *pointer)
{
	free(pointer);
}

unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	if (lock->held.value != 0) {
		printf("FAIL: object lock taken twice\n");
		exit(3);
	}
	lock->held.value = 1;
	return 0;
}

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long irq)
{
	(void)irq;
	if (lock->held.value == 0) {
		printf("FAIL: object lock released while free\n");
		exit(3);
	}
	lock->held.value = 0;
	unlocks++;
	if (unlock_hook != NULL && !in_hook) {
		in_hook = 1;
		unlock_hook();
		in_hook = 0;
	}
}

/* A number that looks random but is the same on every run. */
static unsigned
random_below(
	unsigned limit)
{
	random_state ^= random_state << 13;
	random_state ^= random_state >> 7;
	random_state ^= random_state << 17;
	return (unsigned)(random_state % limit);
}

/* Puts page number n of an object into its index. */
static void
page_in(
	unsigned object,
	unsigned n)
{
	struct vm_object_page *page;

	page = &pages[object][n];
	memset(page, 0, sizeof(*page));
	page->owner = &objects[object];
	page->offset = (off_t)AT(n);
	vm_object_page_index_insert(&objects[object], page);
	resident[object][n] = 1;
}

/* Takes page number n of an object out of its index. */
static void
page_out(
	unsigned object,
	unsigned n)
{
	vm_object_page_index_remove(&objects[object], &pages[object][n]);
	resident[object][n] = 0;
	CHECK(pages[object][n].locked == 0);
}

/* Forgets every object, page, range and model entry. */
static void
reset(
	void)
{
	unsigned object;
	size_t index;

	unlock_hook = NULL;
	for (index = 0; index < table.count; index++)
		free(table.ranges[index]);
	free(table.ranges);
	memset(&table, 0, sizeof(table));
	memset(model, 0, sizeof(model));
	for (object = 0; object < OBJECTS; object++) {
		memset(&objects[object], 0, sizeof(objects[object]));
		objects[object].flags = VM_OBJECT_ANONYMOUS;
		memset(resident[object], 0, sizeof(resident[object]));
	}
}

/* Collects the records of a tree in order, checking it on the way. */
static void
walk(
	struct vm_lock_range *node,
	unsigned *height,
	uint64_t *end)
{
	unsigned left_height;
	unsigned right_height;
	uint64_t left_end;
	uint64_t right_end;
	uint64_t highest;

	if (node == NULL) {
		*height = 0;
		*end = 0;
		return;
	}

	walk(node->tree_left, &left_height, &left_end);
	if (node_count < TREE_NODES)
		nodes[node_count] = node;
	node_count++;
	walk(node->tree_right, &right_height, &right_end);

	highest = node->offset + node->counted;
	if (left_end > highest)
		highest = left_end;
	if (right_end > highest)
		highest = right_end;
	CHECK(node->tree_end == highest);
	CHECK(node->counted != 0);
	CHECK(left_height <= right_height + 1U);
	CHECK(right_height <= left_height + 1U);
	*height = 1U + (left_height > right_height ? left_height : right_height);
	CHECK(node->tree_height == *height);
	*end = highest;
}

/*
 * Recounts an object: the tree is in order and balanced, every page in the
 * index is marked exactly when a record of the tree covers it, a page out of
 * the index is not marked, and the two counts agree.  When the table's
 * operation has ended, the tree holds exactly the table's counted records.
 */
static void
check_object(
	unsigned object,
	int settled)
{
	struct vm_lock_range *range;
	unsigned height;
	uint64_t end;
	unsigned index;
	unsigned n;
	unsigned locked_count;
	unsigned resident_count;
	unsigned expected_nodes;
	unsigned found;
	int covered;

	node_count = 0;
	walk(objects[object].lock_tree, &height, &end);
	CHECK(node_count <= TREE_NODES);

	/* The order of the records is by offset, then by address. */
	for (index = 1; index < node_count; index++) {
		CHECK(nodes[index - 1U]->offset < nodes[index]->offset ||
		    (nodes[index - 1U]->offset == nodes[index]->offset &&
		     (uintptr_t)nodes[index - 1U] < (uintptr_t)nodes[index]));
	}

	locked_count = 0;
	resident_count = 0;
	for (n = 0; n < OBJECT_PAGES; n++) {
		if (!resident[object][n])
			continue;
		resident_count++;
		covered = 0;
		for (index = 0; index < node_count; index++) {
			if (AT(n) >= nodes[index]->offset &&
			    AT(n) < nodes[index]->offset + nodes[index]->counted)
				covered = 1;
		}
		CHECK((int)pages[object][n].locked == covered);
		if (pages[object][n].locked)
			locked_count++;
		if (failures != 0)
			return;
	}
	CHECK(objects[object].resident_pages == resident_count);
	CHECK(objects[object].locked_pages == locked_count);

	if (!settled)
		return;

	expected_nodes = 0;
	for (index = 0; index < table.count; index++) {
		range = table.ranges[index];
		CHECK(range->counted <= range->size);
		if (range->object != &objects[object] || range->counted == 0)
			continue;
		expected_nodes++;
		found = 0;
		for (n = 0; n < node_count; n++) {
			if (nodes[n] == range)
				found++;
		}
		CHECK(found == 1U);
	}
	CHECK(node_count == expected_nodes);
}

/* Recounts every object. */
static void
check_all(
	int settled)
{
	unsigned object;

	for (object = 0; object < OBJECTS; object++)
		check_object(object, settled);
}

/* Puts a range of address pages that keeps pages of an object into the table. */
static struct vm_lock_range *
add_range(
	unsigned first,
	unsigned past,
	int object,
	unsigned offset,
	unsigned flags)
{
	struct vm_lock_range *range;

	range = calloc(1, sizeof(*range));
	if (range == NULL)
		exit(4);
	range->start = VA(first);
	range->size = VA(past) - VA(first);
	range->flags = flags;
	range->charge = 1;
	if (object >= 0) {
		range->object = &objects[object];
		range->offset = AT(offset);
	}
	if (vm_lock_table_room(&table, 1) != 0)
		exit(4);
	vm_lock_table_insert(&table, range);
	return range;
}

/* Counts a range to its end, as mlock() does. */
static void
extend_all(
	struct vm_lock_range *range)
{
	while (range->counted < range->size)
		vm_object_lock_extend(range);
}

/* Removes address pages [first, past) from the table. */
static void
remove_pages(
	unsigned first,
	unsigned past,
	int pending)
{
	struct vm_lock_range *spare;
	struct vm_lock_charge freed;

	memset(&freed, 0, sizeof(freed));
	spare = calloc(1, sizeof(*spare));
	if (spare == NULL || vm_lock_table_room(&table, 1) != 0)
		exit(4);
	vm_lock_table_remove(&table, VA(first), VA(past), pending, &spare, &freed);
	free(spare);
}

/* Whether page n of object 0 is marked as it should be. */
static int
marked(
	unsigned n)
{
	return (int)pages[0][n].locked;
}

/* Page numbers of pages that are not resident are not marked. */
static void
check_basics(
	void)
{
	unsigned n;

	reset();
	for (n = 0; n < 10U; n++)
		page_in(0, n);
	CHECK(objects[0].locked_pages == 0);
	CHECK(marked(5) == 0);
	page_out(0, 5);
	check_all(1);
}

/* A large range is counted a batch at a time. */
static void
check_extend_batches(
	void)
{
	struct vm_lock_range *range;
	unsigned n;

	reset();
	for (n = 0; n < 1200U; n++)
		page_in(0, n);
	range = add_range(0, 1200, 0, 0, 0);

	vm_object_lock_extend(range);
	CHECK(range->counted == AT(512));
	CHECK(objects[0].locked_pages == 512U);
	CHECK(marked(511) == 1);
	CHECK(marked(512) == 0);
	check_all(1);

	vm_object_lock_extend(range);
	CHECK(range->counted == AT(1024));
	CHECK(objects[0].locked_pages == 1024U);

	vm_object_lock_extend(range);
	CHECK(range->counted == AT(1200));
	CHECK(objects[0].locked_pages == 1200U);
	check_all(1);
}

/* Holes cost nothing: a sparse object is counted in one call. */
static void
check_extend_sparse(
	void)
{
	struct vm_lock_range *range;
	unsigned n;

	reset();
	page_in(0, 0);
	page_in(0, 1000);
	page_in(0, 2000);
	page_in(0, 5000);
	range = add_range(0, 6000, 0, 0, 0);
	vm_object_lock_extend(range);
	CHECK(range->counted == AT(6000));
	CHECK(objects[0].locked_pages == 4U);
	check_all(1);

	/* 600 pages three apart: the 513th is at page 1536. */
	reset();
	for (n = 0; n < 600U; n++)
		page_in(0, n * 3U);
	range = add_range(0, 3000, 0, 0, 0);
	vm_object_lock_extend(range);
	CHECK(range->counted == AT(1536));
	CHECK(objects[0].locked_pages == 512U);
	vm_object_lock_extend(range);
	CHECK(range->counted == AT(3000));
	CHECK(objects[0].locked_pages == 600U);
	check_all(1);
}

/* A page that enters the index is marked only inside what is counted. */
static void
check_index(
	void)
{
	struct vm_lock_range *range;
	unsigned n;

	reset();
	for (n = 0; n < 1200U; n++)
		page_in(0, n);
	range = add_range(0, 1200, 0, 0, 0);
	vm_object_lock_extend(range);

	page_out(0, 100);
	CHECK(objects[0].locked_pages == 511U);
	page_in(0, 100);
	CHECK(marked(100) == 1);
	CHECK(objects[0].locked_pages == 512U);

	/* Page 700 is in the range but past what is counted. */
	page_out(0, 700);
	page_in(0, 700);
	CHECK(marked(700) == 0);
	check_all(1);

	extend_all(range);
	CHECK(marked(700) == 1);
	page_out(0, 700);
	page_in(0, 700);
	CHECK(marked(700) == 1);
	check_all(1);
}

/*
 * Cuts the pages [from, to) of a range of 1500 pages at object page 20, with
 * the range counted by "extends" batches, and checks what stays.
 */
static void
cut_case(
	unsigned extends,
	unsigned from,
	unsigned to)
{
	struct vm_lock_range *range;
	struct vm_lock_range *part;
	unsigned n;
	unsigned counted;
	unsigned left;
	unsigned right;
	unsigned parts;
	unsigned step;
	size_t index;
	int expected;

	reset();
	for (n = 0; n < 1540U; n++)
		page_in(0, n);
	range = add_range(0, 1500, 0, 20, 0);
	for (step = 0; step < extends; step++)
		vm_object_lock_extend(range);
	counted = extends * 512U;
	if (counted > 1500U)
		counted = 1500U;
	CHECK(range->counted == AT(counted));

	remove_pages(from, to, 0);
	check_all(1);

	/* The pages counted and outside the removal stay marked. */
	for (n = 0; n < 1540U; n++) {
		expected = 0;
		if (n >= 20U && n < 20U + counted && (n < 20U + from || n >= 20U + to))
			expected = 1;
		if (marked(n) != expected) {
			printf("page %u extends %u cut [%u, %u)\n", n, extends, from, to);
			CHECK(marked(n) == expected);
			return;
		}
	}

	/* What each record left in the table counts and where it starts. */
	left = counted < from ? counted : from;
	right = counted > to ? counted - to : 0;
	parts = (from != 0 ? 1U : 0U) + (to != 1500U ? 1U : 0U);
	CHECK(table.count == parts);
	index = 0;
	if (from != 0 && table.count > index) {
		part = table.ranges[index++];
		CHECK(part->start == VA(0));
		CHECK(part->size == VA(from) - VA(0));
		CHECK(part->offset == AT(20));
		CHECK(part->counted == AT(left));
	}
	if (to != 1500U && table.count > index) {
		part = table.ranges[index];
		CHECK(part->start == VA(to));
		CHECK(part->size == VA(1500) - VA(to));
		CHECK(part->offset == AT(20 + to));
		CHECK(part->counted == AT(right));
	}

	/* The parts that stay can still be counted to the end. */
	for (index = 0; index < table.count; index++)
		extend_all(table.ranges[index]);
	check_all(1);
	for (n = 0; n < 1540U; n++) {
		expected = 0;
		if (n >= 20U && n < 1520U && (n < 20U + from || n >= 20U + to))
			expected = 1;
		if (marked(n) != expected) {
			printf("page %u after extend, cut [%u, %u)\n", n, from, to);
			CHECK(marked(n) == expected);
			return;
		}
	}
}

/* Cuts of the head, the tail, the middle and the whole, counted in 0, 1 or 3 batches. */
static void
check_cuts(
	void)
{
	static const unsigned extends[] = {0, 1, 3};
	unsigned i;

	for (i = 0; i < 3U; i++) {
		cut_case(extends[i], 0, 300);
		cut_case(extends[i], 1200, 1500);
		cut_case(extends[i], 600, 900);
		cut_case(extends[i], 400, 700);
		cut_case(extends[i], 0, 1500);
		cut_case(extends[i], 0, 700);
		cut_case(extends[i], 700, 1500);
		if (failures != 0)
			return;
	}
}

/* A cut releases the lock between batches of 512 pages. */
static void
check_cut_releases(
	void)
{
	struct vm_lock_range *range;
	unsigned n;

	/* 1500 counted pages: batches of 512, 512 and 476. */
	reset();
	for (n = 0; n < 1500U; n++)
		page_in(0, n);
	range = add_range(0, 1500, 0, 0, 0);
	extend_all(range);
	unlocks = 0;
	remove_pages(0, 1500, 0);
	CHECK(unlocks == 3U);
	CHECK(objects[0].locked_pages == 0);
	CHECK(objects[0].lock_tree == NULL);

	/* 1024 counted pages: batches of 512 and 512. */
	reset();
	for (n = 0; n < 1500U; n++)
		page_in(0, n);
	range = add_range(0, 1500, 0, 0, 0);
	vm_object_lock_extend(range);
	vm_object_lock_extend(range);
	unlocks = 0;
	remove_pages(0, 1500, 0);
	CHECK(unlocks == 2U);
	CHECK(objects[0].locked_pages == 0);

	/* Nothing counted: one hold. */
	reset();
	for (n = 0; n < 1500U; n++)
		page_in(0, n);
	(void)add_range(0, 1500, 0, 0, 0);
	unlocks = 0;
	remove_pages(0, 1500, 0);
	CHECK(unlocks == 1U);
}

/* Adds and removes pages while a cut has let go of the lock. */
static void
toggle_pages(
	void)
{
	unsigned step;
	unsigned n;

	check_all(0);
	for (step = 0; step < 40U; step++) {
		n = random_below(1800);
		if (resident[0][n])
			page_out(0, n);
		else
			page_in(0, n);
	}
	check_all(0);
}

/* Pages come and go between the batches of a cut. */
static void
check_cut_with_changes(
	void)
{
	struct vm_lock_range *keep;
	struct vm_lock_range *cut;
	unsigned n;

	reset();
	for (n = 0; n < 1800U; n++) {
		if (n % 5U != 0)
			page_in(0, n);
	}
	cut = add_range(0, 1800, 0, 0, 0);
	keep = add_range(2000, 2200, 0, 600, 0);
	extend_all(cut);
	extend_all(keep);
	check_all(1);

	unlock_hook = toggle_pages;
	remove_pages(0, 1800, 0);
	unlock_hook = NULL;
	check_all(1);

	/* Only the second range still keeps pages: [600, 800). */
	for (n = 0; n < 1800U; n++) {
		if (!resident[0][n])
			continue;
		CHECK(marked(n) == (n >= 600U && n < 800U));
		if (failures != 0)
			return;
	}
}

/* Two ranges that keep the same pages. */
static void
check_shared_pages(
	void)
{
	struct vm_lock_range *first;
	struct vm_lock_range *second;
	unsigned n;

	reset();
	for (n = 0; n < 200U; n++)
		page_in(0, n);
	first = add_range(0, 100, 0, 0, 0);
	second = add_range(500, 600, 0, 50, 0);
	extend_all(first);
	extend_all(second);
	CHECK(objects[0].locked_pages == 150U);
	check_all(1);

	remove_pages(0, 100, 0);
	CHECK(marked(0) == 0);
	CHECK(marked(49) == 0);
	CHECK(marked(50) == 1);
	CHECK(marked(99) == 1);
	CHECK(objects[0].locked_pages == 100U);
	check_all(1);

	remove_pages(500, 600, 0);
	CHECK(objects[0].locked_pages == 0);
	CHECK(objects[0].lock_tree == NULL);
	check_all(1);
}

/* Two touching ranges become one; other neighbours stay two. */
static void
check_join(
	void)
{
	struct vm_lock_range *left;
	struct vm_lock_range *right;
	unsigned n;

	reset();
	for (n = 0; n < 100U; n++)
		page_in(0, n);
	left = add_range(0, 10, 0, 0, VM_LOCK_RANGE_PENDING);
	right = add_range(10, 30, 0, 10, VM_LOCK_RANGE_PENDING);
	extend_all(left);
	extend_all(right);
	vm_lock_table_settle(&table, VA(0), VA(30));
	CHECK(table.count == 1U);
	CHECK(table.ranges[0]->size == VA(30) - VA(0));
	CHECK(table.ranges[0]->counted == AT(30));
	CHECK(table.ranges[0]->offset == 0);
	CHECK(objects[0].locked_pages == 30U);
	check_all(1);

	/* Addresses touch but the pages in the object do not. */
	reset();
	for (n = 0; n < 200U; n++)
		page_in(0, n);
	extend_all(add_range(0, 10, 0, 0, 0));
	extend_all(add_range(10, 20, 0, 100, 0));
	vm_lock_table_settle(&table, VA(0), VA(20));
	CHECK(table.count == 2U);
	check_all(1);

	/* The pages continue but in another object. */
	reset();
	for (n = 0; n < 20U; n++) {
		page_in(0, n);
		page_in(1, n);
	}
	extend_all(add_range(0, 10, 0, 0, 0));
	extend_all(add_range(10, 20, 1, 10, 0));
	vm_lock_table_settle(&table, VA(0), VA(20));
	CHECK(table.count == 2U);
	check_all(1);

	/* A range with no object next to one with an object, both ways. */
	reset();
	for (n = 0; n < 20U; n++)
		page_in(0, n);
	(void)add_range(0, 10, -1, 0, 0);
	extend_all(add_range(10, 20, 0, 10, 0));
	(void)add_range(20, 30, -1, 0, 0);
	vm_lock_table_settle(&table, VA(0), VA(30));
	CHECK(table.count == 3U);
	check_all(1);

	/* A range still being counted stays apart. */
	reset();
	for (n = 0; n < 1100U; n++)
		page_in(0, n);
	extend_all(add_range(0, 10, 0, 0, 0));
	right = add_range(10, 1100, 0, 10, 0);
	vm_object_lock_extend(right);
	vm_lock_table_settle(&table, VA(0), VA(1100));
	CHECK(table.count == 2U);
	check_all(1);
}

/* Removing only the pending ranges leaves the settled ones and their marks. */
static void
check_pending(
	void)
{
	unsigned n;

	reset();
	for (n = 0; n < 40U; n++)
		page_in(0, n);
	extend_all(add_range(0, 10, 0, 0, 0));
	extend_all(add_range(10, 20, 0, 20, VM_LOCK_RANGE_PENDING));
	remove_pages(0, 20, 1);
	CHECK(table.count == 1U);
	CHECK(table.ranges[0]->counted == AT(10));
	CHECK(marked(0) == 1);
	CHECK(marked(9) == 1);
	CHECK(marked(20) == 0);
	CHECK(marked(29) == 0);
	CHECK(objects[0].locked_pages == 10U);
	check_all(1);
}

/* A split with nothing removed, which leaves every mark as it was. */
static void
check_split_only(
	void)
{
	struct vm_lock_range range;
	struct vm_lock_range right;
	unsigned n;

	reset();
	for (n = 0; n < 1500U; n++)
		page_in(0, n);
	memset(&range, 0, sizeof(range));
	range.start = VA(0);
	range.size = VA(1500) - VA(0);
	range.object = &objects[0];
	vm_object_lock_extend(&range);
	vm_object_lock_extend(&range);
	CHECK(range.counted == AT(1024));

	right = range;
	right.start = VA(700);
	right.size = VA(1500) - VA(700);
	vm_object_lock_cut(&range, VA(700), VA(700), &right);
	range.size = VA(700) - VA(0);
	CHECK(range.counted == AT(700));
	CHECK(right.offset == AT(700));
	CHECK(right.counted == AT(324));
	CHECK(objects[0].locked_pages == 1024U);
	check_all(0);

	vm_object_lock_cut(&range, VA(0), VA(0), NULL);
	CHECK(range.counted == AT(700));
	CHECK(range.offset == 0);
	CHECK(objects[0].locked_pages == 1024U);
	check_all(0);
}

/*
 * The counting the design gives: mark resident pages of the range from the
 * first one not counted, and stop before the 513th.
 */
static void
model_extend(
	const struct vm_lock_range *range)
{
	unsigned first;
	unsigned past;
	unsigned v;
	unsigned taken;
	int object;

	first = (unsigned)((range->start - VA(0)) / KERN_PAGE_SIZE);
	past = first + (unsigned)(range->size / KERN_PAGE_SIZE);
	taken = 0;
	for (v = first; v < past; v++) {
		if (model[v].counted)
			continue;
		object = model[v].object;
		if (resident[object][model[v].offset]) {
			if (taken == VM_OBJECT_LOCK_BATCH)
				return;
			taken++;
		}
		model[v].counted = 1;
	}
}

/* Compares the table and the marks with the model. */
static void
check_model(
	void)
{
	static unsigned char expected[OBJECTS][OBJECT_PAGES];
	const struct vm_lock_range *range;
	unsigned object;
	unsigned v;
	unsigned n;
	unsigned first;
	unsigned past;
	unsigned counted;
	size_t index;

	memset(expected, 0, sizeof(expected));
	for (v = 0; v < MODEL_VPAGES; v++) {
		if (model[v].locked && model[v].counted && model[v].object >= 0)
			expected[model[v].object][model[v].offset] = 1;
	}
	for (object = 0; object < OBJECTS; object++) {
		for (n = 0; n < OBJECT_PAGES; n++) {
			if (!resident[object][n])
				continue;
			if (pages[object][n].locked != expected[object][n]) {
				printf("object %u page %u\n", object, n);
				CHECK(pages[object][n].locked == expected[object][n]);
				return;
			}
		}
	}

	for (index = 0; index < table.count; index++) {
		range = table.ranges[index];
		if (range->object == NULL)
			continue;
		first = (unsigned)((range->start - VA(0)) / KERN_PAGE_SIZE);
		past = first + (unsigned)(range->size / KERN_PAGE_SIZE);
		counted = 0;
		for (v = first; v < past && model[v].counted; v++)
			counted++;
		CHECK(range->counted == AT(counted));
		CHECK(range->offset == AT(model[first].offset));
		CHECK(range->object == &objects[model[first].object]);
	}
}

/* Flips pages of both objects while the lock is released. */
static void
toggle_random_pages(
	void)
{
	unsigned step;
	unsigned object;
	unsigned n;

	check_all(0);
	for (step = 0; step < 10U; step++) {
		object = random_below(OBJECTS);
		n = random_below(OBJECT_PAGES);
		if (resident[object][n])
			page_out(object, n);
		else
			page_in(object, n);
	}
	check_all(0);
}

/*
 * Removes address pages from the table and the model, changing pages while the
 * lock is released, and tells whether some cut took more than one hold.
 */
static int
random_remove(
	unsigned first,
	unsigned past,
	int pending)
{
	const struct vm_lock_range *range;
	unsigned cuts;
	unsigned before;
	unsigned v;
	size_t index;

	/* The records that the removal cuts, each releasing the lock once at least. */
	cuts = 0;
	for (index = 0; index < table.count; index++) {
		range = table.ranges[index];
		if (range->object == NULL || range->start >= VA(past) || range->start + range->size <= VA(first))
			continue;
		if (pending && (range->flags & VM_LOCK_RANGE_PENDING) == 0)
			continue;
		cuts++;
	}

	before = unlocks;
	unlock_hook = toggle_random_pages;
	remove_pages(first, past, pending);
	unlock_hook = NULL;

	for (v = first; v < past; v++) {
		if (model[v].locked && (!pending || model[v].pending))
			memset(&model[v], 0, sizeof(model[v]));
	}

	return unlocks - before > cuts;
}

/* Puts a new range into the table and the model, counting most of them. */
static void
random_add(
	unsigned first,
	unsigned past,
	int object,
	unsigned offset,
	int pending)
{
	struct vm_lock_range *range;
	unsigned v;

	range = add_range(first, past, object, offset,
	    pending ? VM_LOCK_RANGE_PENDING : 0U);
	for (v = first; v < past; v++) {
		model[v].locked = 1;
		model[v].object = object;
		model[v].offset = offset + (v - first);
		model[v].counted = 0;
		model[v].pending = pending;
	}

	if (object >= 0 && random_below(4) != 0) {
		while (range->counted < range->size) {
			model_extend(range);
			vm_object_lock_extend(range);
		}
	}
}

/* Settles [first, past) in the table and the model, and tells whether it merged. */
static int
random_settle(
	unsigned first,
	unsigned past)
{
	const struct vm_lock_range *range;
	size_t records;
	size_t index;
	unsigned v;

	/* Every range that starts below the end and reaches past the start. */
	for (index = 0; index < table.count; index++) {
		range = table.ranges[index];
		if (range->start >= VA(past) || range->start + range->size <= VA(first))
			continue;
		for (v = (unsigned)((range->start - VA(0)) / KERN_PAGE_SIZE);
		     v < (unsigned)((range->start + range->size - VA(0)) / KERN_PAGE_SIZE);
		     v++)
			model[v].pending = 0;
	}

	records = table.count;
	vm_lock_table_settle(&table, VA(first), VA(past));
	return table.count < records;
}

/* Random counting, removal, settling and page changes against the model. */
static void
check_random(
	void)
{
	struct vm_lock_range *range;
	unsigned step;
	unsigned action;
	unsigned first;
	unsigned past;
	unsigned length;
	unsigned offset;
	unsigned v;
	unsigned n;
	unsigned object_number;
	int object;
	int pending;
	int several;
	int merged;
	size_t index;
	unsigned merges;
	unsigned batched;

	/* How often the random steps merged records and cut in several holds. */
	merges = 0;
	batched = 0;

	reset();
	for (n = 0; n < OBJECT_PAGES; n++) {
		if (random_below(5) != 0)
			page_in(0, n);
		if (random_below(5) != 0)
			page_in(1, n);
	}

	for (step = 0; step < RANDOM_STEPS; step++) {
		action = random_below(10);
		if (action < 3U) {
			/* A new range where no address page is locked. */
			first = random_below(MODEL_VPAGES - 1U);
			if (table.count != 0 && random_below(2) == 0) {
				/* Right after an existing range, so that the two can merge. */
				range = table.ranges[random_below((unsigned)table.count)];
				first = (unsigned)((range->start + range->size - VA(0)) / KERN_PAGE_SIZE);
				if (first >= MODEL_VPAGES - 1U)
					continue;
			}
			length = 1U + random_below(900);
			past = first + length;
			if (past > MODEL_VPAGES)
				past = MODEL_VPAGES;
			for (v = first; v < past && !model[v].locked; v++) {
			}
			past = v;
			if (past == first)
				continue;
			object = (int)random_below(3) - 1;
			offset = random_below(OBJECT_PAGES - 1000U);

			/* Often right after its neighbour in the object too, so that they merge. */
			if (first > 0 && model[first - 1U].locked && random_below(2) == 0 &&
			    model[first - 1U].object >= 0 &&
			    model[first - 1U].offset + (past - first) < OBJECT_PAGES) {
				object = model[first - 1U].object;
				offset = model[first - 1U].offset + 1U;
			}
			pending = random_below(2) == 0;
			random_add(first, past, object, offset, pending);

			/* As the end of an mlock(), settling what it added and the neighbours. */
			if (random_below(2) == 0) {
				merged = random_settle(first > 0 ? first - 1U : 0, past + 1U);
				if (merged)
					merges++;
			}
		} else if (action < 5U) {
			/* One more batch of a range that is not yet counted. */
			for (index = 0; index < table.count; index++) {
				range = table.ranges[(index + step) % table.count];
				if (range->object != NULL && range->counted < range->size) {
					model_extend(range);
					vm_object_lock_extend(range);
					break;
				}
			}
		} else if (action < 7U) {
			first = random_below(MODEL_VPAGES - 1U);
			past = first + 1U + random_below(1200);
			if (past > MODEL_VPAGES)
				past = MODEL_VPAGES;
			pending = random_below(4) == 0;
			several = random_remove(first, past, pending);
			if (several)
				batched++;
		} else if (action == 7U) {
			first = random_below(MODEL_VPAGES - 1U);
			past = first + 1U + random_below(1200);
			if (past > MODEL_VPAGES)
				past = MODEL_VPAGES;

			merged = random_settle(first, past);
			if (merged)
				merges++;
		} else if (action == 9U && random_below(3) == 0) {
			/* A large range over a cleared space, so that a cut takes several holds. */
			several = random_remove(0, MODEL_VPAGES, 0);
			if (several)
				batched++;
			first = random_below(500);
			length = 1500U + random_below(1500);
			offset = random_below(2000);
			random_add(first, first + length, (int)random_below(2), offset, 0);
		} else {
			for (v = 0; v < 30U; v++) {
				object_number = random_below(OBJECTS);
				n = random_below(OBJECT_PAGES);
				if (resident[object_number][n])
					page_out(object_number, n);
				else
					page_in(object_number, n);
			}
		}
		check_all(1);
		check_model();
		if (failures != 0) {
			printf("at random step %u\n", step);
			return;
		}
	}

	/* The random steps reached what they are meant to reach. */
	CHECK(merges > 10U);
	CHECK(batched > 10U);
	printf("random: %u merging settles, %u removals in several holds\n", merges, batched);

	remove_pages(0, MODEL_VPAGES, 0);
	CHECK(table.count == 0);
	CHECK(objects[0].lock_tree == NULL);
	CHECK(objects[1].lock_tree == NULL);
	CHECK(objects[0].locked_pages == 0);
	CHECK(objects[1].locked_pages == 0);
}

int
main(
	void)
{
	unsigned object;

	for (object = 0; object < OBJECTS; object++) {
		pages[object] = calloc(OBJECT_PAGES, sizeof(*pages[object]));
		if (pages[object] == NULL)
			return 4;
	}

	check_basics();
	check_extend_batches();
	check_extend_sparse();
	check_index();
	check_cuts();
	check_cut_releases();
	check_cut_with_changes();
	check_shared_pages();
	check_join();
	check_pending();
	check_split_only();
	check_random();

	printf("%u checks, %u failures\n", checks, failures);
	if (failures != 0) {
		printf("vm-object-lock-host-test: FAIL\n");
		return 1;
	}

	printf("vm-object-lock-host-test: PASS\n");
	return 0;
}
